// world.h —— Chunk 容器、地形生成、脏标记调度
//
// 线程模型：
//   主线程  ── 创建 chunk、标脏、setBlock
//   工作线程 ── 取脏 chunk、拷贝数据、算顶点（不碰 GL）、投递上传任务
//   渲染线程 ── 从上传队列取出顶点，上传 VBO（见 renderer.h）
//
// 关键约束：
//   1. 工作线程算顶点前先加锁拷贝 4096 字节，算的时候不持锁。
//   2. 算完比对 version，若期间内容又变了就丢弃，避免旧数据覆盖新数据。
//   3. 所有对 chunks_ 容器的访问都加 mutex；chunk 对象本身用 shared_ptr，
//      保证工作线程持有期间不会被主线程销毁。
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "chunk.h"
#include "chunkgen.h"
#include "chunkmesh.h"
#include "terrain.h"

namespace world {

// ChunkPos 的哈希，用于 unordered_map
struct ChunkPosHash {
    size_t operator()(const ChunkPos& p) const {
        // 三个 32 位整数混合
        uint64_t h = (uint64_t)(uint32_t)p.x * 73856093ULL;
        h ^= (uint64_t)(uint32_t)p.y * 19349663ULL;
        h ^= (uint64_t)(uint32_t)p.z * 83492791ULL;
        h ^= h >> 33;
        return (size_t)h;
    }
};

// 网格重建结果：交给渲染线程上传
struct MeshResult {
    ChunkPos pos;
    uint32_t version = 0;
    std::vector<float> vertices;
    // 玩家刚挖/放过方块的 chunk。这类结果必须插队：
    // 跨 chunk 边界放方块时，新进入视距的几十个 chunk 会把这次编辑
    // 挤到队列尾部，而上传预算只有 2 个/帧——实测要等 Vertices
    // 计数稳定（几千个新 chunk 全部传完）方块才出现。
    bool playerEdited = false;
};

// ---------------- World ----------------
class World {
public:
    World() = default;
    ~World() { shutdown(); }

    World(const World&) = delete;
    World& operator=(const World&) = delete;

    // ---------------- 单 chunk 地形生成 ----------------
    // 实现在 chunkgen.h（纯函数、不碰 GL / 不加锁），
    // 因为存储线程也要用它（库里没有这一块时现生成）。
    // 这里保留一个同名转发，让原有调用点（自检等）不用改。
    void generateChunkTerrain(Chunk& chunk, const terrain::Config& cfg) {
        world::generateChunkTerrain(chunk, cfg);
    }

    // 确保某 chunk 存在；不存在则创建并生成地形（幂等）。
    // 返回该 chunk，以及「是否本次新建」。
    //
    // 新建时要把 6 个已存在的邻居标脏：邻居原本以为这边是空气，
    // 边缘面全部生成；现在这边有实体了，那些面该被剔除。
    std::shared_ptr<Chunk> ensureChunk(const ChunkPos& p, const terrain::Config& cfg,
                                       bool* created = nullptr) {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        auto it = chunks_.find(p);
        if (it != chunks_.end()) {
            if (created) *created = false;
            return it->second;
        }

        auto c = std::make_shared<Chunk>();
        c->pos = p;
        generateChunkTerrain(*c, cfg);
        auto sp = c;
        chunks_.emplace(p, sp);
        if (created) *created = true;
        ++generated_;

        // 邻居从无到有：让已存在的 6 个邻居重建，剔除与新邻居贴着的面
        markNeighborChunksDirtyLocked(p);
        return sp;
    }

    // 按世界坐标读一个方块；chunk 不存在视为空气。
    // 归属 World 而不是 raycast.h：这是「读单个方块」的基本查询，
    // physics / player / command_handler 都在用，它们和射线无关。
    uint8_t blockAt(int wx, int wy, int wz) const {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        auto it = chunks_.find(chunkOf(wx, wy, wz));
        if (it == chunks_.end()) return kBlockAir;
        int lx, ly, lz;
        localOf(wx, wy, wz, lx, ly, lz);
        return it->second->get(lx, ly, lz);
    }

