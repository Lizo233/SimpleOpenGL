// worldloader.h —— 区块流式加载调度（无限平面地形）
//
// 职责边界：
//   本类负责：按玩家位置算出「应该加载哪些 chunk」、与已加载集合 diff、
//             调度 World 创建/删除、通知 Renderer 释放 GPU 资源
//   不负责：  chunk 数据本身（World 的事）
//             GL 资源（Renderer 的事）
//             玩家位置（Player 的事，由调用方传进来）
//             渲染距离怎么算雾距（RenderConfig 的事）
//
// 加载形状（用户指定）：圆柱形
//   水平：圆形 dx²+dz² <= R²   —— 视距在各方向等距，比方形省约 33%
//   竖直：方形 |dy| <= R       —— 不缩，保证飞到高处也不会看到地形边缘
//
// 迟滞带：卸载半径比加载大 1，避免玩家在 chunk 边界来回走时反复装卸。
//
// 每帧加载预算：改渲染距离时会需要一次性新建大量 chunk，
// 分帧完成避免主线程冻结。正常行走一次只需十几个，一帧内就够。
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <vector>

#include "chunk.h"
#include "renderconfig.h"
#include "world.h"

namespace game {

// 地表参数由 terrain::Config 定义（terrain.h），这里不再重复定义。
// 加载器只负责「哪些 chunk 该存在」，地形长什么样是 terrain 的事。

// 加载统计
struct LoaderStats {
    long long loadedTotal = 0;     // 累计加载
    long long unloadedTotal = 0;   // 累计卸载
    int currentChunks = 0;         // 当前 chunk 数
    int currentEmpty = 0;          // 其中空 chunk 数
    int lastToLoad = 0;            // 上次实际新建数
    int lastToUnload = 0;          // 上次实际卸载数
    int pendingLoad = 0;           // 仍待加载（限流分帧时 > 0）
};

// ---------------- WorldLoader ----------------
class WorldLoader {
public:
    // 圆柱形判定：水平圆形 + 竖直方形
    static bool inLoadRange(const world::ChunkPos& p, const world::ChunkPos& center,
                            int radius) {
        const int dx = p.x - center.x;
        const int dz = p.z - center.z;
        return dx * dx + dz * dz <= radius * radius &&
               std::abs(p.y - center.y) <= radius;
    }

    // 是否超出卸载范围（半径 +1 的圆柱，形成迟滞带）
    static bool outOfUnloadRange(const world::ChunkPos& p,
                                 const world::ChunkPos& center, int radius) {
        const int dx = p.x - center.x;
        const int dz = p.z - center.z;
        const int r = radius + 1;
        return (dx * dx + dz * dz > r * r) || (std::abs(p.y - center.y) > r);
    }

    // 玩家位置 -> 所在 chunk
    static world::ChunkPos chunkAt(float x, float y, float z) {
        return world::chunkOf((int)std::floor(x), (int)std::floor(y), (int)std::floor(z));
    }

    // 设置渲染配置。若半径变了，标记需要重新 diff（下一帧生效），
    // 并丢弃扫描游标（旧的扫描列表是按旧半径生成的，不能继续用）。
    void setConfig(const render::RenderConfig& cfg) {
        const bool radiusChanged = (cfg.renderDistance != cfg_.renderDistance);
        cfg_ = cfg;
        if (radiusChanged) {
            needResync_ = true;
            scanList_.clear();
            scanIndex_ = 0;
        }
    }

    const render::RenderConfig& config() const { return cfg_; }

    // 强制下一次 update 重新计算（如初始化或测试用）
    void invalidate() {
        needResync_ = true;
        scanList_.clear();
        scanIndex_ = 0;
    }

