// chunkmesh.h —— 由 Chunk 生成顶点数据（纯函数，不依赖 GL，可在任意线程调用）
//
// 网格策略：隐藏面剔除
//   - 邻居在本 chunk 内：是空气才生成该面
//   - 邻居越出本 chunk：查 NeighborFaces（调用方拷入的邻居边缘层）；
//     邻居不存在时视为空气，边缘面照常生成
//
// 顶点格式：pos(3) + uv(2) + layer(1) + light(1) = 7 float
//   layer 是 GL_TEXTURE_2D_ARRAY 的层索引，指向 grass_top / grass_side / grass_bottom。
//   light 是烘焙进顶点的亮度：逐面方向明暗 × 顶点 AO（见 buildChunkVertices）。
//
// 注意：侧面用 grass_side 一张贴图即可 —— 该贴图本身就带了顶部草边
// （第 0~3 行是绿色，第 4 行起是泥土色），所以不必像纯色方案那样拆成两段。
// 这使每个方块回到 6 个面 × 6 顶点 = 36 顶点。
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

#include "chunk.h"

namespace world {

// ---------------- 邻居边界数据 ----------------
// 网格生成需要知道「chunk 外面一格是什么」才能判断边缘面该不该生成，
// 但本模块是纯函数、不认识 World，所以由调用方（World）把邻居的
// **边缘层**拷进来。
//
// 为什么只拷边缘层（每方向 16×16 = 256 字节）而不是整个邻居：
//   整个邻居 4096 字节，6 个就是 24 KB，而且要在锁内拷贝；
//   而网格生成只在越界一格时查邻居，永远只查贴着本 chunk 的那一层。
//   所以只拷边缘层：6 × 256 = 1536 字节，锁持有时间几乎不变。
//
// present[dir] == false 表示邻居不存在 —— 按「视为空气」处理，
// 边缘面照常生成。这就是约定的语义：没邻居就当空气。
struct NeighborFaces {
    static constexpr int kFaceSize = kChunkSize * kChunkSize;   // 256
    static constexpr int kDirCount = 6;

    // 方向顺序与 buildChunkVertices 里的 faces[] 完全一致：
    //   0 +Y  1 -Y  2 +X  3 -X  4 +Z  5 -Z
    // 存「邻居贴着本 chunk 的那一层」：
    //   -X 存邻居 lx=15 层，索引 (ly, lz)
    //   +X 存邻居 lx=0  层，索引 (ly, lz)
    //   -Y 存邻居 ly=15 层，索引 (lx, lz)
    //   +Y 存邻居 ly=0  层，索引 (lx, lz)
    //   -Z 存邻居 lz=15 层，索引 (lx, ly)
    //   +Z 存邻居 lz=0  层，索引 (lx, ly)
    uint8_t face[kDirCount][kFaceSize] = {};
    bool present[kDirCount] = {};

    void clear() {
        std::memset(face, 0, sizeof(face));
        std::memset(present, 0, sizeof(present));
    }

    // 查「本 chunk 局部坐标外面一格」是什么方块。
    // 调用方保证恰好有一个分量越界（面相邻偏移 ±1）。
    uint8_t at(int lx, int ly, int lz) const {
        if (lx < 0)           return present[3] ? face[3][ly * kChunkSize + lz] : kBlockAir;
        if (lx >= kChunkSize) return present[2] ? face[2][ly * kChunkSize + lz] : kBlockAir;
        if (ly < 0)           return present[1] ? face[1][lx * kChunkSize + lz] : kBlockAir;
        if (ly >= kChunkSize) return present[0] ? face[0][lx * kChunkSize + lz] : kBlockAir;
        if (lz < 0)           return present[5] ? face[5][lx * kChunkSize + ly] : kBlockAir;
        return present[4] ? face[4][lx * kChunkSize + ly] : kBlockAir;
    }
};

// 带一圈边壳的邻居数据（18×18×18），给顶点 AO 查询用。
// 面剔除只需要 6 个面层（NeighborFaces），但 AO 还要查棱和角上的方块，
// 所以单独拷一份 18³ 的块数据。索引坐标是「本 chunk 局部坐标」，
// 范围 [-1, kChunkSize]；范围外一律空气（与「邻居不存在视为空气」一致）。
struct ChunkNeighborhood {
    static constexpr int kPadded = kChunkSize + 2;   // 18
    uint8_t blocks[kPadded * kPadded * kPadded] = {};