    // ---------------- 从存档/存储线程装回一块 ----------------
    // 与 ensureChunk 的区别：
    //   ensureChunk      —— 现跑噪声生成（同步、慢）
    //   installChunk     —— 照抄外部已经算好的 4096 字节（快）
    //
    // 数据来源可能是数据库，也可能是存储线程按噪声生成的，
    // World 不关心区别——它只负责把数据装进来并正确标脏邻居。
    //
    // 返回是否本次新建（已存在则覆盖内容，返回 false）。
    bool installChunk(const ChunkPos& p, const uint8_t* blocks,
                      bool markModified = false,
                      bool fromStorage = false) {
        if (!blocks) return false;
        std::lock_guard<std::mutex> lk(chunkMutex_);

        auto it = chunks_.find(p);
        if (it != chunks_.end()) {
            // 已存在：覆盖内容。用于「走回来时数据已经在了」的竞态，
            // 以及自检里重复安装。
            Chunk& c = *it->second;
            std::memcpy(c.blocks, blocks, kChunkVolume);
            int solid = 0;
            for (int i = 0; i < kChunkVolume; ++i) {
                if (c.blocks[i] != kBlockAir) ++solid;
            }
            c.solidCount.store(solid, std::memory_order_relaxed);
            c.version.fetch_add(1, std::memory_order_relaxed);
            c.dirty.store(true, std::memory_order_relaxed);
            if (markModified) c.modified.store(true, std::memory_order_relaxed);
            // 覆盖成存档内容时，这块也就不再是"原样地形"了。
            // 只置 true 不清零：一旦来自存档，后续再被覆盖成生成结果
            // 也不会发生（同一块只会从一个来源装一次），保守保持 true。
            if (fromStorage) c.fromStorage.store(true, std::memory_order_relaxed);
            markNeighborChunksDirtyLocked(p);
            return false;
        }

        auto c = std::make_shared<Chunk>();
        c->pos = p;
        std::memcpy(c->blocks, blocks, kChunkVolume);

        // solidCount 必须算准：workerMain 用它判断「空 chunk 跳过绘制」，
        // 算错会让实心 chunk 被当空、整块地面消失。
        int solid = 0;
        for (int i = 0; i < kChunkVolume; ++i) {
            if (c->blocks[i] != kBlockAir) ++solid;
        }
        c->solidCount.store(solid, std::memory_order_relaxed);
        c->dirty.store(true, std::memory_order_relaxed);
        c->modified.store(markModified, std::memory_order_relaxed);
        c->fromStorage.store(fromStorage, std::memory_order_relaxed);

        chunks_.emplace(p, c);
        ++generated_;
        markNeighborChunksDirtyLocked(p);
        return true;
    }

    // 取某 chunk 的方块快照（供卸载时写存档）。
    // 返回 false 表示该 chunk 不存在。
    bool snapshotChunk(const ChunkPos& p, uint8_t* out) const {
        if (!out) return false;
        std::lock_guard<std::mutex> lk(chunkMutex_);
        auto it = chunks_.find(p);
        if (it == chunks_.end()) return false;
        std::memcpy(out, it->second->blocks, kChunkVolume);
        return true;
    }

    // 某 chunk 是否被玩家改过（决定卸载时要不要写存档）
    bool isModified(const ChunkPos& p) const {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        auto it = chunks_.find(p);
        if (it == chunks_.end()) return false;
        return it->second->modified.load(std::memory_order_relaxed);
    }

    // 某 chunk 是否来自存档（诊断用）
    bool isFromStorage(const ChunkPos& p) const {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        auto it = chunks_.find(p);
        if (it == chunks_.end()) return false;
        return it->second->fromStorage.load(std::memory_order_relaxed);
    }

    // 某 chunk 的内容是否不是「本次运行现生成的原样地形」。    //
    // 判据是 modified || fromStorage：
    //   modified     本次运行改过
    //   fromStorage  内容来自存档（以前改过，或至少不是本机生成的结果）
    // 二者任一为真，就不该拿地形生成规则去断言它。
    bool isTerrainOriginal(const ChunkPos& p) const {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        auto it = chunks_.find(p);
        if (it == chunks_.end()) return false;
        const Chunk& c = *it->second;
        return !c.modified.load(std::memory_order_relaxed) &&
               !c.fromStorage.load(std::memory_order_relaxed);
    }

