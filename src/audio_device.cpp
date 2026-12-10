// audio_device.cpp —— miniaudio 设备封装（唯一接触 miniaudio 的地方）
//
// 为什么单独一个 .cpp：miniaudio.h 4.16 MB，把它 include 进 audio.h
// 会让每个包含 audio.h 的翻译单元都编译一遍这 4MB，构建时间从
// 秒级变成分钟级。这里用 MA_IMPLEMENTATION 只编译一次。
//
// 线程模型（与渲染/存储一致的做法）：
//   主线程 engine.play(...)  →  加锁写一个「请求队列」
//   音频回调线程 render()    →  取走请求、混音、写设备缓冲
//
// 主线程绝不直接调 SourceVoice 式的同步 COM 接口，所以游戏逻辑
// 不会被声卡阻塞。回调线程也绝不碰 World / Player，只处理 float。
#include "audio.h"

#define MA_NO_DECODING      // 不用 mp3/wav/flac 解码，素材是自己合成的
#define MA_NO_ENCODING      // 不导出
#define MA_NO_GENERATION    // 不用 ma_waveform / ma_noise 那套（我们有自己的一套）
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE        // 用最底层的 device + data callback，不需要 engine 的节点图
#define MINIAUDIO_IMPLEMENTATION
#include "third_party/miniaudio/miniaudio.h"

#include <atomic>
#include <cstdio>

namespace audio {

namespace {

// 设备一次要 frames 个样本时，我们混出来再交给 miniaudio。
// 上限：某些驱动会要求很大的周期，先按 8192 备着，超出就截断。
// （正常 wasapi shared 模式是 480 frames 左右，这个上限很宽松。）
constexpr int kMaxPeriodFrames = 8192;

class Engine {
public:
    bool start() {
        if (started_) return true;

        clips_ = makeDefaultClips(kSampleRate);
        mixer_.setClips(clips_);

        // 环境音素材在这里生成一次（48 秒，约 9.2 MB float）。
        // 生成耗时实测约 200ms（主要是混响），放在设备启动前一次性付清，
        // 不进音频回调，也不拖慢每一帧。
        mixer_.setAmbient(makeAmbient(48.0f, kSampleRate), kDefaultAmbientGain);

        ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
        cfg.playback.format   = ma_format_f32;
        cfg.playback.channels = kChannels;
        cfg.sampleRate        = 0;      // 0 = 跟随设备原生采样率
        cfg.dataCallback      = &Engine::onData;
        cfg.pUserData         = this;
        cfg.periodSizeInFrames = 480;   // 10ms @48k，声音延迟与断流风险的折中

        if (ma_device_init(nullptr, &cfg, &device_) != MA_SUCCESS) {
            std::fprintf(stderr, "[audio] ma_device_init 失败\n");
            return false;
        }
        // 设备实际采样率可能不是 48000（蓝牙耳机常见 44100/16000）。
        // mixer 按它换算步进，所以不用重新合成素材。
        mixer_.setDeviceSampleRate(static_cast<int>(device_.sampleRate));

        if (ma_device_start(&device_) != MA_SUCCESS) {
            std::fprintf(stderr, "[audio] ma_device_start 失败\n");
            ma_device_uninit(&device_);
            return false;
        }
        started_ = true;
        return true;
    }

    void stop() {
        if (!started_) return;
        started_ = false;
        ma_device_uninit(&device_);   // 内部会先停回调，不会再进 onData
    }

    bool started() const { return started_; }
    int  sampleRate() const { return mixer_.deviceSampleRate(); }
    const char* backendName() const {
        return started_ ? ma_get_backend_name(device_.pContext->backend) : "(未启动)";
    }

    void play(Sfx id, float gain, float pitch) {
        if (!started_ || muted_) return;
        mixer_.trigger(id, gain, pitch);
    }

    void setMuted(bool m) { muted_ = m; }
    bool muted() const { return muted_; }

    bool setAmbientEnabled(bool on) {
        if (!started_) return false;
        mixer_.setAmbientEnabled(on);
        return mixer_.ambientEnabled();
    }
    bool ambientEnabled() const {
        return const_cast<Engine*>(this)->mixer_.ambientEnabled();
    }
    void setAmbientGain(float g) {
        if (!started_) return;
        mixer_.setAmbientGain(g);
    }
    float ambientGain() const {
        return const_cast<Engine*>(this)->mixer_.ambientGain();
    }

    Mixer& mixer() { return mixer_; }

    uint64_t framesRendered() const {
        return framesRendered_.load(std::memory_order_relaxed);
    }

private:
    static constexpr int kChannels = 2;   // 立体声，左右写同样的样本（音效不需要定位）

    static void onData(ma_device* dev, void* out, const void* /*in*/, ma_uint32 frameCount) {
        Engine* self = static_cast<Engine*>(dev->pUserData);
        float* dst = static_cast<float*>(out);
        if (!self || !dst) return;

        // 每进一次回调就把帧数记一笔：这是「设备真的在跑」的唯一硬证据。
        self->framesRendered_.fetch_add(frameCount, std::memory_order_relaxed);

        // 分块混音：一次回调可能要很多帧，而混音器用的是栈上临时缓冲。
        ma_uint32 left = frameCount;
        ma_uint32 done = 0;
        while (left > 0) {
            const int chunk = static_cast<int>(left < kMaxPeriodFrames ? left : kMaxPeriodFrames);
            self->mixer_.render(self->scratch_, chunk);
            // 单声道 -> 双声道：同一份样本写两次
            for (int i = 0; i < chunk; ++i) {
                const float v = self->scratch_[i];
                dst[(done + i) * kChannels + 0] = v;
                dst[(done + i) * kChannels + 1] = v;
            }
            done += chunk;
            left -= chunk;
        }
    }

    ma_device device_{};
    Mixer     mixer_;
    std::vector<Clip> clips_;
    float     scratch_[kMaxPeriodFrames] = {};
    bool      started_ = false;
    bool      muted_   = false;
    std::atomic<uint64_t> framesRendered_{0};
};

Engine& engine() {
    static Engine e;   // 函数内静态：避免静态初始化顺序问题
    return e;
}

} // namespace

// ---------------- 对外接口 ----------------

bool start() { return engine().start(); }
void stop()  { engine().stop(); }
bool isStarted() { return engine().started(); }
int  deviceSampleRate() { return engine().sampleRate(); }
const char* backendName() { return engine().backendName(); }

void play(Sfx id, float gain, float pitch) { engine().play(id, gain, pitch); }

void setMuted(bool m) { engine().setMuted(m); }
bool muted() { return engine().muted(); }
bool toggleMuted() {
    const bool m = !engine().muted();
    engine().setMuted(m);
    return m;
}

bool setAmbientEnabled(bool on) { return engine().setAmbientEnabled(on); }
bool ambientEnabled() { return engine().ambientEnabled(); }
bool toggleAmbient() { return engine().setAmbientEnabled(!engine().ambientEnabled()); }
float ambientGain() { return engine().ambientGain(); }
void setAmbientGain(float g) { engine().setAmbientGain(g); }

Mixer& mixer() { return engine().mixer(); }

uint64_t framesRendered() { return engine().framesRendered(); }

// 供自检用：直接把混音器渲染到缓冲，不需要声卡。
// 这样 CI / 无音频设备的环境也能验「触发后确实有声音」。
void renderForTest(float* out, int frames) { engine().mixer().render(out, frames); }

} // namespace audio
