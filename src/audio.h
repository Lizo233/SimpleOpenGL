// audio.h —— 音效合成与混音（纯 DSP，不碰设备、不碰 miniaudio）
//
// 分层理由：合成和混音是纯计算，能脱离声卡单测；设备封装在
// audio_device.cpp，那一层才是唯一接触 miniaudio 的地方。
// 这样 audio_selftest 只包含本文件就能验波形，不需要链接 4MB 的头。
//
// 采样率约定：clip 自带 sampleRate 字段，播放时按「设备采样率 / clip 采样率」
// 换算步进。所以设备开成 44100 还是 48000 都不用重新生成素材。
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <mutex>
#include <vector>

namespace audio {

// 音效种类。用枚举而非字符串：调用点是编译期常量，
// 拼错会直接编译失败，而不是运行时找不到就静默不响。
enum class Sfx : int {
    Dig = 0,    // 挖掉一个方块
    Place,      // 放下一个方块
    Step,       // 脚步
    Jump,       // 起跳
    Land,       // 落地
    Count
};
inline constexpr int kSfxCount = static_cast<int>(Sfx::Count);

inline constexpr int kSampleRate = 48000;   // 生成时的采样率
inline constexpr int kMaxVoices  = 16;      // 同时最多混多少个声音

// 一段单声道 PCM，值域 [-1, 1]。
struct Clip {
    std::vector<float> samples;
    int sampleRate = kSampleRate;