    // 直接创建一个空 chunk（不生成地形）。
    // 供「还没拿到数据、但需要占位」的场景与自检使用。
    std::shared_ptr<Chunk> createEmpty(const ChunkPos& p, bool* created = nullptr) {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        auto it = chunks_.find(p);
        if (it != chunks_.end()) {
            if (created) *created = false;
            return it->second;
        }
        auto c = std::make_shared<Chunk>();
        c->pos = p;
        auto sp = c;
        chunks_.emplace(p, sp);
        if (created) *created = true;
        ++generated_;
        markNeighborChunksDirtyLocked(p);
        return sp;
    }

    // 卸载某 chunk。先标 removed，再从 map 移除。
    // 工作线程持有 shared_ptr，所以对象不会立即析构；它算完网格后
    // 检查 removed 标志并丢弃结果，避免为已卸载 chunk 上传 GPU 资源。
    //
    // 卸载后相邻 chunk 的边缘面必须重新生成（那边外面变成空气了），
    // 所以要把 6 个邻居标脏——否则会露出空洞。
    //
    // 注意：本函数不负责写存档。写存档由调用方（main 的卸载回调）
    // 在调用本函数「之前」用 snapshotChunk 取快照再做——因为本函数
    // 返回后数据就没了。
    bool removeChunk(const ChunkPos& p) {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        auto it = chunks_.find(p);
        if (it == chunks_.end()) return false;
        it->second->removed.store(true, std::memory_order_relaxed);
        chunks_.erase(it);
        ++unloaded_;
        markNeighborChunksDirtyLocked(p);
        return true;
    }

    bool contains(const ChunkPos& p) const {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        return chunks_.find(p) != chunks_.end();
    }

    // 当前所有已加载 chunk 的坐标（供 loader diff 用）
    std::vector<ChunkPos> loadedPositions() const {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        std::vector<ChunkPos> out;
        out.reserve(chunks_.size());
        for (auto& kv : chunks_) out.push_back(kv.first);
        return out;
    }

    // 已加载但一个方块都没有的 chunk 数（空 chunk 统计）
    int emptyChunkCount() const {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        int n = 0;
        for (auto& kv : chunks_) {
            if (kv.second->solidCount.load(std::memory_order_relaxed) == 0) ++n;
        }
        return n;
    }

    // 统计所有 chunk 的非空气方块总数
    int solidCount() {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        int n = 0;
        for (auto& kv : chunks_) n += kv.second->solidCount.load(std::memory_order_relaxed);
        return n;
    }

    // 一次遍历同时取「chunk 总数 / 空 chunk 数 / 实心方块总数」。
    //
    // 为什么需要它：HUD 每帧都要这三个数，分别调用要遍历三遍
    // （R=16 时 26301 个 chunk，单次约 0.225 ms，三遍 0.68 ms = 帧预算的 16%）。
    // 合并成一次遍历只花一遍的时间，而且只加一次锁。
    struct Counts {
        int chunks = 0;
        int emptyChunks = 0;
        long long solidBlocks = 0;
    };

    Counts counts() const {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        Counts c;
        c.chunks = (int)chunks_.size();
        for (auto& kv : chunks_) {
            const int s = kv.second->solidCount.load(std::memory_order_relaxed);
            if (s == 0) ++c.emptyChunks;
            c.solidBlocks += s;
        }
        return c;
    }

    // 按世界坐标写一个方块；目标 chunk 不存在时自动创建。
    // 供命令与自检使用（不含依赖上层的逻辑）。
    //
    // 若改的是 chunk 边缘方块，相邻 chunk 的网格会受影响（那边贴着这个方块的
    // 面该不该生成变了），必须一并标脏，否则会出现残留面或空洞。
    //
    // 这里会把 chunk 标成 modified——因为本函数只被「玩家动作」路径调用
    // （挖/放/命令），地形生成走 generateChunkTerrain，从存档载入走
    // installChunk，都不会经过这里。这一点必须保持：若将来有别的路径
    // 也要批量写方块，应该直接操作 Chunk::set 而不是调本函数。
    bool setBlockAt(int wx, int wy, int wz, uint8_t id) {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        const ChunkPos cp = chunkOf(wx, wy, wz);
        Chunk* c = getOrCreateLocked(cp);
        int lx, ly, lz;
        localOf(wx, wy, wz, lx, ly, lz);
        const uint8_t before = c->get(lx, ly, lz);
        c->set(lx, ly, lz, id);
        if (c->get(lx, ly, lz) != before) {
            c->modified.store(true, std::memory_order_relaxed);
        }

        // 边缘方块：标脏相邻 chunk（只需 6 个面方向，棱角不共享面）
        markNeighborsDirtyLocked(cp, lx, ly, lz);
        return true;
    }

