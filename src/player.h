// player.h —— 玩家角色：状态、移动、拾取、挖掘/放置
//
// 职责边界（按「谁请求，逻辑就放在谁那里」划分）：
//   本类负责：玩家的位置/朝向/运动状态、移动速度、飞行开关、
//             视线射线拾取、挖方块、放方块
//   不负责：  OpenGL 任何调用（Graphics 的事）
//             chunk 数据存储（Chunk/World 的事）
//             JSON 协议拼装（CommandHandler 的事）
//
// 依赖方向是单向的：player 依赖 world/physics/raycast，
// 而 world/physics/raycast 完全不认识 Player。
#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <cmath>

#include "physics.h"
#include "raycast.h"
#include "tools.h"
#include "viewparams.h"
#include "world.h"

namespace game {

// 拾取距离上限（格）。MC 创造模式 5 格，生存 4.5 格，这里取 5。
inline constexpr float kReachDistance = 5.0f;

// 视角灵敏度（度/像素）
inline constexpr float kLookSensitivity = 0.12f;

// 俯仰限制，避免万向死锁。
// 注意必须是 89.0：重构时曾误写成 89.99，属于行为变更不是笔误——
// renderer 原实现夹紧到 89.0，改回才符合「重构行为保持」。
inline constexpr float kPitchLimit = 89.0f;

// 硬度达到这个值的方块视为「不可挖」（基岩等），徒手永远挖不掉。
inline constexpr float kUnbreakableHardness = 1e8f;

// 生命值。1 HP = 半颗心，20 HP = 10 颗心（与 Minecraft 一致）。
inline constexpr float kMaxHealth = 20.0f;
// 自然回血：非满血且存活时，每 5 秒恢复 1 点生命值
inline constexpr float kRegenInterval = 5.0f;
inline constexpr float kRegenAmount = 1.0f;
// 坠落伤害：下落超过 3 格才开始掉血，每多 1 格掉 1 HP。
inline constexpr float kFallDamageThreshold = 3.0f;

// 玩家输入。刻意独立定义、不复用 input::State，
// 这样本头不依赖输入采集层（input.h），依赖保持单向。
struct PlayerInput {
    float forward = 0.0f;    // -1..1
    float right = 0.0f;      // -1..1
    float up = 0.0f;         // -1..1，仅飞行模式使用
    float lookDx = 0.0f;     // 鼠标像素增量
    float lookDy = 0.0f;
    bool  jump = false;      // 跳跃请求（按下沿，调用方负责只置一帧）
    bool  fast = false;      // 加速
};

// 挖/放的结果码
enum class ActResult {
    Ok = 0,
    NoTarget,          // 射线没打到东西
    Occupied,          // 放置目标格已被占
    WouldTrapPlayer,   // 放置会把自己卡住
    NoSuchChunk,       // 目标 chunk 不存在（挖时）
    Unbreakable,       // 方块硬度为「不可挖」（如基岩）
};

inline const char* actResultName(ActResult r) {
    switch (r) {
        case ActResult::Ok:              return "ok";
        case ActResult::NoTarget:        return "no_target";
        case ActResult::Occupied:        return "occupied";
        case ActResult::WouldTrapPlayer: return "would_trap_player";
        case ActResult::NoSuchChunk:     return "chunk_not_found";
        case ActResult::Unbreakable:     return "unbreakable";
    }
    return "unknown";
}

// 一次挖掘/放置的完整结果，供上层转成协议
struct ActOutcome {
    ActResult result = ActResult::NoTarget;
    int bx = 0, by = 0, bz = 0;        // 目标方块坐标
    uint8_t oldBlock = 0;
    uint8_t newBlock = 0;
    float distance = 0.0f;
    bool createdChunk = false;         // 是否因这次操作新建了 chunk
};

// 渲染层需要的只读视图参数。
// 契约定义在 viewparams.h（Player 与 Renderer 的共同底层），此处不再重复定义。
using ViewParams = view::Params;

// ---------------- Player ----------------
class Player {
public:
    Player() = default;

    // 初始位置：脚底落在地面顶面
    void spawn(float x, float y, float z) {
        pos_ = glm::vec3(x, y, z);
        vel_ = glm::vec3(0.0f);
        onGround_ = false;
        fallDist_ = 0.0f;
    }