    // 每帧调用。
    //   onUnload：通知外部（通常是 Renderer）释放该 chunk 的 GPU 资源
    //   onLoad  ：通知外部该 chunk 重新加载了（需清除「已卸载」标记）
    void update(const world::ChunkPos& playerChunk, world::World& world,
                const terrain::Config& cfg,
                const std::function<void(const world::ChunkPos&)>& onUnload = {},
                const std::function<void(const world::ChunkPos&)>& onLoad = {}) {
        // 玩家没换 chunk、也不需要重新同步、且没有未完成的加载：直接返回。
        // 注意 pendingLoad 必须一起判：分帧加载时 center 不变，
        // 若这里提前返回，扫描游标就永远停在半路，chunk 数会卡住。
        const bool pending = scanIndex_ < scanList_.size();
        if (!needResync_ && hasCenter_ && playerChunk == center_ && !pending) return;

        // 注意：centerChanged 必须在更新 center_ 之前算，否则恒为 false
        const bool centerChanged = !hasCenter_ || playerChunk != center_;
        const bool resyncing = needResync_;   // 渲染距离变了 / 首次
        center_ = playerChunk;
        hasCenter_ = true;
        needResync_ = false;

        const int R = cfg_.renderDistance;

        // ---- 1. 卸载超出迟滞带的 ----
        // 中心变了要卸（玩家走远），重新同步也要卸（渲染距离变小了）。
        if (centerChanged || resyncing) {
            const std::vector<world::ChunkPos> loaded = world.loadedPositions();
            int n = 0;
            for (const auto& p : loaded) {
                if (outOfUnloadRange(p, center_, R)) {
                    if (world.removeChunk(p)) {
                        ++n;
                        if (onUnload) onUnload(p);
                    }
                }
            }
            stats_.lastToUnload = n;
            stats_.unloadedTotal += n;
        }

        // ---- 2. 加载范围内缺失的（受每帧预算限制） ----
        int budget = render::kLoadBudgetPerFrame;
        int n = 0;

        // 先把扫描列表准备好：为空或已走完时，按当前中心重建一份。
        // 必须在消费预算「之前」重建，否则第一帧会扫空列表、白等一帧。
        //
        // 顺序要求（用户指定）：按距离由近到远生成，R=0 → R=1 → R=2 …
        // 也就是玩家脚下的 chunk 最先出现，然后一圈圈向外扩散。
        //
        // 原来的写法是 dy/dz/dx 三层循环，顺序是「先竖直到顶、再逐层」，
        // 加上同层从角落 (-R,-R) 开始，看起来像随机顺序。
        //
        // 现在按三维距离平方 dx²+dy²+dz² 排序。为什么用距离平方而不是
        // 单纯的「层」：竖直方向也是 |dy| ≤ R 的圆柱，
        // 用真实三维距离才能保证「离玩家近的真的先生成」。
        // 距离相同的用坐标做次级排序，保证顺序确定、可复现（便于自检）。
        if (scanIndex_ >= scanList_.size()) {
            scanList_.clear();
            scanIndex_ = 0;
            const int side = 2 * R + 1;
            scanList_.reserve((size_t)side * side * side);
            for (int dy = -R; dy <= R; ++dy) {
                for (int dz = -R; dz <= R; ++dz) {
                    for (int dx = -R; dx <= R; ++dx) {
                        if (dx * dx + dz * dz > R * R) continue;   // 水平圆形
                        scanList_.push_back({ center_.x + dx,
                                              center_.y + dy,
                                              center_.z + dz });
                    }
                }
            }

            // 按到玩家的三维距离平方升序排列。
            // 中心按值捕获：排序期间 center_ 不该被改动，按值更安全，
            // 也避免 lambda 里读成员造成意外依赖。
            const world::ChunkPos c = center_;
            std::stable_sort(scanList_.begin(), scanList_.end(),
                             [c](const world::ChunkPos& a, const world::ChunkPos& b) {
                                 const int ax = a.x - c.x;
                                 const int ay = a.y - c.y;
                                 const int az = a.z - c.z;
                                 const int bx = b.x - c.x;
                                 const int by = b.y - c.y;
                                 const int bz = b.z - c.z;
                                 const int da = ax * ax + ay * ay + az * az;
                                 const int db = bx * bx + by * by + bz * bz;
                                 if (da != db) return da < db;
                                 // 同距离：按 (dy, dz, dx) 定序，保证可复现
                                 if (ay != by) return ay < by;
                                 if (az != bz) return az < bz;
                                 return ax < bx;
                             });
        }

        // 从断点继续消费预算（ensureChunk 幂等，重复访问已存在的 chunk 不会重建）
        while (budget > 0 && scanIndex_ < scanList_.size()) {
            const world::ChunkPos p = scanList_[scanIndex_++];
            bool created = false;
            world.ensureChunk(p, cfg, &created);
            if (onLoad) onLoad(p);
            if (created) { ++n; --budget; }
        }

        stats_.lastToLoad = n;
        stats_.loadedTotal += n;

        // ---- 3. 更新统计 ----
        stats_.currentChunks = (int)world.chunkCount();
        stats_.currentEmpty = world.emptyChunkCount();
        stats_.pendingLoad = (int)(scanList_.size() - scanIndex_);
    }

    const LoaderStats& stats() const { return stats_; }

    // 当前加载中心（供调试）
    world::ChunkPos center() const { return center_; }

    // 理论 chunk 数（圆柱，与 update 的判定一致）
    static int expectedChunkCount(int radius) {
        return render::RenderConfig::cylinderChunkCount(radius, 2 * radius + 1);
    }

private:
    world::ChunkPos center_{};
    bool hasCenter_ = false;
    bool needResync_ = true;      // 首次需要加载
    render::RenderConfig cfg_{};
    LoaderStats stats_{};

    // 分帧加载用的扫描游标
    std::vector<world::ChunkPos> scanList_;
    size_t scanIndex_ = 0;
};

} // namespace game
