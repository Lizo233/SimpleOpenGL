// neighbor_selftest.cpp —— 跨 chunk 边缘面剔除自检
//
// 验证三件事，每件都要能"证伪"（构造反例时必须失败）：
//  1. 邻居不存在      -> 边缘面必须生成（视为空气）
//  2. 邻居是实心      -> 贴着的边缘面必须被剔除
//  3. 邻居数据正确性  -> NeighborFaces 每个方向取的是对的层
//
// 另外验证顶点数确实下降，并核对下降量与"理论该剔除的面数"一致。
#include <cstdio>
#include <vector>
#include <cmath>

#include "chunk.h"
#include "chunkmesh.h"
#include "world.h"

using namespace world;

static int g_fail = 0;

static void check(bool cond, const char* what) {
    std::printf("  %s %s\n", cond ? "[ok]  " : "[FAIL]", what);
    if (!cond) ++g_fail;
}

// 造一个"整块实心"的 chunk（除地表草外全是泥土），便于精确数面
static void fillSolid(Chunk& c) {
    for (int x = 0; x < kChunkSize; ++x)
        for (int y = 0; y < kChunkSize; ++y)
            for (int z = 0; z < kChunkSize; ++z)
                c.set(x, y, z, kBlockDirt);
}

static int faceCount(const std::vector<float>& v) {
    return (int)(v.size() / 7 / 6);   // 每面 6 顶点，每顶点 7 float
}

// 1. 单块实心、无邻居：6 个面全部生成
static void testNoNeighbor() {
    std::printf("[test] 无邻居 -> 边缘面全部生成\n");
    Chunk c; c.pos = {0, 0, 0};
    fillSolid(c);

    std::vector<float> v;
    buildChunkVertices(c, v, nullptr);   // 无邻居
    const int faces = faceCount(v);
    std::printf("  实心 chunk 无邻居: %d 面（期望 6*256=1536）\n", faces);
    check(faces == 6 * 256, "单块实心应有 6 个外表面 × 256");

    // 显式传一个 present 全 false 的 NeighborFaces，结果必须一致
    NeighborFaces nf;
    nf.clear();
    std::vector<float> v2;
    buildChunkVertices(c, v2, &nf);
    std::printf("  present 全 false: %d 面\n", faceCount(v2));
    check(faceCount(v2) == faces, "present 全 false 应等价于无邻居");
}

// 2. 邻居是实心：贴着的面必须被剔除
static void testNeighborSolid() {
    std::printf("[test] 邻居实心 -> 贴着该邻居的面被剔除\n");

    Chunk c; c.pos = {0, 0, 0};
    fillSolid(c);

    // 只填 +X 方向的邻居（邻居 lx=0 层是实心，正好贴着本 chunk 的 +X 面）
    NeighborFaces nf;
    nf.clear();
    nf.present[2] = true;                       // +X
    for (int i = 0; i < NeighborFaces::kFaceSize; ++i)
        nf.face[2][i] = kBlockDirt;

    std::vector<float> v;
    buildChunkVertices(c, v, &nf);
    const int faces = faceCount(v);
    std::printf("  +X 邻居实心: %d 面（期望 1536-256=1280）\n", faces);
    check(faces == 1280, "+X 面应被剔除 256 个");

    // 6 个邻居全实心：所有外表面都被剔除，只剩 0 面
    NeighborFaces all;
    all.clear();
    for (int d = 0; d < 6; ++d) {
        all.present[d] = true;
        for (int i = 0; i < NeighborFaces::kFaceSize; ++i)
            all.face[d][i] = kBlockDirt;
    }
    std::vector<float> v3;
    buildChunkVertices(c, v3, &all);
    std::printf("  6 邻居全实心: %d 面（期望 0，整块被包住）\n", faceCount(v3));
    check(faceCount(v3) == 0, "被完全包住时不应有任何面");
}

// 3. 邻居是空气：面必须保留
static void testNeighborAir() {
    std::printf("[test] 邻居存在但边缘是空气 -> 面必须保留\n");
    Chunk c; c.pos = {0, 0, 0};
    fillSolid(c);

    NeighborFaces nf;
    nf.clear();
    for (int d = 0; d < 6; ++d) nf.present[d] = true;   // 存在
    // face 全 0 = 空气（clear 已经是 0，这里显式说明）

    std::vector<float> v;
    buildChunkVertices(c, v, &nf);
    std::printf("  6 邻居存在但全空气: %d 面（期望 1536）\n", faceCount(v));
    check(faceCount(v) == 1536, "邻居是空气时面应全部保留");
}

// 4. 邻居边缘层取错方向会怎样：验证 NeighborFaces::at 的方向映射
static void testDirectionMapping() {
    std::printf("[test] NeighborFaces 方向映射\n");

    // 让每个方向存一个不同的方块 ID，然后逐方向查
    NeighborFaces nf;
    nf.clear();
    for (int d = 0; d < 6; ++d) {
        nf.present[d] = true;
        for (int i = 0; i < NeighborFaces::kFaceSize; ++i)
            nf.face[d][i] = (uint8_t)(10 + d);   // 10..15
    }

    // +X 越界：lx=16
    check(nf.at(kChunkSize, 3, 5) == 12, "+X 应取 face[2]");
    // -X 越界：lx=-1
    check(nf.at(-1, 3, 5) == 13, "-X 应取 face[3]");
    // +Y 越界：ly=16
    check(nf.at(3, kChunkSize, 5) == 10, "+Y 应取 face[0]");
    // -Y 越界：ly=-1
    check(nf.at(3, -1, 5) == 11, "-Y 应取 face[1]");
    // +Z 越界：lz=16
    check(nf.at(3, 5, kChunkSize) == 14, "+Z 应取 face[4]");
    // -Z 越界：lz=-1
    check(nf.at(3, 5, -1) == 15, "-Z 应取 face[5]");

    // 邻居不存在时返回空气
    NeighborFaces none;
    none.clear();
    check(none.at(kChunkSize, 0, 0) == kBlockAir, "邻居不存在应返回空气");
}

