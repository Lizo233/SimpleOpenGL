// drops.h —— 掉落物实体（纯逻辑：重力、碰撞、拾取，不碰 GL）
//
// 掉落物是方块被挖掉后生成的小实体：
//   - 位置 pos 是「底部中心」，AABB 半宽 0.125、高 0.25（比玩家小很多）
//   - 受重力、与方块碰撞、落地停住；视觉上的旋转/浮动由渲染层按 age 算
//   - 玩家靠近（3D 距离 < kPickupRadius）时自动拾取，进物品栏；
//     物品栏满了就留在原地（count 为剩余数量）
//   - 超过 kDropLifetime 秒自动消失，防止长期游玩后实体无限堆积
#pragma once

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "inventory.h"
#include "physics.h"
#include "world.h"

namespace game {

inline constexpr float kDropHalfWidth = 0.125f;
inline constexpr float kDropHeight = 0.25f;
inline constexpr float kPickupRadius = 1.6f;
inline constexpr float kPickupDelay = 0.25f;    // 刚掉出来先别立刻吸走
inline constexpr float kPickupAnimTime = 0.22f; // 被吸进玩家身体的动画时长
inline constexpr float kDropLifetime = 300.0f;  // 5 分钟
inline constexpr int kMaxDrops = 512;

struct Drop {
    glm::vec3 pos{ 0.0f, 0.0f, 0.0f };   // 底部中心
    glm::vec3 vel{ 0.0f, 0.0f, 0.0f };
    uint8_t id = 0;
    uint8_t count = 0;
    float age = 0.0f;
    bool onGround = false;
    // 拾取动画：<0 表示还没被捡；>=0 是进度 0..1，期间飞向玩家并缩小
    float pickupT = -1.0f;
    glm::vec3 pickupFrom{ 0.0f, 0.0f, 0.0f };
};

// 掉落物 AABB 是否与实心方块重叠（与 physics::collides 同一套逐格检查）
inline bool dropCollides(const world::World& w, const glm::vec3& anchor) {
    const float eps = 1.0e-4f;
    const int x0 = (int)std::floor(anchor.x - kDropHalfWidth + eps);
    const int x1 = (int)std::floor(anchor.x + kDropHalfWidth - eps);
    const int y0 = (int)std::floor(anchor.y + eps);
    const int y1 = (int)std::floor(anchor.y + kDropHeight - eps);
    const int z0 = (int)std::floor(anchor.z - kDropHalfWidth + eps);
    const int z1 = (int)std::floor(anchor.z + kDropHalfWidth - eps);
    for (int x = x0; x <= x1; ++x) {
        for (int y = y0; y <= y1; ++y) {
            for (int z = z0; z <= z1; ++z) {
                if (w.blockAt(x, y, z) != world::kBlockAir) return true;
            }
        }
    }
    return false;
}

inline bool moveDropAxis(const world::World& w, Drop& d, int axis, float delta) {
    if (delta == 0.0f) return false;
    const float old = d.pos[axis];
    d.pos[axis] = old + delta;
    if (dropCollides(w, d.pos)) {
        // 向下落地：吸附到方块顶面（与玩家落地同样的处理）
        if (axis == 1 && delta < 0.0f) {
            const float snapped = std::ceil(d.pos.y);
            const float fixed = (snapped == 0.0f) ? 0.0f : snapped;
            d.pos.y = fixed;
            if (!dropCollides(w, d.pos)) return true;
        }
        d.pos[axis] = old;
        return true;
    }
    return false;
}

inline void stepDrop(const world::World& w, Drop& d, float dt) {
    if (dt <= 0.0f) return;
    d.vel.y -= physics::kGravity * dt;
    if (d.vel.y < -physics::kTerminalVy) d.vel.y = -physics::kTerminalVy;

    const glm::vec3 total = d.vel * dt;
    float maxComp = 0.0f;
    for (int a = 0; a < 3; ++a) maxComp = (maxComp > std::fabs(total[a])) ? maxComp : std::fabs(total[a]);
    int steps = 1;
    if (maxComp > physics::kMaxStepDist) {
        steps = (int)std::ceil(maxComp / physics::kMaxStepDist);
        if (steps > 16) steps = 16;
    }
    const glm::vec3 sd = total / (float)steps;
    for (int s = 0; s < steps; ++s) {
        if (moveDropAxis(w, d, 0, sd.x)) d.vel.x = 0.0f;
        if (moveDropAxis(w, d, 2, sd.z)) d.vel.z = 0.0f;
        const bool by = moveDropAxis(w, d, 1, sd.y);
        if (by) {
            if (sd.y < 0.0f) d.onGround = true;
            d.vel.y = 0.0f;
        } else if (sd.y != 0.0f) {
            d.onGround = false;
        }
    }
    if (!d.onGround && d.vel.y <= 0.0f) {
        glm::vec3 probe = d.pos;
        probe.y -= 0.02f;
        if (dropCollides(w, probe)) {
            d.onGround = true;
            d.vel.y = 0.0f;
            const float lo = std::floor(d.pos.y);
            const float hi = lo + 1.0f;
            glm::vec3 c = d.pos;
            c.y = lo;
            const bool okLo = !dropCollides(w, c);
            c.y = hi;
            const bool okHi = !dropCollides(w, c);
            if (okLo && okHi) d.pos.y = (std::fabs(d.pos.y - lo) <= std::fabs(hi - d.pos.y)) ? lo : hi;
            else if (okLo) d.pos.y = lo;
            else if (okHi) d.pos.y = hi;
        }
    }

    // 落地摩擦：没有摩擦的话水平初速度会永远保持，掉落物会一直在地上滑走
    // （实测：一个掉落物 20 秒滑出 14 格）。每帧指数衰减，速度很小时归零。
    if (d.onGround) {
        const float damp = (dt >= 0.25f) ? 0.0f : std::max(0.0f, 1.0f - 12.0f * dt);
        d.vel.x *= damp;
        d.vel.z *= damp;
        if (std::fabs(d.vel.x) < 0.02f) d.vel.x = 0.0f;
        if (std::fabs(d.vel.z) < 0.02f) d.vel.z = 0.0f;
    }
}

// 掉落物系统：持有实体表 + 一个确定性伪随机序列（自检可复现）
class DropSystem {
public:
    std::vector<Drop> drops;

