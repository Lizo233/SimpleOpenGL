// menu_hittest.h —— 菜单行命中测试（纯几何，不依赖 GL / 窗口）
//
// 为什么单独成文件：这段换算要被两处共用——
//   渲染线程的 drawMenu 用它算出行网格并发布（见 renderer.h）
//   主线程的菜单输入用它把光标坐标换成行号
// 同时自检也要能直接引用它做断言（menu_selftest）。
// 若留在 renderer.h 里，自检就得把 GL 头一起拉进来，跑不了。
//
// 坐标系：像素，左上原点，y 向下，与 HUD 绘制和 GLFW 光标一致。
#pragma once

namespace render {

struct MenuHitTest {
    // 最多支持的行数。菜单可见行上限是 8（menu.h 的 kVisibleRows），
    // 留到 16 是给「将来可能出现更长的列表」的余量。
    static constexpr int kRowsMax = 16;

    float rowX = 0.0f, rowY = 0.0f, rowW = 0.0f, rowH = 0.0f;
    int   rowCount = 0;           // 可点击行数
    int   firstRowIndex = 0;      // 可见第一行在逻辑列表里的下标（滚动偏移）
    bool  valid = false;          // 本帧是否真的画过菜单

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
};

} // namespace render
