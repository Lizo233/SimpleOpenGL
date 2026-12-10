// ambient_probe.cpp —— 量环境音的实际响度，判断「能不能听见」
//
// 只看峰值不够：环境音是稀疏的（和声垫 + 偶尔钟琴），峰值由钟琴决定，
// 而大部分时间听到的是和声垫，响度要按 RMS 看。
//
// 同时量两个参照：
//   - 音效 Dig 的 RMS（玩家已经确认听得见）
//   - 环境音在默认 gain 下的 RMS
// 判据：环境音 RMS 落在 Dig 的 1/20 ~ 1/2 之间——够作背景，
// 又不至于淹没音效。
#include "audio.h"

#include <cmath>
#include <cstdio>
#include <vector>

static double rms(const std::vector<float>& v, size_t from = 0, size_t to = 0) {
    if (to == 0 || to > v.size()) to = v.size();
    if (to <= from) return 0.0;
    double s = 0.0;
    for (size_t i = from; i < to; ++i) s += (double)v[i] * (double)v[i];
    return std::sqrt(s / (double)(to - from));
}

static float peak(const std::vector<float>& v) {
    float m = 0.0f;
    for (float x : v) m = std::max(m, std::fabs(x));
    return m;
}

int main() {
    std::printf("=== 环境音响度探针 ===\n\n");

    const audio::Clip amb = audio::makeAmbient(48.0f, audio::kSampleRate);
    const audio::Clip dig = audio::makeDig();

    std::printf("环境音：%zu 帧（%.1f 秒），峰值 %.4f\n",
                amb.frames(), (double)amb.frames() / amb.sampleRate, peak(amb.samples));

    // 分段量 RMS：环境音是变化的，只量整段会掩盖「某一段特别安静」
    std::printf("\n分段 RMS（每 6 秒一段，共 8 段）：\n");
    const int segFrames = (int)(6.0f * audio::kSampleRate);
    double minSeg = 1e9, maxSeg = 0.0, sumSeg = 0.0;
    int nseg = 0;
    for (size_t start = 0; start + segFrames <= amb.frames(); start += segFrames) {
        const double r = rms(amb.samples, start, start + segFrames);
        std::printf("  [%2d] %.4f\n", nseg, r);
        minSeg = std::min(minSeg, r);
        maxSeg = std::max(maxSeg, r);
        sumSeg += r;
        ++nseg;
    }
    const double meanSeg = sumSeg / nseg;
    std::printf("  均值 %.4f，最小 %.4f，最大 %.4f，起伏比 %.2f\n",
                meanSeg, minSeg, maxSeg, maxSeg / (minSeg > 1e-9 ? minSeg : 1e-9));

    // 起伏太大说明有段几乎听不见——那会让背景音「时有时无」
    std::printf("\n判据 1：最小段不低于均值的 40%% —— %s（%.4f vs %.4f）\n",
                (minSeg >= meanSeg * 0.40) ? "PASS" : "FAIL",
                minSeg, meanSeg * 0.40);

    const double ambRms = rms(amb.samples);
    const double digRms = rms(dig.samples);
    std::printf("\n整段 RMS：环境音 %.4f，Dig %.4f\n", ambRms, digRms);

    const double g = audio::kDefaultAmbientGain;
    const double ambAtGain = ambRms * g;
    const double ratio = ambAtGain / digRms;
    std::printf("默认 gain %.2f 下环境音 RMS = %.4f，是 Dig 的 %.3f 倍\n",
                g, ambAtGain, ratio);

    std::printf("判据 2：在 Dig 的 1/20 ~ 1/2 之间 —— %s\n",
                (ratio >= 0.05 && ratio <= 0.5) ? "PASS" : "FAIL");

    // 换算成 dBFS 更直观：低于 -60 dBFS 基本听不见
    const double dbfs = 20.0 * std::log10(ambAtGain > 1e-9 ? ambAtGain : 1e-9);
    std::printf("判据 3：响度高于 -60 dBFS —— %s（%.1f dBFS）\n",
                (dbfs > -60.0) ? "PASS" : "FAIL", dbfs);

    // 和声垫 vs 钟琴：确认基底一直在，不是只靠偶发的钟琴撑响度。
    // 取第一段（t=0..6s，钟琴从 1.5s 才开始）的 RMS 作为基底估计。
    const double baseRms = rms(amb.samples, 0, (size_t)(1.4 * audio::kSampleRate));
    std::printf("\n纯和声垫段（0~1.4 秒，无钟琴）RMS = %.4f（%.1f dBFS @ gain %.2f）\n",
                baseRms, 20.0 * std::log10(baseRms * g > 1e-9 ? baseRms * g : 1e-9), g);
    std::printf("判据 4：纯和声垫也听得见（> -60 dBFS）—— %s\n",
                (20.0 * std::log10(baseRms * g) > -60.0) ? "PASS" : "FAIL");

    // 正式素材（48 秒）的接缝。自检里用 6 秒短段，这里必须验真实长度：
    // 交叉淡化段是固定的 3 秒，在 48 秒里占 6.25%，在 6 秒里占 50%，
    // 两者不是同一回事。
    double sumD = 0.0;
    float maxD = 0.0f;
    for (size_t i = 1; i < amb.frames(); ++i) {
        const float d = std::fabs(amb.samples[i] - amb.samples[i - 1]);
        sumD += d;
        maxD = std::max(maxD, d);
    }
    const double meanD = sumD / (double)(amb.frames() - 1);
    const float seam = std::fabs(amb.samples.front() - amb.samples.back());
    std::printf("\n正式素材（48 秒）接缝：跳变 %.6f，段内均值 %.6f（%.1f 倍），最大 %.6f\n",
                seam, meanD, seam / meanD, maxD);
    std::printf("判据 5：接缝跳变 < 段内均值×8 —— %s\n",
                (seam < meanD * 8.0) ? "PASS" : "FAIL");

    return 0;
}
