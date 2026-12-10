// ore_probe.cpp —— 矿石生成的候选算法对比
//
// 要回答三个问题：
//   1. 哪种算法既保持纯函数、又便宜？
//   2. 矿脉大小分布像不像「一簇一簇」而不是「均匀撒点」？
//   3. 深度分布合不合理（煤浅、铁深）？
//
// 候选 A：3D 噪声 n > t（正值阈值 → 实心团块）
//   - 纯函数 ✓
//   - 但矿脉需要 3~5 格的细节，必须逐格采样 → 2×fbm3 = 6 次 perlin3/格
//     洞穴那次已经量过：逐格 fbm3 是 0.5ms/chunk，不可接受
//
// 候选 B：cell 内单矿脉中心（Worley / cellular）
//   - 每个 cellSize³ 的格子里放一个矿脉中心，块到中心的距离小于半径就是矿
//   - 纯函数 ✓（哈希只依赖 cell 坐标与种子）
//   - 中心限制在 cell 内部 [r, S-r) 区间 → 一个块最多只受自己 cell 影响 → 1 次哈希/格
//
// 候选 C：粗格点插值（CaveField 那套）
//   - 便宜，但 4 格插值会把 3~5 格的矿脉抹平，只剩大团块
#include <cstdio>
#include <chrono>
#include <cmath>
#include <vector>
#include <queue>
#include <array>
#include <cstring>
#include <algorithm>
#include <numeric>

#include "chunkgen.h"
#include "terrain.h"

// ---------------- 候选 B 的实现（待验证版本）----------------
namespace ore_b {

inline uint32_t hash4(int x, int y, int z, uint32_t seed) {
    uint32_t h = (uint32_t)x * 374761393u
               + (uint32_t)y * 668265263u
               + (uint32_t)z * 2654435761u
               + seed * 1274126177u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

inline float hash01(uint32_t h) {
    return (float)(h & 0xFFFFFFu) / (float)0xFFFFFF;
}

struct OreSpec {
    int      cellSize = 13;
    uint32_t seed     = 0;
    int      minDepth = 5;      // 距地表至少这么深
    int      maxDepth = 60;
    float    radius   = 2.2f;   // 基础半径（格）
    float    density  = 0.55f;  // cell 内真正长出矿脉的概率
};

// 返回 0=不是这个矿，1=是
inline bool oreAt(int wx, int wy, int wz, int surfaceH, const OreSpec& s) {
    const int depth = (surfaceH - 1) - wy;
    if (depth < s.minDepth || depth > s.maxDepth) return false;

    const int S = s.cellSize;
    const int cx = world::floorDiv(wx, S);
    const int cy = world::floorDiv(wy, S);
    const int cz = world::floorDiv(wz, S);

    const uint32_t h = hash4(cx, cy, cz, s.seed);
    // 有些 cell 干脆不长矿脉，制造疏密不均（否则矿脉会像网格一样均匀）
    if (hash01(h) > s.density) return false;

    // 中心限制在 cell 内 [r, S-r)，保证块只受自己 cell 影响
    const int r = (int)std::ceil(s.radius);
    const int span = S - 2 * r;
    if (span <= 0) return false;
    const int lx = (int)((h >> 8)  % (uint32_t)span) + r;
    const int ly = (int)((h >> 14) % (uint32_t)span) + r;
    const int lz = (int)((h >> 20) % (uint32_t)span) + r;
    const float dx = (float)(wx - (cx * S + lx));
    const float dy = (float)(wy - (cy * S + ly));
    const float dz = (float)(wz - (cz * S + lz));
    const float d2 = dx * dx + dy * dy + dz * dz;

    // 半径抖动：同一矿脉内半径随机收缩，边缘才参差不齐，不像球
    const float jitter = 0.72f + 0.56f * hash01(hash4(wx, wy, wz, s.seed ^ 0x9E3779B9u));
    const float rr = s.radius * jitter;
    return d2 < rr * rr;
}

} // namespace ore_b

int main() {
    terrain::Config cfg;
    const int surfaceH0 = terrain::heightAt(0, 0, cfg);

    ore_b::OreSpec coal;
    coal.cellSize = 11; coal.seed = 7001; coal.minDepth = 5;  coal.maxDepth = 55;
    coal.radius = 1.45f; coal.density = 0.95f;

    ore_b::OreSpec iron;
    iron.cellSize = 9; iron.seed = 7002; iron.minDepth = 14; iron.maxDepth = 70;
    iron.radius = 1.15f; iron.density = 0.90f;

    // ---- 1. 成本：只对石头格调用 ----
    const int kChunks = 400;
    long long stoneBlocks = 0, coalBlocks = 0, ironBlocks = 0;

    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kChunks; ++i) {
        world::Chunk c;
        c.pos = world::ChunkPos{ i % 20, 3, i / 20 };
        world::generateChunkTerrain(c, cfg);
        const int baseX = c.pos.x * 16, baseY = c.pos.y * 16, baseZ = c.pos.z * 16;
        for (int lx = 0; lx < 16; ++lx)
            for (int lz = 0; lz < 16; ++lz) {
                const int h = terrain::heightAt(baseX + lx, baseZ + lz, cfg);
                for (int ly = 0; ly < 16; ++ly) {
                    const int wx = baseX + lx, wy = baseY + ly, wz = baseZ + lz;
                    if (c.blocks[world::blockIndex(lx, ly, lz)] != world::kBlockStone) continue;
                    ++stoneBlocks;
                    if (ore_b::oreAt(wx, wy, wz, h, coal)) ++coalBlocks;
                    else if (ore_b::oreAt(wx, wy, wz, h, iron)) ++ironBlocks;
                }
            }
    }
    auto t1 = std::chrono::steady_clock::now();
    const double msWithOre = std::chrono::duration<double, std::milli>(t1 - t0).count() / kChunks;