    void clear() { std::memset(blocks, 0, sizeof(blocks)); }

    static bool inRange(int v) { return v >= -1 && v <= kChunkSize; }
    static int index(int x, int y, int z) {
        return (x + 1) + kPadded * ((y + 1) + kPadded * (z + 1));
    }
    uint8_t at(int x, int y, int z) const {
        if (!inRange(x) || !inRange(y) || !inRange(z)) return kBlockAir;
        return blocks[index(x, y, z)];
    }
    void set(int x, int y, int z, uint8_t id) {
        if (inRange(x) && inRange(y) && inRange(z)) blocks[index(x, y, z)] = id;
    }
};

// 贴图层索引与「方块 → 六面纹理」映射表都搬到了 blocktable.h。
// 原来这里写着 `if (blockId == kBlockGrass) {...} return kLayerGrassBottom;`，
// 加一种方块就得改函数体，而且非草方块六面全部回落成泥土
// （cobblestone.png 因此在 assets 里躺了一个多月没被用上）。
// 现在 layerForFace 直接来自 blocktable.h，本文件不再持有映射规则。

// ---------------- 顶点生成 ----------------
// 顶点坐标用「世界坐标」，所有 chunk 共用一个 model 矩阵（单位矩阵）。
//
// neighbors 为空指针时等价于「所有邻居都不存在」——边缘面全部生成，
// 也就是旧的「边缘面可见」行为。保留这个默认值是为了让自检和老调用点
// 不必都构造 NeighborFaces。
inline void buildChunkVertices(const Chunk& chunk, std::vector<float>& out,
                               const NeighborFaces* neighbors = nullptr,
                               const ChunkNeighborhood* nbhd = nullptr) {
    out.clear();

    const int baseX = chunk.pos.x * kChunkSize;
    const int baseY = chunk.pos.y * kChunkSize;
    const int baseZ = chunk.pos.z * kChunkSize;

    // pos(3) + uv(2) + layer(1) + light(1)
    constexpr int kFloatsPerVertex = 7;

    auto push = [&](float x, float y, float z, float u, float v, float layer, float light) {
        out.push_back(x); out.push_back(y); out.push_back(z);
        out.push_back(u); out.push_back(v);
        out.push_back(layer);
        out.push_back(light);
    };

    out.reserve(256 * 6 * kFloatsPerVertex);

    // 六个方向的邻居偏移
    struct Face { int dx, dy, dz; };
    const Face faces[6] = {
        { 0,  1,  0 },   // 0 +Y
        { 0, -1,  0 },   // 1 -Y
        { 1,  0,  0 },   // 2 +X
        { -1, 0,  0 },   // 3 -X
        { 0,  0,  1 },   // 4 +Z
        { 0,  0, -1 },   // 5 -Z
    };

    // ---- 光照：逐面明暗 × 顶点 AO（Minecraft 风格）----
    // 面方向亮度：顶面最亮、底面最暗、东西（±X）比南北（±Z）略暗。
    // 这与 Minecraft 的经典取值一致：+Y 1.0 / -Y 0.5 / ±X 0.6 / ±Z 0.8。
    const float kFaceShade[6] = { 1.0f, 0.5f, 0.6f, 0.6f, 0.8f, 0.8f };
    // 顶点 AO 四档（0=被两个侧面夹住，最暗；3=完全开阔）
    const float kAoFactor[4] = { 0.50f, 0.66f, 0.83f, 1.0f };
    // 每条面法线方向
    const int kNormal[6][3] = {
        { 0,  1, 0 }, { 0, -1, 0 }, { 1, 0, 0 },
        { -1, 0, 0 }, { 0, 0,  1 }, { 0, 0, -1 },
    };
    // 每个面内两条切线轴（0=X 1=Y 2=Z）：顶点在角上的符号由切线坐标决定
    const int kAxisA[6] = { 0, 0, 1, 1, 0, 0 };
    const int kAxisB[6] = { 2, 2, 2, 2, 1, 1 };

    // 查任意局部坐标是否实心（越界先查带边壳，再退回 NeighborFaces 单面层）
    auto isSolid = [&](int x, int y, int z) -> bool {
        if (x >= 0 && x < kChunkSize && y >= 0 && y < kChunkSize &&
            z >= 0 && z < kChunkSize) {
            return chunk.get(x, y, z) != kBlockAir;
        }
        if (nbhd) return nbhd->at(x, y, z) != kBlockAir;
        if (neighbors) {
            const int out = (x < 0 || x >= kChunkSize) +
                            (y < 0 || y >= kChunkSize) +
                            (z < 0 || z >= kChunkSize);
            if (out == 1) return neighbors->at(x, y, z) != kBlockAir;
        }
        return false;
    };

    // 一个面顶点（相对格子原点给出世界坐标）的光照：
    // 看它前方空气层里「两条切线的相邻格 + 对角格」三个位置，
    // 两个相邻格都实心时最暗（level 0），否则 3 - (s1 + s2 + corner)。
    auto vertexLight = [&](int f, int lx, int ly, int lz,
                           float vx, float vy, float vz) -> float {
        const int cx = lx + kNormal[f][0];
        const int cy = ly + kNormal[f][1];
        const int cz = lz + kNormal[f][2];
        const float local[3] = {
            vx - (float)(baseX + lx),
            vy - (float)(baseY + ly),
            vz - (float)(baseZ + lz),
        };
        const int axA = kAxisA[f], axB = kAxisB[f];
        const int sa = (local[axA] > 0.5f) ? 1 : -1;
        const int sb = (local[axB] > 0.5f) ? 1 : -1;
        int oa[3] = { 0, 0, 0 }; oa[axA] = sa;
        int ob[3] = { 0, 0, 0 }; ob[axB] = sb;
        const bool s1 = isSolid(cx + oa[0], cy + oa[1], cz + oa[2]);
        const bool s2 = isSolid(cx + ob[0], cy + ob[1], cz + ob[2]);
        const bool c  = isSolid(cx + oa[0] + ob[0], cy + oa[1] + ob[1],
                                cz + oa[2] + ob[2]);
        const int level = (s1 && s2)
                              ? 0
                              : 3 - ((s1 ? 1 : 0) + (s2 ? 1 : 0) + (c ? 1 : 0));
        return kFaceShade[f] * kAoFactor[level];
    };

    for (int lx = 0; lx < kChunkSize; ++lx) {
        for (int ly = 0; ly < kChunkSize; ++ly) {
            for (int lz = 0; lz < kChunkSize; ++lz) {
                const uint8_t id = chunk.blocks[blockIndex(lx, ly, lz)];
                if (id == kBlockAir) continue;

                const float fx = (float)(baseX + lx);
                const float fy = (float)(baseY + ly);
                const float fz = (float)(baseZ + lz);

                for (int f = 0; f < 6; ++f) {
                    const int nx = lx + faces[f].dx;
                    const int ny = ly + faces[f].dy;
                    const int nz = lz + faces[f].dz;

                    // 邻居在本 chunk 内：直接查
                    // 越界：查邻居边缘层；邻居不存在则视为空气（边缘面照常生成）
                    if (isSolid(nx, ny, nz)) continue;

                    const float layer = (float)layerForFace(id, f);
                    auto L = [&](float vx, float vy, float vz) {
                        return vertexLight(f, lx, ly, lz, vx, vy, vz);
                    };

                    switch (f) {
                        case 0:   // +Y 顶面
                            push(fx,     fy + 1, fz,     0.0f, 0.0f, layer, L(fx,     fy + 1, fz));
                            push(fx,     fy + 1, fz + 1, 0.0f, 1.0f, layer, L(fx,     fy + 1, fz + 1));
                            push(fx + 1, fy + 1, fz + 1, 1.0f, 1.0f, layer, L(fx + 1, fy + 1, fz + 1));

                            push(fx + 1, fy + 1, fz + 1, 1.0f, 1.0f, layer, L(fx + 1, fy + 1, fz + 1));
                            push(fx + 1, fy + 1, fz,     1.0f, 0.0f, layer, L(fx + 1, fy + 1, fz));
                            push(fx,     fy + 1, fz,     0.0f, 0.0f, layer, L(fx,     fy + 1, fz));
                            break;

                        case 1:   // -Y 底面
                            push(fx,     fy, fz,     0.0f, 1.0f, layer, L(fx,     fy, fz));
                            push(fx + 1, fy, fz,     1.0f, 1.0f, layer, L(fx + 1, fy, fz));
                            push(fx + 1, fy, fz + 1, 1.0f, 0.0f, layer, L(fx + 1, fy, fz + 1));

                            push(fx + 1, fy, fz + 1, 1.0f, 0.0f, layer, L(fx + 1, fy, fz + 1));
                            push(fx,     fy, fz + 1, 0.0f, 0.0f, layer, L(fx,     fy, fz + 1));
                            push(fx,     fy, fz,     0.0f, 1.0f, layer, L(fx,     fy, fz));
                            break;

                        case 2:   // +X
                            // 绕序必须是逆时针（从 +X 外面看）。原来顺序反了，
                            // 开启 GL_CULL_FACE 后这个面会被整个剔掉（出现破洞）。
                            push(fx + 1, fy,     fz + 1, 1.0f, 1.0f, layer, L(fx + 1, fy,     fz + 1));
                            push(fx + 1, fy,     fz,     0.0f, 1.0f, layer, L(fx + 1, fy,     fz));
                            push(fx + 1, fy + 1, fz,     0.0f, 0.0f, layer, L(fx + 1, fy + 1, fz));

                            push(fx + 1, fy + 1, fz,     0.0f, 0.0f, layer, L(fx + 1, fy + 1, fz));
                            push(fx + 1, fy + 1, fz + 1, 1.0f, 0.0f, layer, L(fx + 1, fy + 1, fz + 1));
                            push(fx + 1, fy,     fz + 1, 1.0f, 1.0f, layer, L(fx + 1, fy,     fz + 1));
                            break;

                        case 3:   // -X
                            // 同理，从 -X 外面看必须逆时针
                            push(fx, fy,     fz,     1.0f, 1.0f, layer, L(fx, fy,     fz));
                            push(fx, fy,     fz + 1, 0.0f, 1.0f, layer, L(fx, fy,     fz + 1));
                            push(fx, fy + 1, fz + 1, 0.0f, 0.0f, layer, L(fx, fy + 1, fz + 1));

                            push(fx, fy + 1, fz + 1, 0.0f, 0.0f, layer, L(fx, fy + 1, fz + 1));
                            push(fx, fy + 1, fz,     1.0f, 0.0f, layer, L(fx, fy + 1, fz));
                            push(fx, fy,     fz,     1.0f, 1.0f, layer, L(fx, fy,     fz));
                            break;

                        case 4:   // +Z
                            push(fx,     fy,     fz + 1, 0.0f, 1.0f, layer, L(fx,     fy,     fz + 1));
                            push(fx + 1, fy,     fz + 1, 1.0f, 1.0f, layer, L(fx + 1, fy,     fz + 1));
                            push(fx + 1, fy + 1, fz + 1, 1.0f, 0.0f, layer, L(fx + 1, fy + 1, fz + 1));

                            push(fx + 1, fy + 1, fz + 1, 1.0f, 0.0f, layer, L(fx + 1, fy + 1, fz + 1));
                            push(fx,     fy + 1, fz + 1, 0.0f, 0.0f, layer, L(fx,     fy + 1, fz + 1));
                            push(fx,     fy,     fz + 1, 0.0f, 1.0f, layer, L(fx,     fy,     fz + 1));
                            break;

                        default:  // 5 -Z
                            push(fx + 1, fy,     fz, 0.0f, 1.0f, layer, L(fx + 1, fy,     fz));
                            push(fx,     fy,     fz, 1.0f, 1.0f, layer, L(fx,     fy,     fz));
                            push(fx,     fy + 1, fz, 1.0f, 0.0f, layer, L(fx,     fy + 1, fz));

                            push(fx,     fy + 1, fz, 1.0f, 0.0f, layer, L(fx,     fy + 1, fz));
                            push(fx + 1, fy + 1, fz, 0.0f, 0.0f, layer, L(fx + 1, fy + 1, fz));
                            push(fx + 1, fy,     fz, 0.0f, 1.0f, layer, L(fx + 1, fy,     fz));
                            break;
                    }
                }
            }
        }
    }
}

} // namespace world