    bool empty() const { return samples.empty(); }
    size_t frames() const { return samples.size(); }
};

namespace detail {

// 确定性伪随机。不用 std::rand：它有全局状态，多线程下互相干扰，
// 而且不同 CRT 实现序列不同，自检没法断言具体波形。
struct Lcg {
    uint32_t s;
    explicit Lcg(uint32_t seed) : s(seed) {}
    uint32_t next() { s = s * 1664525u + 1013904223u; return s; }
    // [-1, 1)：取高 24 位映射到 24 位有符号区间
    float bi() { return static_cast<float>(next() >> 8) * (2.0f / 16777216.0f) - 1.0f; }
};

// 软限幅：|x| <= kKnee 时原样通过，超过后续渐近到 1。
//
// 不用 x/(1+|x|)：那个函数在 x=0.9 时输出 0.47，把正常音量砍掉一半，
// 动态范围全丢（实测 gain=1.0 与 gain=0.25 的峰值只差 1.4 倍，
// 听起来毫无区别）。分段后小信号完全不动，只有峰值被削。
inline float softClip(float x) {
    // 阈值取 0.8：单音效归一化到 0.9，只被削 0.067（0.9 -> 0.867），
    // 听不出差别；两个音效叠到 1.8 时才明显压到 0.967。
    // 取 0.6 会把单音削到 0.77，音量与动态范围都白丢。
    constexpr float kKnee = 0.8f;
    constexpr float kRoom = 1.0f - kKnee;
    const float ax = std::fabs(x);
    if (ax <= kKnee) return x;
    const float over = ax - kKnee;
    const float y = kKnee + kRoom * (over / (over + kRoom));
    return (x < 0.0f) ? -y : y;
}

// 一阶低通。用于把白噪声削成「材质感」——噪声全频段听起来像
// 电流声，滤掉高频才像干燥的土/草。
struct OnePole {
    float y = 0.0f;
    float a = 0.5f;
    void setCutoff(float hz, float sr) {
        a = 1.0f - std::exp(-6.2831853f * hz / sr);
        // 必须写成 (std::min)(...)：windows.h 里 min/max 是宏，
        // 展开后 std::min( 会变成语法错误。本项目不定义 NOMINMAX
        // （GLFW/GLAD 依赖那些宏的可用性），所以只能这样绕。
        a = (std::min)(1.0f, (std::max)(0.0f, a));
    }
    float run(float x) { y += (x - y) * a; return y; }
};

// 指数衰减包络，前 attack 秒线性起音。
// 直接用 exp 起音会从 0 突然跳到 1，听感上是「咔」的一声爆音。
inline float env(float t, float attack, float decay) {
    if (t < 0.0f) return 0.0f;
    const float a = (t < attack) ? (t / attack) : 1.0f;
    return a * std::exp(-t * decay);
}

// 把峰值归一到 peak。各音效单独录/单独合成时响度差异很大，
// 归一化后只靠触发时的 gain 控制音量，调起来才有意义。
inline void normalizePeak(Clip& c, float peak = 0.9f) {
    float m = 0.0f;
    for (float v : c.samples) m = (std::max)(m, std::fabs(v));
    if (m < 1e-6f) return;
    const float g = peak / m;
    for (float& v : c.samples) v *= g;
}

} // namespace detail

// ---------------- 程序化音效 ----------------
// 全部靠波形合成，不依赖任何素材文件。好处是零版权风险、零体积，
// 参数就在代码里，改一个数字就能换手感。

// 挖掘：高频碎裂声 + 一点低频土体。
// 草/土是软材质，所以噪声占主导；如果是挖石头，该把低通截止调高、
// 再叠一段更硬的瞬态。
inline Clip makeDig(int sr = kSampleRate) {
    const float dur = 0.14f;
    const int n = static_cast<int>(dur * sr);
    Clip c;
    c.sampleRate = sr;
    c.samples.resize(n);

    detail::Lcg rng(0x51A9u);
    detail::OnePole lp;  lp.setCutoff(2600.0f, static_cast<float>(sr));
    detail::OnePole hp;  hp.setCutoff(180.0f,  static_cast<float>(sr));

    for (int i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(sr);
        const float noise = rng.bi();
        const float body  = lp.run(noise);   // 中频主体
        const float low   = hp.run(noise);   // 低频土体
        const float s = body * 0.85f + low * 0.25f
                      + 0.22f * std::sin(6.2831853f * 150.0f * t);
        c.samples[i] = s * detail::env(t, 0.003f, 34.0f);
    }
    detail::normalizePeak(c);
    return c;
}

// 放置：比挖掘更钝、更短。东西放下去是「噗」不是「啪」。
inline Clip makePlace(int sr = kSampleRate) {
    const float dur = 0.10f;
    const int n = static_cast<int>(dur * sr);
    Clip c;
    c.sampleRate = sr;
    c.samples.resize(n);

    detail::Lcg rng(0x9C31u);
    detail::OnePole lp; lp.setCutoff(1100.0f, static_cast<float>(sr));

    for (int i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(sr);
        const float s = lp.run(rng.bi()) * 0.95f
                      + 0.30f * std::sin(6.2831853f * 95.0f * t);
        c.samples[i] = s * detail::env(t, 0.002f, 52.0f);
    }
    detail::normalizePeak(c);
    return c;
}

// 脚步：很轻的一下。触发时 gain 给 0.3 左右，否则在密集移动时
// 会盖过挖放音效。
inline Clip makeStep(int sr = kSampleRate) {
    const float dur = 0.07f;
    const int n = static_cast<int>(dur * sr);
    Clip c;
    c.sampleRate = sr;
    c.samples.resize(n);

    detail::Lcg rng(0x2EF7u);
    detail::OnePole lp; lp.setCutoff(1500.0f, static_cast<float>(sr));

    for (int i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(sr);
        c.samples[i] = lp.run(rng.bi()) * detail::env(t, 0.0015f, 62.0f);
    }
    detail::normalizePeak(c);
    return c;
}

// 起跳：向上滑音。用指数滑而不是线性——听觉对频率是对数感知，
// 线性滑音听起来前快后慢。
inline Clip makeJump(int sr = kSampleRate) {
    const float dur = 0.16f;
    const int n = static_cast<int>(dur * sr);
    Clip c;
    c.sampleRate = sr;
    c.samples.resize(n);

    detail::Lcg rng(0x7A11u);
    double phase = 0.0;
    const double f0 = 240.0, f1 = 520.0;

    for (int i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(sr);
        const double frac = static_cast<double>(t) / dur;
        const double f = f0 * std::pow(f1 / f0, frac);
        phase += 6.283185307179586 * f / sr;
        const float tone = static_cast<float>(std::sin(phase));
        const float s = tone * 0.85f + rng.bi() * 0.12f;
        c.samples[i] = s * detail::env(t, 0.004f, 18.0f);
    }
    detail::normalizePeak(c);
    return c;
}

// 落地：低频闷响 + 一点灰尘的噪声。
inline Clip makeLand(int sr = kSampleRate) {
    const float dur = 0.16f;
    const int n = static_cast<int>(dur * sr);
    Clip c;
    c.sampleRate = sr;
    c.samples.resize(n);

    detail::Lcg rng(0x3D05u);
    detail::OnePole lp; lp.setCutoff(700.0f, static_cast<float>(sr));

    for (int i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(sr);
        const float s = lp.run(rng.bi()) * 0.55f
                      + 0.75f * std::sin(6.2831853f * 80.0f * t);
        c.samples[i] = s * detail::env(t, 0.002f, 26.0f);
    }
    detail::normalizePeak(c);
    return c;
}

// 全套音效，顺序与 Sfx 枚举一致。
inline std::vector<Clip> makeDefaultClips(int sr = kSampleRate) {
    std::vector<Clip> v(kSfxCount);
    v[static_cast<int>(Sfx::Dig)]   = makeDig(sr);
    v[static_cast<int>(Sfx::Place)] = makePlace(sr);
    v[static_cast<int>(Sfx::Step)]  = makeStep(sr);
    v[static_cast<int>(Sfx::Jump)]  = makeJump(sr);
    v[static_cast<int>(Sfx::Land)]  = makeLand(sr);
    return v;
}

// ---------------- 混音器 ----------------
// 纯 DSP：把若干正在播放的 voice 混成一段输出。
// 不认识设备、不认识 miniaudio，所以能单测。
class Mixer {
public:
    Mixer() : clips_(kSfxCount) {}

