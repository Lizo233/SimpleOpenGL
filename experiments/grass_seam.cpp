// grass_seam.cpp —— 从真实截图里量「草顶面 vs 草侧面绿带」的色差
//
// grass_probe 证明的是「图集里的像素一致了」，但那一步只覆盖了
// 「加载时预乘 tint」这条路径。截图才能证明「渲染出来的画面一致」——
// 中间还有 mipmap、sRGB、雾、面剔除等环节，任何一环都可能重新引入色差。
//
// 做法：扫全图，把像素分成两类：
//   顶面绿：俯视看到的草地（大面积、亮度均匀）
//   侧面绿：草方块侧面顶部那条绿带（窄条、和泥土相邻）
// 两类用「G 明显高于 R 和 B」筛出，再比较均值。
#include <cstdio>
#include <cmath>
#include <vector>
#include <algorithm>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : "output.png";
    int w = 0, h = 0, n = 0;
    unsigned char* d = stbi_load(path, &w, &h, &n, 3);
    if (!d) { std::printf("加载失败: %s\n", path); return 1; }
    std::printf("图像 %dx%d\n", w, h);

    // 判据：绿色。G 明显高于 R 和 B。
    auto isGreen = [](int r, int g, int b) {
        return g > 60 && g > r + 10 && g > b + 25;
    };

    // 侧面绿带的特征：它紧贴泥土色。所以找「绿色像素，且下方 2~6 像素内
    // 出现泥土色」。这样能把侧面绿带和顶面绿分开，不需要知道几何。
    auto isDirt = [](int r, int g, int b) {
        return r > 80 && r > g + 25 && g > b + 10 && b < 110;
    };

    double topR = 0, topG = 0, topB = 0; long topN = 0;
    double sideR = 0, sideG = 0, sideB = 0; long sideN = 0;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = ((size_t)y * w + x) * 3;
            const int r = d[i], g = d[i + 1], b = d[i + 2];
            if (!isGreen(r, g, b)) continue;

            // 向下找泥土
            bool dirtBelow = false;
            for (int dy = 2; dy <= 6 && y + dy < h; ++dy) {
                const size_t j = ((size_t)(y + dy) * w + x) * 3;
                if (isDirt(d[j], d[j + 1], d[j + 2])) { dirtBelow = true; break; }
            }
            if (dirtBelow) {
                sideR += r; sideG += g; sideB += b; ++sideN;
            } else {
                topR += r; topG += g; topB += b; ++topN;
            }
        }
    }
    stbi_image_free(d);

    if (topN == 0 || sideN == 0) {
        std::printf("采样不足: 顶面 %ld，侧面 %ld\n", topN, sideN);
        return 1;
    }
    topR /= topN; topG /= topN; topB /= topN;
    sideR /= sideN; sideG /= sideN; sideB /= sideN;

    std::printf("顶面绿 %ld px  均值 (%.1f, %.1f, %.1f)\n", topN, topR, topG, topB);
    std::printf("侧面绿 %ld px  均值 (%.1f, %.1f, %.1f)\n", sideN, sideR, sideG, sideB);

    const double dr = topR - sideR, dg = topG - sideG, db = topB - sideB;
    const double dist = std::sqrt(dr * dr + dg * dg + db * db);
    std::printf("差值 (%.1f, %.1f, %.1f)  欧氏距离 %.1f\n", dr, dg, db, dist);

    const double topLum = 0.299 * topR + 0.587 * topG + 0.114 * topB;
    const double sideLum = 0.299 * sideR + 0.587 * sideG + 0.114 * sideB;
    std::printf("亮度 顶 %.1f  侧 %.1f  比 %.3f\n", topLum, sideLum, topLum / sideLum);

    // 判据：欧氏距离 < 20 视为「同一颜色」（人眼在 8bit sRGB 下
    // 大约 10~20 以内看不出明显接缝）。
    const bool pass = dist < 20.0;
    std::printf("判据: 距离 < 20 = %s  结论 = %s\n",
                pass ? "是" : "否", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