    // ---------------- 每帧推进 ----------------
    // 视角更新与物理推进都在这里；渲染器不再参与任何物理。
    void update(const PlayerInput& in, float dt, world::World& world) {
        updateLook(in.lookDx, in.lookDy);

        if (dt <= 0.0f) return;
        // dt 夹紧由调用方负责（main 里已有），这里再兜一层防止异常大位移
        const float step = (dt > 0.1f) ? 0.1f : dt;

        // 自然回血计时：与物理同帧推进，扣血/满血/死亡时清零。
        updateRegen(step);

        // 水平期望速度：只受 yaw 影响，与俯仰无关（贴地行走手感）
        const float yawRad = glm::radians(yaw_);
        const glm::vec3 fwd(std::sin(yawRad), 0.0f, -std::cos(yawRad));
        const glm::vec3 right(std::cos(yawRad), 0.0f, std::sin(yawRad));

        float speed = moveSpeed_ * speedScale_;
        if (in.fast) speed *= 3.0f;

        // ---- 飞行模式：无碰撞、无重力 ----
        // 轴分离：WASD 只走水平（按 yaw，不受俯仰影响），
        //         Space/Shift 只走竖直。两者互不干扰。
        // 这样飞行和行走的水平手感完全一致，抬头低头不会改变前进方向。
        if (flyMode_) {
            glm::vec3 move(0.0f);
            move += fwd * in.forward * speed;
            move += right * in.right * speed;
            move.y += in.up * speed;          // Space/Shift 的竖直分量

            pos_ += move * step;
            vel_ = glm::vec3(0.0f);
            onGround_ = false;
            fallDist_ = 0.0f;
            return;
        }

        glm::vec3 hv;
        hv.x = (fwd.x * in.forward + right.x * in.right) * speed;
        hv.z = (fwd.z * in.forward + right.z * in.right) * speed;
        hv.y = 0.0f;

        physics::Body body;
        body.pos = pos_;
        body.vel = vel_;
        body.onGround = onGround_;

        const bool wasOnGround = onGround_;
        const float prevY = pos_.y;
        physics::step(world, body, hv, in.jump, step,
                      /*gravityEnabled=*/true,
                      /*flyVertical=*/0.0f);

        pos_ = body.pos;
        vel_ = body.vel;
        onGround_ = body.onGround;

        // ---- 坠落距离与落地伤害 ----
        // 只在「空中且向下」时累积位移；落地那一帧把本帧的下落量也算上。
        const float drop = prevY - pos_.y;   // 正数 = 向下
        if (onGround_) {
            if (!wasOnGround && drop > 0.0f) fallDist_ += drop;
            if (!wasOnGround) {
                if (fallDist_ > kFallDamageThreshold) {
                    const float dmg = std::floor(fallDist_ - kFallDamageThreshold);
                    if (dmg > 0.0f) {
                        damage(dmg);
                        lastFallDamage_ = dmg;
                    }
                }
                fallDist_ = 0.0f;
            }
        } else if (vel_.y < 0.0f && drop > 0.0f) {
            fallDist_ += drop;
        }
    }

    // ---- 速度倍率（- / = / 0 键）----
    void speedScaleUp()   { speedScale_ *= 2.0f; clampSpeedScale(); }
    void speedScaleDown() { speedScale_ *= 0.5f; clampSpeedScale(); }
    void speedScaleReset() { speedScale_ = 1.0f; }
    float speedScale() const { return speedScale_; }
    // 当前实际水平速度（格/秒），供读数
    float effectiveSpeed() const { return moveSpeed_ * speedScale_; }

    // ---------------- 动作 ----------------
    void toggleFly() { setFlyMode(!flyMode_); }

    void setFlyMode(bool on) {
        flyMode_ = on;
        // 切换时无论开关都清竖直速度。
        // 只清「开启」的话，从飞行关到重力时会带着飞行给的竖直速度
        // （飞行中 vel.y 恒为 ±8），表现为先继续上升一段再下落。
        vel_.y = 0.0f;
        fallDist_ = 0.0f;
    }

    void teleport(float x, float y, float z) {
        pos_ = glm::vec3(x, y, z);
        vel_ = glm::vec3(0.0f);
        onGround_ = false;
        fallDist_ = 0.0f;
    }

