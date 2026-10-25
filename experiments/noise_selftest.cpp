// noise_selftest.cpp —— Perlin / fBm 的数值自检
//
// 噪声最容易出的问题：
//   1. 不可复现（用了 rand()）→ 走远再回来地形变了
//   2. 范围失控（超出预期幅度）
//   3. 是常数（噪声没起作用）
//   4. 有周期性（不同位置得到相同值）
#include <cmath>
#include <cstdio>
#include <vector>

#include "noise.h"

static int g_fail = 0;
static void check(bool cond, const char* what) {
    if (!cond) { std::printf("  [FAIL] %s\n", what); ++g_fail; }
}

int main() {
    std::printf("=== 噪声自检 ===\n\n");

    // 1. 确定性：同坐标多次调用必须完全相同
    {
        std::printf("[test] 确定性\n");
        bool same = true;
        for (int i = 0; i < 100; ++i) {
            const float a = noise::perlin2(12.34f, 56.78f, 1337u);
            const float b = noise::perlin2(12.34f, 56.78f, 1337u);
            if (a != b) same = false;
        }
        check(same, "同坐标同种子应恒等");

        // 跨「模拟重启」：重新算一遍还是同一个值
        const float v1 = noise::perlin2(100.5f, -200.25f, 1337u);
        const float v2 = noise::perlin2(100.5f, -200.25f, 1337u);
        std::printf("  perlin2(100.5,-200.25) = %.6f (两次一致: %s)\n",
                    v1, (v1 == v2) ? "是" : "否");
        check(v1 == v2, "重复调用应一致");

        // 不同种子应得到不同值。
        // 注意：不能在整数格点采样——Perlin 在格点处梯度点积恒为 0，
        // 任何种子都返回 0，测不出差异（这是算法性质，不是 bug）。
        const float s1 = noise::perlin2(10.37f, 20.61f, 1u);
        const float s2 = noise::perlin2(10.37f, 20.61f, 2u);
        std::printf("  不同种子: %.4f vs %.4f（应不同）\n", s1, s2);
        check(std::fabs(s1 - s2) > 1e-4f, "不同种子应给出不同值");

        // 顺带确认这个性质：整数格点处应为 0
        const float atGrid = noise::perlin2(10.0f, 20.0f, 1337u);
        std::printf("  整数格点 (10,20) = %.6f（Perlin 性质：应为 0）\n", atGrid);
        check(std::fabs(atGrid) < 1e-5f, "Perlin 在整数格点处应为 0");
    }

    // 2. 范围
    {
        std::printf("\n[test] 取值范围\n");
        float mn = 1e9f, mx = -1e9f;
        double sum = 0.0;
        const int N = 200;
        for (int i = 0; i < N; ++i) {
            for (int j = 0; j < N; ++j) {
                const float v = noise::perlin2((float)i * 0.37f, (float)j * 0.53f, 1337u);
                if (v < mn) mn = v;
                if (v > mx) mx = v;
                sum += v;
            }
        }
        const int total = N * N;
        const double mean = sum / total;
        std::printf("  perlin2 范围 [%.4f, %.4f] 均值 %.4f（%d 采样）\n",
                    mn, mx, mean, total);
        check(mn >= -1.05f && mx <= 1.05f, "perlin2 应落在约 [-1,1]");
        check(std::fabs(mean) < 0.1, "均值应接近 0");
        check(mx - mn > 0.5f, "不应是常数");
    }

    // 3. fBm 范围与方差
    {
        std::printf("\n[test] fBm\n");
        float mn = 1e9f, mx = -1e9f;
        double sum = 0.0, sum2 = 0.0;
        const int N = 200;
        for (int i = 0; i < N; ++i) {
            for (int j = 0; j < N; ++j) {
                const float v = noise::fbm2((float)i * 0.37f, (float)j * 0.53f,
                                            1337u, 4, 2.0f, 0.5f);
                if (v < mn) mn = v;
                if (v > mx) mx = v;
                sum += v;
                sum2 += (double)v * v;
            }
        }
        const int total = N * N;
        const double mean = sum / total;
        const double var = sum2 / total - mean * mean;
        const double sd = std::sqrt(var);
        std::printf("  fbm2 范围 [%.4f, %.4f] 均值 %.4f 标准差 %.4f\n", mn, mx, mean, sd);
        check(mn >= -1.05f && mx <= 1.05f, "fbm2 应落在约 [-1,1]");
        check(std::fabs(mean) < 0.1, "均值应接近 0");
        check(sd > 0.05, "标准差应明显大于 0（噪声有效）");
    }

    // 4. 连续性：相邻采样点不应突变
    {
        std::printf("\n[test] 连续性（相邻 0.01 步长的跳变）\n");
        float maxJump = 0.0f;
        for (int i = 0; i < 2000; ++i) {
            const float x = (float)i * 0.013f;
            const float a = noise::perlin2(x, 7.7f, 1337u);
            const float b = noise::perlin2(x + 0.01f, 7.7f, 1337u);
            const float d = std::fabs(b - a);
            if (d > maxJump) maxJump = d;
        }
        std::printf("  最大跳变 = %.5f（步长 0.01，应远小于 1）\n", maxJump);
        check(maxJump < 0.05f, "相邻点应连续，无突变");
    }

    // 5. 无周期性：相隔很远的点应不同
    // 注意：必须用非整数坐标采样，否则全是 0（Perlin 格点性质）
    {
        std::printf("\n[test] 无周期性\n");
        int sameCount = 0;
        for (int i = 1; i <= 100; ++i) {
            const float a = noise::perlin2((float)i + 0.37f, 0.61f, 1337u);
            const float b = noise::perlin2((float)(i + 1000) + 0.37f, 0.61f, 1337u);
            if (std::fabs(a - b) < 1e-6f) ++sameCount;
        }
        std::printf("  相隔 1000 格完全相同的点数 = %d / 100\n", sameCount);
        check(sameCount < 3, "不应有周期性重复");
    }

    // 6. 模拟地形：基线 64、幅度 16，检查高度分布
    {
        std::printf("\n[test] 模拟地形高度（基线 64，幅度 16，密度 128）\n");
        const float kScale = 128.0f;
        const float kAmp = 16.0f;
        const int kBase = 64;

        int mn = 99999, mx = -99999;
        long long sum = 0;
        const int N = 300;
        for (int i = 0; i < N; ++i) {
            for (int j = 0; j < N; ++j) {
                const int wx = (i - N / 2) * 2;
                const int wz = (j - N / 2) * 2;
                const float n = noise::fbm2((float)wx / kScale, (float)wz / kScale,
                                            1337u, 4, 2.0f, 0.5f);
                const int h = kBase + (int)std::lround(n * kAmp);
                if (h < mn) mn = h;
                if (h > mx) mx = h;
                sum += h;
            }
        }
        const int total = N * N;
        const double mean = (double)sum / total;
        std::printf("  高度范围 [%d, %d] 均值 %.2f（理论 [48, 80]，均值 64）\n",
                    mn, mx, mean);
        check(mn >= 48 && mx <= 80, "高度应在 [48,80] 内");
        check(std::fabs(mean - 64.0) < 2.0, "均值应接近基线 64");
        check(mx - mn > 10, "应有明显起伏（>10 格）");
    }

    // 7. 跨 chunk 连续：x=15 与 x=16 是相邻 chunk 的边界
    {
        std::printf("\n[test] 跨 chunk 边界连续\n");
        const float kScale = 128.0f;
        const float kAmp = 16.0f;
        const int kBase = 64;
        auto heightAt = [&](int wx, int wz) {
            const float n = noise::fbm2((float)wx / kScale, (float)wz / kScale,
                                        1337u, 4, 2.0f, 0.5f);
            return kBase + (int)std::lround(n * kAmp);
        };
        int maxDiff = 0;
        for (int z = -50; z <= 50; ++z) {
            const int a = heightAt(15, z);
            const int b = heightAt(16, z);
            const int d = std::abs(a - b);
            if (d > maxDiff) maxDiff = d;
        }
        std::printf("  x=15 与 x=16 的最大高度差 = %d 格\n", maxDiff);
        // 用世界坐标算就不会有断崖；允许 1~2 格的正常坡度
        check(maxDiff <= 2, "跨 chunk 边界不应出现断崖（<=2 格）");
    }

    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
