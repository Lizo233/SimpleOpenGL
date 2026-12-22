// lighting_selftest.cpp —— 逐面明暗 + 顶点 AO 自检（纯逻辑，不碰 GL）
//
// 验证：
//  1. 顶点格式：pos(3)+uv(2)+layer(1)+light(1) = 7 float，light 在 [0.5, 1.0]
//  2. 单方块六面亮度：+Y=1.0 / -Y=0.5 / ±X=0.6 / ±Z=0.8
//  3. AO 侧面遮挡：旁边有实心块时，靠那一侧的顶点变暗（0.83）
//  4. AO 角落：两个相邻实心块夹住 → 最暗 0.5；只有一个侧面遮挡 → 0.83
//  5. 跨 chunk：带边壳 ChunkNeighborhood 提供邻居方块，AO 生效且 +X 面被剔除
//  6. 没有邻居数据时越界按空气处理（亮度不衰减）
#include <cstdio>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "chunk.h"
#include "chunkmesh.h"

static int g_fail = 0;
static void check(bool c, const char* what) {
    std::printf("  %s %s\n", c ? "[ok]  " : "[fail]", what);
    if (!c) ++g_fail;
}
static bool feq(float a, float b) { return std::fabs(a - b) < 1e-3f; }

// 在顶点数组里找：法线为 normal 的三角形中，位置等于 (px,py,pz) 的那个顶点的 light
static float lightAtCorner(const std::vector<float>& v,
                           float nx, float ny, float nz,
                           float px, float py, float pz) {
    const int stride = 7;
    for (size_t i = 0; i + 3 * stride <= v.size(); i += 3 * stride) {
        const float* p0 = &v[i];
        const float* p1 = &v[i + stride];
        const float* p2 = &v[i + 2 * stride];
        const float e1[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] };
        const float e2[3] = { p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2] };
        const float cx = e1[1] * e2[2] - e1[2] * e2[1];
        const float cy = e1[2] * e2[0] - e1[0] * e2[2];
        const float cz = e1[0] * e2[1] - e1[1] * e2[0];
        const float len = std::sqrt(cx * cx + cy * cy + cz * cz);
        if (len < 1e-6f) continue;
        if (std::fabs(cx / len - nx) > 1e-3f ||
            std::fabs(cy / len - ny) > 1e-3f ||
            std::fabs(cz / len - nz) > 1e-3f) continue;
        for (int k = 0; k < 3; ++k) {
            const float* p = &v[i + k * stride];
            if (std::fabs(p[0] - px) < 1e-4f &&
                std::fabs(p[1] - py) < 1e-4f &&
                std::fabs(p[2] - pz) < 1e-4f) {
                return p[6];
            }
        }
    }
    return -1.0f;
}

static void testFormatAndFaces() {
    std::printf("[test] 顶点格式与六面亮度\n");
    world::Chunk c;
    c.pos = { 0, 0, 0 };
    c.set(8, 8, 8, world::kBlockStone);
    std::vector<float> v;
    world::buildChunkVertices(c, v, nullptr, nullptr);

    check(v.size() % 7 == 0, "顶点数 × 7 float");
    check((int)(v.size() / 7) == 36, "单方块 6 面 × 6 顶点 = 36 顶点");

    bool lightRange = true;
    for (size_t i = 6; i < v.size(); i += 7) {
        if (v[i] < 0.5f - 1e-4f || v[i] > 1.0f + 1e-4f) lightRange = false;
    }
    check(lightRange, "所有顶点 light 在 [0.5, 1.0]");

    // 方块在局部 (8,8,8)，世界坐标也是 (8,8,8)
    check(feq(lightAtCorner(v, 0, 1, 0, 8, 9, 8), 1.0f), "+Y 顶面亮度 1.0");
    check(feq(lightAtCorner(v, 0, -1, 0, 8, 8, 8), 0.5f), "-Y 底面亮度 0.5");
    check(feq(lightAtCorner(v, 1, 0, 0, 9, 8, 8), 0.6f), "+X 面亮度 0.6");
    check(feq(lightAtCorner(v, -1, 0, 0, 8, 8, 8), 0.6f), "-X 面亮度 0.6");
    check(feq(lightAtCorner(v, 0, 0, 1, 8, 8, 9), 0.8f), "+Z 面亮度 0.8");
    check(feq(lightAtCorner(v, 0, 0, -1, 8, 8, 8), 0.8f), "-Z 面亮度 0.8");
}