    // 分项设置位姿（控制通道用）。传送到新位置时清竖直速度，
    // 否则会带着旧的下落速度继续掉。
    void setPose(bool hasX, float x, bool hasY, float y, bool hasZ, float z) {
        if (hasX) pos_.x = x;
        if (hasY) pos_.y = y;
        if (hasZ) pos_.z = z;
        if (hasX || hasY || hasZ) {
            vel_ = glm::vec3(0.0f);
            onGround_ = false;
            fallDist_ = 0.0f;
        }
    }

    void setLook(bool hasYaw, float yaw, bool hasPitch, float pitch,
                 bool hasRoll, float roll) {
        if (hasYaw)   yaw_ = yaw;
        if (hasPitch) {
            pitch_ = pitch;
            if (pitch_ > kPitchLimit)  pitch_ = kPitchLimit;
            if (pitch_ < -kPitchLimit) pitch_ = -kPitchLimit;
        }
        if (hasRoll)  roll_ = roll;
        while (yaw_ > 180.0f)  yaw_ -= 360.0f;
        while (yaw_ < -180.0f) yaw_ += 360.0f;
    }

    // ---------------- 查询（只读） ----------------
    glm::vec3 pos() const { return pos_; }                                  // 脚底
    glm::vec3 eyePos() const { return pos_ + glm::vec3(0.0f, physics::kEyeHeight, 0.0f); }
    glm::vec3 forward() const { return world::forwardFromAngles(yaw_, pitch_); }

    float yaw() const { return yaw_; }
    float pitch() const { return pitch_; }
    float roll() const { return roll_; }
    float vy() const { return vel_.y; }
    bool onGround() const { return onGround_; }
    bool flyMode() const { return flyMode_; }
    float health() const { return health_; }
    float maxHealth() const { return kMaxHealth; }
    bool dead() const { return health_ <= 0.0f; }
    float fallDistance() const { return fallDist_; }

    // 落地伤害在 update 里已经扣过血；这里把「这一帧刚造成的伤害」取走，
    // 供上层写日志 / 放音效（取走即清零）。
    float takeFallDamage() {
        const float d = lastFallDamage_;
        lastFallDamage_ = 0.0f;
        return d;
    }

    void setHealth(float h) {
        if (h < 0.0f) h = 0.0f;
        if (h > kMaxHealth) h = kMaxHealth;
        health_ = h;
        regenTimer_ = 0.0f;
    }
    void damage(float amount) {
        if (amount <= 0.0f) return;
        health_ -= amount;
        if (health_ < 0.0f) health_ = 0.0f;
        regenTimer_ = 0.0f;
    }
    void heal(float amount) {
        if (amount <= 0.0f) return;
        health_ += amount;
        if (health_ > kMaxHealth) health_ = kMaxHealth;
    }
    void resetHealth() { health_ = kMaxHealth; fallDist_ = 0.0f; lastFallDamage_ = 0.0f; regenTimer_ = 0.0f; }
    float moveSpeed() const { return moveSpeed_; }
    void setMoveSpeed(float s) { if (s > 0.0f) moveSpeed_ = s; }

    // 给 Graphics 的只读快照
    ViewParams view() const {
        ViewParams v;
        v.eye = eyePos();
        v.yaw = yaw_;
        v.pitch = pitch_;
        v.roll = roll_;
        return v;
    }

    // ---------------- 交互：拾取 / 挖 / 放 ----------------
    // 射线从眼睛出发，沿视线方向，最多 kReachDistance
    world::RayHit pick(const world::World& world) const {
        return world::raycastVoxel(world, eyePos(), forward(), kReachDistance);
    }

