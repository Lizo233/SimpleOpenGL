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
    Pickup,     // 拾取掉落物
    Count
};
inline constexpr int kSfxCount = static_cast<int>(Sfx::Count);

inline constexpr int kSampleRate = 48000;   // 生成时的采样率
inline constexpr int kMaxVoices  = 16;      // 同时最多混多少个声音
// 环境音默认音量。素材峰值归一化到 0.5，乘 0.35 后峰值约 0.175，
// 在音效（峰值 0.9）下面垫一层，不会盖住挖掘/脚步。
inline constexpr float kDefaultAmbientGain = 0.35f;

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

// 拾取：短促上扬的「啵/叮」一声（类似 Minecraft 捡起物品的 pop）。
// 用指数上滑音 + 极快衰减：0.09 秒，不会和脚步/挖掘声糊在一起。
inline Clip makePickup(int sr = kSampleRate) {
    const float dur = 0.09f;
    const int n = static_cast<int>(dur * sr);
    Clip c;
    c.sampleRate = sr;
    c.samples.resize(n);

    detail::Lcg rng(0x6B2Du);
    double phase = 0.0;
    const double f0 = 520.0, f1 = 1040.0;

    for (int i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(sr);
        const double frac = static_cast<double>(t) / dur;
        const double f = f0 * std::pow(f1 / f0, frac);
        phase += 6.283185307179586 * f / sr;
        const float tone = static_cast<float>(std::sin(phase));
        const float s = tone * 0.9f + rng.bi() * 0.08f;
        c.samples[i] = s * detail::env(t, 0.002f, 34.0f);
    }
    detail::normalizePeak(c);
    return c;
}

// ---------------- 环境音乐（ambient） ----------------
//
// 设计目标：能连续放很久而不烦人。所以刻意做得极简稀疏——
// 一个持续的低频和声垫（drone），偶尔落下一两个钟琴音（bell），
// 整体过一遍长混响。没有旋律、没有节奏，只有「空间在呼吸」。
//
// 为什么必须无缝循环：环境音是背景，一旦循环点有断口，玩家每隔
// 几十秒就会听到一次「咔」，那比不放音乐更糟。做法见 makeAmbient
// 末尾的交叉淡化。
//
// 为什么不用音频文件：与现有音效一致，全程序化合成，零素材依赖，
// 也不会因为 assets 缺文件而静默无声。

