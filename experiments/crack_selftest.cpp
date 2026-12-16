// crack_selftest.cpp —— 挖掘裂纹纹理的纯数据自检（不依赖 GL）
//
// 验证：
//  1. 纹理非空，且像素阶段值只在 0 或 1..kMaxStage 之间；
//  2. 至少存在裂纹像素，且分布在多个阶段（不是全挤在同一阶段）；
//  3. 固定种子：两次生成完全一致（确定性）；
//  4. 阶段越大的像素数越多：进度 0.25 可见像素 < 进度 0.5 < 进度 1.0；
//  5. 立方体顶点数 = 36，每顶点 5 float，且坐标都在 [0,1] 内。
#include <cstdio>
#include <cstdint>
#include <vector>

#include "crack.h"

static int g_fail = 0;
static void check(bool cond, const char* what) {
    if (!cond) { std::printf("  [FAIL] %s\n", what); ++g_fail; }
}

int main() {
    std::printf("=== 裂纹纹理自检 ===\n");

    const std::vector<uint8_t> tex = crack::buildTexture();
    check(tex.size() == (size_t)(crack::kSize * crack::kSize * 4), "纹理大小 = 16x16x4");

    int total = 0, nonzero = 0;
    int minStage = 999, maxStage = 0;
    int distinct = 0;
    bool seen[crack::kMaxStage + 1] = {};
    for (int i = 0; i < crack::kSize * crack::kSize; ++i) {
        const uint8_t a = tex[(size_t)i * 4 + 3];
        ++total;
        if (a == 0) continue;
        ++nonzero;
        if (a < minStage) minStage = a;
        if (a > maxStage) maxStage = a;
        if (!seen[a]) { seen[a] = true; ++distinct; }
        check(tex[(size_t)i * 4 + 0] == 0 && tex[(size_t)i * 4 + 1] == 0 &&
              tex[(size_t)i * 4 + 2] == 0, "裂纹像素 RGB 应为 0");
    }
    std::printf("  像素 %d，裂纹像素 %d，阶段范围 %d..%d，不同阶段数 %d\n",
                total, nonzero, minStage, maxStage, distinct);
    check(nonzero > 30, "裂纹像素应超过 30 个");
    check(maxStage > 100, "裂纹阶段应覆盖到较晚阶段");
    check(distinct > 20, "裂纹应分布在多个阶段（逐渐出现）");

    // 进度阈值可见像素数单调递增
    auto visibleAt = [&](float progress) {
        const float stage = progress * (float)crack::kMaxStage;
        int n = 0;
        for (int i = 0; i < crack::kSize * crack::kSize; ++i) {
            const uint8_t a = tex[(size_t)i * 4 + 3];
            if (a > 0 && (float)a <= stage + 0.5f) ++n;
        }
        return n;
    };
    const int n25 = visibleAt(0.25f), n50 = visibleAt(0.5f), n100 = visibleAt(1.0f);
    std::printf("  进度 0.25/0.50/1.00 可见像素: %d / %d / %d\n", n25, n50, n100);
    check(n25 > 0, "进度 0.25 应已有裂纹出现");
    check(n25 < n50 && n50 < n100, "可见裂纹像素随进度单调增加");

    // 确定性
    const std::vector<uint8_t> tex2 = crack::buildTexture();
    check(tex == tex2, "两次生成的裂纹纹理完全一致");

    // 立方体几何
    const std::vector<float> v = crack::buildCubeVertices();
    check((int)(v.size() / crack::kFloatsPerVertex) == crack::kVertexCount,
          "顶点数 = 36");
    bool inRange = true;
    for (size_t i = 0; i < v.size(); i += 5) {
        for (int k = 0; k < 3; ++k) {
            if (v[i + k] < 0.0f || v[i + k] > 1.0f) inRange = false;
        }
    }
    check(inRange, "顶点坐标都在 [0,1] 内");

    std::printf("\n=== 结果：%s（失败 %d 项）===\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
