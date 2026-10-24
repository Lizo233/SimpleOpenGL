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
#include "chunkmesh.h"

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
};

// ---------------- World ----------------
class World {
public:
    World() = default;
    ~World() { shutdown(); }

    World(const World&) = delete;
    World& operator=(const World&) = delete;

    // ---------------- 单 chunk 地形生成 ----------------
    // 无限平坦地形：地表顶面固定在 groundY，向下 depth 层实心。
    // 只填充这个 chunk 自己范围内的方块，不涉及邻居（符合「Chunk 只管 Chunk」）。
    //
    // 竖直方向约定：地表方块占 y = groundY-1 那一层（即 chunk cy 由坐标决定）。
    // 对 11×11×11 加载来说，只有 cy 落在 [groundY-depth, groundY-1] 范围内的
    // chunk 才有内容，其余是纯空气（保留 blocks 空间但不绘制）。
    void generateChunkTerrain(Chunk& chunk, int groundY, int depth) {
        const int baseX = chunk.pos.x * kChunkSize;
        const int baseY = chunk.pos.y * kChunkSize;
        const int baseZ = chunk.pos.z * kChunkSize;

        for (int lx = 0; lx < kChunkSize; ++lx) {
            for (int lz = 0; lz < kChunkSize; ++lz) {
                for (int ly = 0; ly < kChunkSize; ++ly) {
                    const int wy = baseY + ly;
                    if (wy < groundY - depth || wy >= groundY) {
                        continue;   // 这一列不在实心范围内，留空气
                    }
                    // 最顶层是草，其余是泥土
                    chunk.set(lx, ly, lz,
                              (wy == groundY - 1) ? kBlockGrass : kBlockDirt);
                }
            }
        }
    }

    // 确保某 chunk 存在；不存在则创建并生成地形（幂等）。
    // 返回该 chunk，以及「是否本次新建」。
    std::shared_ptr<Chunk> ensureChunk(const ChunkPos& p, int groundY, int depth,
                                       bool* created = nullptr) {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        auto it = chunks_.find(p);
        if (it != chunks_.end()) {
            if (created) *created = false;
            return it->second;
        }

        auto c = std::make_shared<Chunk>();
        c->pos = p;
        generateChunkTerrain(*c, groundY, depth);
        auto sp = c;
        chunks_.emplace(p, sp);
        if (created) *created = true;
        ++generated_;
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

    // 卸载某 chunk。先标 removed，再从 map 移除。
    // 工作线程持有 shared_ptr，所以对象不会立即析构；它算完网格后
    // 检查 removed 标志并丢弃结果，避免为已卸载 chunk 上传 GPU 资源。
    bool removeChunk(const ChunkPos& p) {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        auto it = chunks_.find(p);
        if (it == chunks_.end()) return false;
        it->second->removed.store(true, std::memory_order_relaxed);
        chunks_.erase(it);
        ++unloaded_;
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

    // 按世界坐标写一个方块；目标 chunk 不存在时自动创建。
    // 供命令与自检使用（不含依赖上层的逻辑）。
    bool setBlockAt(int wx, int wy, int wz, uint8_t id) {
        std::lock_guard<std::mutex> lk(chunkMutex_);
        const ChunkPos cp = chunkOf(wx, wy, wz);
        Chunk* c = getOrCreateLocked(cp);
        int lx, ly, lz;
        localOf(wx, wy, wz, lx, ly, lz);
        c->set(lx, ly, lz, id);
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

    // 收集当前所有脏 chunk（给工作线程用）
    std::vector<std::shared_ptr<Chunk>> takeDirty() {
        std::vector<std::shared_ptr<Chunk>> out;
        std::lock_guard<std::mutex> lk(chunkMutex_);
        for (auto& kv : chunks_) {
            if (kv.second->dirty.load(std::memory_order_relaxed)) {
                out.push_back(kv.second);
            }
        }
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

                // 加锁拷贝数据快照，随后在锁外计算
                Chunk snapshot;
                snapshot.pos = chunk->pos;
                uint32_t ver = 0;
                {
                    std::lock_guard<std::mutex> lk(chunkMutex_);
                    std::memcpy(snapshot.blocks, chunk->blocks, kChunkVolume);
                    ver = chunk->version.load(std::memory_order_relaxed);
                }

                // 先清脏标记：期间若有新修改，set() 会重新置 true
                chunk->dirty.store(false, std::memory_order_relaxed);

                // 算顶点（不碰 GL，可以慢慢算）
                MeshResult res;
                res.pos = chunk->pos;
                res.version = ver;
                buildChunkVertices(snapshot, res.vertices);

                // 版本校验：若计算期间内容又变了，丢弃这次结果
                if (chunk->version.load(std::memory_order_relaxed) != ver) {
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
