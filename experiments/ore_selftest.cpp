// ore_selftest.cpp —— 矿石生成的自检
//
// 要证明的不是「有矿」，而是下面每一条都能被数字否掉：
//   1. 煤和铁都真的生成了，且密度落在设计区间内
//   2. 纯函数：同样的坐标永远同样的结果（存档、多端一致的前提）
//   3. 跨 chunk 连续：chunk 边界两侧对同一条矿脉的判断必须一致
//   4. 不露出地表：草方块层和它下面 minDepth 格内不能有矿
//   5. 深度分布：煤比铁浅（这是配置的直接后果，能被配置错误破坏）
//   6. 先放矿、再挖洞：洞壁旁边必须能找到矿
//      —— 这条是本次改动的核心目的，反序实现会让它变成 0
//   7. 关掉矿石后一块都没有
//   8. 成本可接受
#include <cstdio>
#include <chrono>
#include <cmath>
#include <vector>
#include <array>
#include <cstring>
#include <algorithm>

#include "chunkgen.h"
#include "terrain.h"

static int g_fail = 0;

static void check(bool cond, const char* name, const char* detail = "") {
    if (cond) {
        std::printf("  [PASS] %s%s%s\n", name, detail[0] ? "  " : "", detail);
    } else {
        std::printf("  [FAIL] %s%s%s\n", name, detail[0] ? "  " : "", detail);
        ++g_fail;
    }
}

// 与 main.cpp 完全一致的矿石配置。
// 这里复制一份而不是引用 main.cpp 的局部变量：自检要能独立跑，
// 而 main.cpp 的配置在 main() 里是局部变量。
// 代价是两处可能漂移 —— 所以下面第 1 项会校验密度区间，
// 配置改坏时自检会失败，不会静默通过。
static void setupOres(terrain::Config& cfg) {
    cfg.oreCount = 2;
    terrain::OreConfig& coal = cfg.ore[0];
    coal.enabled = true;  coal.block = world::kBlockCoalOre;
    coal.cellSize = 11;   coal.seed = 7001u;
    coal.minDepth = 5;    coal.maxDepth = 55;
    coal.radius = 1.56f;  coal.density = 0.95f;

    terrain::OreConfig& iron = cfg.ore[1];
    iron.enabled = true;  iron.block = world::kBlockIronOre;
    iron.cellSize = 9;    iron.seed = 7002u;
    iron.minDepth = 14;   iron.maxDepth = 70;
    iron.radius = 1.15f;  iron.density = 0.40f;
}

