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

    // 整个 chunk 都在**最高可能地表**之上：全是空气，没有石头可挖。
    // 这个判断很关键：R=16 时竖直有 33 层 chunk，地形只占 5~6 层，
    // 其余 80% 是空 chunk。若不加这一条，每个空 chunk 也要建一遍噪声场
    // （250 次 fbm3），白白多花约 0.04 ms × 21000 块 = 0.9 秒。
    //
    // 上界取 baseHeight + amplitude：heightAt 的输出被 lround 钳在这个范围内
    // （见 terrain.h 的 heightAt），所以 baseY >= 该上界时必然整块在空气里。
    const int maxSurfaceY = cfg.baseHeight + cfg.amplitude;
    if (baseY >= maxSurfaceY) {
        chunk.modified.store(false, std::memory_order_relaxed);
        return;
    }

    // 洞穴噪声场：每 chunk 只算一次粗格点（6×6×6 两套 = 432 次 perlin3），
    // 之后每个方块只是三次线性插值。见 terrain.h 的 CaveField 注释。
    terrain::CaveField caveField;
    const bool caves = cfg.cave.enabled;
    if (caves) caveField.build(baseX, baseY, baseZ, cfg);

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

                // 只有石头层可以被动（挖洞、换矿）。草/泥土/基岩是地形骨架，
                // 一旦允许替换，陡坡处同一列的 hi 在相邻两格可能差十几格，
                // 坡面上就会开出缺口。限定「只动 undergroundBlock」是最稳的约束。
                const bool carvable = (id == cfg.undergroundBlock);

                // ---- 第一步：放矿 ----
                // 顺序很关键，这里是照 Minecraft 的 chunk 生成流水线来的：
                //   fill（噪声填石头）→ surface（表层 + 矿脉）→ carvers（挖洞）
                // 矿石在挖洞**之前**写入，所以洞穴会把矿脉一并挖掉一部分，
                // 于是洞壁上能看到矿石——这正是 MC 里「下洞找矿」的由来。
                //
                // 如果反过来先挖洞再放矿，矿只会出现在实心岩石里，
                // 洞壁上永远干干净净，洞穴就失去了「往下挖的理由」。
                if (carvable) {
                    const uint8_t ore = terrain::oreAt(wx, wy, wz, hi, cfg);
                    if (ore != 0) id = ore;
                }

                // ---- 第二步：挖洞 ----
                // 矿和石头一样可被挖穿（carvable 已经涵盖了两者）：
                // 洞穴挖到矿脉时会吃掉一部分，剩下的矿块就露在洞壁上。
                if (caves && carvable &&
                    caveField.isCaveAt(lx, ly, lz, hi, cfg)) {
                    id = kBlockAir;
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
