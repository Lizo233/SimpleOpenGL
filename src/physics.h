// physics.h —— 体素 AABB 碰撞与重力（纯函数，不依赖 GL，可单独自检）
//
// 坐标约定：
//   - 世界按整数格划分，一个方块占据 [x, x+1] × [y, y+1] × [z, z+1]
//   - 角色用一个 AABB 表示，anchor 是「脚底中心」：
//       水平半径 halfWidth，竖直方向从 anchor.y 到 anchor.y + height
//   - 相机眼睛高度 = anchor.y + eyeHeight
//
// 碰撞策略：逐轴分离检测（swept 的简化版）
//   分别沿 X / Y / Z 试探移动，每个轴单独判断是否与实心方块重叠，
//   重叠则该轴回退并将该轴速度清零。
//   一次性算完全部位移再统一判断会让斜向撞墙「粘住」，逐轴分离不会。
#pragma once

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>

#include "chunk.h"
#include "raycast.h"
#include "world.h"

namespace physics {

// ---------------- 角色尺寸（参考 Minecraft 玩家） ----------------
inline constexpr float kHalfWidth  = 0.3f;    // 碰撞盒半宽（0.6 / 2）
inline constexpr float kHeight     = 1.8f;    // 碰撞盒高
inline constexpr float kEyeHeight  = 1.62f;   // 眼睛相对脚底的高度
inline constexpr float kEpsilon    = 1.0e-4f; // 贴边容差，避免浮点误差误判为重叠

// ---------------- 运动参数 ----------------
inline constexpr float kGravity      = 32.0f;  // 格/秒²（MC 约 32）
inline constexpr float kJumpSpeed    = 9.0f;   // 跳跃初速，约 1.25 格高
inline constexpr float kTerminalVy   = 50.0f;  // 终端速度，防高速穿透
inline constexpr float kMaxStepDist  = 0.45f;  // 单次子步最大位移（小于 1 格，防穿透）

// ---------------- 碰撞查询 ----------------
// AABB 是否与任意实心方块重叠。
// 只遍历盒子覆盖到的整数格，0.6×1.8×0.6 最多跨 2×3×2 格，开销很小。
inline bool collides(const world::World& w, const glm::vec3& anchor) {
    const float minX = anchor.x - kHalfWidth + kEpsilon;
    const float maxX = anchor.x + kHalfWidth - kEpsilon;
    const float minY = anchor.y + kEpsilon;
    const float maxY = anchor.y + kHeight - kEpsilon;
    const float minZ = anchor.z - kHalfWidth + kEpsilon;
    const float maxZ = anchor.z + kHalfWidth - kEpsilon;

    const int x0 = (int)std::floor(minX), x1 = (int)std::floor(maxX);
    const int y0 = (int)std::floor(minY), y1 = (int)std::floor(maxY);
    const int z0 = (int)std::floor(minZ), z1 = (int)std::floor(maxZ);

    for (int x = x0; x <= x1; ++x) {
        for (int y = y0; y <= y1; ++y) {
            for (int z = z0; z <= z1; ++z) {
                if (w.blockAt(x, y, z) != world::kBlockAir) {
                    return true;
                }
            }
        }
    }
    return false;
}

// 给定「脚底中心」，返回角色 AABB 是否与实心方块重叠
inline bool bodyOverlapsBlock(const world::World& w, float x, float y, float z) {
    return collides(w, glm::vec3(x, y, z));
}

// 检查某个方块格子是否与角色 AABB 重叠。
// 用于放置方块前的前置校验：不能把方块放到自己身上。
inline bool blockOverlapsBody(float bx, float by, float bz,
                              const glm::vec3& anchor) {
    const float minX = anchor.x - kHalfWidth;
    const float maxX = anchor.x + kHalfWidth;
    const float minY = anchor.y;
    const float maxY = anchor.y + kHeight;
    const float minZ = anchor.z - kHalfWidth;
    const float maxZ = anchor.z + kHalfWidth;

    // 方块占据 [bx, bx+1) 等区间；用开区间比较避免贴边误判
    return (bx < maxX && bx + 1.0f > minX) &&
           (by < maxY && by + 1.0f > minY) &&
           (bz < maxZ && bz + 1.0f > minZ);
}

// 运动状态
struct Body {
    glm::vec3 pos{ 0.0f, 0.0f, 0.0f };   // 脚底中心
    glm::vec3 vel{ 0.0f, 0.0f, 0.0f };
    bool onGround = false;
};

// 分轴移动一步：返回该轴是否被阻挡
inline bool moveAxis(const world::World& w, Body& body, int axis, float delta) {
    if (delta == 0.0f) return false;

    const float old = body.pos[axis];

    // 先判断「移动前」是否已经卡在方块里。
    // 若已重叠，说明角色被困住了（例如方块被放到脚下、或从高处挤进方块）。
    // 此时若仍按「新位置重叠就回退」处理，每一步都被判非法，人就永远出不来。
    // 所以脱困时允许任何能让重叠减轻的移动。
    const bool stuckAtStart = collides(w, body.pos);

    body.pos[axis] = old + delta;

    if (collides(w, body.pos)) {
        if (stuckAtStart) {
            // 已困住：允许这一步（哪怕是重叠的），让玩家能往外挪出去
            return false;
        }

        // 向下落地时不要简单退回 old。
        //
        // 退回会让身体停在「离地面还有一点空隙」的位置：本次位移是
        // vel*dt 的一个子步，空隙最多一个 stepDelta（≈0.04）。之后每帧
        // 速度变大、子步变细，空隙就一帧一帧地缩小——视觉上像落定后
        // 还在慢慢往下沉（实测从 0.04 缓降到 0）。
        //
        // 方块顶面必然是整数 y，所以直接吸附到 new 的上方那个整数面。
        // 用 ceil 而不是 floor：从 64.0 下沉 0.04 得 63.96，floor 是 63
        // （那是方块底面，会把人塞进地里），ceil 才是 64（方块顶面）。
        if (axis == 1 && delta < 0.0f) {
            float snapped = std::ceil(body.pos[axis]);
            // ceil 对负小数的结果是 -0.0（数值等于 0 但符号位为负）。
            // 归一化成 +0，否则 HUD 上会显示 "-0.000" 这种看着像 bug 的读数。
            if (snapped == 0.0f) snapped = 0.0f;
            if (snapped != body.pos[axis]) {
                body.pos[axis] = snapped;
                if (!collides(w, body.pos)) {
                    return true;      // 吸附成功，等价于「被挡住」
                }
            }
            // 吸附位置反而重叠（脚底本就已在方块内），退回 old 走原逻辑
        }

        body.pos[axis] = old;      // 正常情况：回退
        return true;
    }
    return false;
}

// 按给定水平速度与竖直状态推进一帧。
//   horizontalVel：水平期望速度（格/秒），已在调用方按 yaw 算好方向
//   wantJump：本帧是否请求跳跃
//   gravityEnabled：false 时等价于自由飞行（不受重力，Space/Shift 直接控制升降）
//   flyVertical：飞行模式下的竖直输入（-1/0/1）
inline void step(const world::World& w, Body& body, const glm::vec3& horizontalVel,
                 bool wantJump, float dt, bool gravityEnabled,
                 float flyVertical) {
    if (dt <= 0.0f) return;

    // ---- 竖直速度 ----
    if (gravityEnabled) {
        if (wantJump && body.onGround) {
            body.vel.y = kJumpSpeed;
            body.onGround = false;
        }
        body.vel.y -= kGravity * dt;
        if (body.vel.y < -kTerminalVy) body.vel.y = -kTerminalVy;
    } else {
        // 飞行模式：竖直速度直接由输入决定，无重力
        body.vel.y = flyVertical * 8.0f;
    }

    // ---- 水平速度直接采用输入（无惯性，手感干脆） ----
    body.vel.x = horizontalVel.x;
    body.vel.z = horizontalVel.z;

    // ---- 按子步推进，每次位移不超过 kMaxStepDist，防止穿透 ----
    const glm::vec3 totalDelta = body.vel * dt;
    float maxComp = 0.0f;
    for (int a = 0; a < 3; ++a) {
        maxComp = std::max(maxComp, std::fabs(totalDelta[a]));
    }
    int steps = 1;
    if (maxComp > kMaxStepDist) {
        steps = (int)std::ceil(maxComp / kMaxStepDist);
        if (steps > 16) steps = 16;   // 保险上限
    }
    const glm::vec3 stepDelta = totalDelta / (float)steps;

    for (int s = 0; s < steps; ++s) {
        // X
        if (moveAxis(w, body, 0, stepDelta.x)) body.vel.x = 0.0f;
        // Z
        if (moveAxis(w, body, 2, stepDelta.z)) body.vel.z = 0.0f;
        // Y（最后处理：落地判定依赖它）
        const bool blockedY = moveAxis(w, body, 1, stepDelta.y);
        if (blockedY) {
            if (stepDelta.y < 0.0f) {
                body.onGround = true;      // 向下被挡 = 落地
            }
            body.vel.y = 0.0f;
        } else if (stepDelta.y != 0.0f) {
            body.onGround = false;         // 有竖直位移且未被挡 = 离地
        }
    }

    // 竖直速度为零且没有向下试探时，也要探测脚下是否有支撑，
    // 否则站在地面上会因为「本帧无竖直位移」而永远 onGround=false。
    if (gravityEnabled && !body.onGround && body.vel.y <= 0.0f) {
        glm::vec3 probe = body.pos;
        probe.y -= 0.02f;
        if (collides(w, probe)) {
            body.onGround = true;
            // 关键：贴地时把竖直速度清零。
            // 否则 vy 会一直累积成很大的负值（实测落地后还读到 -25），
            // 虽然位置被挡住看不出问题，但读数错、且一旦离地会瞬间弹射。
            body.vel.y = 0.0f;

            // 吸附到脚下整数面，否则会停在离地面一点点的地方然后缓慢下沉。
            //
            // 实测轨迹（240fps，vy=-40.7）：一帧位移 0.069，从 y=64.0804
            // 落到 64.0114。这个位置本身不碰撞（脚底 64.0115 > 地面 64.0），
            // 但 0.02 的探针碰到了，于是 onGround 置位、vy 清零。
            // 此后每帧只位移 gravity*dt²≈0.0003，一帧帧往下蹭——
            // 正是用户看到的「停在 0.0X 再慢慢到 0」。
            //
            // 地面顶面必然是整数，但脚底可能落在它「上方」也可能落在
            // 它「下方」——两边的候选都要试，取不碰撞且距离最近的那个。
            //
            // 曾只用 floor：那假设了脚底还在方块顶面之上。实测 gctl 读到
            // 玩家 y=63.9999（脚底陷进 63 号方块顶端 0.0001，靠 collides
            // 的 kEpsilon 内缩才不算重叠）。此时 floor 得 63——那是方块
            // 自身，必然碰撞，吸附被放弃，人就永远停在 63.9999。
            // 而这个值跨在 chunk 边界上，worldloader 的 floor 换算会在
            // chunk 3 / chunk 4 之间反复横跳，每帧重建 26301 条扫描表。
            const float lo = std::floor(body.pos.y);
            const float hi = lo + 1.0f;
            const float loDist = std::fabs(body.pos.y - lo);
            const float hiDist = std::fabs(hi - body.pos.y);
            glm::vec3 cand = body.pos;
            cand.y = lo;
            const bool okLo = !collides(w, cand);
            cand.y = hi;
            const bool okHi = !collides(w, cand);
            if (okLo && okHi) {
                body.pos.y = (loDist <= hiDist) ? lo : hi;
            } else if (okLo) {
                body.pos.y = lo;
            } else if (okHi) {
                body.pos.y = hi;      // 脚底陷进地面：抬到上一层顶面
            }
            if (body.pos.y == 0.0f) body.pos.y = 0.0f;   // 归一化 -0.0
        }
    }
}

} // namespace physics
