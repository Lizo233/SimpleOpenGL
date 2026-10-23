// chunk_selftest.cpp —— Chunk 坐标换算与网格生成的数值自检（不依赖 GL）
//
// 编译：与 build.bat 同环境，直接 cl 编译
// 运行：chunk_selftest.exe，全部通过则退出码 0
//
// 重点验证：
//  1. 负坐标的向下取整（C++ 整数除法会向零截断，这是最易犯的错）
//  2. 世界坐标 -> (chunk, local) -> 世界坐标 往返一致
//  3. 隐藏面剔除的顶点数符合预期
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "chunk.h"
#include "chunkmesh.h"

static int g_fail = 0;

static void check(bool cond, const char* what) {
    if (!cond) {
        std::printf("  [FAIL] %s\n", what);
        ++g_fail;
    }
}

// 1. floorDiv / floorMod 对负数的正确性
static void testFloor() {
    std::printf("[test] floorDiv / floorMod\n");
    using namespace world;

    struct Case { int v, d, q, r; };
    const Case cases[] = {
        {  0, 16,  0,  0 },
        { 15, 16,  0, 15 },
        { 16, 16,  1,  0 },
        { -1, 16, -1, 15 },   // 关键：-1/16 截断是 0，正确应为 -1
        { -15, 16, -1, 1 },
        { -16, 16, -1, 0 },
        { -17, 16, -2, 15 },
        { 31, 16,  1, 15 },
        { 32, 16,  2,  0 },
    };

    for (const auto& c : cases) {
        const int q = floorDiv(c.v, c.d);
        const int r = floorMod(c.v, c.d);
        if (q != c.q || r != c.r) {
            std::printf("  [FAIL] floorDiv(%d,%d)=%d 期望 %d；floorMod=%d 期望 %d\n",
                        c.v, c.d, q, c.q, r, c.r);
            ++g_fail;
        }
        // 不变式：v == q*d + r 且 r 在 [0,d)
        check(c.v == q * c.d + r, "v == q*d + r");
        check(r >= 0 && r < c.d, "r in [0,d)");
    }
    std::printf("  完成 %d 组用例\n", (int)(sizeof(cases) / sizeof(cases[0])));
}

// 2. 世界坐标 <-> (chunk, local) 往返
static void testRoundTrip() {
    std::printf("[test] 世界坐标往返\n");
    using namespace world;

    int tested = 0;
    for (int w = -50; w <= 50; ++w) {
        const ChunkPos cp = chunkOf(w, w, w);
        int lx, ly, lz;
        localOf(w, w, w, lx, ly, lz);

        // 局部坐标必须落在 [0,15]
        if (lx < 0 || lx >= kChunkSize || ly < 0 || ly >= kChunkSize ||
            lz < 0 || lz >= kChunkSize) {
            std::printf("  [FAIL] w=%d 局部坐标越界 (%d,%d,%d)\n", w, lx, ly, lz);
            ++g_fail;
            continue;
        }
        // 反向还原
        const int back = cp.x * kChunkSize + lx;
        if (back != w) {
            std::printf("  [FAIL] w=%d 还原成 %d（chunk.x=%d lx=%d）\n", w, back, cp.x, lx);
            ++g_fail;
        }
        ++tested;
    }
    std::printf("  往返 %d 个坐标\n", tested);
}

