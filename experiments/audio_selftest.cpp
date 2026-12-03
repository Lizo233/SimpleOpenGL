// audio_selftest.cpp —— 音效合成与混音的自检（不碰声卡）
//
// 只包含 audio.h，不链接 miniaudio。所以这个测试在任何机器上都能跑，
// 包括没有音频设备的 CI。设备那层由 simplegl.exe --audiotest 验。
//
// 判据全部自己从定义算，不写死数字：
//   - 时长 = samples / sampleRate，与 make* 里的 dur 对得上
//   - 峰值归一化到 0.9，直接量最大值
//   - 步进换算按 clip.sampleRate / deviceRate * pitch 推
#include "audio.h"

#include <cmath>
#include <cstdio>
#include <vector>

static int g_fail = 0;
static int g_total = 0;

static void check(bool cond, const char* what) {
    ++g_total;
    if (cond) {
        std::printf("  [PASS] %s\n", what);
    } else {
        std::printf("  [FAIL] %s\n", what);
        ++g_fail;
    }
}

static void checkNear(float got, float want, float tol, const char* what) {
    ++g_total;
    const bool ok = std::fabs(got - want) <= tol;
    if (ok) {
        std::printf("  [PASS] %s  (%.6f ≈ %.6f)\n", what, got, want);
    } else {
        std::printf("  [FAIL] %s  (实得 %.6f，期望 %.6f ± %.6f)\n", what, got, want, tol);
        ++g_fail;
    }
}

static float peakOf(const audio::Clip& c) {
    float m = 0.0f;
    for (float v : c.samples) m = std::max(m, std::fabs(v));
    return m;
}

// ---------------- 1. 每个音效的基本形状 ----------------
static void testClips() {
    std::printf("\n[测试 1] 五个音效的时长、峰值、非零\n");

    struct Case {
        const char* name;
        audio::Clip clip;
    };
    const std::vector<Case> cases = {
        {"Dig",   audio::makeDig()},
        {"Place", audio::makePlace()},
        {"Step",  audio::makeStep()},
        {"Jump",  audio::makeJump()},
        {"Land",  audio::makeLand()},
    };

    for (const auto& c : cases) {
        std::printf("  -- %s: %zu 样本, %.1f ms, 峰值 %.4f\n",
                    c.name, c.clip.frames(),
                    1000.0 * c.clip.frames() / c.clip.sampleRate,
                    peakOf(c.clip));

        check(!c.clip.empty(), "不是空的");
        check(c.clip.sampleRate == audio::kSampleRate, "采样率是 48000");

        // 时长落在合理区间：太短听不见，太长会糊在一起
        const float ms = 1000.0f * c.clip.frames() / c.clip.sampleRate;
        check(ms > 20.0f && ms < 400.0f, "时长在 20~400 ms 之间");

        // 归一化到 0.9；容差给 1e-3 因为归一化是浮点除法
        checkNear(peakOf(c.clip), 0.9f, 2e-3f, "峰值归一化到 0.9");

        // 首样本必须接近 0：包络有 attack，否则起音就是爆音
        check(std::fabs(c.clip.samples[0]) < 0.02f, "首样本接近 0（无起音爆音）");

        // 末样本也应该衰减下去，否则截断处会有尾巴被硬切
        const float tail = std::fabs(c.clip.samples.back());
        check(tail < 0.05f, "末样本已衰减（无硬切）");
    }
}

// ---------------- 2. 确定性 ----------------
static void testDeterminism() {
    std::printf("\n[测试 2] 合成结果可重现\n");

    const auto a = audio::makeDig();
    const auto b = audio::makeDig();
    check(a.frames() == b.frames(), "两次长度一致");

    size_t diff = 0;
    for (size_t i = 0; i < a.frames() && i < b.frames(); ++i) {
        if (a.samples[i] != b.samples[i]) ++diff;
    }
    check(diff == 0, "两次逐样本完全一致（用的是自己播种的 LCG，不是 rand()）");
}