    void setClips(std::vector<Clip> c) {
        std::lock_guard<std::mutex> lk(m_);
        clips_ = std::move(c);
        // 换素材后旧 voice 的索引可能越界，一律停掉。
        for (auto& v : voices_) v = Voice{};
    }

    // 设备采样率。clip 与它不同时靠 step 换算，所以不用重新合成素材。
    void setDeviceSampleRate(int sr) {
        if (sr > 0) deviceRate_ = sr;
    }
    int deviceSampleRate() const { return deviceRate_; }

    // 触发一次播放。主线程调用，设备回调线程消费。
    void trigger(Sfx id, float gain = 1.0f, float pitch = 1.0f) {
        const int idx = static_cast<int>(id);
        if (idx < 0 || idx >= static_cast<int>(clips_.size())) return;
        if (gain <= 0.0f) return;
        if (pitch < 0.05f) pitch = 0.05f;
        if (pitch > 8.0f)  pitch = 8.0f;

        std::lock_guard<std::mutex> lk(m_);
        const Clip& c = clips_[idx];
        if (c.empty()) return;

        int slot = -1;
        for (int i = 0; i < kMaxVoices; ++i) {
            if (!voices_[i].active) { slot = i; break; }
        }
        if (slot < 0) {
            // 全忙：抢「进度最靠后」的那个。
            // 快速连点挖方块时，玩家想听的是最新一下，不是被压住的旧声音，
            // 而最靠后的 voice 本来也快播完了，抢它损失最小。
            double best = -1.0;
            for (int i = 0; i < kMaxVoices; ++i) {
                const Voice& v = voices_[i];
                if (!v.active || v.clip < 0) continue;
                const auto& sc = clips_[v.clip];
                if (sc.empty()) continue;
                const double frac = v.pos / static_cast<double>(sc.frames());
                if (frac > best) { best = frac; slot = i; }
            }
            if (slot < 0) slot = 0;   // 兜底：理论上到不了
        }

        Voice& v = voices_[slot];
        v.clip   = idx;
        v.pos    = 0.0;
        v.gain   = gain;
        v.step   = static_cast<double>(c.sampleRate) / static_cast<double>(deviceRate_)
                 * static_cast<double>(pitch);
        v.active = true;
        ++triggered_;
    }