    // 挖掉准星指向的方块。
    // 飞行模式无视硬度、瞬间挖掉（包括基岩）；普通模式按方块硬度累积时间，
    // 由 updateMining() 推进进度，满了才真正调用这里删方块。
    ActOutcome dig(world::World& world) {
        ActOutcome out;
        const world::RayHit hit = pick(world);
        if (!hit.hit) { out.result = ActResult::NoTarget; return out; }

        out.bx = hit.bx; out.by = hit.by; out.bz = hit.bz;
        out.distance = hit.distance;

        auto chunk = world.find(world::chunkOf(hit.bx, hit.by, hit.bz));
        if (!chunk) { out.result = ActResult::NoSuchChunk; return out; }

        int lx, ly, lz;
        world::localOf(hit.bx, hit.by, hit.bz, lx, ly, lz);
        out.oldBlock = chunk->get(lx, ly, lz);
        out.newBlock = world::kBlockAir;

        // 不可挖的方块（基岩）普通模式挖不动；飞行模式无视硬度，连基岩也能瞬间挖掉
        if (!flyMode_ && world::blockDef(out.oldBlock).hardness >= kUnbreakableHardness) {
            out.result = ActResult::Unbreakable;
            return out;
        }

        world.setBlockAt(hit.bx, hit.by, hit.bz, world::kBlockAir);
        out.result = ActResult::Ok;
        return out;
    }

    // 徒手按住左键挖掘的进度推进。返回 true 表示这一刻挖掉了方块，
    // 结果写在 out 里（调用方据此播音效/写存档/更新状态）。
    // 飞行模式瞬间挖：按下沿（press 标志）就立刻挖掉，不累积进度。
    bool updateMining(world::World& world, bool held, bool press, float dt,
                      ActOutcome& out, uint8_t toolItemId = 0) {
        // 松开、没指到方块、或目标变了 -> 进度清零
        if (!held || dt <= 0.0f) {
            if (!held) { miningProgress_ = 0.0f; miningTarget_ = -1; }
            return false;
        }
        const world::RayHit hit = pick(world);
        if (!hit.hit) { miningProgress_ = 0.0f; miningTarget_ = -1; return false; }

        const auto key = [](int x, int y, int z) {
            // 掩掉符号位：负数哈希会被当成「无目标」(-1) 而每帧清零进度。
            const unsigned long long h =
                (unsigned long long)(unsigned int)x * 73856093ULL ^
                (unsigned long long)(unsigned int)y * 19349663ULL ^
                (unsigned long long)(unsigned int)z * 83492791ULL;
            return (long long)(h & 0x7FFFFFFFFFFFFFFFULL);
        };
        const long long k = key(hit.bx, hit.by, hit.bz);
        if (k != miningTarget_) { miningTarget_ = k; miningProgress_ = 0.0f; }

        if (flyMode_) {
            // 飞行模式：按下沿瞬间挖掉
            if (!press) return false;
            out = dig(world);
            miningProgress_ = 0.0f;
            return out.result == ActResult::Ok;
        }

        const float hard = world::blockDef(hit.block).hardness;
        if (hard <= 0.0f) {
            // 空气/零硬度：瞬间
            out = dig(world);
            miningProgress_ = 0.0f;
            return out.result == ActResult::Ok;
        }
        if (hard >= kUnbreakableHardness) {
            miningProgress_ = 0.0f;
            return false;
        }

        // 正确工具（镐对石头类方块）按等级加速；徒手/错误工具 1x。
        miningProgress_ += dt * miningSpeedFor(toolItemId, hit.block);
        if (miningProgress_ >= hard) {
            out = dig(world);
            miningProgress_ = 0.0f;
            miningTarget_ = -1;
            return out.result == ActResult::Ok;
        }
        return false;
    }

    // 当前挖掘进度 0..1（HUD 用）。无目标时为 0。
    float miningProgress01(const world::World& world) const {
        if (miningTarget_ < 0) return 0.0f;
        const world::RayHit hit = pick(world);
        if (!hit.hit) return 0.0f;
        const float hard = world::blockDef(hit.block).hardness;
        if (hard <= 0.0f) return 0.0f;
        if (hard >= kUnbreakableHardness) return 0.0f;
        float p = miningProgress_ / hard;
        if (p < 0.0f) p = 0.0f;
        if (p > 1.0f) p = 1.0f;
        return p;
    }

