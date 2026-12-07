// cave_probe.cpp —— 洞穴生成的三个关键数字
//   1) 挖空比例（决定洞穴多不多）
//   2) 单个 chunk 的生成耗时（决定加载速度）
//   3) 地表是否被挖穿（决定观感）
#include <cstdio>
#include <chrono>
#include <cmath>

#include "chunkgen.h"
#include "terrain.h"

int main() {
    terrain::Config cfg;

    // ---- 1. 一个 chunk 的耗时与挖空比例 ----
    const int kChunks = 400;
    long long caveBlocks = 0;
    long long solidBefore = 0;
    long long totalBlocks = 0;

    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kChunks; ++i) {
        world::Chunk c;
        // 取地表附近的一层 chunk（cy=3 → y 48..63）
        c.pos = world::ChunkPos{i % 20, 3, i / 20};
        world::generateChunkTerrain(c, cfg);
        for (int b = 0; b < world::kChunkVolume; ++b) {
            ++totalBlocks;
            if (c.blocks[b] == world::kBlockAir) ++caveBlocks;
        }
    }
    auto t1 = std::chrono::steady_clock::now();
    const double msPerChunk =
        std::chrono::duration<double, std::milli>(t1 - t0).count() / kChunks;

    std::printf("chunk 生成耗时 = %.3f ms/chunk (%d 个样本)\n", msPerChunk, kChunks);
    std::printf("空气占比 = %.2f%%  (该层本应几乎全实心)\n",
                100.0 * caveBlocks / totalBlocks);

    // ---- 对照：关掉洞穴，同一批 chunk ----
    terrain::Config noCave = cfg;
    noCave.cave.enabled = false;
    long long airNoCave = 0;
    auto t2 = std::chrono::steady_clock::now();
    for (int i = 0; i < kChunks; ++i) {
        world::Chunk c;
        c.pos = world::ChunkPos{i % 20, 3, i / 20};
        world::generateChunkTerrain(c, noCave);
        for (int b = 0; b < world::kChunkVolume; ++b) {
            if (c.blocks[b] == world::kBlockAir) ++airNoCave;
        }
    }
    auto t3 = std::chrono::steady_clock::now();
    const double msPerChunkNoCave =
        std::chrono::duration<double, std::milli>(t3 - t2).count() / kChunks;

    std::printf("关洞穴耗时 = %.3f ms/chunk   空气占比 = %.2f%%\n",
                msPerChunkNoCave, 100.0 * airNoCave / totalBlocks);
    std::printf("洞穴带来的耗时增量 = %.3f ms/chunk (%.1fx)\n",
                msPerChunk - msPerChunkNoCave,
                msPerChunk / (msPerChunkNoCave > 0 ? msPerChunkNoCave : 1));

    // ---- 2. 地表有没有被挖穿 ----
    // 沿地表逐列检查：草方块正下方 4 格内不能出现空气
    int colsChecked = 0, colsHollow = 0;
    for (int x = -128; x < 128; ++x) {
        for (int z = -128; z < 128; ++z) {
            const int h = terrain::heightAt(x, z, cfg);
            ++colsChecked;
            bool hollow = false;
            for (int d = 1; d <= cfg.cave.surfaceGuard && d < h; ++d) {
                if (terrain::isCave(x, h - d, z, h, cfg)) { hollow = true; break; }
            }
            if (hollow) ++colsHollow;
        }
    }
    std::printf("地表保护: 检查 %d 列, 表层被挖穿 %d 列 (%.3f%%)\n",
                colsChecked, colsHollow, 100.0 * colsHollow / colsChecked);

    // ---- 3. 地下挖空率（只看石头区，排除本来就空的地方）----
    long long stoneTotal = 0, stoneCave = 0;
    for (int x = -64; x < 64; ++x) {
        for (int z = -64; z < 64; ++z) {
            const int h = terrain::heightAt(x, z, cfg);
            for (int y = cfg.bedrockY + cfg.cave.bedrockGuard;
                 y < h - cfg.cave.surfaceGuard; ++y) {
                ++stoneTotal;
                if (terrain::isCave(x, y, z, h, cfg)) ++stoneCave;
            }
        }
    }
    std::printf("石头区挖空率 = %.2f%%  (%lld / %lld)\n",
                100.0 * stoneCave / (stoneTotal ? stoneTotal : 1),
                stoneCave, stoneTotal);

    return 0;
}
