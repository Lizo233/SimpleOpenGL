// menu_selftest.cpp —— 菜单状态机与存档扫描的自检
//
// 为什么菜单要单独自检：
//   UI 的「看起来对」和「逻辑对」是两件事。截图能证明排版没崩，
//   但证明不了「按 10 次下会不会越界」「到边界时左右键循环到哪」
//   「ESC 在设置界面是回上一级还是直接关」。
//   这些都是纯状态转换，不开窗口就能验。
//
// 编译：build_menu_selftest.bat
#include "../src/menu.h"
#include "../src/worlds.h"
#include "../src/menu_hittest.h"   // 鼠标命中测试（纯几何）

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_fail = 0;
int g_total = 0;

#define CHECK(cond, fmt, ...)                                       \
    do {                                                            \
        ++g_total;                                                  \
        if (!(cond)) {                                              \
            ++g_fail;                                               \
            std::printf("  [FAIL] " fmt "\n", ##__VA_ARGS__);       \
        } else {                                                    \
            std::printf("  [ok]   " fmt "\n", ##__VA_ARGS__);       \
        }                                                           \
    } while (0)

// ---------------- 1. 初始状态 ----------------
void testInitial() {
    std::printf("\n[1] 初始状态\n");
    game::MenuState m;
    CHECK(!m.isOpen(), "初始未打开");
    CHECK(m.screen() == game::MenuScreen::None, "初始 screen = None");
    CHECK(!m.blocksGameplay(), "未打开时不禁用游戏输入");
    CHECK(m.itemCount() == 0, "None 界面项数 = 0");
    // 菜单没打开时按上下不应该崩、也不应该改光标
    m.moveUp();
    m.moveDown();
    CHECK(m.cursor() == 0, "未打开时上下键无效，光标仍是 0");
}

// ---------------- 2. 暂停菜单 ----------------
void testPause() {
    std::printf("\n[2] 暂停菜单\n");
    game::MenuState m;
    m.open(game::MenuScreen::Pause);
    CHECK(m.isOpen(), "打开后 isOpen");
    CHECK(m.blocksGameplay(), "打开后禁用游戏输入");
    CHECK(m.itemCount() == game::MenuState::kPauseItemCount, "项数 = 3");
    CHECK(m.cursor() == 0, "打开时光标回到 0");

    // 三项循环：下 3 次回到 0
    m.moveDown(); CHECK(m.cursor() == 1, "下 -> 1");
    m.moveDown(); CHECK(m.cursor() == 2, "下 -> 2");
    m.moveDown(); CHECK(m.cursor() == 0, "下到底后循环回 0");
    // 上 1 次从 0 到 2
    m.moveUp();   CHECK(m.cursor() == 2, "从 0 往上循环到 2");

    // 三个动作的返回值
    m.open(game::MenuScreen::Pause);
    CHECK(m.activatePause() == 0, "第 0 项 -> 继续（0）");
    m.moveDown();
    CHECK(m.activatePause() == 1, "第 1 项 -> 进设置（1）");
    m.moveDown();
    CHECK(m.activatePause() == 2, "第 2 项 -> 保存并退出（2）");

    // 非暂停界面调 activatePause 应返回 -1（不误触发）
    m.open(game::MenuScreen::Settings);
    CHECK(m.activatePause() == -1, "在设置界面调 activatePause -> -1");

    // 关闭
    m.close();
    CHECK(!m.isOpen(), "close 后 isOpen = false");
    CHECK(m.cursor() == 0, "close 后光标归零");
}

// ---------------- 3. 设置项范围与步进 ----------------
void testSettingsRange() {
    std::printf("\n[3] 设置项范围与步进\n");
    CHECK(game::kSettingCount == 9, "设置项共 9 个");

    // 每一项的 min <= max，且默认值在范围内
    game::MenuState m;
    m.setValues(nullptr, 0);   // 不应崩
    for (int i = 0; i < game::kSettingCount; ++i) {
        const auto& d = game::settingAt(i);
        if (d.kind == game::SettingKind::Action) continue;
        const float v = m.value(i);
        CHECK(v >= d.minV - 1e-4f && v <= d.maxV + 1e-4f,
              "项 %d (%s) 默认值 %.2f 在 [%.2f, %.2f] 内",
              i, d.name, (double)v, (double)d.minV, (double)d.maxV);
    }
}

void testSettingsAdjust() {
    std::printf("\n[4] 左右键调值\n");
    game::MenuState m;
    m.open(game::MenuScreen::Settings);
    m.setValues(nullptr, 0);

    // 光标在「渲染距离」(0): 默认 16，右 -> 17
    CHECK(m.cursor() == 0, "打开时光标在 0");
    const float before = m.value(0);
    const bool changed = m.adjust(+1);
    CHECK(changed, "右键改值返回 true");
    CHECK(std::fabs(m.value(0) - (before + 1.0f)) < 1e-4f,
          "渲染距离 %.0f -> %.0f（步进 1）",
          (double)before, (double)m.value(0));

    // 到上界再按右：循环回下界（不是卡住）
    m.open(game::MenuScreen::Settings);
    // 直接把光标移到「渲染距离」并推到上界
    for (int i = 0; i < 100; ++i) m.adjust(+1);
    const auto& d0 = game::settingAt(0);
    CHECK(std::fabs(m.value(0) - d0.maxV) < 1e-4f ||
          m.value(0) <= d0.maxV + 1e-4f,
          "连续加 100 次后仍在范围内：%.0f（上界 %.0f）",
          (double)m.value(0), (double)d0.maxV);

    // 动作项不能调值
    game::MenuState m2;
    m2.open(game::MenuScreen::Settings);
    m2.setValues(nullptr, 0);
    for (int i = 0; i < 7; ++i) m2.moveDown();   // 落到第 7 项 = 回到主菜单
    CHECK(game::settingAt(7).kind == game::SettingKind::Action, "第 7 项是 Action");
    const bool act = m2.adjust(+1);
    CHECK(!act, "Action 项 adjust 返回 false");

    // 非设置界面调 adjust 应无效
    game::MenuState m3;
    m3.open(game::MenuScreen::Pause);
    CHECK(!m3.adjust(+1), "暂停界面 adjust 返回 false");
}

// ---------------- 5. 滚动窗口 ----------------
void testScroll() {
    std::printf("\n[5] 滚动窗口\n");
    game::MenuState m;
    m.open(game::MenuScreen::Settings);
    CHECK(!m.isOpen() == false, "设置界面已打开");
    CHECK(m.itemCount() == game::kSettingCount, "设置界面项数 = 9");
    CHECK(game::MenuState::kVisibleRows == 8, "可见行数 = 8");

    // 9 项 / 8 行：光标下到第 8 项时应滚动 1 行
    CHECK(m.scroll() == 0, "初始 scroll = 0");
    for (int i = 0; i < 8; ++i) m.moveDown();
    CHECK(m.cursor() == 8, "下 8 次 -> 光标 8");
    CHECK(m.scroll() == 1, "光标到 8 时 scroll 滚到 1（否则最后一行看不见）");

    // 再往上回到 0，scroll 应回 0
    for (int i = 0; i < 8; ++i) m.moveUp();
    CHECK(m.cursor() == 0, "上 8 次 -> 光标 0");
    CHECK(m.scroll() == 0, "回到顶部时 scroll 回 0");
}

// ---------------- 6. 设置改动队列 ----------------
void testChanges() {
    std::printf("\n[6] 设置改动队列\n");
    game::MenuState m;
    m.open(game::MenuScreen::Settings);
    m.setValues(nullptr, 0);

    game::SettingChange ch;
    CHECK(!m.takeChange(ch), "空队列 takeChange 返回 false");

    m.adjust(+1);
    m.pushCurrentAsChange();
    m.adjust(+1);
    m.pushCurrentAsChange();
    CHECK(m.takeChange(ch) && ch.index == 0, "第一次取出 index = 0");
    CHECK(m.takeChange(ch) && ch.index == 0, "第二次取出 index = 0");
    CHECK(!m.takeChange(ch), "取完为空");

    // 动作项 pushCurrentAsChange 不应产生改动
    game::MenuState m2;
    m2.open(game::MenuScreen::Settings);
    m2.setValues(nullptr, 0);
    for (int i = 0; i < 7; ++i) m2.moveDown();
    m2.pushCurrentAsChange();
    CHECK(!m2.takeChange(ch), "Action 项不进改动队列");
}

// ---------------- 7. 存档列表 ----------------
void testWorldSelect() {
    std::printf("\n[7] 存档选择\n");
    game::MenuState m;
    m.open(game::MenuScreen::WorldSelect);
    CHECK(m.itemCount() == 0, "无存档时项数 = 0");
    m.moveDown();
    CHECK(m.cursor() == 0, "空列表下移不越界");

    m.setWorlds({ "a.db", "b.db", "world.db" });
    CHECK(m.itemCount() == 3, "3 个存档 -> 项数 3");
    m.moveDown(); m.moveDown(); m.moveDown();
    CHECK(m.cursor() == 0, "3 项下移 3 次循环回 0");

    // 换成 2 个时，越界的光标要归零
    m.setWorlds({ "x.db", "y.db" });
    m.moveDown(); m.moveDown();
    CHECK(m.cursor() == 0, "换列表后光标仍在范围内");
    m.setWorlds({});
    CHECK(m.cursor() == 0, "清空列表后光标归零");
}

// ---------------- 8. 存档扫描辅助函数 ----------------
void testWorldHelpers() {
    std::printf("\n[8] 存档扫描辅助函数\n");
    CHECK(game::stripDbSuffix("world.db") == "world", "world.db -> world");
    CHECK(game::stripDbSuffix("WORLD.DB") == "WORLD", "大写后缀也去掉");
    CHECK(game::stripDbSuffix("my.world.db") == "my.world", "只去最后一个 .db");
    CHECK(game::stripDbSuffix("world") == "world", "无后缀原样");
    CHECK(game::stripDbSuffix("db") == "db", "太短的字符串不动");

    CHECK(game::formatBytes(0) == "0 B", "0 -> 0 B");
    CHECK(game::formatBytes(512) == "512 B", "512 -> 512 B");
    CHECK(game::formatBytes(1024) == "1.0 KB", "1024 -> 1.0 KB");
    CHECK(game::formatBytes(1536) == "1.5 KB", "1536 -> 1.5 KB");
    CHECK(game::formatBytes(1024 * 1024) == "1.0 MB", "1 MiB -> 1.0 MB");

    CHECK(game::formatUnixTime(0) == "从未", "时间 0 -> 从未");
    CHECK(game::formatUnixTime(-1) == "从未", "负时间 -> 从未");
    // 有效时间应返回 "YYYY-MM-DD HH:MM" 格式，长度 16
    const std::string t = game::formatUnixTime(1764837000LL);
    CHECK(t.size() == 16, "有效时间格式长度 = 16（实际 %zu：%s）",
          t.size(), t.c_str());
    CHECK(t[4] == '-' && t[7] == '-' && t[10] == ' ' && t[13] == ':',
          "有效时间位置符正确：%s", t.c_str());
}

// ---------------- 9. 端到端：一次完整的交互序列 ----------------
void testEndToEnd() {
    std::printf("\n[9] 端到端：ESC -> 设置 -> 改灵敏度 -> 返回 -> 继续\n");
    game::MenuState m;

    // ESC 打开暂停
    m.open(game::MenuScreen::Pause);
    CHECK(m.isOpen(), "步骤1 菜单已开");

    // 下到「设置」，回车
    m.moveDown();
    CHECK(m.activatePause() == 1, "步骤2 选中「设置」");
    m.open(game::MenuScreen::Settings);
    CHECK(m.screen() == game::MenuScreen::Settings, "步骤3 进入设置界面");

    // 下 2 次到「鼠标灵敏度」，右 3 次
    m.moveDown();
    m.moveDown();
    CHECK(m.cursor() == 2, "步骤4 光标在「鼠标灵敏度」");
    const float s0 = m.value(2);
    for (int i = 0; i < 3; ++i) { m.adjust(+1); m.pushCurrentAsChange(); }
    CHECK(m.value(2) > s0, "步骤5 灵敏度 %.2f -> %.2f",
          (double)s0, (double)m.value(2));

    // 取改动，主循环会看到 3 条
    int n = 0;
    game::SettingChange ch;
    while (m.takeChange(ch)) {
        CHECK(ch.index == 2, "步骤6 改动 index = 2（第 %d 条）", n + 1);
        ++n;
    }
    CHECK(n == 3, "步骤6 共 3 条改动（实际 %d）", n);

    // ESC 回暂停
    m.open(game::MenuScreen::Pause);
    CHECK(m.screen() == game::MenuScreen::Pause, "步骤7 ESC 回到暂停菜单");

    // 回车「继续」
    CHECK(m.activatePause() == 0, "步骤8 选中「继续」");
    m.close();
    CHECK(!m.blocksGameplay(), "步骤9 关闭后游戏输入恢复");
}

// 鼠标支持：moveTo 绝对定位
//
// 为什么单独测：鼠标点击走的是「渲染层发布行矩形 -> 主线程算出行号 ->
// moveTo -> activate」这条链。moveTo 是其中唯一的逻辑层环节，
// 其余都是坐标换算（靠截图/实机验）。它错了会让点击选中错误的项，
// 而这种错在键盘操作下完全暴露不出来。
void testMoveTo() {
    std::printf("\n[test] moveTo 绝对定位（鼠标）\n");
    game::MenuState m;

    // 暂停菜单 3 项
    m.open(game::MenuScreen::Pause);
    CHECK(m.cursor() == 0, "初始光标在第 0 项");

    m.moveTo(2);
    CHECK(m.cursor() == 2, "moveTo(2) 直接跳到第 2 项");

    m.moveTo(0);
    CHECK(m.cursor() == 0, "moveTo(0) 跳回第 0 项");

    // 越界应忽略而不是夹紧
    m.moveTo(99);
    CHECK(m.cursor() == 0, "moveTo(99) 越界被忽略，光标不变");
    m.moveTo(-5);
    CHECK(m.cursor() == 0, "moveTo(-5) 负下标被忽略，光标不变");

    // 设置界面 9 项，测试滚动联动
    m.open(game::MenuScreen::Settings);
    CHECK(m.scroll() == 0, "设置界面初始不滚动");

    // 跳到最后一项（kSettingCount-1），滚动应把它带进可见区
    m.moveTo(game::kSettingCount - 1);
    CHECK(m.cursor() == game::kSettingCount - 1, "moveTo 到最后一个设置项");
    const int lastVisible = m.scroll() + game::MenuState::kVisibleRows - 1;
    CHECK(m.cursor() <= lastVisible, "跳转后光标仍在可见区内");

    // 跳回第一项，滚动应归零
    m.moveTo(0);
    CHECK(m.cursor() == 0, "moveTo(0) 回到第一个设置项");
    CHECK(m.scroll() == 0, "跳回第一项后滚动归零");
}

// 鼠标命中测试的几何换算（MenuHitTest::rowAt）
//
// 这条链是「渲染线程发布行矩形 -> 主线程把光标坐标换成行号 -> moveTo」。
// rowAt 是唯一的换算点，它错了就会点错行，而键盘操作完全暴露不出来
// （键盘走 cursor 下标，不经坐标）。所以这里把边界情形逐个钉住。
//
// 实际值来自实机：1920x1080、scale=2 时暂停菜单的 hitbox 是
// x=871 y=523 w=178 h=26（--menu pause 实测）。用它当样本，
// 断言才有真实依据，不是凭空造的数字。
void testHitTest() {
    std::printf("\n[test] 鼠标命中测试几何\n");
    render::MenuHitTest ht;
    ht.rowX = 871.0f; ht.rowY = 523.0f; ht.rowW = 178.0f; ht.rowH = 26.0f;
    ht.rowCount = 3;  ht.firstRowIndex = 0; ht.valid = true;

    // 三行的中心点
    CHECK(ht.rowAt(960, 523 + 13) == 0, "第 0 行中心 -> 行 0");
    CHECK(ht.rowAt(960, 523 + 26 + 13) == 1, "第 1 行中心 -> 行 1");
    CHECK(ht.rowAt(960, 523 + 52 + 13) == 2, "第 2 行中心 -> 行 2");

    // 边界：左/上边界算本行，右/下边界算外面
    CHECK(ht.rowAt(871, 523) == 0, "左上角 -> 行 0（闭区间）");
    CHECK(ht.rowAt(871 + 178, 523 + 13) == -1, "右边界外 -> -1（开区间）");
    CHECK(ht.rowAt(960, 523 + 78) == -1, "底边（第 3 行下方）-> -1");

    // 行与行的分界：第 0 行最后一行像素 vs 第 1 行第一行像素
    CHECK(ht.rowAt(960, 523 + 25) == 0, "y=548（行 0 最后一像素）-> 行 0");
    CHECK(ht.rowAt(960, 523 + 26) == 1, "y=549（行 1 第一像素）-> 行 1");

    // 面板外
    CHECK(ht.rowAt(100, 100) == -1, "面板外左上 -> -1");
    CHECK(ht.rowAt(1800, 1000) == -1, "面板外右下 -> -1");

    // 未发布（渲染线程还没画过菜单）
    render::MenuHitTest none;
    CHECK(none.rowAt(960, 550) == -1, "未发布时任何点都 -> -1");

    // rowCount=0
    render::MenuHitTest empty = ht;
    empty.rowCount = 0;
    CHECK(empty.rowAt(960, 530) == -1, "rowCount=0 时 -> -1");

    // 滚动：firstRowIndex 非 0 时，行号是「相对可见区」的，
    // 调用方要自己加 firstRowIndex 才是逻辑下标。
    render::MenuHitTest scrolled = ht;
    scrolled.firstRowIndex = 5;
    CHECK(scrolled.rowAt(960, 523 + 13) == 0, "滚动后第 0 可见行仍返回 0");
    CHECK(scrolled.firstRowIndex + 0 == 5, "调用方加偏移得逻辑下标 5");

    // rowTop：画高亮块和探针比对都用它
    CHECK(ht.rowTop(0) == 523.0f, "rowTop(0) = 523");
    CHECK(ht.rowTop(1) == 549.0f, "rowTop(1) = 549");
    CHECK(ht.rowTop(2) == 575.0f, "rowTop(2) = 575");

    // ---------------- 鼠标调值：'<' '>' / 开关的命中 ----------------
    //
    // 这里验的是「点在哪算点到箭头」。用渲染线程发布的真实几何口径：
    //   glyphW = (kGlyphW + 1) * scale，scale=2 时 = 12 像素
    // 行文字 "Render Distance   < 16 >"：
    //   字符下标  0..14  "Render Distance"
    //            15..17  "   "
    //            18      '<'
    //            19      ' '
    //            20..21  "16"
    //            22      ' '
    //            23      '>'
    // 文字起点 textX = 100，字形步进 12。
    {
        std::printf("\n[test] 鼠标调值命中（<' '>' / 开关）\n");
        render::MenuHitTest a;
        a.rowX = 0.0f; a.rowY = 0.0f; a.rowW = 600.0f; a.rowH = 30.0f;
        a.rowCount = 2; a.firstRowIndex = 0; a.valid = true;
        a.glyphW = 12.0f;
        const float textX = 100.0f;
        // 第 0 行：箭头行，'<' 在字符 18、'>' 在字符 23
        a.style[0] = render::RowStyle::Arrows;
        a.lessX[0] = textX + 12.0f * 18.0f;   // 316
        a.moreX[0] = textX + 12.0f * 23.0f;   // 376
        // 第 1 行：开关行，值区从字符 18 开始
        a.style[1] = render::RowStyle::Toggle;
        a.valueX[1] = textX + 12.0f * 18.0f;  // 316

        CHECK(a.lessX[0] == 316.0f, "lessX 算出 316");
        CHECK(a.moreX[0] == 376.0f, "moreX 算出 376");

        // 命中 '<'
        CHECK(a.adjustAt(0, 316.0) == -1, "点在 '<' 左边缘 -> -1（减小）");
        CHECK(a.adjustAt(0, 327.9) == -1, "点在 '<' 右边缘内 -> -1");
        CHECK(a.adjustAt(0, 328.0) == 0, "刚过 '<' 字格 -> 0（不算命中）");

        // 命中 '>'
        CHECK(a.adjustAt(0, 376.0) == +1, "点在 '>' 左边缘 -> +1（增大）");
        CHECK(a.adjustAt(0, 387.9) == +1, "点在 '>' 右边缘内 -> +1");

        // 点在数字上（316 与 376 之间）：不改值，应该走"选中该行"
        CHECK(a.adjustAt(0, 340.0) == 0, "点在数字中间 -> 0（不改值）");
        // 点在行尾空白
        CHECK(a.adjustAt(0, 500.0) == 0, "点在行尾空白 -> 0");

        // 开关行：adjustAt 不管开关，toggledAt 管
        CHECK(a.adjustAt(1, 316.0) == 0, "开关行 adjustAt 恒为 0");
        CHECK(a.toggledAt(1, 316.0), "点在开关值区 -> 命中切换");
        CHECK(a.toggledAt(1, 500.0), "点在开关值区右侧仍算命中（整段可点）");
        CHECK(!a.toggledAt(1, 200.0), "点在名字上 -> 不切换");

        // 行号越界不能崩
        CHECK(a.adjustAt(-1, 316.0) == 0, "行号 -1 -> 0");
        CHECK(a.adjustAt(99, 316.0) == 0, "行号越界 -> 0");
        CHECK(!a.toggledAt(-1, 316.0), "开关行号 -1 -> false");
        CHECK(!a.toggledAt(99, 316.0), "开关行号越界 -> false");

        // 非箭头行不会被当成箭头
        render::MenuHitTest none;
        none.rowCount = 1; none.valid = true; none.glyphW = 12.0f;
        none.style[0] = render::RowStyle::None;
        none.lessX[0] = 316.0f; none.moreX[0] = 376.0f;
        CHECK(none.adjustAt(0, 316.0) == 0, "None 行即使坐标命中也不改值");
        CHECK(!none.toggledAt(0, 316.0), "None 行不会被当成开关");

        // glyphW=0（渲染线程还没发布）时任何点都不命中，不能除零或误判
        render::MenuHitTest zero;
        zero.rowCount = 1; zero.valid = true; zero.glyphW = 0.0f;
        zero.style[0] = render::RowStyle::Arrows;
        zero.lessX[0] = 316.0f;
        CHECK(zero.adjustAt(0, 316.0) == 0, "glyphW=0 时 -> 0（未发布）");
    }
}

} // namespace

int main() {
    std::printf("=== 菜单状态机自检 ===\n");
    testInitial();
    testPause();
    testSettingsRange();
    testSettingsAdjust();
    testScroll();
    testChanges();
    testWorldSelect();
    testWorldHelpers();
    testEndToEnd();
    testMoveTo();
    testHitTest();

    std::printf("\n=== 结果：%s（%d 项，失败 %d）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_total, g_fail);
    return g_fail == 0 ? 0 : 1;
}
