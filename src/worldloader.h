// worldloader.h —— 区块流式加载调度（无限平面地形）
//
// 职责边界：
//   本类负责：按玩家位置算出「应该加载哪些 chunk」、与已加载集合 diff、
//             调度 World 创建/删除、通知 Renderer 释放 GPU 资源
//   不负责：  chunk 数据本身（World 的事）
//             GL 资源（Renderer 的事）
//             玩家位置（Player 的事，由调用方传进来）
//             渲染距离怎么算雾距（RenderConfig 的事）
//             数据从哪来（存储线程的事，见 storage.h）
//
// 加载形状（用户指定）：圆柱形
//   水平：圆形 dx²+dz² <= R²   —— 视距在各方向等距，比方形省约 33%
//   竖直：方形 |dy| <= R       —— 不缩，保证飞到高处也不会看到地形边缘
//
// 迟滞带：卸载半径比加载大 1，避免玩家在 chunk 边界来回走时反复装卸。
//
// 加载流程（异步，与存储线程配合）：
//   1. update() 扫出「该有但没有」的坐标，通过 onRequestLoad 请求数据
//   2. 数据到齐后调用方调 install(p, world)，把数据装进 World
//   3. pending_ 记录「已请求但还没装进来」的坐标，防止重复请求
#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <unordered_set>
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

    // ---- 分段耗时（毫秒，最近一次 update 的值） ----
    // 加这四个字段的原因：实测主循环偶发 chunk=8~9ms 长帧，
    // 但 update 内部有卸载扫描、扫描表重建+排序、预算消费、统计四段，
    // 不拆开就不知道是哪一段贵。四次 steady_clock 调用约 100ns，可忽略。
    double msUnload = 0.0;   // 卸载超出范围的 chunk
    double msScan = 0.0;     // 重建扫描表 + 排序（26k 条）
    double msBudget = 0.0;   // 消费加载预算
    double msStats = 0.0;    // 统计（含 chunkCount）

    // 扫描表被「重建」的次数。真正的重建要遍历 (2R+1)³ 并排序 2 万多条，
    // 现在只在半径变化时发生（跨 chunk 只拨游标，不重建）。
    long long scanBuilds = 0;
    // 游标被拨回 0 的次数（不只是重建）。跨 chunk 走位时它会增长，
    // 但那只是把 scanIndex_ 清零，成本可忽略。
    long long scanRewinds = 0;
    // 最近一次 update 是否因为「中心变化」而重建（否则是列表走完重建）
    bool lastWasCenterChange = false;
    // 重建原因分类：中心变了 / 列表走完 / 首次
    long long scanBuildsCenter = 0;
    long long scanBuildsExhausted = 0;
    long long scanBuildsFirst = 0;
    // update 的总次数与早退次数（用于判断「空闲时每帧都在空转」）
    long long updateCalls = 0;
    long long updateEarlyReturns = 0;
    // 中心变化次数（玩家换 chunk 的次数）。静止时它必须为 0，
    // 若它一直在涨，说明玩家位置在抖，而每次抖动都会触发
    // 「卸载全量扫描 + 重建 26k 扫描表」，那就是周期性卡顿的来源。
    long long centerChanges = 0;
    int lastCenterX = 0, lastCenterY = 0, lastCenterZ = 0;
    // 分轴统计中心变化次数：定位是哪一轴在抖
    long long centerChangesX = 0, centerChangesY = 0, centerChangesZ = 0;
    // 该轴变化时跨过的边界值（记录「刚好在整数边界来回横跳」的现场）
    int lastBoundaryY = 0;
};