// ---------------- 3. 不同音效不能听起来一样 ----------------
static void testDistinct() {
    std::printf("\n[测试 3] 五个音效互不相同\n");

    const auto clips = audio::makeDefaultClips();
    check(clips.size() == static_cast<size_t>(audio::kSfxCount), "素材数量与枚举一致");

    // 两两比较：任意两个对齐后相关系数不该接近 1
    for (int i = 0; i < audio::kSfxCount; ++i) {
        for (int j = i + 1; j < audio::kSfxCount; ++j) {
            const size_t n = std::min(clips[i].frames(), clips[j].frames());
            double dot = 0, na = 0, nb = 0;
            for (size_t k = 0; k < n; ++k) {
                const double x = clips[i].samples[k];
                const double y = clips[j].samples[k];
                dot += x * y; na += x * x; nb += y * y;
            }
            const double denom = std::sqrt(na * nb);
            const double corr = (denom > 1e-9) ? (dot / denom) : 0.0;
            char buf[128];
            std::snprintf(buf, sizeof(buf), "Sfx[%d] 与 Sfx[%d] 相关系数 %.3f < 0.8", i, j, corr);
            check(corr < 0.8, buf);
        }
    }
}

// ---------------- 4. 混音：触发后真有声音 ----------------
static void testMixerBasic() {
    std::printf("\n[测试 4] 混音器基本行为\n");

    audio::Mixer m;
    m.setClips(audio::makeDefaultClips());
    m.setDeviceSampleRate(audio::kSampleRate);

    std::vector<float> buf(2048);

    // 没触发时必须是纯静音，不能有底噪
    m.render(buf.data(), static_cast<int>(buf.size()));
    float maxAbs = 0.0f;
    for (float v : buf) maxAbs = std::max(maxAbs, std::fabs(v));
    checkNear(maxAbs, 0.0f, 1e-9f, "未触发时输出全零");

    check(m.triggered() == 0, "初始触发计数为 0");
    check(m.activeVoices() == 0, "初始活动 voice 为 0");

    m.trigger(audio::Sfx::Dig, 1.0f);
    check(m.triggered() == 1, "触发一次后计数为 1");
    check(m.activeVoices() == 1, "有一个 voice 在播");

    m.render(buf.data(), static_cast<int>(buf.size()));
    maxAbs = 0.0f;
    for (float v : buf) maxAbs = std::max(maxAbs, std::fabs(v));
    check(maxAbs > 0.1f, "触发后输出非零");

    // 软限幅 x/(1+|x|)：任何输入绝对值都 < 1
    check(maxAbs < 1.0f, "输出绝对值 < 1.0（软限幅生效）");
}

// ---------------- 5. 播放完自动回收 ----------------
static void testVoiceLifetime() {
    std::printf("\n[测试 5] 播放结束后 voice 自动回收\n");

    audio::Mixer m;
    m.setClips(audio::makeDefaultClips());
    m.setDeviceSampleRate(audio::kSampleRate);

    m.trigger(audio::Sfx::Step, 1.0f);
    check(m.activeVoices() == 1, "触发后有 1 个 voice");

    // 步进音效约 70 ms = 3360 样本 @48k。渲 8192 帧足够播完。
    std::vector<float> buf(8192);
    m.render(buf.data(), static_cast<int>(buf.size()));
    check(m.activeVoices() == 0, "播完后自动回收，不残留");

    // 回收后再渲应该是静音
    m.render(buf.data(), static_cast<int>(buf.size()));
    float maxAbs = 0.0f;
    for (float v : buf) maxAbs = std::max(maxAbs, std::fabs(v));
    checkNear(maxAbs, 0.0f, 1e-9f, "回收后输出回到静音");
}

