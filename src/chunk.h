// chunk.h —— Chunk 数据模型与坐标换算（纯数据，不依赖 GL）
//
// 设计约定：
//  1. Chunk 是 16×16×16 的方块立方体，存 uint8_t 方块 ID（256 种足够）。
//  2. 世界坐标 -> Chunk 坐标必须用「向下取整」而不是 C++ 的整数除法。
//     C++ 的 / 对负数向零截断：-1/16 == 0，但方块 y=-1 属于 chunk cy=-1。
//     这个错误只在负坐标出现，只测正半轴发现不了。
//  3. dirty / version 用 atomic：主线程标记、工作线程读取与比对。
#pragma once

#include <atomic>
#include <cstdint>

namespace world {

// ---------------- 常量 ----------------
inline constexpr int kChunkSize   = 16;
inline constexpr int kChunkVolume = kChunkSize * kChunkSize * kChunkSize;   // 4096
inline constexpr int kChunkMask   = kChunkSize - 1;                         // 15

// 方块 ID
inline constexpr uint8_t kBlockAir   = 0;
inline constexpr uint8_t kBlockGrass = 1;
inline constexpr uint8_t kBlockDirt  = 2;

// ---------------- 坐标 ----------------
struct ChunkPos {
    int x = 0, y = 0, z = 0;

    bool operator==(const ChunkPos& o) const { return x == o.x && y == o.y && z == o.z; }
    bool operator!=(const ChunkPos& o) const { return !(*this == o); }
};

// 向下取整除法（对负数正确）
inline int floorDiv(int v, int d) {
    const int q = v / d;
    // 若除不尽且为负，q 已经向零截断，需要再减 1
    return (v % d != 0 && ((v < 0) != (d < 0))) ? q - 1 : q;
}

// 向下取整取模，结果恒在 [0, d)
inline int floorMod(int v, int d) {
    const int r = v % d;
    return (r < 0) ? r + d : r;
}

// 世界坐标 -> 所属 chunk
inline ChunkPos chunkOf(int wx, int wy, int wz) {
    return ChunkPos{ floorDiv(wx, kChunkSize),
                     floorDiv(wy, kChunkSize),
                     floorDiv(wz, kChunkSize) };
}

// 世界坐标 -> chunk 内局部坐标，恒在 [0,15]
inline void localOf(int wx, int wy, int wz, int& lx, int& ly, int& lz) {
    lx = floorMod(wx, kChunkSize);
    ly = floorMod(wy, kChunkSize);
    lz = floorMod(wz, kChunkSize);
}

// 局部索引：索引顺序 [x][y][z]，与渲染时的遍历顺序一致
inline int blockIndex(int lx, int ly, int lz) {
    return (lx * kChunkSize + ly) * kChunkSize + lz;
}

// ---------------- Chunk ----------------
struct Chunk {
    ChunkPos pos;

    // 方块数据。默认全空气，由 World 填充。
    uint8_t blocks[kChunkVolume] = {};

    // 需要重建网格。主线程置 true，工作线程重建完成后置 false。
    std::atomic<bool> dirty{true};

    // 内容版本号：每次 setBlock 递增。
    // 工作线程算完网格后比对版本，若已变化则丢弃结果，避免旧数据覆盖新数据。
    std::atomic<uint32_t> version{0};

    Chunk() = default;
    Chunk(const Chunk&) = delete;
    Chunk& operator=(const Chunk&) = delete;

    // 越界访问返回空气（配合「边缘面可见」策略）
    uint8_t get(int lx, int ly, int lz) const {
        if (lx < 0 || lx >= kChunkSize || ly < 0 || ly >= kChunkSize ||
            lz < 0 || lz >= kChunkSize) {
            return kBlockAir;
        }
        return blocks[blockIndex(lx, ly, lz)];
    }

    void set(int lx, int ly, int lz, uint8_t id) {
        if (lx < 0 || lx >= kChunkSize || ly < 0 || ly >= kChunkSize ||
            lz < 0 || lz >= kChunkSize) {
            return;
        }
        const int i = blockIndex(lx, ly, lz);
        if (blocks[i] == id) return;   // 值没变，不必标脏
        blocks[i] = id;
        version.fetch_add(1, std::memory_order_relaxed);
        dirty.store(true, std::memory_order_relaxed);
    }
};

// 统计非空气方块数（自检用）
inline int countSolid(const Chunk& c) {
    int n = 0;
    for (int i = 0; i < kChunkVolume; ++i) {
        if (c.blocks[i] != kBlockAir) ++n;
    }
    return n;
}

} // namespace world