static void testSideAO() {
    std::printf("[test] AO 侧面遮挡\n");
    world::Chunk c;
    c.pos = { 0, 0, 0 };
    for (int x = 0; x < 16; ++x)
        for (int z = 0; z < 16; ++z)
            c.set(x, 0, z, world::kBlockStone);   // y=0 一层地板
    c.set(8, 1, 8, world::kBlockStone);            // 地板上放一块

    std::vector<float> v;
    world::buildChunkVertices(c, v, nullptr, nullptr);

    // 看地板方块 (7,0,8) 的顶面（y=1）：靠 x=8 的顶点旁边有 (8,1,8) → 0.83
    const float nearSide = lightAtCorner(v, 0, 1, 0, 8, 1, 8);
    const float farSide  = lightAtCorner(v, 0, 1, 0, 7, 1, 8);
    std::printf("  顶面近侧 = %.3f（期望 0.83），远侧 = %.3f（期望 1.0）\n",
                nearSide, farSide);
    check(feq(nearSide, 0.83f), "靠实心块一侧的顶面顶点变暗为 0.83");
    check(feq(farSide, 1.0f), "远离实心块一侧的顶面顶点保持 1.0");
}

static void testCornerAO() {
    std::printf("[test] AO 角落\n");
    world::Chunk c;
    c.pos = { 0, 0, 0 };
    for (int x = 0; x < 16; ++x)
        for (int z = 0; z < 16; ++z)
            c.set(x, 0, z, world::kBlockStone);
    // 把 (7,0,8) 顶面空气格 (7,1,8) 的两个侧面 + 对角夹住
    c.set(8, 1, 8, world::kBlockStone);
    c.set(7, 1, 9, world::kBlockStone);
    c.set(8, 1, 9, world::kBlockStone);

    std::vector<float> v;
    world::buildChunkVertices(c, v, nullptr, nullptr);

    // 顶点 (8,1,9)：sa=+1, sb=+1 → s1=(8,1,8) 实心, s2=(7,1,9) 实心 → 最暗 0.5
    const float corner = lightAtCorner(v, 0, 1, 0, 8, 1, 9);
    // 顶点 (7,1,9)：sa=-1, sb=+1 → s1=(6,1,8) 空, s2=(7,1,9) 实心 → 3-1=2 → 0.83
    const float side = lightAtCorner(v, 0, 1, 0, 7, 1, 9);
    std::printf("  角落 = %.3f（期望 0.5），单侧 = %.3f（期望 0.83）\n", corner, side);
    check(feq(corner, 0.5f), "两个相邻实心块夹住的角落最暗 0.5");
    check(feq(side, 0.83f), "只有一个侧面遮挡的顶点 0.83");
}

static void testNeighborAO() {
    std::printf("[test] 跨 chunk 邻居 AO\n");
    world::Chunk c;
    c.pos = { 0, 0, 0 };
    c.set(0, 0, 8, world::kBlockStone);   // 贴着 -X 边界的方块

    // 没有邻居数据：越界按空气 → 顶面四角都是 1.0
    std::vector<float> v0;
    world::buildChunkVertices(c, v0, nullptr, nullptr);
    const float open = lightAtCorner(v0, 0, 1, 0, 0, 1, 8);
    check(feq(open, 1.0f), "无邻居数据时边界顶点保持 1.0");

    // 邻居 chunk 在局部 (-1,1,8) 放一块 → 顶点 (0,1,8) 一侧被挡 → 0.83
    world::ChunkNeighborhood nh;
    nh.set(-1, 1, 8, world::kBlockStone);
    std::vector<float> v1;
    world::buildChunkVertices(c, v1, nullptr, &nh);
    const float blocked = lightAtCorner(v1, 0, 1, 0, 0, 1, 8);
    const float other = lightAtCorner(v1, 0, 1, 0, 1, 1, 8);
    std::printf("  跨块近侧 = %.3f（期望 0.83），远侧 = %.3f（期望 1.0）\n",
                blocked, other);
    check(feq(blocked, 0.83f), "邻居 chunk 的方块参与 AO（0.83）");
    check(feq(other, 1.0f), "另一侧不受影响（1.0）");

    // 邻居 chunk 在局部 (16,0,8) 放一块 → 本块 (15,0,8) 的 +X 面被剔除
    world::Chunk c2;
    c2.pos = { 0, 0, 0 };
    c2.set(15, 0, 8, world::kBlockStone);
    world::ChunkNeighborhood nh2;
    nh2.set(16, 0, 8, world::kBlockStone);
    std::vector<float> v2;
    world::buildChunkVertices(c2, v2, nullptr, &nh2);
    check((int)(v2.size() / 7) == 30, "带边壳也能剔除 +X 面（剩 5 面 = 30 顶点）");
}

int main() {
    std::printf("=== 光照（逐面明暗 + 顶点 AO）自检 ===\n\n");
    testFormatAndFaces();
    testSideAO();
    testCornerAO();
    testNeighborAO();
    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