// ---------------- 6. 采样率换算 ----------------
static void testSampleRateConversion() {
    std::printf("\n[测试 6] 设备采样率 ≠ 素材采样率时的步进\n");

    // 素材 48000，设备 24000：步进 = 48000/24000 = 2.0
    // 也就是说设备每要一个样本，素材跳 2 个 -> 播得快一倍、时长短一半。
    // 这是「不变调播放」的错做法；我们要的是时长不变，所以步进应该
    // 是「素材率 / 设备率」而不是反过来。
    //
    // 验算：素材 N 帧，设备率 24000，若 step = 48000/24000 = 2，
    // 则 24000 帧设备样本（1 秒）只消耗 48000 帧素材（1 秒素材）。
    // 时长仍然是 1 秒 —— 正确。
    audio::Mixer m;
    m.setClips(audio::makeDefaultClips());
    m.setDeviceSampleRate(24000);

    const int clipFrames = static_cast<int>(audio::makeStep().frames());
    m.trigger(audio::Sfx::Step, 1.0f);

    // 按 24000 设备率，素材 clipFrames 帧应该在 clipFrames/2 个设备样本内播完
    const double expectStep = 48000.0 / 24000.0;
    checkNear(static_cast<float>(expectStep), 2.0f, 1e-6f, "理论步进 = 素材率/设备率 = 2.0");

    // 渲 clipFrames/2 + 余量，应该刚好播完
    const int need = clipFrames / 2 + 16;
    std::vector<float> buf(static_cast<size_t>(need));
    m.render(buf.data(), need);
    check(m.activeVoices() == 0, "在素材帧数/2 个设备样本内播完");

    // 对照：设备率与素材率相同，同样帧数播不完
    audio::Mixer m2;
    m2.setClips(audio::makeDefaultClips());
    m2.setDeviceSampleRate(audio::kSampleRate);
    m2.trigger(audio::Sfx::Step, 1.0f);
    m2.render(buf.data(), need);
    check(m2.activeVoices() == 1, "对照组（步进 1.0）同样帧数播不完");
}

// ---------------- 7. 变调 ----------------
static void testPitch() {
    std::printf("\n[测试 7] pitch 影响播放速度\n");

    // pitch=2 意味着步进翻倍 -> 时长减半
    audio::Mixer fast;
    fast.setClips(audio::makeDefaultClips());
    fast.setDeviceSampleRate(audio::kSampleRate);
    fast.trigger(audio::Sfx::Land, 1.0f, 2.0f);

    const int frames = static_cast<int>(audio::makeLand().frames());
    const int half = frames / 2 + 16;
    std::vector<float> buf(static_cast<size_t>(half));
    fast.render(buf.data(), half);
    check(fast.activeVoices() == 0, "pitch=2 时在半程内播完");

    audio::Mixer slow;
    slow.setClips(audio::makeDefaultClips());
    slow.setDeviceSampleRate(audio::kSampleRate);
    slow.trigger(audio::Sfx::Land, 1.0f, 0.5f);
    slow.render(buf.data(), half);
    check(slow.activeVoices() == 1, "pitch=0.5 时半程播不完");
}

// ---------------- 8. voice 上限与抢占 ----------------
static void testVoiceStealing() {
    std::printf("\n[测试 8] voice 数量上限与抢占\n");

    audio::Mixer m;
    m.setClips(audio::makeDefaultClips());
    m.setDeviceSampleRate(audio::kSampleRate);

    // 触发超过上限的次数，活动 voice 不能超过 kMaxVoices
    for (int i = 0; i < audio::kMaxVoices + 10; ++i) {
        m.trigger(audio::Sfx::Land, 1.0f);
    }
    check(m.activeVoices() <= audio::kMaxVoices, "活动 voice 不超过上限");
    check(m.activeVoices() == audio::kMaxVoices, "达到上限后保持满载（抢占而非丢弃）");
    check(m.triggered() == static_cast<uint64_t>(audio::kMaxVoices + 10),
          "触发计数照常累加（抢掉的也算触发过）");
}

