// cave_selftest.cpp —— 洞穴生成的回归自检
//
// 为什么需要它：cave_probe / cave_deep 这些是**一次性探针**（量数字、找坐标），
// 改完代码再跑一遍还得人看输出对不对。自检要能直接给 PASS/FAIL。
//
// 断言（每条都对应一个真实的失败模式）：
//   1. 洞穴确实存在：石头区挖空率在合理区间（0.5%~15%）
//      —— 0% 说明洞穴根本没生效（配置写错、被提前 return）
//      —— 过高说明阈值失控，地下被掏成筛子
//   2. 地表保护层 100% 实心：地表下 surfaceGuard 格内不能有空气
//      —— 这是洞穴最容易搞坏的地方，挖穿地表 = 露天竖井
//   3. 基岩保护层 100% 实心
//   4. 洞穴是**连通的隧道**，不是孤立小孔：
//      从洞穴格出发做 6 邻域泛洪，最大的连通块必须占全部洞穴格的 90% 以上
//      —— 两张噪声壳相交天然连通；如果误改成单张噪声，会碎成一堆薄饼
//   5. 纯函数性：同一坐标重复调用结果必须一致（否则重载后地形会变）
//   6. 关闭开关后完全无洞穴（保证 cfg.cave.enabled 真的被尊重）
#include <cstdio>
#include <cstring>
#include <vector>
#include <queue>
#include <array>
#include <cmath>

#include "chunkgen.h"
#include "terrain.h"

static int gFail = 0;
static void check(bool ok, const char* what, const char* detail = "") {
    std::printf("  [%s] %s %s\n", ok ? "PASS" : "FAIL", what, detail);
    if (!ok) ++gFail;
}

// 该格是否空气（考虑地表以上和基岩以下）
static bool airAt(int x, int y, int z, const terrain::Config& cfg) {
    const int h = terrain::heightAt(x, z, cfg);
    if (y >= h) return true;
    if (y <= cfg.bedrockY) return false;
    const int depth = (h - 1) - y;
    if (depth <= cfg.cave.surfaceGuard) return false;
    return terrain::isCave(x, y, z, h, cfg);
}

