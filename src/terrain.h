// terrain.h —— 地形相关的全局常量
//
// 注意：原来的「整体地面网格生成」已被 Chunk 系统取代，
// 顶点生成逻辑在 chunkmesh.h，方块数据在 chunk.h / world.h。
// 无限地形加载范围由 worldloader.h 的 kLoadRadius 决定，
// 这里只保留「地表在哪」这一个真正被引用的常量。
#pragma once

namespace terrain {

// 地表顶面高度（y=0 为地表，方块占据 y-1 那一层）
inline constexpr float kGroundY = 0.0f;

} // namespace terrain