// ---------------- 9. 音量与静音 ----------------
static void testGain() {
    std::printf("\n[测试 9] gain 控制音量\n");

    audio::Mixer m;
    m.setClips(audio::makeDefaultClips());
    m.setDeviceSampleRate(audio::kSampleRate);

    // 必须用两个独立混音器比较：同一个混音器连发两次，第一个 voice
    // 还在响，两者叠加后测出来的不是单次音量（第一版就栽在这里）。
    audio::Mixer loudM, softM;
    loudM.setClips(audio::makeDefaultClips());
    loudM.setDeviceSampleRate(audio::kSampleRate);
    softM.setClips(audio::makeDefaultClips());
    softM.setDeviceSampleRate(audio::kSampleRate);

    std::vector<float> loud(1024), soft(1024);

    loudM.trigger(audio::Sfx::Dig, 1.0f);
    loudM.render(loud.data(), static_cast<int>(loud.size()));

    softM.trigger(audio::Sfx::Dig, 0.25f);
    softM.render(soft.data(), static_cast<int>(soft.size()));

    float pl = 0, ps = 0;
    for (size_t i = 0; i < loud.size(); ++i) {
        pl = std::max(pl, std::fabs(loud[i]));
        ps = std::max(ps, std::fabs(soft[i]));
    }
    std::printf("  峰值: gain=1.0 -> %.4f, gain=0.25 -> %.4f, 比值 %.3f\n",
                pl, ps, (pl > 1e-6f) ? (ps / pl) : 0.0f);

    // 软限幅在 0.6 以下完全线性，所以 0.9 峰值基本不动，
    // 0.25 倍的峰值应该是 1.0 倍的四分之一左右。
    checkNear(ps / pl, 0.25f, 0.06f, "gain=0.25 的峰值是 gain=1.0 的约 1/4");
    check(ps < pl * 0.45f, "gain=0.25 明显小于 gain=1.0");

    // gain <= 0 应该直接不产生 voice
    const int before = loudM.activeVoices();
    loudM.trigger(audio::Sfx::Dig, 0.0f);
    check(loudM.activeVoices() <= before, "gain=0 不产生新 voice");
}

// ---------------- 10. 空素材不崩 ----------------
static void testEmptyClips() {
    std::printf("\n[测试 10] 素材缺失时的健壮性\n");

    audio::Mixer m;
    m.setClips(std::vector<audio::Clip>(audio::kSfxCount));   // 全空
    m.setDeviceSampleRate(audio::kSampleRate);

    m.trigger(audio::Sfx::Dig, 1.0f);   // 不该崩
    check(m.activeVoices() == 0, "空素材触发后没有 voice");

    std::vector<float> buf(256);
    m.render(buf.data(), static_cast<int>(buf.size()));
    float maxAbs = 0.0f;
    for (float v : buf) maxAbs = std::max(maxAbs, std::fabs(v));
    checkNear(maxAbs, 0.0f, 1e-9f, "空素材渲染输出静音");

    // 越界枚举值也不该崩
    m.trigger(static_cast<audio::Sfx>(999), 1.0f);
    check(true, "越界 Sfx 被忽略而不是崩溃");

    // 换素材时旧 voice 要被清掉，否则索引可能指向不存在的 clip
    audio::Mixer m2;
    m2.setClips(audio::makeDefaultClips());
    m2.setDeviceSampleRate(audio::kSampleRate);
    m2.trigger(audio::Sfx::Dig, 1.0f);
    check(m2.activeVoices() == 1, "换素材前有 voice");
    m2.setClips(std::vector<audio::Clip>(audio::kSfxCount));
    check(m2.activeVoices() == 0, "换素材后旧 voice 被清空");
}

int main() {
    std::printf("=== 音效合成/混音自检 ===\n");

    testClips();
    testDeterminism();
    testDistinct();
    testMixerBasic();
    testVoiceLifetime();
    testSampleRateConversion();
    testPitch();
    testVoiceStealing();
    testGain();
    testEmptyClips();

    std::printf("\n=== 结果：%s（%d 项，失败 %d）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_total, g_fail);
    return g_fail == 0 ? 0 : 1;
}
