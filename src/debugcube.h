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

// 顶点格式：pos(3) + color(3)，共 6 float
inline constexpr int kFloatsPerVertex = 6;
inline constexpr int kVertexCount = 36;

// 立方体默认摆放位置（相对世界原点）。
// 这是场景配置，不是渲染常量——放在这里因为它是这个物体自己的属性。
inline constexpr float kSpawnX = 0.0f;
inline constexpr float kSpawnY = 0.0f;
inline constexpr float kSpawnZ = -7.0f;

// 自校验用的固定视角（绕方块自身中心旋转）
inline constexpr float kFixedYawDeg = 35.0f;
inline constexpr float kFixedPitchDeg = -25.0f;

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

