// ore_view.cpp —— 为 --ore 截图模式搜索一个「洞壁上有矿」的相机位置
//
// 目的：矿石在地下，默认相机在地表只能看到草地。要肉眼确认矿石真的生成了、
// 贴图正确、和洞穴共存，必须把相机放进洞里、且正对着一片暴露的矿。
//
// 判据（按优先级）：
//   1. 相机所在格必须是空气（在洞里，不是埋在石头里）
//   2. 相机周围 3×3×3 必须大部分是空气（不然视野被石头糊住）
//   3. 视线方向上要有矿块，越多越好
//   4. 相机不能离地表太近（否则光从破口进来，看不出是地下）
//
// 输出：相机坐标 + 朝向 + 该位置看到的矿块数，直接抄进 main.cpp。
#include <cstdio>
#include <cmath>
#include <vector>
#include <algorithm>

#include "chunkgen.h"
#include "terrain.h"

static terrain::Config makeConfig() {
    terrain::Config cfg;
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
    return cfg;
}

int main() {
    terrain::Config cfg = makeConfig();

    struct Best {
        int x, y, z;
        int oreSeen;
        int airAround;
        int depth;
        float yaw, pitch;
    } best{0, 0, 0, -1, 0, 0, 0, 0};

    // 扫描一片区域。范围要够大才能找到「洞里 + 有矿」的组合。
    // 32×32 列 × 地下 40 格 = 约 4 万格，几秒能跑完。
    const int X0 = -160, X1 = 160, Z0 = -160, Z1 = 160;
    const int step = 2;      // 隔格扫，够密了（相机不是像素级敏感）

    long long candidates = 0;

    for (int x = X0; x < X1; x += step) {
        for (int z = Z0; z < Z1; z += step) {
            const int h = terrain::heightAt(x, z, cfg);
            // 只看地下 6~50 格
            for (int y = std::max(2, h - 50); y < h - 6; ++y) {
                // 1. 相机必须在空气里
                if (terrain::isCave(x, y, z, h, cfg)) {
                    // 是洞穴格 → 空气
                } else {
                    continue;   // 实心，不能放相机
                }

                // 2. 周围 5×3×5 的空气比例（视野要开阔）
                int air = 0, total = 0;
                for (int dx = -2; dx <= 2; ++dx) {
                    for (int dz = -2; dz <= 2; ++dz) {
                        for (int dy = -1; dy <= 1; ++dy) {
                            ++total;
                            const int nx = x + dx, ny = y + dy, nz = z + dz;
                            if (ny < 1) continue;
                            const int nh = terrain::heightAt(nx, nz, cfg);
                            if (ny >= nh) { ++air; continue; }
                            if (terrain::isCave(nx, ny, nz, nh, cfg)) ++air;
                        }
                    }
                }
                // 要求至少 55% 是空气，否则相机贴在石头里，画面全是贴面
                if (air * 100 < total * 55) continue;

                // 2b. 封闭性：六个轴向都必须在 14 格内撞到实心块。
                //     这是为了排除「洞穴通到地表」的位置——那种地方拍出来
                //     一半是天空，看不出是地下，也看不清矿脉形状。
                //     第一版没加这条，拍到的是个露天大坑（实测）。
                {
                    const int axis[6][3] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
                    bool enclosed = true;
                    for (int a = 0; a < 6 && enclosed; ++a) {
                        bool hit = false;
                        for (int s = 1; s <= 14; ++s) {
                            const int nx = x + axis[a][0] * s;
                            const int ny = y + axis[a][1] * s;
                            const int nz = z + axis[a][2] * s;
                            if (ny < 1) { hit = true; break; }   // 世界底部算封闭
                            const int nh = terrain::heightAt(nx, nz, cfg);
                            if (ny >= nh) break;                 // 见天空
                            if (!terrain::isCave(nx, ny, nz, nh, cfg)) { hit = true; break; }
                        }
                        if (!hit) enclosed = false;
                    }
                    if (!enclosed) continue;
                }

                // 3. 四个水平方向各数一次矿块（视线方向上 8 格内）
                //    取最多的那个方向作为朝向
                const int dirs[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
                const float yaws[4] = {0.0f, 180.0f, 90.0f, -90.0f};
                int bestDirOre = 0;
                int bestDir = 0;
                for (int d = 0; d < 4; ++d) {
                    int cnt = 0;
                    for (int s = 1; s <= 8; ++s) {
                        for (int off = -2; off <= 2; ++off) {
                            for (int dy = -2; dy <= 2; ++dy) {
                                const int nx = x + dirs[d][0] * s + (dirs[d][1] != 0 ? off : 0);
                                const int nz = z + dirs[d][1] * s + (dirs[d][0] != 0 ? off : 0);
                                const int ny = y + dy;
                                if (ny < 1) continue;
                                const int nh = terrain::heightAt(nx, nz, cfg);
                                if (ny >= nh) continue;
                                if (terrain::oreAt(nx, ny, nz, nh, cfg) != 0) ++cnt;
                            }
                        }
                    }
                    if (cnt > bestDirOre) { bestDirOre = cnt; bestDir = d; }
                }
                if (bestDirOre == 0) continue;

                // 3b. 视线前方必须有遮挡：16 格内撞到实心块。
                //     没有这条，相机可能正对洞穴出口，画面一半是天空——
                //     矿石反而看不清。这是第一版实测出来的问题。
                {
                    bool blocked = false;
                    for (int s = 1; s <= 16 && !blocked; ++s) {
                        const int nx = x + dirs[bestDir][0] * s;
                        const int nz = z + dirs[bestDir][1] * s;
                        const int nh = terrain::heightAt(nx, nz, cfg);
                        if (y >= nh) continue;                  // 这一格在地表以上
                        if (!terrain::isCave(nx, y, nz, nh, cfg)) blocked = true;
                    }
                    if (!blocked) continue;
                }

                ++candidates;
                const int depth = (h - 1) - y;
                if (bestDirOre > best.oreSeen) {
                    best.x = x; best.y = y; best.z = z;
                    best.oreSeen = bestDirOre;
                    best.airAround = air;
                    best.depth = depth;
                    best.yaw = yaws[bestDir];
                    best.pitch = -5.0f;
                }
            }
        }
    }

    std::printf("候选位置 %lld 个\n", candidates);
    if (best.oreSeen <= 0) {
        std::printf("未找到合适位置\n");
        return 1;
    }
    std::printf("最佳位置: (%d, %d, %d)  深度 %d\n", best.x, best.y, best.z, best.depth);
    std::printf("  视线内矿块 %d 个，周围空气 %d/75\n", best.oreSeen, best.airAround);
    std::printf("  yaw=%.0f pitch=%.0f\n", best.yaw, best.pitch);
    std::printf("\nmain.cpp 用：\n");
    std::printf("  oreCamX = %d; oreCamY = %d; oreCamZ = %d;\n", best.x, best.y, best.z);
    std::printf("  oreCamYaw = %.0ff; oreCamPitch = %.0ff;\n", best.yaw, best.pitch);
    return 0;
}