// 3. 网格生成：验证隐藏面剔除的顶点计数
//
// 顶点计数规则（改为纹理数组后）：
//   每个面 = 1 个四边形 = 6 顶点（pos 3 + uv 2 + layer 1 = 6 float）
//   侧面不再拆两段 —— grass_side.png 自带草边，一张贴图即可
//   所以六面全可见的方块 = 6 × 6 = 36 顶点
//
// 历史：纯顶点色方案里侧面要拆「草边 + 泥土」两段，那时是 60 顶点。
static void testMesh() {
    std::printf("[test] 隐藏面剔除\n");
    using namespace world;

    constexpr int kFaceVerts = 6;                       // 一个四边形
    constexpr int kFullBlock = 6 * kFaceVerts;          // 36

    // --- 单方块：6 面全出 ---
    {
        Chunk c;
        c.pos = { 0, 0, 0 };
        c.set(8, 8, 8, kBlockGrass);
        std::vector<float> v;
        buildChunkVertices(c, v);
        const int verts = (int)(v.size() / 6);
        std::printf("  单方块顶点数 = %d（期望 %d）\n", verts, kFullBlock);
        check(verts == kFullBlock, "单方块应为 36 顶点");
    }

    // --- 两个水平相邻（+X 方向）：中间两个面被剔除，少 2 面 = 12 顶点 ---
    {
        Chunk c;
        c.pos = { 0, 0, 0 };
        c.set(8, 8, 8, kBlockGrass);
        c.set(9, 8, 8, kBlockGrass);
        std::vector<float> v;
        buildChunkVertices(c, v);
        const int verts = (int)(v.size() / 6);
        const int expect = kFullBlock * 2 - 2 * kFaceVerts;
        std::printf("  两相邻方块顶点数 = %d（期望 %d）\n", verts, expect);
        check(verts == expect, "两相邻方块顶点数");
    }

    // --- 一个 16x16 满层（y=0 平面）---
    // 顶面 256 + 底面 256 = 512 四边形；四周 4 边 × 16 格 = 64 四边形
    // 合计 576 面 × 6 顶点 = 3456
    {
        Chunk c;
        c.pos = { 0, 0, 0 };
        for (int x = 0; x < kChunkSize; ++x)
            for (int z = 0; z < kChunkSize; ++z)
                c.set(x, 0, z, kBlockGrass);

        std::vector<float> v;
        buildChunkVertices(c, v);
        const int verts = (int)(v.size() / 6);
        const int expect = (512 + 4 * kChunkSize) * kFaceVerts;
        std::printf("  满层 16x16 顶点数 = %d（期望 %d）\n", verts, expect);
        check(verts == expect, "满层顶点数");
    }

    // --- 越界邻居视为空气：贴边的方块仍生成外侧面 ---
    {
        Chunk c;
        c.pos = { 0, 0, 0 };
        c.set(0, 0, 0, kBlockGrass);   // 位于 chunk 角上
        std::vector<float> v;
        buildChunkVertices(c, v);
        const int verts = (int)(v.size() / 6);
        std::printf("  角落方块顶点数 = %d（期望 %d，边缘面可见）\n", verts, kFullBlock);
        check(verts == kFullBlock, "角落方块应为 36 顶点");
    }

    // --- 全空气：无顶点 ---
    {
        Chunk c;
        std::vector<float> v;
        buildChunkVertices(c, v);
        std::printf("  空 chunk 顶点数 = %d（期望 0）\n", (int)(v.size() / 6));
        check(v.empty(), "空 chunk 应无顶点");
    }

    // --- 顶点属性：layer 必须落在 [0, kLayerCount) ---
    {
        Chunk c;
        c.pos = { 0, 0, 0 };
        c.set(4, 4, 4, kBlockGrass);
        std::vector<float> v;
        buildChunkVertices(c, v);
        bool layerOk = true;
        for (size_t i = 5; i < v.size(); i += 6) {
            const float layer = v[i];
            if (layer < 0.0f || layer >= (float)kLayerCount) { layerOk = false; break; }
        }
        std::printf("  layer 取值范围合法 = %s\n", layerOk ? "是" : "否");
        check(layerOk, "layer 必须落在 [0, kLayerCount)");
    }
}

int main() {
    std::printf("=== Chunk 数值自检 ===\n\n");
    testFloor();
    std::printf("\n");
    testRoundTrip();
    std::printf("\n");
    testMesh();

    std::printf("\n=== 结果：%s（失败 %d 项）===\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