namespace detail {

// 钟琴音：正弦加两个泛音，指数衰减。
// 纯正弦听起来像电子音；加八度和十二度泛音（1 : 0.35 : 0.12）
// 才有金属/玻璃的质感。
inline void addBell(Clip& c, int sr, float startSec, float freqHz, float amp) {
    const float dur = 3.2f;
    const int n = (int)(dur * sr);
    const int off = (int)(startSec * sr);
    const double k2pi = 6.283185307179586;
    for (int i = 0; i < n; ++i) {
        const int idx = off + i;
        if (idx < 0 || idx >= (int)c.samples.size()) continue;
        const float t = (float)i / (float)sr;
        const float e = env(t, 0.008f, 1.05f);
        const double ph = k2pi * (double)freqHz * (double)t;
        const float s = (float)(std::sin(ph)
                              + 0.35 * std::sin(ph * 2.0)
                              + 0.12 * std::sin(ph * 3.0));
        c.samples[idx] += s * e * amp;
    }
}

// Schroeder 混响：4 个并联梳状 + 2 个串联全通。
//
// 用长延时配较高反馈（0.88），尾巴 3 秒以上。环境音的空间感几乎
// 全来自这里——干声听起来是「贴着耳朵」的，加混响才像在开阔的地方。
//
// 梳状滤波器里的低通（damp）很关键：没有它，高频在反馈环里反复
// 叠加会变成金属味的「叮——」，加了才是自然的空气吸收。
inline void applyReverb(std::vector<float>& buf, int sr, float wet) {
    if (buf.empty() || wet <= 0.0f) return;

    struct Comb {
        std::vector<float> line;
        size_t idx = 0;
        float  store = 0.0f;
    };
    struct Allpass {
        std::vector<float> line;
        size_t idx = 0;
    };

    // 延时长度取自经典 Freeverb 的比例，按 sr/44100 缩放，
    // 这样换采样率音色不变。再乘 1.6 拉长，得到更空旷的尾巴。
    const float scale = (float)sr / 44100.0f;
    const int combDelays[4] = { 1557, 1617, 1491, 1422 };
    const int apDelays[2]   = { 556, 441 };

    Comb combs[4];
    for (int i = 0; i < 4; ++i) {
        const int len = (std::max)(2, (int)(combDelays[i] * scale * 1.6f));
        combs[i].line.assign((size_t)len, 0.0f);
    }
    Allpass aps[2];
    for (int i = 0; i < 2; ++i) {
        const int len = (std::max)(2, (int)(apDelays[i] * scale * 1.6f));
        aps[i].line.assign((size_t)len, 0.0f);
    }

    constexpr float kFeedback = 0.88f;
    constexpr float kDamp     = 0.25f;

    std::vector<float> wetBuf(buf.size(), 0.0f);
    for (size_t i = 0; i < buf.size(); ++i) {
        const float x = buf[i];
        float acc = 0.0f;
        for (int k = 0; k < 4; ++k) {
            Comb& cb = combs[k];
            const float y = cb.line[cb.idx];
            cb.store = y * (1.0f - kDamp) + cb.store * kDamp;
            cb.line[cb.idx] = x + cb.store * kFeedback;
            if (++cb.idx >= cb.line.size()) cb.idx = 0;
            acc += y;
        }
        acc *= 0.25f;
        for (int k = 0; k < 2; ++k) {
            Allpass& ap = aps[k];
            const float y = ap.line[ap.idx];
            const float o = -acc + y;
            ap.line[ap.idx] = acc + y * 0.5f;
            if (++ap.idx >= ap.line.size()) ap.idx = 0;
            acc = o;
        }
        wetBuf[i] = acc;
    }

    // 干湿混合。wet=0.55 时干声仍清楚、混响托得住；
    // 全湿会糊成一片，听不出钟琴的起音。
    for (size_t i = 0; i < buf.size(); ++i) {
        buf[i] = buf[i] * (1.0f - wet * 0.5f) + wetBuf[i] * wet;
    }
}

} // namespace detail

