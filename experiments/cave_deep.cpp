// cave_deep.cpp —— 找一个「深且封闭」的洞穴空腔用于截图
// 要求：5x3x5 空间大部分是空气，但 7x5x7 外圈几乎全实心（封闭洞穴，看不到天空）
#include <cstdio>
#include "terrain.h"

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

    int bestScore = -1;
    int bx = 0, by = 0, bz = 0;

    for (int x = -240; x <= 240; x += 2) {
        for (int z = -240; z <= 240; z += 2) {
            const int h = terrain::heightAt(x, z, cfg);
            // 只找深洞：地表下 18 格以上，且绝对高度不超过 45
            for (int y = cfg.bedrockY + 5; y < h - 18 && y <= 45; ++y) {
                if (!airAt(x, y, z, cfg)) continue;

                int inner = 0;
                for (int dx = -2; dx <= 2; ++dx)
                    for (int dz = -2; dz <= 2; ++dz)
                        for (int dy = -1; dy <= 1; ++dy)
                            if (airAt(x + dx, y + dy, z + dz, cfg)) ++inner;

                // 外圈必须封闭：7x5x7 壳上不能有太多空气（否则能看到地表天空）
                int outerAir = 0;
                for (int dx = -3; dx <= 3; ++dx)
                    for (int dz = -3; dz <= 3; ++dz)
                        for (int dy = -2; dy <= 2; ++dy) {
                            const bool onShell = (dx == -3 || dx == 3 || dy == -2 ||
                                                  dy == 2 || dz == -3 || dz == 3);
                            if (onShell && airAt(x + dx, y + dy, z + dz, cfg)) ++outerAir;
                        }

                const int score = inner * 3 - outerAir * 2;
                if (inner >= 45 && score > bestScore) {
                    bestScore = score;
                    bx = x; by = y; bz = z;
                }
            }
        }
    }
    std::printf("deep x=%d y=%d z=%d score=%d surface=%d depth=%d\n",
                bx, by, bz, bestScore, terrain::heightAt(bx, bz, cfg),
                terrain::heightAt(bx, bz, cfg) - 1 - by);
    return 0;
}
