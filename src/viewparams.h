// viewparams.h —— 「怎么看世界」的跨层数据契约
//
// 为什么独立成一个文件：
//   这份数据由 Player 产生（它有位置与朝向），被 Renderer 消费（它算 view 矩阵）。
//   若定义在 player.h，renderer.h 就要依赖 player.h；反之亦然。
//   两边都不该拥有这份契约，所以提到最底层独立定义，双方都只依赖本文件。
//
// 依赖方向：
//        viewparams.h        （只依赖 glm）
//         ↑            ↑
//      player.h    renderer.h
//
// 坐标语义（唯一来源，改这里即可，不要在别处重复定义）：
//   eye   是「眼睛」位置，不是脚底。脚底 + 眼高 = eye。
//   yaw   水平朝向（度），0 朝 -Z，90 朝 +X。
//   pitch 俯仰（度），正值抬头，范围 [-89, 89]。
//   roll  翻滚（度），通常为 0。
#pragma once

#include <glm/glm.hpp>

namespace view {

struct Params {
    glm::vec3 eye{ 0.0f, 0.0f, 0.0f };   // 眼睛位置（不是脚底）
    float yaw = 0.0f;
    float pitch = 0.0f;
    float roll = 0.0f;
};

} // namespace view
