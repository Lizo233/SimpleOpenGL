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

#include "blocktable.h"

namespace world {

// ---------------- 常量 ----------------
inline constexpr int kChunkSize   = 16;
inline constexpr int kChunkVolume = kChunkSize * kChunkSize * kChunkSize;   // 4096
inline constexpr int kChunkMask   = kChunkSize - 1;                         // 15

// 方块 ID 与「方块 → 六面纹理」映射表都在 blocktable.h。
// 放在 chunk.h 里是因为 ID 不属于「Chunk 这个数据结构」，而属于
// 「世界上有哪几种方块」这层知识；chunk.h 只是使用者。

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
    // 按用户要求：空 chunk 也保留这块空间（不延迟分配），只是跳过绘制。
    uint8_t blocks[kChunkVolume] = {};

    // 需要重建网格。主线程置 true，工作线程重建完成后置 false。
    std::atomic<bool> dirty{true};

    // 内容版本号：每次 setBlock 递增。
    // 工作线程算完网格后比对版本，若已变化则丢弃结果，避免旧数据覆盖新数据。
    std::atomic<uint32_t> version{0};

    // 已被卸载。工作线程算完网格后检查此标志，若为 true 则丢弃结果，
    // 避免为已卸载的 chunk 提交 GPU 上传（会导致显存泄漏）。
    std::atomic<bool> removed{false};

    // 非空气方块数。0 表示空 chunk，渲染时跳过绘制。
    // 由 set() 增量维护，避免每次重建都遍历 4096 格。
    std::atomic<int> solidCount{0};

    // 是否被玩家改过（挖或放）。
    //
    // 用途：决定卸载时要不要写进存档。没改过的 chunk 重新生成能得到
    // 完全一样的结果，存它是浪费——R=16 时 26301 块 × 4096 字节 = 103 MB。
    //
    // 为什么必须单独一个标志、不能靠「和生成结果比对」：
    // 玩家把方块挖了又放回原位，内容与生成结果相同，但这次改动仍然
    // 需要被记下来（否则以后改了地形生成参数，这块会被重新生成成别的东西，
    // 而玩家明明「定」过它）。这个区别只有写入时才知道，事后比不出来。
    std::atomic<bool> modified{false};

    // 这块内容来自存档（玩家以前改过），而不是本次运行刚生成的。
    //
    // 与 modified 的区别：
    //   modified   「本次运行需要写回存档」——从库里读回来的块是 false，
    //              因为内容已经和库里一致，再写一遍是浪费
    //   fromStorage「内容不是地形生成的原样」——读回来的块是 true
    //
    // 为什么必须分开：地形校验（selfCheckUnderground）要判断「这列是否
    // 还符合生成规则」，它问的是后者。用 modified 会漏判——库里读回来的
    // 块 modified=false，校验就以为它是没动过的原始地形，于是把玩家挖的
    // 洞当成"地形生成有 bug"。实测过：主存档 40 个改动块让分层正确率
    // 掉到 91.4%，看着像回归。
    std::atomic<bool> fromStorage{false};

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
        const uint8_t old = blocks[i];
        if (old == id) return;   // 值没变，不必标脏

        blocks[i] = id;
        // 增量维护实心方块计数：从空气变实心 +1，反之 -1
        if (old == kBlockAir && id != kBlockAir) {
            solidCount.fetch_add(1, std::memory_order_relaxed);
        } else if (old != kBlockAir && id == kBlockAir) {
            solidCount.fetch_sub(1, std::memory_order_relaxed);
        }
        version.fetch_add(1, std::memory_order_relaxed);
        dirty.store(true, std::memory_order_relaxed);
    }

    // 注意：set() 不动 modified。
    //
    // 因为 set() 同时被三条路径使用：地形生成、从存档载入、玩家挖放。
    // 只有第三条才算「改动」。让 set() 自己判断不出来（它不知道调用方是谁），
    // 所以由调用方在真正是玩家改动时显式置位——见 World::setBlockAt。
    //
    // 反过来「让 set() 一律置位、生成后重置」也能work，但那样一旦有人
    // 忘了重置，整个世界的 chunk 都会被写进存档，症状是硬盘突然暴涨，
    // 很难联想到原因。显式置位不会犯这种错。
};

} // namespace world
