// chunkmesh.h —— 由 Chunk 生成顶点数据（纯函数，不依赖 GL，可在任意线程调用）
//
// 网格策略：隐藏面剔除
//   - 邻居在本 chunk 内：是空气才生成该面
//   - 邻居越出本 chunk：查 NeighborFaces（调用方拷入的邻居边缘层）；
//     邻居不存在时视为空气，边缘面照常生成
//
// 顶点格式：pos(3) + uv(2) + layer(1) = 6 float
//   layer 是 GL_TEXTURE_2D_ARRAY 的层索引，指向 grass_top / grass_side / grass_bottom。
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

// 贴图层索引，与 main.cpp 里加载贴图的顺序必须一致
inline constexpr int kLayerGrassTop    = 0;
inline constexpr int kLayerGrassSide   = 1;
inline constexpr int kLayerGrassBottom = 2;
inline constexpr int kLayerCount       = 3;

// 每个方块面用哪个 layer
inline int layerForFace(uint8_t blockId, int faceIndex) {
    // 目前只有草方块一种实心方块；faceIndex: 0=+Y 1=-Y 2=+X 3=-X 4=+Z 5=-Z
    if (blockId == kBlockGrass) {
        if (faceIndex == 0) return kLayerGrassTop;
        if (faceIndex == 1) return kLayerGrassBottom;
        return kLayerGrassSide;
    }
    // 泥土及其它：六面都用底面贴图（纯泥土）
    return kLayerGrassBottom;
}

// ---------------- 顶点生成 ----------------
// 顶点坐标用「世界坐标」，所有 chunk 共用一个 model 矩阵（单位矩阵）。
//
// neighbors 为空指针时等价于「所有邻居都不存在」——边缘面全部生成，
// 也就是旧的「边缘面可见」行为。保留这个默认值是为了让自检和老调用点
// 不必都构造 NeighborFaces。
inline void buildChunkVertices(const Chunk& chunk, std::vector<float>& out,
                               const NeighborFaces* neighbors = nullptr) {
    out.clear();

    const int baseX = chunk.pos.x * kChunkSize;
    const int baseY = chunk.pos.y * kChunkSize;
    const int baseZ = chunk.pos.z * kChunkSize;

    // pos(3) + uv(2) + layer(1)
    constexpr int kFloatsPerVertex = 6;

    auto push = [&](float x, float y, float z, float u, float v, float layer) {
        out.push_back(x); out.push_back(y); out.push_back(z);
        out.push_back(u); out.push_back(v);
        out.push_back(layer);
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
                    const uint8_t nb = (nx >= 0 && nx < kChunkSize &&
                                        ny >= 0 && ny < kChunkSize &&
                                        nz >= 0 && nz < kChunkSize)
                                           ? chunk.get(nx, ny, nz)
                                           : (neighbors ? neighbors->at(nx, ny, nz)
                                                        : kBlockAir);
                    if (nb != kBlockAir) continue;

                    const float layer = (float)layerForFace(id, f);

                    switch (f) {
                        case 0:   // +Y 顶面
                            push(fx,     fy + 1, fz,     0.0f, 0.0f, layer);
                            push(fx,     fy + 1, fz + 1, 0.0f, 1.0f, layer);
                            push(fx + 1, fy + 1, fz + 1, 1.0f, 1.0f, layer);

                            push(fx + 1, fy + 1, fz + 1, 1.0f, 1.0f, layer);
                            push(fx + 1, fy + 1, fz,     1.0f, 0.0f, layer);
                            push(fx,     fy + 1, fz,     0.0f, 0.0f, layer);
                            break;

                        case 1:   // -Y 底面
                            push(fx,     fy, fz,     0.0f, 1.0f, layer);
                            push(fx + 1, fy, fz,     1.0f, 1.0f, layer);
                            push(fx + 1, fy, fz + 1, 1.0f, 0.0f, layer);

                            push(fx + 1, fy, fz + 1, 1.0f, 0.0f, layer);
                            push(fx,     fy, fz + 1, 0.0f, 0.0f, layer);
                            push(fx,     fy, fz,     0.0f, 1.0f, layer);
                            break;

                        case 2:   // +X
                            // 绕序必须是逆时针（从 +X 外面看）。原来顺序反了，
                            // 开启 GL_CULL_FACE 后这个面会被整个剔掉（出现破洞）。
                            push(fx + 1, fy,     fz + 1, 1.0f, 1.0f, layer);
                            push(fx + 1, fy,     fz,     0.0f, 1.0f, layer);
                            push(fx + 1, fy + 1, fz,     0.0f, 0.0f, layer);

                            push(fx + 1, fy + 1, fz,     0.0f, 0.0f, layer);
                            push(fx + 1, fy + 1, fz + 1, 1.0f, 0.0f, layer);
                            push(fx + 1, fy,     fz + 1, 1.0f, 1.0f, layer);
                            break;

                        case 3:   // -X
                            // 同理，从 -X 外面看必须逆时针
                            push(fx, fy,     fz,     1.0f, 1.0f, layer);
                            push(fx, fy,     fz + 1, 0.0f, 1.0f, layer);
                            push(fx, fy + 1, fz + 1, 0.0f, 0.0f, layer);

                            push(fx, fy + 1, fz + 1, 0.0f, 0.0f, layer);
                            push(fx, fy + 1, fz,     1.0f, 0.0f, layer);
                            push(fx, fy,     fz,     1.0f, 1.0f, layer);
                            break;

                        case 4:   // +Z
                            push(fx,     fy,     fz + 1, 0.0f, 1.0f, layer);
                            push(fx + 1, fy,     fz + 1, 1.0f, 1.0f, layer);
                            push(fx + 1, fy + 1, fz + 1, 1.0f, 0.0f, layer);

                            push(fx + 1, fy + 1, fz + 1, 1.0f, 0.0f, layer);
                            push(fx,     fy + 1, fz + 1, 0.0f, 0.0f, layer);
                            push(fx,     fy,     fz + 1, 0.0f, 1.0f, layer);
                            break;

                        default:  // 5 -Z
                            push(fx + 1, fy,     fz, 0.0f, 1.0f, layer);
                            push(fx,     fy,     fz, 1.0f, 1.0f, layer);
                            push(fx,     fy + 1, fz, 1.0f, 0.0f, layer);

                            push(fx,     fy + 1, fz, 1.0f, 0.0f, layer);
                            push(fx + 1, fy + 1, fz, 0.0f, 0.0f, layer);
                            push(fx + 1, fy,     fz, 0.0f, 1.0f, layer);
                            break;
                    }
                }
            }
        }
    }
}

} // namespace world
