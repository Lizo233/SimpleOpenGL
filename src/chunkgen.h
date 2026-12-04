// chunkgen.h —— 单个 chunk 的地形生成（纯函数，不碰 GL / 不加锁）
//
// 为什么单独抽出来：地形生成既被 World 用（同步路径、自检），
// 也被 ChunkStorage 的存储线程用（异步路径：库里没有就现生成）。
// 两处各写一份必然漂移，所以只留这一个实现。
//
// 线程安全：不碰任何共享状态，只往传进来的 Chunk 里写。
// 调用方自己保证这个 Chunk 不被别人同时访问。
#pragma once

#include "chunk.h"
#include "terrain.h"

namespace world {

// 噪声地形：每列的地表高度由 terrain::heightAt 按世界坐标算出，
// 从基岩层 cfg.bedrockY 一路填到地表（h 本身是空气，h-1 是草方块）。
// 只填充这个 chunk 自己范围内的方块，不涉及邻居（符合「Chunk 只管 Chunk」）。
//
// 高度必须按「世界坐标」算而不是「chunk 内坐标」：相邻 chunk 的边缘列
// 只有用同一个世界坐标才能得到同一个高度，否则接缝处会错开一格。
//
// 性能：高度计算提到 ly 循环外，每列只算一次（每 chunk 256 次），
// 而不是每个方块算一次（4096 次）。
inline void generateChunkTerrain(Chunk& chunk, const terrain::Config& cfg) {
    const int baseX = chunk.pos.x * kChunkSize;
    const int baseY = chunk.pos.y * kChunkSize;
    const int baseZ = chunk.pos.z * kChunkSize;

    // 整个 chunk 都在基岩层之下或地表之上：直接跳过，不必逐列判断
    if (baseY + kChunkSize <= cfg.bedrockY) {
        chunk.modified.store(false, std::memory_order_relaxed);
        return;
    }

    for (int lx = 0; lx < kChunkSize; ++lx) {
        const int wx = baseX + lx;
        for (int lz = 0; lz < kChunkSize; ++lz) {
            const int wz = baseZ + lz;

            // 该列实心区间 [lo, hi)，来自 terrain 的唯一来源
            int lo = 0, hi = 0;
            terrain::columnRange(wx, wz, cfg, lo, hi);

            // 转成 chunk 内的 ly 区间，并裁剪到这个 chunk 的竖直范围
            int ly0 = lo - baseY;
            int ly1 = hi - baseY;          // 开区间
            if (ly0 < 0) ly0 = 0;
            if (ly1 > kChunkSize) ly1 = kChunkSize;

            for (int ly = ly0; ly < ly1; ++ly) {
                const int wy = baseY + ly;

                // 分层（由上到下）：
                //   hi-1            草方块（地表，永远是实心列的最顶层）
                //   hi-2 ~ hi-1-d   泥土（d = cfg.dirtDepth）
                //   bedrockY        基岩（最底一层，挖不动）
                //   其余            石头
                //
                // 用 wy 而不是 ly 判断，是为了让分层跟着「世界高度」走：
                // 相邻 chunk 的边缘列只有用同一个世界坐标才接得上，
                // 否则 chunk 边界会出现土层错位的横线。
                //
                // 两条容易写错的地方，都是实测出来的：
                //  1. 泥土的边界必须是 >= 而不是 >。泥土占 hi-2 .. hi-1-d 共 d 层；
                //     写成 > 只覆盖 hi-2 .. hi-1-d+1，正好少一层
                //     （配置 d=3 实际只有 2 层泥土）。
                //  2. 基岩必须第一个判。低洼处 hi 可能低到 hi-1-d <= bedrockY，
                //     泥土的条件会先把基岩层吃掉，y=0 就变成泥土了。
                uint8_t id;
                if (wy <= cfg.bedrockY) {
                    id = cfg.baseBlock;
                } else if (wy == hi - 1) {
                    id = kBlockGrass;
                } else if (wy >= hi - 1 - cfg.dirtDepth) {
                    id = cfg.surfaceBlock;
                } else {
                    id = cfg.undergroundBlock;
                }
                chunk.set(lx, ly, lz, id);
            }
        }
    }

    // 生成过程本身不算「玩家改动」——否则每个 chunk 都会被写进存档，
    // R=16 时要存 26301 块 × 4096 字节 = 103 MB，全是噪声的冗余副本。
    chunk.modified.store(false, std::memory_order_relaxed);
}

} // namespace world