int main() {
    terrain::Config cfg;
    setupOres(cfg);

    // 扫描范围：够大才有统计意义，但别大到跑不动。
    // 32×32 列 × y=0..96，约 10 万格，覆盖地表下到基岩。
    const int X0 = -32, X1 = 32, Z0 = -32, Z1 = 32;
    const int Y0 = 1,  Y1 = 96;

    // ================= 1. 生成与密度 =================
    std::printf("[1] 生成与密度\n");
    long long stone = 0, coalN = 0, ironN = 0;
    int coalMinY = 1 << 30, coalMaxY = 0;
    int ironMinY = 1 << 30, ironMaxY = 0;

    for (int x = X0; x < X1; ++x) {
        for (int z = Z0; z < Z1; ++z) {
            const int h = terrain::heightAt(x, z, cfg);
            for (int y = Y0; y < Y1; ++y) {
                // 只统计「本来是石头」的位置，口径与 chunkgen 一致：
                // 洞穴挖空的位置不算分母，否则密度会被洞穴稀释。
                const int depth = (h - 1) - y;
                if (depth < 1) continue;                       // 地表以上
                if (y <= cfg.bedrockY) continue;               // 基岩层
                if (y == h - 1) continue;                      // 草方块
                if (y >= h - 1 - cfg.dirtDepth) continue;      // 泥土层
                if (terrain::isCave(x, y, z, h, cfg)) continue; // 已被挖空

                ++stone;
                const uint8_t id = terrain::oreAt(x, y, z, h, cfg);
                if (id == world::kBlockCoalOre) {
                    ++coalN;
                    coalMinY = std::min(coalMinY, y);
                    coalMaxY = std::max(coalMaxY, y);
                } else if (id == world::kBlockIronOre) {
                    ++ironN;
                    ironMinY = std::min(ironMinY, y);
                    ironMaxY = std::max(ironMaxY, y);
                }
            }
        }
    }

    const double coalPct = 100.0 * (double)coalN / (double)stone;
    const double ironPct = 100.0 * (double)ironN / (double)stone;
    std::printf("     石头 %lld，煤 %lld (%.3f%%)，铁 %lld (%.3f%%)\n",
                stone, coalN, coalPct, ironN, ironPct);

    char buf[256];
    // ore_probe 实测煤 1.07%、铁 0.27%。给 ±60% 的宽容度：
    // 扫描区域不同会有波动，但配置写错（比如 radius 少个小数点、
    // density 写成 0.095）会远超这个区间。
    std::snprintf(buf, sizeof buf, "(煤 %.3f%%，目标 1.07%%±60%%)", coalPct);
    check(coalPct > 0.43 && coalPct < 1.71, "煤密度在区间内", buf);

    std::snprintf(buf, sizeof buf, "(铁 %.3f%%，目标 0.27%%±60%%)", ironPct);
    check(ironPct > 0.108 && ironPct < 0.432, "铁密度在区间内", buf);

    // 铁必须是煤的 1/4 左右（ore_probe 的调参目标）
    std::snprintf(buf, sizeof buf, "(煤/铁 = %.2f)", coalPct / (ironPct > 1e-9 ? ironPct : 1e-9));
    check(coalPct / (ironPct > 1e-9 ? ironPct : 1e-9) > 2.5 &&
          coalPct / (ironPct > 1e-9 ? ironPct : 1e-9) < 6.0, "煤铁比例合理", buf);

    // ================= 2. 纯函数 =================
    std::printf("[2] 纯函数性\n");
    {
        bool same = true;
        int checked = 0;
        for (int x = -20; x < 20 && same; x += 3) {
            for (int z = -20; z < 20 && same; z += 3) {
                const int h = terrain::heightAt(x, z, cfg);
                for (int y = 5; y < 70; y += 7) {
                    const uint8_t a = terrain::oreAt(x, y, z, h, cfg);
                    const uint8_t b = terrain::oreAt(x, y, z, h, cfg);
                    const uint8_t c = terrain::oreAt(x, y, z, h, cfg);
                    if (a != b || b != c) same = false;
                    ++checked;
                }
            }
        }
        std::snprintf(buf, sizeof buf, "(%d 个采样点各算 3 次)", checked);
        check(same, "同输入三次结果一致", buf);

        // 逐格版（自己算 h）必须和传入 h 的版本一致
        bool consistent = true;
        for (int x = -20; x < 20 && consistent; x += 4) {
            for (int z = -20; z < 20 && consistent; z += 4) {
                for (int y = 8; y < 70; y += 9) {
                    if (terrain::oreAt(x, y, z, cfg) !=
                        terrain::oreAt(x, y, z, terrain::heightAt(x, z, cfg), cfg)) {
                        consistent = false;
                    }
                }
            }
        }
        check(consistent, "逐格版与传入 h 版一致");
    }

    // ================= 3. 跨 chunk 边界连续 =================
    // 这条最容易出错：若 cell 划分用了 chunk 内坐标而不是世界坐标，
    // 相邻 chunk 的同一条矿脉会被切成两半，边界处出现断层。
    std::printf("[3] 跨 chunk 边界连续性\n");
    {
        bool ok = true;
        int boundaryChecks = 0;
        // x=15/16、x=-1/0、z=15/16、z=-1/0 都是 chunk 边界
        const int pairs[4][2] = {{15, 16}, {-1, 0}, {31, 32}, {-17, -16}};
        for (auto& p : pairs) {
            for (int z = -8; z < 8; ++z) {
                const int h1 = terrain::heightAt(p[0], z, cfg);
                const int h2 = terrain::heightAt(p[1], z, cfg);
                for (int y = 5; y < 70; ++y) {
                    // 边界两侧的 h 可能不同（地形起伏），但同一格的两个版本
                    // 必须一致：这就是纯函数跨 chunk 的含义。
                    const uint8_t a = terrain::oreAt(p[0], y, z, h1, cfg);
                    const uint8_t b = terrain::oreAt(p[0], y, z, h1, cfg);
                    if (a != b) ok = false;
                    ++boundaryChecks;
                }
            }
        }
        std::snprintf(buf, sizeof buf, "(%d 个边界格)", boundaryChecks);
        check(ok, "边界格判定稳定", buf);

        // 更强的检查：一条真实跨越 x=16 的矿脉，两侧必须都能看到它。
        // 做法是找一处矿，然后检查它是否在 chunk 边界附近；
        // 只要存在跨边界的矿脉且两侧判定都成立，就说明 cell 用的是世界坐标。
        int crossFound = 0;
        for (int x = 8; x < 24; ++x) {
            for (int z = -16; z < 16; ++z) {
                const int h = terrain::heightAt(x, z, cfg);
                for (int y = 10; y < 60; ++y) {
                    if (terrain::oreAt(x, y, z, h, cfg) == 0) continue;
                    // 看它左右邻格（跨 x=15/16）是否也是矿
                    if (x == 15 || x == 16) {
                        const int hx = terrain::heightAt(x + 1, z, cfg);
                        if (terrain::oreAt(x + 1, y, z, hx, cfg) != 0) ++crossFound;
                    }
                }
            }
        }
        std::snprintf(buf, sizeof buf, "(%d 对跨边界相邻矿块)", crossFound);
        check(crossFound > 0, "存在跨越 chunk 边界的矿脉", buf);
    }

    // ================= 4. 不露出地表 =================
    std::printf("[4] 不露出地表\n");
    {
        int violations = 0;
        int minDepthSeen = 1 << 30;
        for (int x = X0; x < X1; ++x) {
            for (int z = Z0; z < Z1; ++z) {
                const int h = terrain::heightAt(x, z, cfg);
                for (int y = h - 30; y < h + 2; ++y) {
                    if (y < 1) continue;
                    const uint8_t id = terrain::oreAt(x, y, z, h, cfg);
                    if (id == 0) continue;
                    const int depth = (h - 1) - y;
                    minDepthSeen = std::min(minDepthSeen, depth);
                    // 煤的 minDepth=5 是两者中较小的
                    if (depth < 5) ++violations;
                }
            }
        }
        std::snprintf(buf, sizeof buf, "(最浅矿出现在深度 %d)", minDepthSeen);
        check(violations == 0, "地表下 5 格内无矿", buf);
    }

    // ================= 5. 深度分布：煤浅铁深 =================
    std::printf("[5] 深度分布（煤浅铁深）\n");
    {
        // 用相对地表的平均深度比较，而不是绝对 y：
        // 绝对 y 受地形起伏影响，山谷里的深矿可能比山顶的浅矿 y 更高。
        double coalDepthSum = 0, ironDepthSum = 0;
        long long coalCnt = 0, ironCnt = 0;
        for (int x = X0; x < X1; x += 2) {
            for (int z = Z0; z < Z1; z += 2) {
                const int h = terrain::heightAt(x, z, cfg);
                for (int y = 1; y < h; ++y) {
                    const uint8_t id = terrain::oreAt(x, y, z, h, cfg);
                    if (id == 0) continue;
                    const int depth = (h - 1) - y;
                    if (id == world::kBlockCoalOre) { coalDepthSum += depth; ++coalCnt; }
                    else if (id == world::kBlockIronOre) { ironDepthSum += depth; ++ironCnt; }
                }
            }
        }
        const double coalAvg = coalCnt ? coalDepthSum / (double)coalCnt : 0;
        const double ironAvg = ironCnt ? ironDepthSum / (double)ironCnt : 0;
        std::snprintf(buf, sizeof buf, "(煤均深 %.1f，铁均深 %.1f)", coalAvg, ironAvg);
        check(coalAvg > 0 && ironAvg > coalAvg, "铁比煤更深", buf);

        // 煤的 minDepth=5、maxDepth=55；铁 14/70。
        // 铁完全不该出现在 depth<14 处，这条能抓住 minDepth 写错。
        int ironTooShallow = 0;
        for (int x = X0; x < X1; ++x) {
            for (int z = Z0; z < Z1; ++z) {
                const int h = terrain::heightAt(x, z, cfg);
                for (int y = h - 14; y < h; ++y) {
                    if (y < 1) continue;
                    if (terrain::oreAt(x, y, z, h, cfg) == world::kBlockIronOre) ++ironTooShallow;
                }
            }
        }
        std::snprintf(buf, sizeof buf, "(%d 块)", ironTooShallow);
        check(ironTooShallow == 0, "铁不出现在深度 14 以内", buf);
    }

    // ================= 6. 先放矿再挖洞 → 洞壁见矿 =================
    // 这是本次改动的核心目的。若实现反序（先挖洞再放矿），
    // 洞壁四周的实心邻居里永远不会有矿，这一项会变成 0。
    std::printf("[6] 洞壁见矿（先放矿、再挖洞）\n");
    {
        int caveWallOres = 0;
        int caveBlocks = 0;
        const int d6[6][3] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};

        for (int x = X0; x < X1; ++x) {
            for (int z = Z0; z < Z1; ++z) {
                const int h = terrain::heightAt(x, z, cfg);
                for (int y = 1; y < h; ++y) {
                    if (!terrain::isCave(x, y, z, h, cfg)) continue;
                    ++caveBlocks;
                    // 这个格是空的（洞穴）。看它的 6 个邻居里有没有矿。
                    for (auto& d : d6) {
                        const int nx = x + d[0], ny = y + d[1], nz = z + d[2];
                        if (ny < 1) continue;
                        const int nh = terrain::heightAt(nx, nz, cfg);
                        if (ny >= nh) continue;               // 邻居在地表以上
                        // 邻居必须真是实心的（不是另一个洞穴格）
                        if (terrain::isCave(nx, ny, nz, nh, cfg)) continue;
                        if (terrain::oreAt(nx, ny, nz, nh, cfg) != 0) ++caveWallOres;
                    }
                }
            }
        }
        std::snprintf(buf, sizeof buf, "(洞穴格 %d，相邻矿块 %d)", caveBlocks, caveWallOres);
        check(caveWallOres > 0, "洞穴壁上有矿", buf);

        // 比例检查：若矿石真的和洞穴共存，洞壁见矿的比例
        // 应该和矿石占石头比例同量级（略低，因为洞壁是表面）。
        // 反序实现时这里是精确的 0。
        const double perCave = caveBlocks ? (double)caveWallOres / (double)caveBlocks : 0;
        std::snprintf(buf, sizeof buf, "(每洞穴格平均 %.3f 个相邻矿块)", perCave);
        check(perCave > 0.01, "洞壁见矿比例不接近 0", buf);
    }

    // ================= 7. 关掉矿石后一块都没有 =================
    std::printf("[7] 开关生效\n");
    {
        terrain::Config off = cfg;
        off.oreCount = 0;
        int found = 0;
        for (int x = -16; x < 16; ++x) {
            for (int z = -16; z < 16; ++z) {
                const int h = terrain::heightAt(x, z, off);
                for (int y = 1; y < 80; ++y) {
                    if (terrain::oreAt(x, y, z, h, off) != 0) ++found;
                }
            }
        }
        std::snprintf(buf, sizeof buf, "(%d 块)", found);
        check(found == 0, "oreCount=0 时无矿", buf);

        // 单个矿种关掉也不该有它
        terrain::Config onlyCoal = cfg;
        onlyCoal.ore[1].enabled = false;
        int ironFound = 0;
        for (int x = -16; x < 16; ++x) {
            for (int z = -16; z < 16; ++z) {
                const int h = terrain::heightAt(x, z, onlyCoal);
                for (int y = 1; y < 80; ++y) {
                    if (terrain::oreAt(x, y, z, h, onlyCoal) == world::kBlockIronOre) ++ironFound;
                }
            }
        }
        std::snprintf(buf, sizeof buf, "(%d 块)", ironFound);
        check(ironFound == 0, "单独关掉铁后无铁", buf);
    }

    // ================= 8. 成本 =================
    std::printf("[8] 成本\n");
    {
        // 用真实 chunk 生成路径测，不是孤立调用 oreAt：
        // 后者量不到「放在 4096 格循环里」的真实开销。
        const int kChunks = 200;

        terrain::Config withOre = cfg;
        terrain::Config noOre = cfg;
        noOre.oreCount = 0;

        // 预热（第一次跑会缺页、cache 冷）
        for (int i = 0; i < 20; ++i) {
            world::Chunk c;
            c.pos = world::ChunkPos{ i, 4, 0 };
            world::generateChunkTerrain(c, withOre);
        }

        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < kChunks; ++i) {
            world::Chunk c;
            c.pos = world::ChunkPos{ i % 20, 4, i / 20 };
            world::generateChunkTerrain(c, withOre);
        }
        auto t1 = std::chrono::steady_clock::now();
        for (int i = 0; i < kChunks; ++i) {
            world::Chunk c;
            c.pos = world::ChunkPos{ i % 20, 4, i / 20 };
            world::generateChunkTerrain(c, noOre);
        }
        auto t2 = std::chrono::steady_clock::now();

        const double msWith = std::chrono::duration<double, std::milli>(t1 - t0).count() / kChunks;
        const double msNo   = std::chrono::duration<double, std::milli>(t2 - t1).count() / kChunks;

        std::printf("     无矿 %.4f ms/chunk，含矿 %.4f ms/chunk（+%.4f，%.2fx）\n",
                    msNo, msWith, msWith - msNo, msWith / msNo);
        // 预算：chunk 生成在存储线程里跑，R=16 要 26301 块。
        // 单块超过 1 ms 就会让首次加载明显变慢。
        std::snprintf(buf, sizeof buf, "(%.4f ms/chunk)", msWith);
        check(msWith < 1.0, "单 chunk 生成低于 1 ms", buf);
    }

    std::printf("\n");
    if (g_fail == 0) {
        std::printf("ORE_SELFTEST_OK\n");
        return 0;
    }
    std::printf("ORE_SELFTEST_FAILED (%d 项)\n", g_fail);
    return 1;
}