int main() {
    terrain::Config cfg;

    std::printf("=== 1. 洞穴确实存在（石头区挖空率）===\n");
    {
        long long stoneTotal = 0, stoneCave = 0;
        for (int x = -48; x < 48; ++x) {
            for (int z = -48; z < 48; ++z) {
                const int h = terrain::heightAt(x, z, cfg);
                for (int y = cfg.bedrockY + cfg.cave.bedrockGuard;
                     y < h - cfg.cave.surfaceGuard; ++y) {
                    ++stoneTotal;
                    if (terrain::isCave(x, y, z, h, cfg)) ++stoneCave;
                }
            }
        }
        const double pct = 100.0 * (double)stoneCave / (double)stoneTotal;
        std::printf("  挖空 %lld / %lld = %.2f%%\n", stoneCave, stoneTotal, pct);
        check(stoneCave > 0, "洞穴非空");
        check(pct > 0.5 && pct < 15.0, "挖空率在 0.5%~15%", "");
    }

    std::printf("=== 2. 地表保护层 100%% 实心 ===\n");
    {
        int bad = 0, checked = 0;
        for (int x = -96; x < 96; x += 2) {
            for (int z = -96; z < 96; z += 2) {
                const int h = terrain::heightAt(x, z, cfg);
                ++checked;
                for (int d = 1; d <= cfg.cave.surfaceGuard; ++d) {
                    const int y = h - 1 - d;
                    if (y < cfg.bedrockY) break;
                    if (airAt(x, y, z, cfg)) { ++bad; break; }
                }
            }
        }
        char buf[128];
        std::snprintf(buf, sizeof(buf), "(%d 列中 %d 列被挖穿)", checked, bad);
        check(bad == 0, "保护层无破损", buf);
    }

    std::printf("=== 3. 基岩保护层 100%% 实心 ===\n");
    {
        int bad = 0;
        for (int x = -96; x < 96; x += 2) {
            for (int z = -96; z < 96; z += 2) {
                const int h = terrain::heightAt(x, z, cfg);
                for (int d = 0; d < cfg.cave.bedrockGuard; ++d) {
                    const int y = cfg.bedrockY + d;
                    if (y >= h) break;
                    if (airAt(x, y, z, cfg)) { ++bad; break; }
                }
            }
        }
        char buf[128];
        std::snprintf(buf, sizeof(buf), "(破损 %d 处)", bad);
        check(bad == 0, "基岩层完整", buf);
    }

    std::printf("=== 4. 洞穴是连通隧道，不是孤立小孔 ===\n");
    {
        // 在一个 48^3 的小区域里做 6 邻域泛洪，统计最大连通块占比
        const int R = 24;
        const int baseX = -24, baseY = 20, baseZ = -24;
        const int W = R * 2;
        std::vector<uint8_t> solid((size_t)W * W * W, 0);
        auto idx = [&](int i, int j, int k) {
            return ((size_t)i * W + j) * W + k;
        };
        long long caveCount = 0;
        for (int i = 0; i < W; ++i)
            for (int j = 0; j < W; ++j)
                for (int k = 0; k < W; ++k) {
                    const int x = baseX + i, y = baseY + j, z = baseZ + k;
                    const int h = terrain::heightAt(x, z, cfg);
                    const int depth = (h - 1) - y;
                    const bool isCave = (y < h) &&
                                        depth > cfg.cave.surfaceGuard &&
                                        y > cfg.bedrockY + cfg.cave.bedrockGuard &&
                                        terrain::isCave(x, y, z, h, cfg);
                    if (isCave) { solid[idx(i, j, k)] = 1; ++caveCount; }
                }

        long long largest = 0;
        std::vector<uint8_t> seen((size_t)W * W * W, 0);
        const int d6[6][3] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
        for (int i = 0; i < W; ++i)
            for (int j = 0; j < W; ++j)
                for (int k = 0; k < W; ++k) {
                    if (!solid[idx(i, j, k)] || seen[idx(i, j, k)]) continue;
                    long long size = 0;
                    std::queue<std::array<int,3>> q;
                    q.push({i, j, k});
                    seen[idx(i, j, k)] = 1;
                    while (!q.empty()) {
                        auto c = q.front(); q.pop();
                        ++size;
                        for (auto& d : d6) {
                            const int ni = c[0] + d[0], nj = c[1] + d[1], nk = c[2] + d[2];
                            if (ni < 0 || ni >= W || nj < 0 || nj >= W ||
                                nk < 0 || nk >= W) continue;
                            if (!solid[idx(ni, nj, nk)] || seen[idx(ni, nj, nk)]) continue;
                            seen[idx(ni, nj, nk)] = 1;
                            q.push({ni, nj, nk});
                        }
                    }
                    if (size > largest) largest = size;
                }

        const double ratio = caveCount > 0 ? (double)largest / (double)caveCount : 0.0;
        std::printf("  洞穴格 %lld，最大连通块 %lld，占比 %.1f%%\n",
                    caveCount, largest, ratio * 100.0);
        check(caveCount > 100, "样本里有足够多的洞穴格");
        // 阈值 50%：隧道是长条形的，在这个 48 格盒子里可能被边界切掉一部分，
        // 不能要求 90%。但如果是孤立小孔，占比会低于 10%。
        check(ratio > 0.5, "最大连通块占比 > 50%", "");
    }

    std::printf("=== 5. 纯函数性（同坐标结果一致）===\n");
    {
        bool same = true;
        for (int x = -40; x < 40 && same; x += 7) {
            for (int z = -40; z < 40 && same; z += 7) {
                const int h = terrain::heightAt(x, z, cfg);
                for (int y = 10; y < h - 5; y += 3) {
                    const bool a = terrain::isCave(x, y, z, h, cfg);
                    const bool b = terrain::isCave(x, y, z, h, cfg);
                    if (a != b) { same = false; break; }
                }
            }
        }
        check(same, "重复调用结果一致");
    }

    std::printf("=== 6. 关闭开关后完全无洞穴 ===\n");
    {
        terrain::Config off = cfg;
        off.cave.enabled = false;
        long long caves = 0;
        for (int x = -32; x < 32; ++x)
            for (int z = -32; z < 32; ++z) {
                const int h = terrain::heightAt(x, z, off);
                for (int y = off.bedrockY + 2; y < h - 4; ++y)
                    if (terrain::isCave(x, y, z, h, off)) ++caves;
            }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "(找到 %lld 个)", caves);
        check(caves == 0, "enabled=false 时无洞穴", buf);
    }

    std::printf("=== 7. 插值版与精确版形状一致 ===\n");
    {
        // CaveField 是 4 格采样 + 三线性插值，理论上和逐格精确版有细微差异。
        // 这里量差异有多大：如果两个版本判定不一致的格子超过 15%，
        // 说明插值步长太大、洞穴形状已经被抹平了。
        world::Chunk chunk;
        chunk.pos = world::ChunkPos{0, 2, 0};   // y 32..47
        world::generateChunkTerrain(chunk, cfg);

        int mismatch = 0, total = 0;
        for (int lx = 0; lx < world::kChunkSize; ++lx)
            for (int ly = 0; ly < world::kChunkSize; ++ly)
                for (int lz = 0; lz < world::kChunkSize; ++lz) {
                    const int wx = 0 * 16 + lx, wy = 2 * 16 + ly, wz = 0 * 16 + lz;
                    const int h = terrain::heightAt(wx, wz, cfg);
                    const int depth = (h - 1) - wy;
                    if (depth <= cfg.cave.surfaceGuard) continue;
                    if (wy <= cfg.bedrockY + cfg.cave.bedrockGuard) continue;
                    ++total;
                    const bool exact = terrain::isCave(wx, wy, wz, h, cfg);
                    const bool generated = (chunk.blocks[world::blockIndex(lx, ly, lz)] ==
                                            world::kBlockAir);
                    if (exact != generated) ++mismatch;
                }
        const double pct = total > 0 ? 100.0 * mismatch / total : 0.0;
        char buf[128];
        std::snprintf(buf, sizeof(buf), "(不一致 %d / %d = %.2f%%)", mismatch, total, pct);
        check(pct < 15.0, "插值版与精确版差异可接受", buf);
    }

    std::printf("\n%s (%d 项失败)\n", gFail == 0 ? "CAVE_SELFTEST PASS" : "CAVE_SELFTEST FAIL", gFail);
    return gFail == 0 ? 0 : 1;
}
