// chunkmesh.h —— 由 Chunk 生成顶点数据（纯函数，不依赖 GL，可在任意线程调用）
//
// 网格策略：隐藏面剔除
//   - 邻居在本 chunk 内：是空气才生成该面
//   - 邻居越出本 chunk：一律生成（按约定「边缘面暂时可见」）
//
// 顶点格式：pos(3) + uv(2) + layer(1) = 6 float
//   layer 是 GL_TEXTURE_2D_ARRAY 的层索引，指向 grass_top / grass_side / grass_bottom。
//
// 注意：侧面用 grass_side 一张贴图即可 —— 该贴图本身就带了顶部草边
// （第 0~3 行是绿色，第 4 行起是泥土色），所以不必像纯色方案那样拆成两段。
// 这使每个方块回到 6 个面 × 6 顶点 = 36 顶点。
#pragma once

#include <cstdint>
#include <vector>

#include "chunk.h"

namespace world {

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
inline void buildChunkVertices(const Chunk& chunk, std::vector<float>& out) {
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

                    // 越界 => get 返回空气 => 生成面（边缘可见策略）
                    if (chunk.get(nx, ny, nz) != kBlockAir) continue;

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
