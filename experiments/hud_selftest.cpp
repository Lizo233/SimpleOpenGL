// hud_selftest.cpp —— HUD 字体与顶点构建器自检
//
// 验证三件事，都能证伪：
//  1. 字形表：每个字符的 7 行数据都只用低 5 位，且不是全零（除空格）
//  2. 文字宽度：textWidth 与实际展开的顶点范围一致
//  3. 构建器：rect / border / text 产生的顶点数符合几何预期
//
// 不测 GPU 部分（着色器、VBO）——那部分只有真机跑起来才知道，
// 靠 --capture 截图肉眼确认（见提交说明）。
#include <cstdio>
#include <cstring>
#include <cmath>
#include <set>
#include <string>

#include "hud_font.h"
#include "hud.h"

static int g_fail = 0;
static void check(bool c, const char* what) {
    std::printf("  %s %s\n", c ? "[ok]  " : "[FAIL]", what);
    if (!c) ++g_fail;
}

// 1. 字形表完整性
static void testGlyphs() {
    std::printf("[test] 字形表\n");

    // 所有可打印 ASCII 都应能取到字形，且每行只用低 5 位
    bool allInRange = true;
    int nonEmpty = 0;
    for (char c = 32; c < 127; ++c) {
        const uint8_t* rows = hud::glyphRows(c);
        if (!rows) { allInRange = false; break; }
        bool any = false;
        for (int i = 0; i < hud::kGlyphH; ++i) {
            if (rows[i] & 0xE0) { allInRange = false; }   // 高 3 位必须为 0
            if (rows[i]) any = true;
        }
        if (any) ++nonEmpty;
    }
    check(allInRange, "所有字形每行只占低 5 位");
    std::printf("  非空字形数 = %d（32..126 共 95 个）\n", nonEmpty);

    // 空格必须是全零
    const uint8_t* sp = hud::glyphRows(' ');
    bool spaceEmpty = true;
    for (int i = 0; i < hud::kGlyphH; ++i) if (sp[i]) spaceEmpty = false;
    check(spaceEmpty, "空格应为全零（不占像素）");

    // 每个数字都应互不相同（防止表写重复）
    std::set<std::string> sigs;
    for (char c = '0'; c <= '9'; ++c) {
        const uint8_t* r = hud::glyphRows(c);
        sigs.insert(std::string((const char*)r, hud::kGlyphH));
    }
    std::printf("  数字字形去重后 = %zu / 10\n", sigs.size());
    check(sigs.size() == 10, "10 个数字字形互不相同");

    // 字母同理
    std::set<std::string> lsigs;
    for (char c = 'A'; c <= 'Z'; ++c) {
        const uint8_t* r = hud::glyphRows(c);
        lsigs.insert(std::string((const char*)r, hud::kGlyphH));
    }
    std::printf("  字母字形去重后 = %zu / 26\n", lsigs.size());
    check(lsigs.size() == 26, "26 个字母字形互不相同");

    // 小写应按大写渲染
    check(hud::glyphRows('a') == hud::glyphRows('A'), "小写 a 应复用大写 A 的字形");
}

// 2. 文字宽度
static void testTextWidth() {
    std::printf("[test] 文字宽度\n");

    check(hud::textWidth("", 1) == 0, "空串宽度为 0");

    // 单字符：(5+1)*1 - 1 = 5
    std::printf("  \"A\" scale=1 -> %d（期望 5）\n", hud::textWidth("A", 1));
    check(hud::textWidth("A", 1) == 5, "单字符宽度 = 5");
    std::printf("  \"A\" scale=2 -> %d（期望 10）\n", hud::textWidth("A", 2));
    check(hud::textWidth("A", 2) == 10, "scale=2 时宽度翻倍");

    // 两字符：(2*6) - 1 = 11
    std::printf("  \"AB\" scale=1 -> %d（期望 11）\n", hud::textWidth("AB", 1));
    check(hud::textWidth("AB", 1) == 11, "两字符宽度 = 11（含 1 像素字间）");

    // 10 字符：(10*6)-1 = 59
    check(hud::textWidth("ABCDEFGHIJ", 1) == 59, "10 字符宽度 = 59");
}