    // 取 chunk（可能为空）
    std::shared_ptr<Chunk> find(const ChunkPos& p) {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        auto it = chunks_.find(p);
        return (it == chunks_.end()) ? nullptr : it->second;
    }

    // const 版本：只读查询不该要求非 const 引用。
    // chunkMutex_ 声明为 mutable，const 方法里也能加锁。
    std::shared_ptr<const Chunk> find(const ChunkPos& p) const {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        auto it = chunks_.find(p);
        return (it == chunks_.end()) ? nullptr : it->second;
    }

    size_t chunkCount() {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        return chunks_.size();
    }

    // 当前还有多少 chunk 待重建网格（供 capture 判断「是否真的画完了」）
    int dirtyChunkCount() const {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        int n = 0;
        for (auto& kv : chunks_) {
            if (kv.second->dirty.load(std::memory_order_relaxed)) ++n;
        }
        return n;
    }

    // 收集当前所有脏 chunk（给工作线程用）。
    // 玩家改过的 chunk 排在前面——跨 chunk 放方块时，新进入视距的
    // 几十个 chunk 不能把这次编辑挤到队尾（上传预算 2/帧，要等几秒）。
    // 同组内按版本升序：先算出来的版本先上传，减少被覆盖的浪费。
    std::vector<std::shared_ptr<Chunk>> takeDirty() {
        std::vector<std::shared_ptr<Chunk>> out;
        std::lock_guard<std::mutex> lk(chunkMutex_);
        for (auto& kv : chunks_) {
            if (kv.second->dirty.load(std::memory_order_relaxed)) {
                out.push_back(kv.second);
            }
        }
        std::stable_sort(out.begin(), out.end(),
            [](const std::shared_ptr<Chunk>& a, const std::shared_ptr<Chunk>& b) {
                const bool ma = a->modified.load(std::memory_order_relaxed);
                const bool mb = b->modified.load(std::memory_order_relaxed);
                if (ma != mb) return ma > mb;   // 玩家改过的优先
                return a->version.load(std::memory_order_relaxed) <
                       b->version.load(std::memory_order_relaxed);
            });
        return out;
    }

    // ---------------- 异步重建 ----------------
    void startWorkers(int threadCount, std::function<void(MeshResult&&)> onDone) {
        stop_.store(false);
        onDone_ = std::move(onDone);
        for (int i = 0; i < threadCount; ++i) {
            workers_.emplace_back(&World::workerMain, this);
        }
    }

    void shutdown() {
        stop_.store(true);
        cv_.notify_all();
        for (auto& t : workers_) {
            if (t.joinable()) t.join();
        }
        workers_.clear();
    }

    // 统计
    long long builtChunks() const { return built_.load(); }
    long long droppedChunks() const { return dropped_.load(); }
    long long generatedChunks() const { return generated_.load(); }
    long long unloadedChunks() const { return unloaded_.load(); }

private:
    // 六个面方向的偏移，顺序与 chunkmesh.h 的 faces[] 一致
    //   0 +Y  1 -Y  2 +X  3 -X  4 +Z  5 -Z
    static constexpr int kNeighborDir[6][3] = {
        {  0,  1,  0 },
        {  0, -1,  0 },
        {  1,  0,  0 },
        { -1,  0,  0 },
        {  0,  0,  1 },
        {  0,  0, -1 },
    };

