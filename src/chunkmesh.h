// chunkmesh.h —— 由 Chunk 生成顶点数据（纯函数，不依赖 GL，可在任意线程调用）
//
// 网格策略：隐藏面剔除
//   - 邻居在本 chunk 内：是空气才生成该面
//   - 邻居越出本 chunk：一律生成（按约定「边缘面暂时可见」）
//     这样每个 chunk 的边界处会有多余的面，但不必查邻居区块，
//     等以后做跨区块邻居查询再优化。
//
// 顶点格式：pos(3) + color(3)，与现有着色器一致。
#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

#include "chunk.h"

namespace world {

// ---------------- 配色 ----------------
// 取自 assets/textures 里 grass_* 的实际平均色
inline constexpr glm::vec3 kGrassColor(109.0f / 255.0f, 147.0f / 255.0f, 34.0f / 255.0f);
inline constexpr glm::vec3 kDirtColor (111.0f / 255.0f,  87.0f / 255.0f, 56.0f / 255.0f);

// 侧面草边占方块高度的比例
inline constexpr float kGrassEdge = 0.22f;

// 确定性明暗扰动：按世界坐标哈希，保证分块前后视觉一致。
// 幅度必须很小，稍大整片地面就像棋盘。
inline float blockShade(int wx, int wz) {
    uint32_t h = (uint32_t)(wx * 73856093) ^ (uint32_t)(wz * 19349663);
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return 0.98f + (float)(h & 0xFFFF) / 65535.0f * 0.04f;   // [0.98, 1.02]
}

// ---------------- 顶点生成 ----------------
// 顶点坐标用「世界坐标」，这样所有 chunk 共用一个 model 矩阵（单位矩阵），
// 不必为每个 chunk 设 uniform。
inline void buildChunkVertices(const Chunk& chunk, std::vector<float>& out) {
    out.clear();

    const int baseX = chunk.pos.x * kChunkSize;
    const int baseY = chunk.pos.y * kChunkSize;
    const int baseZ = chunk.pos.z * kChunkSize;

    auto push = [&](float x, float y, float z, const glm::vec3& c) {
        out.push_back(x); out.push_back(y); out.push_back(z);
        out.push_back(c.r); out.push_back(c.g); out.push_back(c.b);
    };

    // 预分配：经验值，单 chunk 实心地面约 600 顶点 × 6 float
    out.reserve(1024 * 6);

    for (int lx = 0; lx < kChunkSize; ++lx) {
        for (int ly = 0; ly < kChunkSize; ++ly) {
            for (int lz = 0; lz < kChunkSize; ++lz) {
                const uint8_t id = chunk.blocks[blockIndex(lx, ly, lz)];
                if (id == kBlockAir) continue;

                // 世界坐标（方块占据 [wx, wx+1] 区间）
                const int wx = baseX + lx;
                const int wy = baseY + ly;
                const int wz = baseZ + lz;
                const float fx = (float)wx;
                const float fy = (float)wy;
                const float fz = (float)wz;

                const float shade = blockShade(wx, wz);
                const glm::vec3 grass = kGrassColor * shade;
                const glm::vec3 dirt  = kDirtColor  * shade;

                // 六个方向：(dx,dy,dz) 与对应颜色
                // 顶面用草色，底面与侧面用泥土色（侧面另加草边）
                struct Face { int dx, dy, dz; };
                const Face faces[6] = {
                    { 0,  1,  0 },   // +Y 顶
                    { 0, -1,  0 },   // -Y 底
                    { 1,  0,  0 },   // +X
                    { -1, 0,  0 },   // -X
                    { 0,  0,  1 },   // +Z
                    { 0,  0, -1 },   // -Z
                };

                for (int f = 0; f < 6; ++f) {
                    const int nx = lx + faces[f].dx;
                    const int ny = ly + faces[f].dy;
                    const int nz = lz + faces[f].dz;

                    // 越界 => get 返回空气 => 生成面（边缘可见策略）
                    if (chunk.get(nx, ny, nz) != kBlockAir) continue;

                    if (f == 0) {
                        // ---- 顶面（+Y）：草绿 ----
                        push(fx,     fy + 1, fz,     grass);
                        push(fx,     fy + 1, fz + 1, grass);
                        push(fx + 1, fy + 1, fz + 1, grass);

                        push(fx + 1, fy + 1, fz + 1, grass);
                        push(fx + 1, fy + 1, fz,     grass);
                        push(fx,     fy + 1, fz,     grass);
                    } else if (f == 1) {
                        // ---- 底面（-Y）：泥土 ----
                        push(fx,     fy, fz,     dirt);
                        push(fx + 1, fy, fz,     dirt);
                        push(fx + 1, fy, fz + 1, dirt);

                        push(fx + 1, fy, fz + 1, dirt);
                        push(fx,     fy, fz + 1, dirt);
                        push(fx,     fy, fz,     dirt);
                    } else {
                        // ---- 侧面：上沿草边 + 下方泥土 ----
                        // 按方向确定四边形的两个水平端点 a->b（保证外法线为 CCW）
                        float ax, az, bx, bz;
                        if (f == 2) {        // +X：a=(z0) b=(z1)
                            ax = fx + 1; az = fz;     bx = fx + 1; bz = fz + 1;
                        } else if (f == 3) { // -X：a=(z1) b=(z0)
                            ax = fx;     az = fz + 1; bx = fx;     bz = fz;
                        } else if (f == 4) { // +Z：a=(x1) b=(x0)
                            ax = fx + 1; az = fz + 1; bx = fx;     bz = fz + 1;
                        } else {             // -Z：a=(x0) b=(x1)
                            ax = fx;     az = fz;     bx = fx + 1; bz = fz;
                        }

                        const float yTop = fy + 1.0f;
                        const float yMid = fy + 1.0f - kGrassEdge;
                        const float yBot = fy;

                        // 上段：草边
                        push(ax, yTop, az, grass);
                        push(bx, yTop, bz, grass);
                        push(bx, yMid, bz, grass);

                        push(bx, yMid, bz, grass);
                        push(ax, yMid, az, grass);
                        push(ax, yTop, az, grass);

                        // 下段：泥土
                        push(ax, yMid, az, dirt);
                        push(bx, yMid, bz, dirt);
                        push(bx, yBot, bz, dirt);

                        push(bx, yBot, bz, dirt);
                        push(ax, yBot, az, dirt);
                        push(ax, yMid, az, dirt);
                    }
                }
            }
        }
    }
}

} // namespace world