    // 混出 frames 个单声道样本。out 必须先分配好。
    // 设备回调里调，必须是实时安全的：不 malloc，锁的临界区极短。
    void render(float* out, int frames) {
        if (!out || frames <= 0) return;
        std::memset(out, 0, static_cast<size_t>(frames) * sizeof(float));

        std::lock_guard<std::mutex> lk(m_);
        for (auto& v : voices_) {
            if (!v.active) continue;
            if (v.clip < 0 || v.clip >= static_cast<int>(clips_.size())) {
                v.active = false;
                continue;
            }
            const Clip& c = clips_[v.clip];
            const double n = static_cast<double>(c.frames());
            if (n < 2.0) { v.active = false; continue; }

            for (int i = 0; i < frames; ++i) {
                // 留一格给插值的右邻，所以上界是 n-1 而不是 n
                if (v.pos >= n - 1.0) { v.active = false; break; }
                const size_t k = static_cast<size_t>(v.pos);
                const float frac = static_cast<float>(v.pos - static_cast<double>(k));
                const float a = c.samples[k];
                const float b = c.samples[k + 1];
                out[i] += (a + (b - a) * frac) * v.gain;
                v.pos += v.step;   // 线性插值读，所以变调不会产生混叠台阶
            }
        }

        // 软限幅：多个音效叠在一起超 1.0 时不出「咔哒」撕裂，
        // 但单个音效（正常音量下峰值 ~0.9）基本原样通过。
        for (int i = 0; i < frames; ++i) {
            out[i] = detail::softClip(out[i]);
        }
    }

    int activeVoices() const {
        std::lock_guard<std::mutex> lk(m_);
        int n = 0;
        for (const auto& v : voices_) if (v.active) ++n;
        return n;
    }

    uint64_t triggered() const {
        std::lock_guard<std::mutex> lk(m_);
        return triggered_;
    }

private:
    struct Voice {
        int    clip   = -1;
        double pos    = 0.0;
        float  gain   = 0.0f;
        double step   = 1.0;
        bool   active = false;
    };

    mutable std::mutex m_;
    std::vector<Clip>  clips_;
    Voice              voices_[kMaxVoices];
    int                deviceRate_ = kSampleRate;
    uint64_t           triggered_  = 0;
};

// ---------------- 设备层接口 ----------------
// 实现在 audio_device.cpp。这里只做声明，好处是包含 audio.h 的
// 翻译单元不会连带编译 4.16 MB 的 miniaudio.h。

bool start();          // 打开设备并生成默认音效；失败返回 false（游戏照跑，只是没声）
void stop();
bool isStarted();
int  deviceSampleRate();
const char* backendName();

void play(Sfx id, float gain = 1.0f, float pitch = 1.0f);

void setMuted(bool m);
bool muted();
bool toggleMuted();    // 返回切换后的状态

Mixer& mixer();

// 设备回调累计拉走的帧数。
//
// 这是「真的在出声」的硬证据：只证明 ma_device_start 返回成功还不够
// （驱动可能接受启动但不给回调），而这个计数每 10ms 就应该涨 480。
// 停止增长就说明设备卡住或已被系统抢占。
uint64_t framesRendered();

// 供自检：不经声卡直接混音，用来断言「触发后确实有非零样本」。
void renderForTest(float* out, int frames);

} // namespace audio