    void clear() { drops.clear(); rng_ = 0x9E3779B9u; }

    // 在方块中心生成掉落物，带一点随机初速度（向上弹起 + 水平散开）
    void spawn(int bx, int by, int bz, uint8_t id, uint8_t count = 1) {
        if (id == 0 || count == 0) return;
        if ((int)drops.size() >= kMaxDrops) drops.erase(drops.begin());
        Drop d;
        d.pos = glm::vec3((float)bx + 0.5f, (float)by + 0.5f, (float)bz + 0.5f);
        d.vel.x = (rand01() - 0.5f) * 2.0f;
        d.vel.z = (rand01() - 0.5f) * 2.0f;
        d.vel.y = 3.0f;
        d.id = id;
        d.count = count;
        d.age = 0.0f;
        d.onGround = false;
        drops.push_back(d);
    }

    // 推进一帧：物理 + 拾取 + 过期清理。返回本帧拾取进物品栏的总数量。
    int update(const world::World& w, const glm::vec3& playerPos, float dt, Inventory& inv) {
        if (dt <= 0.0f) return 0;
        int picked = 0;
        for (size_t i = 0; i < drops.size();) {
            Drop& d = drops[i];
            d.age += dt;

            // ---- 拾取动画：飞向玩家中心并缩小，走完才移除 ----
            // 物品在触发那一刻已经进物品栏（下面 inv.add），这里只是视觉上
            // 「吸进去」的补间：pos = lerp(from, target, t²)，加速靠近。
            if (d.pickupT >= 0.0f) {
                d.pickupT += dt / kPickupAnimTime;
                if (d.pickupT >= 1.0f) {
                    drops.erase(drops.begin() + (long long)i);
                    continue;
                }
                const float t = d.pickupT;
                const float e = t * t;
                const glm::vec3 target = playerPos + glm::vec3(0.0f, 0.9f, 0.0f);
                d.pos = d.pickupFrom + (target - d.pickupFrom) * e;
                ++i;
                continue;
            }

            stepDrop(w, d, dt);

            bool remove = false;
            if (d.age > kDropLifetime) {
                remove = true;
            } else if (d.age >= kPickupDelay) {
                // 用「底部中心到玩家底部中心」的距离；玩家高 1.8，加个垂直容差
                const glm::vec3 pcenter = playerPos + glm::vec3(0.0f, 0.9f, 0.0f);
                const glm::vec3 dcenter = d.pos + glm::vec3(0.0f, kDropHeight * 0.5f, 0.0f);
                const glm::vec3 diff = dcenter - pcenter;
                if (glm::dot(diff, diff) <= kPickupRadius * kPickupRadius) {
                    const int left = inv.add(d.id, d.count);
                    picked += (int)d.count - left;
                    if (left == 0) {
                        // 全部进包：启动拾取动画，不立刻删除
                        d.pickupT = 0.0f;
                        d.pickupFrom = d.pos;
                        ++i;
                        continue;
                    } else {
                        d.count = (uint8_t)left;
                    }
                }
            }

            if (remove) {
                drops.erase(drops.begin() + (long long)i);
            } else {
                ++i;
            }
        }
        return picked;
    }

private:
    uint32_t rng_ = 0x9E3779B9u;
    float rand01() {
        rng_ = rng_ * 1664525u + 1013904223u;
        return (float)((rng_ >> 8) & 0xFFFFFFu) / (float)0x1000000u;
    }
};

} // namespace game