    // 把 p 的 26 个相邻 chunk 标脏（已存在才标）。调用方必须持有 chunkMutex_。
    // 为什么要连棱/角一起标：顶点 AO 会查带边壳的邻居（ChunkNeighborhood），
    // 新加载/卸载的邻居 chunk 会改变本 chunk 边缘顶点的 AO，而不仅是面剔除。
    void markNeighborChunksDirtyLocked(const ChunkPos& p) {
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = -1; dz <= 1; ++dz) {
                    if (dx == 0 && dy == 0 && dz == 0) continue;
                    auto it = chunks_.find({ p.x + dx, p.y + dy, p.z + dz });
                    if (it != chunks_.end()) {
                        it->second->dirty.store(true, std::memory_order_relaxed);
                    }
                }
            }
        }
    }

    // 某个方块被改动后，若它位于 chunk 边缘，则标脏对应的相邻 chunk。
    // 除了 6 个面方向，还要标棱/角方向的邻居（最多 26 个）：顶点 AO
    // 会看对角格，方块在边缘 1 格内改动时，对角 chunk 的 AO 也会变。
    // 调用方必须持有 chunkMutex_。
    void markNeighborsDirtyLocked(const ChunkPos& cp, int lx, int ly, int lz) {
        auto mark = [&](int dx, int dy, int dz) {
            auto it = chunks_.find({ cp.x + dx, cp.y + dy, cp.z + dz });
            if (it != chunks_.end()) {
                it->second->dirty.store(true, std::memory_order_relaxed);
            }
        };
        int dxs[3], dys[3], dzs[3];
        int nx = 0, ny = 0, nz = 0;
        // 每个轴：0 表示「本 chunk 这一侧」，边缘再加 ±1。
        // 必须把 0 也放进去，否则只有棱/角（两个以上轴同时贴边）才会
        // 进入三重循环，单面贴边的方块（最常见的区块边界）一个邻居都标不到。
        dxs[nx++] = 0;
        dys[ny++] = 0;
        dzs[nz++] = 0;
        if (lx == 0)              dxs[nx++] = -1;
        if (lx == kChunkSize - 1) dxs[nx++] =  1;
        if (ly == 0)              dys[ny++] = -1;
        if (ly == kChunkSize - 1) dys[ny++] =  1;
        if (lz == 0)              dzs[nz++] = -1;
        if (lz == kChunkSize - 1) dzs[nz++] =  1;
        for (int i = 0; i < nx; ++i)
            for (int j = 0; j < ny; ++j)
                for (int k = 0; k < nz; ++k) {
                    if (dxs[i] == 0 && dys[j] == 0 && dzs[k] == 0) continue;
                    mark(dxs[i], dys[j], dzs[k]);
                }
    }

    // 拷贝 p 周围 27 个 chunk（含自身）的块数据到一个 18³ 的带边壳里，
    // 供顶点 AO 查询。outVer[27] 记录每个邻居的版本（索引 (ox+1)*9+(oy+1)*3+(oz+1)），
    // 缺失的邻居版本记 0（视为空气）。调用方必须持有 chunkMutex_。
    void copyNeighborhoodLocked(const ChunkPos& p, ChunkNeighborhood& nh,
                                uint32_t outVer[27]) const {
        nh.clear();
        for (int i = 0; i < 27; ++i) outVer[i] = 0;
        for (int oy = -1; oy <= 1; ++oy) {
            for (int ox = -1; ox <= 1; ++ox) {
                for (int oz = -1; oz <= 1; ++oz) {
                    const int vi = (ox + 1) * 9 + (oy + 1) * 3 + (oz + 1);
                    auto it = chunks_.find({ p.x + ox, p.y + oy, p.z + oz });
                    if (it == chunks_.end()) continue;
                    const Chunk& nb = *it->second;
                    outVer[vi] = nb.version.load(std::memory_order_relaxed);
                    // 该 chunk 覆盖本 chunk 局部坐标 [o*16, o*16+15]，
                    // 与带边壳范围 [-1, 16] 求交后拷贝
                    const int x0 = std::max(-1, ox * kChunkSize);
                    const int x1 = std::min(kChunkSize, ox * kChunkSize + kChunkSize - 1);
                    const int y0 = std::max(-1, oy * kChunkSize);
                    const int y1 = std::min(kChunkSize, oy * kChunkSize + kChunkSize - 1);
                    const int z0 = std::max(-1, oz * kChunkSize);
                    const int z1 = std::min(kChunkSize, oz * kChunkSize + kChunkSize - 1);
                    for (int y = y0; y <= y1; ++y)
                        for (int x = x0; x <= x1; ++x)
                            for (int z = z0; z <= z1; ++z)
                                nh.set(x, y, z,
                                       nb.get(x - ox * kChunkSize,
                                              y - oy * kChunkSize,
                                              z - oz * kChunkSize));
                }
            }
        }
    }

    // 拷贝 p 的 6 个邻居的边缘层到 nf，并把各邻居的版本写进 outVer。
    // 调用方必须持有 chunkMutex_。
    // 邻居不存在时 present 保持 false，网格侧会视为空气，版本记 0。
    void copyNeighborFacesLocked(const ChunkPos& p, NeighborFaces& nf,
                                 uint32_t outVer[6]) const {
        nf.clear();
        for (int i = 0; i < 6; ++i) outVer[i] = 0;

        for (int dir = 0; dir < 6; ++dir) {
            const ChunkPos np{ p.x + kNeighborDir[dir][0],
                               p.y + kNeighborDir[dir][1],
                               p.z + kNeighborDir[dir][2] };
            auto it = chunks_.find(np);
            if (it == chunks_.end()) continue;   // 邻居不存在 -> 视为空气
            const Chunk& nb = *it->second;
            nf.present[dir] = true;
            outVer[dir] = nb.version.load(std::memory_order_relaxed);

            // 取邻居贴着本 chunk 的那一层
            uint8_t* dst = nf.face[dir];
            switch (dir) {
                case 0:   // +Y：邻居的 ly=0 层，索引 (lx, lz)
                    for (int x = 0; x < kChunkSize; ++x)
                        for (int z = 0; z < kChunkSize; ++z)
                            dst[x * kChunkSize + z] = nb.get(x, 0, z);
                    break;
                case 1:   // -Y：邻居的 ly=15 层
                    for (int x = 0; x < kChunkSize; ++x)
                        for (int z = 0; z < kChunkSize; ++z)
                            dst[x * kChunkSize + z] = nb.get(x, kChunkSize - 1, z);
                    break;
                case 2:   // +X：邻居的 lx=0 层，索引 (ly, lz)
                    for (int y = 0; y < kChunkSize; ++y)
                        for (int z = 0; z < kChunkSize; ++z)
                            dst[y * kChunkSize + z] = nb.get(0, y, z);
                    break;
                case 3:   // -X：邻居的 lx=15 层
                    for (int y = 0; y < kChunkSize; ++y)
                        for (int z = 0; z < kChunkSize; ++z)
                            dst[y * kChunkSize + z] = nb.get(kChunkSize - 1, y, z);
                    break;
                case 4:   // +Z：邻居的 lz=0 层，索引 (lx, ly)
                    for (int x = 0; x < kChunkSize; ++x)
                        for (int y = 0; y < kChunkSize; ++y)
                            dst[x * kChunkSize + y] = nb.get(x, y, 0);
                    break;
                default:  // 5 -Z：邻居的 lz=15 层
                    for (int x = 0; x < kChunkSize; ++x)
                        for (int y = 0; y < kChunkSize; ++y)
                            dst[x * kChunkSize + y] = nb.get(x, y, kChunkSize - 1);
                    break;
            }
        }
    }

    // 调用方必须已持有 chunkMutex_
    Chunk* getOrCreateLocked(const ChunkPos& p) {
        auto it = chunks_.find(p);
        if (it != chunks_.end()) return it->second.get();

        auto c = std::make_shared<Chunk>();
        c->pos = p;
        Chunk* raw = c.get();
        chunks_.emplace(p, std::move(c));
        return raw;
    }

    void workerMain() {
        while (!stop_.load()) {
            std::vector<std::shared_ptr<Chunk>> dirty = takeDirty();

            if (dirty.empty()) {
                // 没活干，睡一会再查（简单轮询，避免复杂的条件变量通知）
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
                continue;
            }

            for (auto& chunk : dirty) {
                if (stop_.load()) return;

                // 已被卸载：不必再算（卸载时已标 removed）
                if (chunk->removed.load(std::memory_order_relaxed)) {
                    chunk->dirty.store(false, std::memory_order_relaxed);
                    dropped_.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }

                // 空 chunk（一个方块都没有）：不产生网格。
                // 用户要求「空 chunk 保留空间但跳过绘制」，所以这里直接清脏标记返回，
                // 渲染侧不会为它建 VAO/VBO。
                if (chunk->solidCount.load(std::memory_order_relaxed) == 0) {
                    chunk->dirty.store(false, std::memory_order_relaxed);
                    MeshResult empty;
                    empty.pos = chunk->pos;
                    empty.version = chunk->version.load(std::memory_order_relaxed);
                    empty.vertices.clear();
                    built_.fetch_add(1, std::memory_order_relaxed);
                    if (onDone_) onDone_(std::move(empty));
                    continue;
                }

                // 加锁拷贝数据快照（自己 + 6 个邻居的边缘层），随后在锁外计算。
                // 邻居只拷边缘层：网格只在越界一格时查邻居，
                // 拷整个邻居要多 24 KB 且拉长锁持有时间。
                Chunk snapshot;
                snapshot.pos = chunk->pos;
                NeighborFaces nf;
                ChunkNeighborhood nh;
                uint32_t ver = 0;
                uint32_t nbVer[6] = {};   // 邻居版本快照，用于算完后校验
                uint32_t nbVer27[27] = {};   // 27 个邻居（含棱/角）的版本，AO 校验用
                {
                    std::lock_guard<std::mutex> lk(chunkMutex_);
                    std::memcpy(snapshot.blocks, chunk->blocks, kChunkVolume);
                    ver = chunk->version.load(std::memory_order_relaxed);
                    copyNeighborFacesLocked(chunk->pos, nf, nbVer);
                    copyNeighborhoodLocked(chunk->pos, nh, nbVer27);
                }

                // 先清脏标记：期间若有新修改，set() 会重新置 true
                chunk->dirty.store(false, std::memory_order_relaxed);

                // 算顶点（不碰 GL，可以慢慢算）
                MeshResult res;
                res.pos = chunk->pos;
                res.version = ver;
                res.playerEdited = chunk->modified.load(std::memory_order_relaxed);
                buildChunkVertices(snapshot, res.vertices, &nf, &nh);

                // 版本校验：若计算期间内容又变了，丢弃这次结果。
                //
                // 除了自己的版本，还要校验 6 个邻居的版本：
                // 邻居边缘方块在计算期间被改动，会让这次算出的边缘面过时
                // （该剔除的没剔除、该生成的没生成）。此时标脏重算，
                // 而不是把错误结果上传。
                bool stale = (chunk->version.load(std::memory_order_relaxed) != ver);
                if (!stale) {
                    std::lock_guard<std::mutex> lk(chunkMutex_);
                    for (int d = 0; d < 6; ++d) {
                        const ChunkPos np{ chunk->pos.x + kNeighborDir[d][0],
                                           chunk->pos.y + kNeighborDir[d][1],
                                           chunk->pos.z + kNeighborDir[d][2] };
                        auto it = chunks_.find(np);
                        const uint32_t cur =
                            (it == chunks_.end())
                                ? 0u
                                : it->second->version.load(std::memory_order_relaxed);
                        if (cur != nbVer[d]) { stale = true; break; }
                    }
                    // 棱/角邻居的版本也要校验（AO 会读到它们）
                    if (!stale) {
                        for (int oy = -1; oy <= 1 && !stale; ++oy) {
                            for (int ox = -1; ox <= 1 && !stale; ++ox) {
                                for (int oz = -1; oz <= 1; ++oz) {
                                    if (ox == 0 && oy == 0 && oz == 0) continue;
                                    const int vi = (ox + 1) * 9 + (oy + 1) * 3 + (oz + 1);
                                    auto it = chunks_.find({ chunk->pos.x + ox,
                                                             chunk->pos.y + oy,
                                                             chunk->pos.z + oz });
                                    const uint32_t cur =
                                        (it == chunks_.end())
                                            ? 0u
                                            : it->second->version.load(std::memory_order_relaxed);
                                    if (cur != nbVer27[vi]) { stale = true; break; }
                                }
                            }
                        }
                    }
                }
                if (stale) {
                    dropped_.fetch_add(1);
                    chunk->dirty.store(true, std::memory_order_relaxed);
                    continue;
                }

                // 计算期间被卸载了：丢弃结果，避免为已卸载 chunk 上传 GPU 资源
                if (chunk->removed.load(std::memory_order_relaxed)) {
                    dropped_.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }

                built_.fetch_add(1);
                if (onDone_) onDone_(std::move(res));
            }
        }
    }

    // mutable：const 版本的 find() 也要加锁，只读查询不该要求非 const 引用
    mutable std::mutex chunkMutex_;
    std::unordered_map<ChunkPos, std::shared_ptr<Chunk>, ChunkPosHash> chunks_;

    std::vector<std::thread> workers_;
    std::atomic<bool> stop_{false};
    std::condition_variable cv_;
    std::function<void(MeshResult&&)> onDone_;

    std::atomic<long long> built_{0};
    std::atomic<long long> dropped_{0};
    std::atomic<long long> generated_{0};   // 累计因加载而创建的 chunk
    std::atomic<long long> unloaded_{0};    // 累计卸载的 chunk
};

} // namespace world
