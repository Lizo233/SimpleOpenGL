// menu_hittest.h —— 菜单命中测试（纯几何，不依赖 GL / 窗口）
//
// 为什么单独成文件：这段换算要被三处共用——
//   渲染线程的 drawMenu 用它算出行网格并发布（见 renderer.h）
//   主线程的菜单输入用它把光标坐标换成行号 / 调整动作
//   自检（menu_selftest）直接引用它做断言
// 若留在 renderer.h 里，自检就得把 GL 头一起拉进来，跑不了。
//
// 坐标系：像素，左上原点，y 向下，与 HUD 绘制和 GLFW 光标一致。
//
// 一条硬规矩：**几何只有一处算**。行矩形、'<' '>' 的位置都由绘制方
// 在画的时候顺手记下来发布，消费方只做"点在不在里面"的判断。
// 两边各算一份的话，改个 padding 就会悄悄错位，而且看不出来。
#pragma once

#include <cstdint>

namespace render {

// 一行的可交互类型，与 menu.h 的 SettingKind 对应但不 include 它
// （渲染层不该反向依赖菜单逻辑层的枚举）。
enum class RowStyle : uint8_t {
    None = 0,     // 动作项 / 纯文本，只能点选
    Arrows,       // "< 16 >"：点左右两侧改值
    Toggle,       // "[ ON ]"：点一下切换
};

struct MenuHitTest {
    // 最多支持的行数。菜单可见行上限是 8（menu.h 的 kVisibleRows），
    // 留到 16 是给「将来可能出现更长的列表」的余量。
    static constexpr int kRowsMax = 16;

    float rowX = 0.0f, rowY = 0.0f, rowW = 0.0f, rowH = 0.0f;
    int   rowCount = 0;           // 可点击行数
    int   firstRowIndex = 0;      // 可见第一行在逻辑列表里的下标（滚动偏移）
    bool  valid = false;          // 本帧是否真的画过菜单

    // 每行里可点击子区域的位置（相对可见行下标 0..rowCount-1）。
    //   lessX   '<' 的左边缘
    //   moreX   '>' 的左边缘
    //   valueX  开关值（"[ ON ]"）的左边缘
    //   glyphW  一个字形格的宽度（含字距），用来判断点击是否命中该字形
    // 不是该样式的行，这些值无意义（由 style 决定看不看）。
    float   lessX[kRowsMax]  = { 0 };
    float   moreX[kRowsMax]  = { 0 };
    float   valueX[kRowsMax] = { 0 };
    float   glyphW = 0.0f;
    RowStyle style[kRowsMax] = { RowStyle::None };

    // 光标落在第几行（相对可见区，0 起）；不在任何行上返回 -1。
    //
    // 这是「像素坐标 -> 行号」的唯一一处换算，调用方不要再自己算。
    //
    // 边界口径：右/下边界取开区间（x < X+W），与矩形绘制习惯一致——
    // 落在右边界那一像素属于下一列，不属于本行。
    // 行号再夹到 [0, rowCount) 是因为浮点除法在「正好等于底边」时
    // 可能算出 rowCount（开区间判断已挡住，但夹一下更稳）。
    int rowAt(double mx, double my) const {
        if (!valid || rowCount <= 0 || rowH <= 0.0f) return -1;
        if (mx < (double)rowX || mx >= (double)(rowX + rowW)) return -1;
        if (my < (double)rowY || my >= (double)(rowY + rowH * (float)rowCount)) return -1;
        int r = (int)((my - (double)rowY) / (double)rowH);
        if (r < 0) r = 0;
        if (r >= rowCount) r = rowCount - 1;
        return r;
    }

    // 第 i 行的顶边 y。画高亮块、做探针比对都用它，避免各处重复算。
    float rowTop(int i) const { return rowY + rowH * (float)i; }

    // 点在某个字形的水平范围内？命中判定用「字形格宽」而不是
    // 半个行宽，这样点到文字中间的空隙不会被误当成点箭头。
    bool hitGlyph(int row, double mx, float glyphX) const {
        if (row < 0 || row >= rowCount) return false;
        if (glyphW <= 0.0f) return false;
        return mx >= (double)glyphX && mx < (double)(glyphX + glyphW);
    }

    // 在这一行上，光标是不是点到了"减小"或"增大"。
    //   返回 -1 点中 '<'（或开关行左侧）
    //   返回 +1 点中 '>'（或开关行——开关只有一下，由调用方决定怎么用）
    //   返回  0 没点中可调整区域
    //
    // 开关行两种情况都返回 +1 语义不合适，所以单独用 toggledAt()。
    int adjustAt(int row, double mx) const {
        if (row < 0 || row >= rowCount) return 0;
        if (style[row] != RowStyle::Arrows) return 0;
        if (hitGlyph(row, mx, lessX[row]))  return -1;
        if (hitGlyph(row, mx, moreX[row]))  return +1;
        return 0;
    }

    // 这一行是不是开关行、且光标点在了开关上。
    bool toggledAt(int row, double mx) const {
        if (row < 0 || row >= rowCount) return false;
        if (style[row] != RowStyle::Toggle) return false;
        // 开关的值区比较宽（"[ ON  ]" 有 7 个字符），点整段都算，
        // 不像箭头那样要求精确命中单个字符。
        return mx >= (double)valueX[row];
    }
};

} // namespace render
