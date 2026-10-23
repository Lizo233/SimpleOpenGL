// terrain.h —— 地形相关的全局常量
//
// 注意：原来的「整体地面网格生成」已被 Chunk 系统取代，
// 顶点生成逻辑在 chunkmesh.h，方块数据在 chunk.h / world.h。
// 这里只保留仍被引用的常量。
#pragma once

namespace terrain {

// 地面范围：64×64 个方块（= 4×4 个 chunk）
inline constexpr int   kGroundSize = 64;
// 地表顶面高度（y=0 为地表，方块占据 y-1 那一层）
inline constexpr float kGroundY    = 0.0f;
// 第一人称眼高
inline constexpr float kEyeHeight  = 1.6f;

} // namespace terrain