// ChunkPos 的哈希（world.h 里已有一份，这里复用）
using ChunkPosSet = std::unordered_set<world::ChunkPos, world::ChunkPosHash>;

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
            scanOffsets_.clear();
            scanIndex_ = 0;
            scanRadius_ = -1;
        }
    }

    const render::RenderConfig& config() const { return cfg_; }

    // 强制下一次 update 重新计算（如初始化或测试用）
    void invalidate() {
        needResync_ = true;
        scanOffsets_.clear();
        scanIndex_ = 0;
        scanRadius_ = -1;
    }

    // 每帧调用（主线程）。
    //   onUnload      ：通知外部（通常是 Renderer）释放该 chunk 的 GPU 资源
    //   onLoad        ：通知外部该 chunk 重新加载了（需清除「已卸载」标记）
    //   onRequestLoad ：请求数据（通常是 storage.requestLoad）。
    //                   为空时退回同步路径（world.ensureChunk 现生成），
    //                   供自检和「没有存储线程」的场景使用。
    void update(const world::ChunkPos& playerChunk, world::World& world,
                const terrain::Config& cfg,
                const std::function<void(const world::ChunkPos&)>& onUnload = {},
                const std::function<void(const world::ChunkPos&)>& onLoad = {},
                const std::function<void(const world::ChunkPos&)>& onRequestLoad = {}) {
        // 玩家没换 chunk、也不需要重新同步、且没有未完成的加载：直接返回。
        //
        // 「未完成」有三个来源：
        //   needResync_                   —— 首次 / 渲染距离变了
        //   scanIndex_ < scanOffsets_.size() —— 扫描列表还没走完（分帧加载中）
        //   !pending_.empty()             —— 请求已发出、数据还没回来
        //
        // 这里不能直接 return 就走，必须先把 stats_ 刷新一遍：
        // 异步路径下 install() 会擦掉 pending_，但 stats_ 只在 update()
        // 里重算。若这次正好「没活儿干」，stats_ 就永远停在旧值，
        // 调用方看到 pendingLoad > 0 会一直以为还在加载而空转。
        // （实测：启动时 26301 块全部装完，pendingLoad 卡在 20 不退。）
        const bool hasWork = needResync_ || !hasCenter_ || playerChunk != center_ ||
                             scanIndex_ < scanOffsets_.size() || !pending_.empty();
        ++stats_.updateCalls;
        if (!hasWork) {
            ++stats_.updateEarlyReturns;
            stats_.pendingLoad = 0;
            // 早退也必须清零：否则上一次的分段耗时会一直挂在那里，
            // 让调用方误以为「这一帧 chunk 又花了 8ms」。
            stats_.msUnload = stats_.msScan = stats_.msBudget = stats_.msStats = 0.0;
            return;
        }

        // 注意：centerChanged 必须在更新 center_ 之前算，否则恒为 false
        const bool centerChanged = !hasCenter_ || playerChunk != center_;
        const bool resyncing = needResync_;   // 渲染距离变了 / 首次
        if (centerChanged && hasCenter_) {
            ++stats_.centerChanges;
            if (playerChunk.x != center_.x) ++stats_.centerChangesX;
            if (playerChunk.y != center_.y) { ++stats_.centerChangesY;
                                              stats_.lastBoundaryY = playerChunk.y; }
            if (playerChunk.z != center_.z) ++stats_.centerChangesZ;
            // 记录抖动：只记「上一次的中心」，能看出是同一格反复横跳
            stats_.lastCenterX = center_.x;
            stats_.lastCenterY = center_.y;
            stats_.lastCenterZ = center_.z;
        }
        center_ = playerChunk;
        hasCenter_ = true;
        needResync_ = false;

        const int R = cfg_.renderDistance;

        auto nowMs = []() {
            return std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now().time_since_epoch()).count();
        };
        double tPrev = nowMs();

        // ---- 1. 卸载超出迟滞带的 ----
        // 中心变了要卸（玩家走远），重新同步也要卸（渲染距离变小了）。
        if (centerChanged || resyncing) {
            const std::vector<world::ChunkPos> loaded = world.loadedPositions();
            int n = 0;
            for (const auto& p : loaded) {
                if (outOfUnloadRange(p, center_, R)) {
                    // 顺序很重要：先在 onUnload 里取快照写存档，
                    // 再 removeChunk 把数据丢掉。反了就存不到东西。
                    if (onUnload) onUnload(p);
                    if (world.removeChunk(p)) ++n;
                    pending_.erase(p);   // 卸载后允许重新请求
                }
            }
            stats_.lastToUnload = n;
            stats_.unloadedTotal += n;
        }
        { const double t = nowMs(); stats_.msUnload = t - tPrev; tPrev = t; }

        // ---- 2. 加载范围内缺失的（受每帧预算限制） ----
        int budget = render::kLoadBudgetPerFrame;
        int n = 0;

        // 扫描表存的是「相对中心的三维偏移」，不是绝对坐标。
        // 排序键是偏移量的距离平方——与中心放在哪里无关，所以整张表
        // 只需建一次：玩家跨 chunk 时把游标拨回 0 即可，不必重建 + 排序。
        //
        // 这曾是「一走动就卡」的根因：旧实现在每次 centerChanged 时
        // 重建 26301 条并 stable_sort，实测单帧 8~9ms（240fps 预算 4.17ms）。
        //
        // 顺序要求（用户指定）：按距离由近到远，R=0 → R=1 → R=2 …
        // 也就是玩家脚下的 chunk 最先出现，然后一圈圈向外扩散。
        //
        // 按三维距离平方 dx²+dy²+dz² 排序。为什么用距离平方而不是
        // 单纯的「层」：竖直方向也是 |dy| ≤ R 的圆柱，
        // 用真实三维距离才能保证「离玩家近的真的先生成」。
        // 距离相同的按 (dy, dz, dx) 定序，保证顺序确定、可复现（便于自检）。
        if (scanRadius_ != R) {
            rebuildScanOffsets(R);
        } else if (centerChanged || resyncing) {
            // 中心变了：旧游标对应旧中心，必须从头再来（但不重建表）。
            scanIndex_ = 0;
            ++stats_.scanRewinds;
            if (centerChanged) ++stats_.scanBuildsCenter;
        } else if (scanIndex_ >= scanOffsets_.size()) {
            ++stats_.scanBuildsExhausted;
            scanIndex_ = 0;
            ++stats_.scanRewinds;
        }

        // 从断点继续消费预算
        { const double t = nowMs(); stats_.msScan = t - tPrev; tPrev = t; }
        while (budget > 0 && scanIndex_ < scanOffsets_.size()) {
            // 偏移 + 当前中心还原成绝对坐标
            const world::ChunkPos p{ center_.x + scanOffsets_[scanIndex_].x,
                                     center_.y + scanOffsets_[scanIndex_].y,
                                     center_.z + scanOffsets_[scanIndex_].z };
            ++scanIndex_;

            // 已经有了：跳过（ensureChunk 幂等，但异步路径下不该重复请求）
            if (world.contains(p)) {
                pending_.erase(p);
                continue;
            }
            // 已请求过、数据还没到：跳过，不重复请求
            if (pending_.count(p)) continue;

            if (onRequestLoad) {
                // 异步路径：请求数据，等存储线程回报
                onRequestLoad(p);
                pending_.insert(p);
                ++n;
                --budget;
            } else {
                // 同步路径（自检 / 无存储线程）：现生成
                bool created = false;
                world.ensureChunk(p, cfg, &created);
                if (onLoad) onLoad(p);
                if (created) { ++n; --budget; }
            }
        }

        { const double t = nowMs(); stats_.msBudget = t - tPrev; tPrev = t; }

        stats_.lastToLoad = n;
        stats_.loadedTotal += n;

        // ---- 3. 更新统计 ----
        stats_.currentChunks = (int)world.chunkCount();
        stats_.currentEmpty = world.emptyChunkCount();
        stats_.pendingLoad = (int)(scanOffsets_.size() - scanIndex_) + (int)pending_.size();
        stats_.msStats = nowMs() - tPrev;
    }

    // 数据到齐后由调用方调：把一块数据装进 World 并解除 pending。
    // 返回 true 表示本次真的装了（false = 已经被别的路径装过了）。
    bool install(const world::ChunkPos& p, const uint8_t* blocks,
                 world::World& world, bool modified = false,
                 bool fromStorage = false) {
        const bool created = world.installChunk(p, blocks, modified, fromStorage);
        pending_.erase(p);
        return created;
    }

    // 某坐标是否还在等数据（供诊断）
    bool isPending(const world::ChunkPos& p) const { return pending_.count(p) != 0; }
    size_t pendingCount() const { return pending_.size(); }

    // 诊断用：当前所有「已请求、数据未到」的坐标
    std::vector<world::ChunkPos> pendingPositions() const {
        return std::vector<world::ChunkPos>(pending_.begin(), pending_.end());
    }

    const LoaderStats& stats() const { return stats_; }

    // 当前加载中心（供调试）
    world::ChunkPos center() const { return center_; }

    // 理论 chunk 数（圆柱，与 update 的判定一致）
    static int expectedChunkCount(int radius) {
        return render::RenderConfig::cylinderChunkCount(radius, 2 * radius + 1);
    }