// 5. 只剔除"该剔除的"：邻居实心但本块该面朝内是空气，面仍要生成
static void testPartialNeighbor() {
    std::printf("[test] 邻居只在部分高度实心 -> 只有对齐的面被剔除\n");

    // 本块：只在 ly=0 这一层实心（一层地板）
    Chunk c; c.pos = {0, 0, 0};
    for (int x = 0; x < kChunkSize; ++x)
        for (int z = 0; z < kChunkSize; ++z)
            c.set(x, 0, z, kBlockDirt);

    // 无邻居时：顶面 256 + 底面 256 + 四个侧面各 16 = 256+256+64 = 576
    std::vector<float> v0;
    buildChunkVertices(c, v0, nullptr);
    const int base = faceCount(v0);
    std::printf("  单层地板无邻居: %d 面\n", base);
    check(base == 256 + 256 + 4 * 16, "单层地板应为 顶+底+四侧");

    // +X 邻居：只有 ly=0 那一行的 lx=0 层是实心（对应本块的 16 个侧面之一）
    NeighborFaces nf;
    nf.clear();
    nf.present[2] = true;
    for (int y = 0; y < kChunkSize; ++y)
        for (int z = 0; z < kChunkSize; ++z)
            nf.face[2][y * kChunkSize + z] = (y == 0) ? kBlockDirt : kBlockAir;

    std::vector<float> v1;
    buildChunkVertices(c, v1, &nf);
    std::printf("  +X 邻居仅 ly=0 实心: %d 面（期望 %d-16）\n",
                faceCount(v1), base);
    check(faceCount(v1) == base - 16, "只应剔除与邻居对齐的 16 个面");
}

// 6. 区块边界改方块 -> 相邻 chunk 必须被标脏
//    （回归：旧实现的三重循环漏了「0=本侧」，单面贴边时一个邻居都标不到）
static void testBoundaryEditMarksNeighborDirty() {
    std::printf("[test] 区块边界改方块 -> 相邻 chunk 被标脏\n");
    World w;
    uint8_t a[kChunkVolume] = {}, b[kChunkVolume] = {};
    a[blockIndex(15, 8, 8)] = kBlockStone;
    b[blockIndex(0, 8, 8)] = kBlockStone;
    w.installChunk({0, 0, 0}, a, true, false);
    w.installChunk({1, 0, 0}, b, true, false);

    auto ca = w.find({0, 0, 0});
    auto cb = w.find({1, 0, 0});
    check(ca && cb, "两个 chunk 都应存在");
    if (!ca || !cb) return;
    ca->dirty.store(false);
    cb->dirty.store(false);

    w.setBlockAt(16, 8, 8, kBlockAir);   // 挖掉 B 的 lx=0 边界块
    check(ca->dirty.load(), "边界挖方块应把 +X 邻居 chunk 标脏");
    check(cb->dirty.load(), "被挖的 chunk 自身应标脏");

    // 棱上的方块：两个轴贴边，应标到 3 个邻居（面 + 面 + 棱）
    uint8_t c[kChunkVolume] = {};
    uint8_t empty[kChunkVolume] = {};
    c[blockIndex(15, 0, 8)] = kBlockStone;   // (2,0,0) 的 lx=15、ly=0 棱块
    w.installChunk({2, 0, 0}, c, true, false);
    w.installChunk({3, 0, 0}, empty, true, false);
    w.installChunk({2, -1, 0}, empty, true, false);
    w.installChunk({3, -1, 0}, empty, true, false);
    auto cc = w.find({2, 0, 0});
    auto cxp = w.find({3, 0, 0});
    auto cym = w.find({2, -1, 0});
    auto cxy = w.find({3, -1, 0});
    if (cc && cxp && cym && cxy) {
        cc->dirty.store(false);
        cxp->dirty.store(false);
        cym->dirty.store(false);
        cxy->dirty.store(false);
        w.setBlockAt(2 * kChunkSize + 15, 0, 8, kBlockAir);
        check(cc->dirty.load(), "棱块自身标脏");
        check(cxp->dirty.load(), "棱块 +X 邻居标脏");
        check(cym->dirty.load(), "棱块 -Y 邻居标脏");
        check(cxy->dirty.load(), "棱块 +X/-Y 对角邻居标脏");
    } else {
        check(false, "棱测试的四个 chunk 应都存在");
    }
}

int main() {
    std::printf("=== 跨 chunk 边缘面剔除自检 ===\n\n");
    testNoNeighbor();
    testNeighborSolid();
    testNeighborAir();
    testDirectionMapping();
    testPartialNeighbor();
    testBoundaryEditMarksNeighborDirty();
    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
