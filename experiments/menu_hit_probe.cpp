// menu_hit_probe.cpp —— 验证菜单命中矩形与画面上高亮块的实际位置一致
//
// 为什么需要它：鼠标点击靠渲染线程发布的 MenuHitTest 定位。
// 那组数字若和实际画出来的高亮块对不上，点 SETTINGS 会选中 RESUME，
// 而且这种错在键盘操作下完全暴露不出来（键盘走的是 cursor 下标，不经坐标）。
//
// 关键理解：MenuHitTest 描述的是**行网格的起点**，不是高亮块本身。
//   第 i 行的矩形 = (rowX, rowY + i*rowH, rowW, rowH)
// 高亮块画在 cursor 那一行上，所以预期位置 = rowY + cursor*rowH。
// 第一版探针把 hitbox 直接当成高亮块来比，必然对不上——那是探针错了。
//
// 做法：在 hitbox 的水平范围内逐行统计「高亮色像素」数量。
// 高亮块是半透明白叠在深色面板上（13% 白），灰阶明显高于面板底色；
// 文字是接近纯白（远超该区间），会被排除掉——所以按**像素计数**判定，
// 不按「连续长度」判定：文字会把连续段打断，但打断不了计数。
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <vector>
#include <cstdlib>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

int main(int argc, char** argv) {
    if (argc < 7) {
        std::printf("用法: menu_hit_probe <png> <hitX> <hitY> <hitW> <hitH> <cursorRow>\n");
        return 2;
    }
    const char* path = argv[1];
    const double hx = std::atof(argv[2]);
    const double hy = std::atof(argv[3]);
    const double hw = std::atof(argv[4]);
    const double hh = std::atof(argv[5]);
    const int    cursorRow = std::atoi(argv[6]);

    int w = 0, h = 0, n = 0;
    unsigned char* d = stbi_load(path, &w, &h, &n, 3);
    if (!d) { std::printf("加载失败: %s\n", path); return 1; }
    std::printf("图像 %dx%d\n", w, h);
    std::printf("hitbox: x=%.1f y=%.1f w=%.1f h=%.1f，cursor 行 = %d\n",
                hx, hy, hw, hh, cursorRow);

    // 预期高亮块 = cursor 那一行
    const double expectTop = hy + cursorRow * hh;
    const double expectCenter = expectTop + hh * 0.5;
    std::printf("预期高亮块: y=%.1f .. %.1f（中心 %.1f）\n",
                expectTop, expectTop + hh, expectCenter);

    // 采样列范围：只取 hitbox 左端一小段。
    //
    // 为什么不用整个 hitbox 宽度：文字的抗锯齿边缘灰阶正好落在
    // 42~115 这个区间（第一版就是这么误判的，把三行的文字边缘全算成高亮，
    // 高度量出 80 行）。而文字是从 px + (pad + 4*scale) 开始画的，
    // hitbox 从 px + 6*scale 开始，所以左端这 20px 是**纯底色、无文字**：
    // 有高亮时它是亮条，没高亮时它是面板底色，区分度最高。
    const int xs = (int)hx + 2;
    const int xe = xs + 18;
    if (xe >= w) { std::printf("hitbox 横向越界\n"); return 1; }

    const int width = xe - xs;
    const int ys = (int)hy - 10;
    const int ye = (int)(hy + hh * 4) + 10;
    std::vector<int> rowCount;
    std::vector<int> rowIdx;
    for (int y = (ys < 0 ? 0 : ys); y < (ye < h ? ye : h); ++y) {
        int cnt = 0;
        for (int x = xs; x < xe; ++x) {
            const size_t i = ((size_t)y * w + x) * 3;
            const int r = d[i], g = d[i + 1], b = d[i + 2];
            const int lum = (r * 299 + g * 587 + b * 114) / 1000;
            // 高亮块灰阶：面板底色约 20~35，叠 13% 白后约 50~70。
            // 文字是 ~230，排除。草地偏绿，用 |r-g|<12 排除。
            if (lum >= 42 && lum <= 115 &&
                std::abs(r - g) < 12 && std::abs(g - b) < 16) {
                ++cnt;
            }
        }
        rowCount.push_back(cnt);
        rowIdx.push_back(y);
    }
    stbi_image_free(d);

    // 命中行：这 18 列里**全部**是亮色（纯底色区域，要么整段亮、要么整段暗）
    const int threshold = width * 80 / 100;

    // 取**最长连续段**，而不是所有命中行的并集。
    //
    // 为什么：面板底部的边框线（kPanelEdge）也落在 42~115 这个灰阶区间，
    // 会额外命中几行（实测 y=625..628）。若把并集当高亮块，
    // 起点对得上但终点被拉到底部，高度量成 80 行、中心偏下 8 像素，
    // 判据必然失败——而实际的高亮块是 549..574 共 26 行，与 hitbox
    // 的 h=26 精确吻合。这是探针的口径问题，不是代码问题。
    int segTop = -1, segBottom = -1, curTop = -1;
    for (size_t k = 0; k < rowCount.size(); ++k) {
        if (rowCount[k] >= threshold) {
            if (curTop < 0) curTop = rowIdx[k];
            const int len = rowIdx[k] - curTop + 1;
            if (segTop < 0 || len > (segBottom - segTop + 1)) {
                segTop = curTop;
                segBottom = rowIdx[k];
            }
        } else {
            curTop = -1;
        }
    }
    if (segTop < 0) {
        std::printf("未找到高亮块（阈值 %d，宽度 %d）\n", threshold, width);
        return 1;
    }

    // 调试：打印每行的计数，直接看数据形状
    if (std::getenv("MENU_HIT_VERBOSE")) {
        std::printf("--- 逐行计数（阈值 %d / 宽度 %d）---\n", threshold, width);
        for (size_t k = 0; k < rowCount.size(); ++k) {
            std::printf("  y=%4d  cnt=%2d %s\n", rowIdx[k], rowCount[k],
                        rowCount[k] >= threshold ? "<== 命中" : "");
        }
    }
    const int top = segTop, bottom = segBottom;
    const int cntY = bottom - top + 1;
    const double foundCenter = (top + bottom) * 0.5;
    std::printf("实测高亮块: y=%d .. %d（中心 %.1f，共 %d 行）\n",
                top, bottom, foundCenter, cntY);

    // 判据一：中心偏差 <= 半行高
    const double centerDiff = std::fabs(foundCenter - expectCenter);
    // 判据二：实测高度应接近行高（高亮块就是 lineH 高）
    const double foundH = (double)(bottom - top + 1);
    const double heightDiff = std::fabs(foundH - hh);

    std::printf("中心偏差 %.1f（容差 %.1f），高度 %.0f vs %.1f（偏差 %.1f）\n",
                centerDiff, hh * 0.5, foundH, hh, heightDiff);

    const bool pass = centerDiff <= hh * 0.5 && heightDiff <= hh * 0.35;
    std::printf("判据: 中心偏差 <= 半行高 且 高度偏差 <= 35%%行高 = %s  结论 = %s\n",
                pass ? "是" : "否", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
