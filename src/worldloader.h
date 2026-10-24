// worldloader.h —— 区块流式加载调度（无限平面地形）
//
// 职责边界：
//   本类负责：按玩家位置算出「应该加载哪些 chunk」、与已加载集合 diff、
//             调度 World 创建/删除、通知 Renderer 释放 GPU 资源
//   不负责：  chunk 数据本身（World 的事）
//             GL 资源（Renderer 的事）
//             玩家位置（Player 的事，由调用方传进来）
//
// 加载形状（用户指定）：以玩家所在 chunk 为中心的方形
//   加载：|dx| <= 5 && |dy| <= 5 && |dz| <= 5   → 11×11×11 = 1331 个
//   卸载：|dx| >  6 || |dy| >  6 || |dz| >  6   → 迟滞带 1 格，避免边界抖动
#pragma once

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <vector>

#include "chunk.h"
#include "world.h"

namespace game {

// 加载半径（chunk）。用户指定：前后上下左右各 5 个 → 11×11×11
inline constexpr int kLoadRadius = 5;
// 卸载半径：比加载大 1，形成迟滞带
inline constexpr int kUnloadRadius = kLoadRadius + 1;

// 地表参数（与 main 里的地形配置保持一致，由调用方传入）
struct TerrainConfig {
    int groundY = 0;    // 地表顶面高度（方块占 y-1 那一层）
    int depth = 4;      // 地表下方实心层数
};

// 加载统计
struct LoaderStats {
    long long loadedTotal = 0;     // 累计加载
    long long unloadedTotal = 0;   // 累计卸载
    int currentChunks = 0;         // 当前 chunk 数
    int currentEmpty = 0;          // 其中空 chunk 数
    int lastToLoad = 0;            // 上次计算的待加载数
    int lastToUnload = 0;          // 上次计算的待卸载数
};

// ---------------- WorldLoader ----------------
class WorldLoader {
public:
    // 是否在加载范围内（方形）
    static bool inLoadRange(const world::ChunkPos& p, const world::ChunkPos& center) {
        return std::abs(p.x - center.x) <= kLoadRadius &&
               std::abs(p.y - center.y) <= kLoadRadius &&
               std::abs(p.z - center.z) <= kLoadRadius;
    }

    // 是否超出卸载范围（方形，比加载大一圈）
    static bool outOfUnloadRange(const world::ChunkPos& p, const world::ChunkPos& center) {
        return std::abs(p.x - center.x) > kUnloadRadius ||
               std::abs(p.y - center.y) > kUnloadRadius ||
               std::abs(p.z - center.z) > kUnloadRadius;
    }

    // 玩家位置 -> 所在 chunk
    static world::ChunkPos chunkAt(float x, float y, float z) {
        return world::chunkOf((int)std::floor(x), (int)std::floor(y), (int)std::floor(z));
    }

    // 每帧调用。玩家跨越 chunk 时才真正做 diff。
    //   onUnload：通知外部（通常是 Renderer）释放该 chunk 的 GPU 资源
    //   onLoad  ：通知外部该 chunk 重新加载了（需清除「已卸载」标记）
    void update(const world::ChunkPos& playerChunk, world::World& world,
                const TerrainConfig& cfg,
                const std::function<void(const world::ChunkPos&)>& onUnload = {},
                const std::function<void(const world::ChunkPos&)>& onLoad = {}) {
        // 玩家还在同一个 chunk 内，不需要重新计算
        if (hasCenter_ && playerChunk == center_) return;
        center_ = playerChunk;
        hasCenter_ = true;

        // ---- 1. 卸载超出迟滞带的 ----
        {
            const std::vector<world::ChunkPos> loaded = world.loadedPositions();
            int n = 0;
            for (const auto& p : loaded) {
                if (outOfUnloadRange(p, center_)) {
                    if (world.removeChunk(p)) {
                        ++n;
                        if (onUnload) onUnload(p);
                    }
                }
            }
            stats_.lastToUnload = n;
            stats_.unloadedTotal += n;
        }

        // ---- 2. 加载范围内缺失的 ----
        {
            int n = 0;
            for (int dz = -kLoadRadius; dz <= kLoadRadius; ++dz) {
                for (int dy = -kLoadRadius; dy <= kLoadRadius; ++dy) {
                    for (int dx = -kLoadRadius; dx <= kLoadRadius; ++dx) {
                        const world::ChunkPos p{ center_.x + dx, center_.y + dy,
                                                 center_.z + dz };
                        bool created = false;
                        world.ensureChunk(p, cfg.groundY, cfg.depth, &created);
                        // 无论新建还是「之前被卸载过、现在重新加载」，
                        // 都要通知外部这个 pos 当前是有效的
                        if (onLoad) onLoad(p);
                        if (created) ++n;
                    }
                }
            }
            stats_.lastToLoad = n;
            stats_.loadedTotal += n;
        }

        // ---- 3. 更新统计 ----
        stats_.currentChunks = (int)world.chunkCount();
        stats_.currentEmpty = world.emptyChunkCount();
    }

    // 强制下次 update 重新计算（如初始化或测试用）
    void invalidate() { hasCenter_ = false; }

    const LoaderStats& stats() const { return stats_; }

    // 当前加载中心（供调试）
    world::ChunkPos center() const { return center_; }

    // 理论 chunk 数（不依赖 World，供自检核对）
    static int expectedChunkCount() {
        const int side = kLoadRadius * 2 + 1;
        return side * side * side;
    }

private:
    world::ChunkPos center_{};
    bool hasCenter_ = false;
    LoaderStats stats_{};
};

} // namespace game