private:
    // 依据半径 R 建一张「按到中心距离升序」的偏移表。只算一次。
    void rebuildScanOffsets(int R) {
        scanOffsets_.clear();
        scanIndex_ = 0;
        scanRadius_ = R;
        ++stats_.scanBuilds;
        const int side = 2 * R + 1;
        scanOffsets_.reserve((size_t)side * side * side);
        for (int dy = -R; dy <= R; ++dy) {
            for (int dz = -R; dz <= R; ++dz) {
                for (int dx = -R; dx <= R; ++dx) {
                    if (dx * dx + dz * dz > R * R) continue;   // 水平圆形
                    scanOffsets_.push_back({ dx, dy, dz });
                }
            }
        }
        std::stable_sort(scanOffsets_.begin(), scanOffsets_.end(),
                         [](const world::ChunkPos& a, const world::ChunkPos& b) {
                             const int da = a.x * a.x + a.y * a.y + a.z * a.z;
                             const int db = b.x * b.x + b.y * b.y + b.z * b.z;
                             if (da != db) return da < db;
                             // 同距离：按 (dy, dz, dx) 定序，保证可复现
                             if (a.y != b.y) return a.y < b.y;
                             if (a.z != b.z) return a.z < b.z;
                             return a.x < b.x;
                         });
    }

    world::ChunkPos center_{};
    bool hasCenter_ = false;
    bool needResync_ = true;      // 首次需要加载
    render::RenderConfig cfg_{};
    LoaderStats stats_{};

    // 分帧加载用的扫描游标
    //
    // 存的是「相对中心的三维偏移」，不是绝对坐标。
    // 因为排序键就是偏移量的距离平方——与中心放在哪里无关，
    // 所以整张表建一次就能反复用：玩家跨 chunk 只要把游标拨回 0，
    // 不必重建 26301 条再排序（实测那一步 8ms，正是「一走动就卡」的来源）。
    std::vector<world::ChunkPos> scanOffsets_;
    size_t scanIndex_ = 0;
    int scanRadius_ = -1;         // 建表时的半径；变了才需要重建

    // 已请求、数据未到的坐标（防重复请求）
    ChunkPosSet pending_;
};

} // namespace game
