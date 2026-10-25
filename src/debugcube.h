// debugcube.h —— 调试立方体：六色参照物
//
// 职责：只提供几何数据与位置约定，不碰 GL（渲染由 Renderer 完成）。
//
// 历史：它原本是验证「渲染管线通不通」的参照物，硬编码在 renderer.h 里，
// 属于渲染层不该有的内容。现独立成文件：
//   - Renderer 用它画场景里的参照物
//   - --capture 自校验也用它验证渲染管线
// 两边共用同一份顶点，避免两处各写一遍导致几何不一致。
#pragma once

#include <cstddef>

namespace debugcube {

// ---------------- 显示开关 ----------------
// 默认开启（用户指定）。可用 `gctl debugcube on|off` 或 `gctl debugcube` 切换。
//
// 为什么需要开关：地形填实到 y=0 后，立方体原本的位置 (0,0,-7) 埋在地下、
// 而玩家出生在 y≈64，正常游玩时根本看不见它，却每帧仍在画一次 draw call。
// 需要时开、不需要时关，比直接删掉更灵活——它仍是排查渲染管线问题的
// 最直接参照物（六种颜色能一眼看出某个面/某个轴出了问题）。
inline bool g_enabled = true;

inline bool enabled() { return g_enabled; }
inline void setEnabled(bool v) { g_enabled = v; }
inline bool toggle() { g_enabled = !g_enabled; return g_enabled; }

// 顶点数：6 面 × 2 三角 × 3 顶点 = 36。
// 供 glDrawArrays 使用，避免在渲染器里写死数字。
inline constexpr int kVertexCount = 36;

// 立方体默认摆放位置（相对世界原点）。
// 这是场景配置，不是渲染常量——放在这里因为它是这个物体自己的属性。
inline constexpr float kSpawnX = 0.0f;
inline constexpr float kSpawnY = 0.0f;
inline constexpr float kSpawnZ = -7.0f;

// ---------------- 方块几何 ----------------
// 36 个顶点，每顶点 6 个 float：位置 xyz + 颜色 rgb。
//
// 顶点范围是 [0,1]³ 而不是以原点为中心的 [-0.5,0.5]³：
// 方块占据「一格」的世界坐标区间，与地形网格（terrain 的整数格）对齐。
// 这样放置方块时直接 translate 到整数坐标即可，不需要额外的 +0.5 偏移。
inline const float kCubeVertices[] = {
    // 前面 (+Z)  红
    0.0f, 0.0f, 1.0f,  1.0f, 0.0f, 0.0f,
    1.0f, 0.0f, 1.0f,  1.0f, 0.0f, 0.0f,
    1.0f, 1.0f, 1.0f,  1.0f, 0.0f, 0.0f,
    1.0f, 1.0f, 1.0f,  1.0f, 0.0f, 0.0f,
    0.0f, 1.0f, 1.0f,  1.0f, 0.0f, 0.0f,
    0.0f, 0.0f, 1.0f,  1.0f, 0.0f, 0.0f,

    // 后面 (-Z)  绿
    0.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,
    0.0f, 1.0f, 0.0f,  0.0f, 1.0f, 0.0f,
    1.0f, 1.0f, 0.0f,  0.0f, 1.0f, 0.0f,
    1.0f, 1.0f, 0.0f,  0.0f, 1.0f, 0.0f,
    1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,
    0.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,

    // 左面 (-X)  蓝
    0.0f, 0.0f, 0.0f,  0.0f, 0.0f, 1.0f,
    0.0f, 0.0f, 1.0f,  0.0f, 0.0f, 1.0f,
    0.0f, 1.0f, 1.0f,  0.0f, 0.0f, 1.0f,
    0.0f, 1.0f, 1.0f,  0.0f, 0.0f, 1.0f,
    0.0f, 1.0f, 0.0f,  0.0f, 0.0f, 1.0f,
    0.0f, 0.0f, 0.0f,  0.0f, 0.0f, 1.0f,

    // 右面 (+X)  黄
    1.0f, 0.0f, 0.0f,  1.0f, 1.0f, 0.0f,
    1.0f, 1.0f, 0.0f,  1.0f, 1.0f, 0.0f,
    1.0f, 1.0f, 1.0f,  1.0f, 1.0f, 0.0f,
    1.0f, 1.0f, 1.0f,  1.0f, 1.0f, 0.0f,
    1.0f, 0.0f, 1.0f,  1.0f, 1.0f, 0.0f,
    1.0f, 0.0f, 0.0f,  1.0f, 1.0f, 0.0f,

    // 底面 (-Y)  青
    0.0f, 0.0f, 0.0f,  0.0f, 1.0f, 1.0f,
    1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 1.0f,
    1.0f, 0.0f, 1.0f,  0.0f, 1.0f, 1.0f,
    1.0f, 0.0f, 1.0f,  0.0f, 1.0f, 1.0f,
    0.0f, 0.0f, 1.0f,  0.0f, 1.0f, 1.0f,
    0.0f, 0.0f, 0.0f,  0.0f, 1.0f, 1.0f,

    // 顶面 (+Y)  品红
    0.0f, 1.0f, 0.0f,  1.0f, 0.0f, 1.0f,
    0.0f, 1.0f, 1.0f,  1.0f, 0.0f, 1.0f,
    1.0f, 1.0f, 1.0f,  1.0f, 0.0f, 1.0f,
    1.0f, 1.0f, 1.0f,  1.0f, 0.0f, 1.0f,
    1.0f, 1.0f, 0.0f,  1.0f, 0.0f, 1.0f,
    0.0f, 1.0f, 0.0f,  1.0f, 0.0f, 1.0f,
};


} // namespace debugcube