    // 对照：只生成地形，不做矿石
    auto t2 = std::chrono::steady_clock::now();
    for (int i = 0; i < kChunks; ++i) {
        world::Chunk c;
        c.pos = world::ChunkPos{ i % 20, 3, i / 20 };
        world::generateChunkTerrain(c, cfg);
    }
    auto t3 = std::chrono::steady_clock::now();
    const double msNoOre = std::chrono::duration<double, std::milli>(t3 - t2).count() / kChunks;

    std::printf("石头格 %lld，煤 %lld (%.2f%%)，铁 %lld (%.2f%%)\n",
                stoneBlocks, coalBlocks, 100.0 * coalBlocks / stoneBlocks,
                ironBlocks, 100.0 * ironBlocks / stoneBlocks);
    std::printf("生成耗时: 无矿石 %.3f ms/chunk，含矿石 %.3f ms/chunk（+%.3f，%.1fx）\n",
                msNoOre, msWithOre, msWithOre - msNoOre, msWithOre / msNoOre);

    // ---- 2. 矿脉大小分布（泛洪）----
    // 取一个 48x48 的水平区域，竖直覆盖 y=10..60
    const int X0 = -24, Z0 = -24, Y0 = 8, Y1 = 62;
    const int W = 48;
    std::vector<uint8_t> grid((size_t)W * W * (Y1 - Y0), 0);
    auto gi = [&](int i, int j, int k) { return ((size_t)i * W + j) * (Y1 - Y0) + k; };

    for (int i = 0; i < W; ++i)
        for (int j = 0; j < W; ++j) {
            const int x = X0 + i, z = Z0 + j;
            const int h = terrain::heightAt(x, z, cfg);
            for (int k = 0; k < (Y1 - Y0); ++k) {
                const int y = Y0 + k;
                // 只统计「本来该是石头」的位置（排除洞穴挖空和地表以上）
                const int depth = (h - 1) - y;
                if (depth <= cfg.cave.surfaceGuard) continue;
                if (y <= cfg.bedrockY + cfg.cave.bedrockGuard) continue;
                if (terrain::isCave(x, y, z, h, cfg)) continue;
                if (ore_b::oreAt(x, y, z, h, coal) || ore_b::oreAt(x, y, z, h, iron)) {
                    grid[gi(i, j, k)] = 1;
                }
            }
        }

    std::vector<uint8_t> seen((size_t)W * W * (Y1 - Y0), 0);
    std::vector<int> sizes;
    const int d6[6][3] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
    for (int i = 0; i < W; ++i)
        for (int j = 0; j < W; ++j)
            for (int k = 0; k < (Y1 - Y0); ++k) {
                if (!grid[gi(i, j, k)] || seen[gi(i, j, k)]) continue;
                int size = 0;
                std::queue<std::array<int,3>> q;
                q.push({i, j, k}); seen[gi(i, j, k)] = 1;
                while (!q.empty()) {
                    auto c = q.front(); q.pop(); ++size;
                    for (auto& d : d6) {
                        const int ni = c[0]+d[0], nj = c[1]+d[1], nk = c[2]+d[2];
                        if (ni<0||ni>=W||nj<0||nj>=W||nk<0||nk>=(Y1-Y0)) continue;
                        if (!grid[gi(ni,nj,nk)] || seen[gi(ni,nj,nk)]) continue;
                        seen[gi(ni,nj,nk)] = 1;
                        q.push({ni,nj,nk});
                    }
                }
                sizes.push_back(size);
            }
    std::sort(sizes.begin(), sizes.end());
    if (!sizes.empty()) {
        std::printf("矿脉数 %zu，大小 min=%d p50=%d p90=%d max=%d 平均=%.1f\n",
                    sizes.size(), sizes.front(),
                    sizes[sizes.size()/2], sizes[sizes.size()*9/10], sizes.back(),
                    (double)std::accumulate(sizes.begin(), sizes.end(), 0) / sizes.size());
    }

    // ---- 3. 深度分布 ----
    std::printf("深度分布（相对地表，格）：\n");
    int hist[8] = {};
    for (int i = 0; i < W; ++i)
        for (int j = 0; j < W; ++j) {
            const int x = X0 + i, z = Z0 + j;
            const int h = terrain::heightAt(x, z, cfg);
            for (int k = 0; k < (Y1 - Y0); ++k) {
                if (!grid[gi(i, j, k)]) continue;
                const int depth = (h - 1) - (Y0 + k);
                int bin = depth / 10;
                if (bin < 0) bin = 0;
                if (bin > 7) bin = 7;
                ++hist[bin];
            }
        }
    for (int b = 0; b < 8; ++b)
        std::printf("  %2d-%2d 格: %d\n", b * 10, b * 10 + 9, hist[b]);

    return 0;
}