// 生成一段可无缝循环的环境音乐。
//
// 返回的 Clip 长度为 loopSec 秒；播放器应当**循环播放**它，
// 循环点在数学上是连续的（见末尾交叉淡化）。
inline Clip makeAmbient(float loopSec = 48.0f, int sr = kSampleRate) {
    // 交叉淡化长度必须短于整段的四分之一。
    //
    // 这条约束不是形式上的：淡化段一旦长过整段，输出的每一格都在
    // 「干声×a + 尾巴×b」里取，a 最大也只到 sqrt(nLoop/nXfade)，
    // 整段被压得很小，而且首尾连续性也不再成立。
    // 实测（loopSec=0.05 且不设限）接缝跳变 0.0204，是段内平均的 38 倍，
    // 也就是能听见「咔」。限死之后恢复连续。
    const float xfadeSec = (std::min)(3.0f, loopSec * 0.25f);
    const int nLoop  = (int)(loopSec * sr);
    const int nXfade = (int)(xfadeSec * sr);
    const int nTotal = nLoop + nXfade;   // 多渲染一段尾巴，后面折进开头

    Clip c;
    c.sampleRate = sr;
    c.samples.assign((size_t)nTotal, 0.0f);

    const double k2pi = 6.283185307179586;

    // 把频率吸附到「loopSec 内整数个周期」的最近值。
    // 这样各分音在整段循环里都走完整数个周期，循环点处相位天然吻合，
    // 交叉区不会出现「两个不同相位的同一频率打架」的拍频。
    auto snap = [loopSec](float f) {
        const double cycles = std::round((double)f * (double)loopSec);
        return (float)(cycles / (double)loopSec);
    };

    // ---- 1. 低频和声垫 ----
    // A + E + C = A 小三和弦，暗而暖，适合空旷的地形。
    // 每个分音配一个极慢的 LFO 做呼吸感；LFO 频率同样取整数周期，
    // 否则循环点会有一次「呼吸被打断」。
    struct Partial { float f; float a; float lfoPhase; float lfoRate; };
    const float baseF = 1.0f / loopSec;   // 一个周期/整段
    const Partial parts[4] = {
        { snap(55.0f),     0.50f, 0.0f,        baseF * 2.0f },
        { snap(82.5f),     0.26f, 1.5707963f,  baseF * 3.0f },
        { snap(110.0f),    0.16f, 3.1415927f,  baseF * 1.0f },
        { snap(130.8333f), 0.10f, 4.7123890f,  baseF * 4.0f },
    };

    for (int i = 0; i < nTotal; ++i) {
        const double t = (double)i / (double)sr;
        float s = 0.0f;
        for (int k = 0; k < 4; ++k) {
            const float lfo = 0.75f + 0.25f * (float)std::sin(
                k2pi * (double)parts[k].lfoRate * t + parts[k].lfoPhase);
            s += parts[k].a * lfo * (float)std::sin(k2pi * (double)parts[k].f * t);
        }
        c.samples[i] = s;
    }

    // ---- 2. 稀疏的钟琴音 ----
    // 小调五声音阶（A C D E G）。五声音阶没有半音冲突，
    // 随便挑几个音叠在一起都不会难听——这是「不用作曲也能写氛围」的关键。
    const float scale[5] = { 220.0f, 261.6256f, 293.6648f, 329.6276f, 391.9954f };

    detail::Lcg rng(0xA3F1u);
    float t = 1.5f;
    while (t < loopSec + xfadeSec - 4.0f) {
        // 间隔 2.5~6.5 秒随机。固定间隔会让人不自觉地数拍子，
        // 反而破坏「无节奏」的感觉。
        const float gap = 2.5f + 4.0f * ((rng.next() >> 8) / 16777216.0f);
        const int noteIdx = (int)((rng.next() >> 8) % 5u);
        const float f0 = scale[noteIdx];
        const float amp = 0.55f + 0.25f * ((rng.next() >> 8) / 16777216.0f);
        detail::addBell(c, sr, t, f0, amp);
        // 30% 概率补一个高八度，形成「泛音云」
        if (((rng.next() >> 8) % 100u) < 30u) {
            detail::addBell(c, sr, t + 0.12f, f0 * 2.0f, amp * 0.45f);
        }
        t += gap;
    }

    // ---- 3. 混响 ----
    detail::applyReverb(c.samples, sr, 0.55f);

    // ---- 4. 交叉淡化，做成无缝循环 ----
    //
    // 把末尾 nXfade 段折进开头：
    //   out[i] = render[i]*a + render[nLoop+i]*b ，i < nXfade
    //   out[i] = render[i]                        ，其余
    // 输出长度是 nLoop，于是
    //   out 的最后一格 = render[nLoop-1]
    //   out 的第一格   = render[nLoop]
    // 这两格在 render 里本来就相邻，所以循环点连续。
    //
    // 用等功率淡化（sqrt）而不是线性：两段信号相位不相关，
    // 线性淡化在交叉区会有 3dB 能量凹陷，听起来像「忽然远了」。
    for (int i = 0; i < nXfade; ++i) {
        const float w = (float)i / (float)nXfade;
        const float a = std::sqrt(w);
        const float b = std::sqrt(1.0f - w);
        c.samples[(size_t)i] = c.samples[(size_t)i] * a
                             + c.samples[(size_t)nLoop + (size_t)i] * b;
    }
    c.samples.resize((size_t)nLoop);

    // 归一化到 0.5 而不是 0.9：环境音是背景，峰值留余量，
    // 播放时再乘增益，避免和音效抢动态。
    detail::normalizePeak(c, 0.5f);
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
    v[static_cast<int>(Sfx::Pickup)] = makePickup(sr);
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
        if (sr > 0) {
            deviceRate_ = sr;
            // 设备率变了，环境音的步长要跟着重算，否则会变速。
            recomputeAmbientStepLocked();
        }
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

        // 环境音在软限幅之后加：它是背景，不该被音效的限幅压掉，
        // 也不该反过来影响音效的峰值。峰值 0.5 × gain(默认 0.35)
        // ≈ 0.175，与音效叠加后仍在 1.0 以内。
        if (ambientOn_ && ambient_.frames() >= 2) {
            const double n = static_cast<double>(ambient_.frames());
            for (int i = 0; i < frames; ++i) {
                const size_t k = static_cast<size_t>(ambientPos_);
                const float frac = static_cast<float>(ambientPos_ - static_cast<double>(k));
                const size_t k1 = (k + 1 < ambient_.frames()) ? (k + 1) : 0;  // 回绕读下一格
                const float a = ambient_.samples[k];
                const float b = ambient_.samples[k1];
                out[i] += (a + (b - a) * frac) * ambientGain_;
                ambientPos_ += ambientStep_;
                if (ambientPos_ >= n) ambientPos_ -= n;   // 循环回绕
            }
        }
    }

    int activeVoices() const {
        std::lock_guard<std::mutex> lk(m_);
        int n = 0;
        for (const auto& v : voices_) if (v.active) ++n;
        return n;
    }

    // ---------------- 环境音乐通道 ----------------
    //
    // 独立于 16 个音效 voice，不参与抢占。为什么必须独立：
    // 音效全忙时 trigger 会抢「进度最靠后」的那个 voice，环境音若走
    // 同一条路，连续挖方块（每秒可能十几次）就会把它反复打断/重启，
    // 听起来像卡带。环境音要的是「一直在那儿」，不能参与竞争。
    //
    // 循环用位置回绕实现（pos 到达末尾就减掉长度），不做重采样拼接：
    // 素材本身已经做过交叉淡化，首尾连续，回绕处听不出接缝。
    void setAmbient(const Clip& c, float gain) {
        std::lock_guard<std::mutex> lk(m_);
        ambient_ = c;
        ambientGain_ = gain;
        ambientPos_ = 0.0;
        recomputeAmbientStepLocked();
        ambientOn_ = !c.empty() && gain > 0.0f;
    }

    void setAmbientGain(float g) {
        std::lock_guard<std::mutex> lk(m_);
        ambientGain_ = (g > 0.0f) ? g : 0.0f;
        if (ambientGain_ <= 0.0f) ambientOn_ = false;
        else if (!ambient_.empty()) ambientOn_ = true;
    }
    float ambientGain() const {
        std::lock_guard<std::mutex> lk(m_);
        return ambientGain_;
    }
    void setAmbientEnabled(bool on) {
        std::lock_guard<std::mutex> lk(m_);
        ambientOn_ = on && !ambient_.empty() && ambientGain_ > 0.0f;
    }
    bool ambientEnabled() const {
        std::lock_guard<std::mutex> lk(m_);
        return ambientOn_;
    }
    // 播放位置占整段的比例（0..1）。用于自检证明它真的在推进、且会回绕。
    float ambientProgress() const {
        std::lock_guard<std::mutex> lk(m_);
        if (ambient_.frames() < 2) return 0.0f;
        return (float)(ambientPos_ / (double)ambient_.frames());
    }

    uint64_t triggered() const {
        std::lock_guard<std::mutex> lk(m_);
        return triggered_;
    }

private:
    // 调用方必须已持锁。
    void recomputeAmbientStepLocked() {
        if (ambient_.empty()) { ambientStep_ = 1.0; return; }
        ambientStep_ = static_cast<double>(ambient_.sampleRate) / static_cast<double>(deviceRate_);
    }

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

    // 环境音通道。素材按 kSampleRate 合成，设备率不同时靠 ambientStep_ 换算，
    // 与音效 voice 的做法一致。
    Clip   ambient_;
    double ambientPos_  = 0.0;
    double ambientStep_ = 1.0;
    float  ambientGain_ = 0.0f;
    bool   ambientOn_   = false;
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

// 环境音乐开关与音量。默认关闭：启动时静默，
// 由调用方（命令行 --ambient 或设置界面）显式打开。
bool setAmbientEnabled(bool on);
bool ambientEnabled();
bool toggleAmbient();
float ambientGain();
void setAmbientGain(float g);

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
