// grass_probe.cpp —— 量草方块顶面与侧面的实际颜色差
//
// 用户看到的问题：草顶面和草侧面那条绿明显不是一个颜色。
//
// 要区分两种可能，否则改错地方：
//   A. 贴图本身不一致（顶面灰度×tint ≠ 侧面上色图）
//   B. 贴图一致但光照/着色不同（顶面亮、侧面暗）
//
// 做法：直接从图集加载路径算出渲染前的最终像素均值，
// 再把两者换算到「同一光照假设」下比较。
#include <cstdio>
#include <cmath>
#include <vector>
#include <string>

#include "blocktable.h"

// 只做 PNG 解码，不碰 GL。用 stb_image。
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

struct Img {
    std::vector<unsigned char> px;
    int w = 0, h = 0;
};

static bool load(const char* path, Img& img) {
    int n = 0;
    unsigned char* d = stbi_load(path, &img.w, &img.h, &n, 4);
    if (!d) { std::printf("  加载失败: %s\n", path); return false; }
    img.px.assign(d, d + (size_t)img.w * img.h * 4);
    stbi_image_free(d);
    return true;
}

static void meanRgb(const Img& img, double& r, double& g, double& b, int y0 = -1, int y1 = -1) {
    if (y0 < 0) y0 = 0;
    if (y1 < 0) y1 = img.h;
    double sr = 0, sg = 0, sb = 0;
    long n = 0;
    for (int y = y0; y < y1; ++y) {
        for (int x = 0; x < img.w; ++x) {
            const size_t i = ((size_t)y * img.w + x) * 4;
            sr += img.px[i + 0]; sg += img.px[i + 1]; sb += img.px[i + 2];
            ++n;
        }
    }
    r = n ? sr / n : 0; g = n ? sg / n : 0; b = n ? sb / n : 0;
}

int main() {
    Img top, side;
    if (!load("assets/textures/grass_block_top.png", top)) return 1;
    if (!load("assets/textures/grass_block_side.png", side)) return 1;

    double tr, tg, tb, sr, sg, sb;
    meanRgb(top, tr, tg, tb);
    meanRgb(side, sr, sg, sb);

    std::printf("原始贴图均值:\n");
    std::printf("  草顶(灰度)  (%.1f, %.1f, %.1f)\n", tr, tg, tb);
    std::printf("  草侧(成品)  (%.1f, %.1f, %.1f)\n", sr, sg, sb);

    // 顶面实际渲染颜色 = 灰度 × tint（与 main.cpp 的 loadBlockAtlas 一致）
    const double ttr = tr * world::kGrassTint[0];
    const double ttg = tg * world::kGrassTint[1];
    const double ttb = tb * world::kGrassTint[2];
    std::printf("\n染色后（顶面实际用的像素）:\n");
    std::printf("  草顶        (%.1f, %.1f, %.1f)\n", ttr, ttg, ttb);

    // 侧面只有顶部 3 行是绿的（y=0..2），下面已经是泥土。
    // 必须只取绿色部分比较，否则会被泥土色拉低均值。
    double gr, gg, gb;
    meanRgb(side, gr, gg, gb, 0, 3);
    std::printf("  草侧绿色部分(y=0..2)  (%.1f, %.1f, %.1f)\n", gr, gg, gb);

    // 比较
    std::printf("\n对比:\n");
    const double dr = ttr - gr, dg = ttg - gg, db = ttb - gb;
    std::printf("  差值(顶-侧)  (%.1f, %.1f, %.1f)\n", dr, dg, db);
    const double dist = std::sqrt(dr * dr + dg * dg + db * db);
    std::printf("  欧氏距离 %.1f\n", dist);

    // 亮度比：若主要差在亮度，说明是光照问题；若色相也差，说明贴图不一致
    const double topLum = 0.299 * ttr + 0.587 * ttg + 0.114 * ttb;
    const double sideLum = 0.299 * gr + 0.587 * gg + 0.114 * gb;
    std::printf("  亮度: 顶 %.1f  侧 %.1f  比 %.3f\n", topLum, sideLum, topLum / sideLum);

    // 色相（用 G/(R+B) 做粗判：绿色越纯这个值越大）
    const double topHue = ttg / (ttr + ttb + 1e-6);
    const double sideHue = gg / (gr + gb + 1e-6);
    std::printf("  绿度 G/(R+B): 顶 %.3f  侧 %.3f  比 %.3f\n", topHue, sideHue, topHue / sideHue);

    // 若要一致，tint 应该调成什么：
    // 目标 = 侧面绿色。顶面灰度均值 × tint = 目标 → tint = 目标 / 灰度
    std::printf("\n若要让顶面等于侧面绿色，tint 应改为:\n");
    std::printf("  { %.4f, %.4f, %.4f }  即 #%02X%02X%02X\n",
                gr / tr, gg / tg, gb / tb,
                (int)(gr / tr * 255 + 0.5),
                (int)(gg / tg * 255 + 0.5),
                (int)(gb / tb * 255 + 0.5));

    return 0;
}