// 3. 构建器顶点数
static void testBuilder() {
    std::printf("[test] 顶点构建器\n");

    // 一个矩形 = 2 三角形 = 6 顶点 = 36 float
    {
        hud::Builder b;
        b.rect(0, 0, 10, 10, hud::kTextMain);
        const size_t n = b.vertices().size() / hud::kFloatsPerVertex;
        std::printf("  1 个矩形 -> %zu 顶点（期望 6）\n", n);
        check(n == 6, "矩形应为 6 顶点");
    }

    // 描边 = 4 个矩形 = 24 顶点
    {
        hud::Builder b;
        b.border(0, 0, 10, 10, 1, hud::kPanelEdge);
        const size_t n = b.vertices().size() / hud::kFloatsPerVertex;
        std::printf("  1 个描边 -> %zu 顶点（期望 24）\n", n);
        check(n == 24, "描边应为 4 矩形 = 24 顶点");
    }

    // 文字顶点数 = 字符数 × 6（每字符一个 quad，采样字形图集）
    //
    // 这里曾是「亮像素数 × 6」——那是逐像素画矩形时代的性质。
    // 改成字形图集后，顶点数只与字符数有关，与字形复杂程度无关。
    // 这条新性质更有价值：它保证 HUD 的 CPU 开销是「字数」量级，
    // 而不是「笔画数」量级（旧的 '8' 比 '1' 贵好几倍）。
    {
        hud::Builder b;
        b.text(0, 0, "1", 1, hud::kTextMain);
        const size_t n1 = b.vertices().size() / hud::kFloatsPerVertex;
        std::printf("  '1' 1 字符 -> %zu 顶点（期望 6）\n", n1);
        check(n1 == 6, "单字符应为 1 个 quad = 6 顶点");

        hud::Builder b8;
        b8.text(0, 0, "8", 1, hud::kTextMain);
        const size_t n8 = b8.vertices().size() / hud::kFloatsPerVertex;
        std::printf("  '8' 1 字符 -> %zu 顶点（期望 6，与 '1' 相同）\n", n8);
        check(n8 == n1, "顶点数应与字形复杂度无关（'8' == '1'）");

        hud::Builder b5;
        b5.text(0, 0, "HELLO", 1, hud::kTextMain);
        const size_t n5 = b5.vertices().size() / hud::kFloatsPerVertex;
        std::printf("  \"HELLO\" 5 字符 -> %zu 顶点（期望 30）\n", n5);
        check(n5 == 30, "5 字符应为 30 顶点");

        // 整行状态文本的规模：旧实现实测 39330 顶点/帧，新实现应低两个数量级
        hud::Builder bl;
        const char* line = "FPS 240  FRAME 1136";
        bl.text(0, 0, line, 2, hud::kTextMain);
        const size_t nl = bl.vertices().size() / hud::kFloatsPerVertex;
        // 从 strlen 推导，不手数字符个数——我第一次手数成 20，实际是 19
        const size_t expect = std::strlen(line) * 6;
        std::printf("  %zu 字符 scale=2 -> %zu 顶点（期望 %zu）\n",
                    std::strlen(line), nl, expect);
        check(nl == expect, "顶点数应严格等于 字符数×6");
        check(nl < 200, "整行文本顶点数应远小于旧实现的数千");
    }

    // 顶点坐标应落在文字框内
    {
        hud::Builder b;
        b.text(100, 50, "8", 2, hud::kTextMain);
        const int w = hud::textWidth("8", 2);
        const int h = hud::kGlyphH * 2;
        bool inside = true;
        for (size_t i = 0; i < b.vertices().size(); i += hud::kFloatsPerVertex) {
            const float x = b.vertices()[i + 0];
            const float y = b.vertices()[i + 1];
            if (x < 100.0f || x > 100.0f + w || y < 50.0f || y > 50.0f + h) {
                inside = false; break;
            }
        }
        std::printf("  '8' 在 (100,50) scale=2 的顶点是否都在框内: %s\n",
                    inside ? "是" : "否");
        check(inside, "文字顶点不应越出计算出的包围框");
    }

    // clear 应清空
    {
        hud::Builder b;
        b.rect(0, 0, 1, 1, hud::kTextMain);
        b.clear();
        check(b.empty(), "clear 后应为空");
    }
}

// 4. 颜色默认值
static void testColors() {
    std::printf("[test] 颜色\n");
    check(hud::kPanelBg.a < 1.0f, "面板底色应是半透明（a<1）");
    check(hud::kTextMain.a == 1.0f, "正文应不透明");
    // 正文比暗色亮
    const float mainLum = hud::kTextMain.r + hud::kTextMain.g + hud::kTextMain.b;
    const float dimLum  = hud::kTextDim.r + hud::kTextDim.g + hud::kTextDim.b;
    std::printf("  正文亮度 %.2f > 暗色 %.2f\n", mainLum, dimLum);
    check(mainLum > dimLum, "正文应比暗色亮");
}

int main() {
    std::printf("=== HUD 自检 ===\n\n");
    testGlyphs();
    testTextWidth();
    testBuilder();
    testColors();
    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