    // 在命中面的外侧放一个方块
    ActOutcome place(world::World& world, uint8_t blockId) {
        ActOutcome out;
        const world::RayHit hit = pick(world);
        if (!hit.hit) { out.result = ActResult::NoTarget; return out; }

        // 放置位置 = 命中方块 + 面法线
        const int px = hit.bx + hit.nx;
        const int py = hit.by + hit.ny;
        const int pz = hit.bz + hit.nz;

        out.bx = px; out.by = py; out.bz = pz;
        out.distance = hit.distance;
        out.newBlock = blockId;

        if (world.blockAt(px, py, pz) != world::kBlockAir) {
            out.result = ActResult::Occupied;
            return out;
        }

        // 不能把方块放到自己身上：否则会把自己卡进方块里。
        //
        // 飞行模式例外：飞行没有碰撞、不受重力，玩家可以直接穿过方块，
        // 「卡住」这件事在飞行时不存在。反过来，飞行时想在自己脚下垫方块、
        // 或者在身边搭结构，正是最常见的用法——这条检查会把它挡掉。
        //
        // 注意退出飞行时要处理「人在方块里」：见 setFlyMode。
        if (!flyMode_ &&
            physics::blockOverlapsBody((float)px, (float)py, (float)pz, pos_)) {
            out.result = ActResult::WouldTrapPlayer;
            return out;
        }

        out.oldBlock = world::kBlockAir;
        out.createdChunk = (world.find(world::chunkOf(px, py, pz)) == nullptr);
        world.setBlockAt(px, py, pz, blockId);
        out.result = ActResult::Ok;
        return out;
    }

    // 鼠标灵敏度（度/像素）。默认取常量 kLookSensitivity，
    // 菜单里可以改；改成成员是为了运行时生效，不再需要重编译。
    float lookSens_ = kLookSensitivity;

public:
    void setLookSensitivity(float v) {
        // 下界 0.01：再低会变成「甩半天不动」，上界 1.0 已接近一像素一度
        if (v < 0.01f) v = 0.01f;
        if (v > 1.00f) v = 1.00f;
        lookSens_ = v;
    }
    float lookSensitivity() const { return lookSens_; }

private:
    // 自然回血：存活且未满血时累计 dt，每满 5 秒恢复 1 点。
    // 满血 / 死亡 / 刚受伤时计时清零（伤害后要重新等 5 秒）。
    void updateRegen(float dt) {
        if (dead() || health_ >= kMaxHealth) {
            regenTimer_ = 0.0f;
            return;
        }
        regenTimer_ += dt;
        while (regenTimer_ >= kRegenInterval) {
            regenTimer_ -= kRegenInterval;
            heal(kRegenAmount);
            if (health_ >= kMaxHealth) {
                regenTimer_ = 0.0f;
                break;
            }
        }
    }

    // 视角更新：鼠标增量 -> yaw/pitch，含夹紧与归一
    void updateLook(float lookDx, float lookDy) {
        yaw_ += lookDx * lookSens_;
        pitch_ -= lookDy * lookSens_;

        if (pitch_ > kPitchLimit)  pitch_ = kPitchLimit;
        if (pitch_ < -kPitchLimit) pitch_ = -kPitchLimit;

        while (yaw_ > 180.0f)  yaw_ -= 360.0f;
        while (yaw_ < -180.0f) yaw_ += 360.0f;
    }

    glm::vec3 pos_{ 0.0f, 0.0f, 0.0f };   // 脚底中心
    glm::vec3 vel_{ 0.0f, 0.0f, 0.0f };
    float yaw_ = 0.0f;    float pitch_ = 0.0f;
    float roll_ = 0.0f;
    bool onGround_ = false;
    bool flyMode_ = false;
    float health_ = kMaxHealth;
    float regenTimer_ = 0.0f;   // 自然回血累计时间（秒）
    float fallDist_ = 0.0f;
    float lastFallDamage_ = 0.0f;
    // 挖掘进度（普通模式按住左键累积）。miningTarget_ 是当前目标方块的哈希，
    // -1 表示没有目标；进度随目标变化清零。
    float miningProgress_ = 0.0f;
    long long miningTarget_ = -1;
    float moveSpeed_ = 3.0f;              // 基础移动速度（格/秒）
    float speedScale_ = 1.0f;             // 倍率（- / = / 0 键调节）

    // 倍率钳制：防止连按 = 后速度大到穿模或 float 溢出
    void clampSpeedScale() {
        if (speedScale_ < kMinSpeedScale) speedScale_ = kMinSpeedScale;
        if (speedScale_ > kMaxSpeedScale) speedScale_ = kMaxSpeedScale;
    }

public:
    static constexpr float kMinSpeedScale = 0.125f;   // 连续按 3 次减半
    static constexpr float kMaxSpeedScale = 32.0f;    // 连续按 5 次加倍
};

} // namespace game
