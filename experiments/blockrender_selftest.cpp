// blockrender_selftest.cpp —— 「新方块真的会被画成新贴图」的端到端自检
//
// 前面 blocktable_selftest 验的是「表本身对不对」，
// 但表对了不等于画面对：chunkmesh 生成顶点时取的是 layerForFace(id, f)，
// 一旦那里写错，表再正确也白搭。
//
// 这个自检走完整链路（不碰 GL）：
//   方块 ID -> World::setBlockAt -> buildChunkVertices -> 解出每个顶点的层
// 然后断言「每个方块每个可见面用的层 == 表里写的层」。
// 顶点格式是 pos(3)+uv(2)+layer(1) 六个 float，层在最后一位。
#include <cstdio>
#include <cstdint>
#include <vector>
#include <set>
#include <cmath>

#include "world.h"
#include "chunkmesh.h"
#include "blocktable.h"

static int g_fail = 0;

static void check(bool cond, const char* what) {
    std::printf("  [%s] %s\n", cond ? "ok" : "FAIL", what);
    if (!cond) ++g_fail;
}

// 顶点格式常量（必须与 chunkmesh.h 的 kFloatsPerVertex 一致）
static constexpr int kFloats = 6;
static constexpr int kLayerOffset = 5;

// 造一个只有「中心一格是 target」的 chunk，生成顶点，收集每个面用到的层。
// 返回的 layerCount 是这个方块六面各用了哪一层（-1 表示该面不存在）。
static void probeBlock(uint8_t target, int outLayers[6]) {
    for (int i = 0; i < 6; ++i) outLayers[i] = -1;

    world::Chunk c;
    c.pos = world::ChunkPos{0, 0, 0};
    // 清空（默认已全空气）
    // 中心放目标方块，六面都会暴露，因此六面都会生成
    c.set(8, 8, 8, target);

    std::vector<float> verts;
    world::buildChunkVertices(c, verts, nullptr);

    if (verts.empty()) return;

    // 每个面 6 个顶点；共 6 面 36 个顶点（中心块六面全暴露）
    // 直接按顶点顺序切：前 6 个是 +Y，接着 6 个 -Y，…… 顺序与 chunkmesh 的 f 循环一致
    const int vertexCount = (int)(verts.size() / kFloats);
    std::set<int> layersSeen;
    for (int v = 0; v < vertexCount; ++v) {
        const int layer = (int)std::lround(verts[v * kFloats + kLayerOffset]);
        layersSeen.insert(layer);
    }

    // 按「顶点块序」还原每面用了哪层：每面 6 个顶点
    for (int f = 0; f < 6 && (f + 1) * 6 <= vertexCount; ++f) {
        const int idx = f * 6;
        outLayers[f] = (int)std::lround(verts[idx * kFloats + kLayerOffset]);
    }
}

// 1. 每种方块单独放进世界，六面层必须等于表里写的
static void testEachBlockRendersOwnLayer() {
    std::printf("[test] 每种方块的六面层 = 表里写的层\n");
    for (int id = 1; id < world::kBlockTypeCount; ++id) {
        int got[6];
        probeBlock((uint8_t)id, got);

        bool ok = true;
        for (int f = 0; f < 6; ++f) {
            const int want = world::kBlockDefs[id].faces[f];
            if (got[f] != want) {
                std::printf("  [FAIL] id=%d(%s) face=%d 顶点层=%d 期望=%d\n",
                            id, world::blockName((uint8_t)id), f, got[f], want);
                ok = false;
            }
        }
        if (ok) {
            std::printf("  [ok] %-14s 六面层 = %d %d %d %d %d %d\n",
                        world::blockName((uint8_t)id),
                        got[0], got[1], got[2], got[3], got[4], got[5]);
        } else {
            ++g_fail;
        }
    }
}

// 2. 关键判别：不同方块必须画成不同贴图
//    这条能抓住「表里改了但 chunkmesh 还在用旧映射」这一类错误。
static void testDifferentBlocksDifferentLayers() {
    std::printf("[test] 不同方块用不同层（不是全都画成泥土）\n");

    int stone[6], dirt[6], sand[6], cobble[6];
    probeBlock(world::kBlockStone,     stone);
    probeBlock(world::kBlockDirt,      dirt);
    probeBlock(world::kBlockSand,      sand);
    probeBlock(world::kBlockCobblestone, cobble);

    check(stone[0]  != dirt[0],  "石头顶面 != 泥土顶面");
    check(sand[0]   != dirt[0],  "沙子顶面 != 泥土顶面");
    check(cobble[0] != stone[0], "圆石顶面 != 石头顶面");
    check(stone[0]  == world::kLayerStone, "石头用的是石头层");

    // 反向：改之前所有非草方块都回落泥土层。若这个模式还在，
    // 说明 layerForFace 没真正走表。
    int sameAsDirt = 0;
    for (int id : { (int)world::kBlockStone, (int)world::kBlockSand,
                    (int)world::kBlockBricks, (int)world::kBlockOakPlanks }) {
        int l[6]; probeBlock((uint8_t)id, l);
        if (l[0] == world::kLayerDirt) {
            std::printf("  [FAIL] id=%d(%s) 顶面仍是泥土层 %d\n",
                        id, world::blockName((uint8_t)id), l[0]);
            ++sameAsDirt;
        }
    }
    check(sameAsDirt == 0, "没有方块错误地回落泥土层（旧行为已消失）");
}

// 3. 草方块必须真的用三层不同的图
static void testGrassUsesThreeLayers() {
    std::printf("[test] 草方块用三层不同贴图\n");
    int g[6];
    probeBlock(world::kBlockGrass, g);

    std::printf("  草方块六面层: +Y=%d -Y=%d +X=%d -X=%d +Z=%d -Z=%d\n",
                g[0], g[1], g[2], g[3], g[4], g[5]);
    check(g[0] == world::kLayerGrassTop, "顶面 = 草顶");
    check(g[1] == world::kLayerDirt,     "底面 = 泥土");
    check(g[0] != g[1], "顶面 != 底面");
    check(g[2] == world::kLayerGrassSide, "侧面 = 草侧");
    check(g[2] != g[0] && g[2] != g[1], "侧面与顶/底都不同");

    // 四面侧壁必须一致（不然会出现「一侧绿一侧土」的接缝）
    check(g[2] == g[3] && g[3] == g[4] && g[4] == g[5], "四个侧面层一致");
}

// 4. 挖掉一个方块后，邻居的面必须补上
//    这条防的是「加了新方块但隐藏面剔除把它算错了」。
static void testNeighborCullingWithNewBlocks() {
    std::printf("[test] 新方块的隐藏面剔除\n");

    // 两个相邻石头：中间那两面都不该生成
    world::Chunk c;
    c.pos = world::ChunkPos{0, 0, 0};
    c.set(8, 8, 8, world::kBlockStone);
    c.set(9, 8, 8, world::kBlockStone);   // +X 方向紧邻

    std::vector<float> verts;
    world::buildChunkVertices(c, verts, nullptr);
    const int oneBlockVerts = 36;         // 单个方块 6 面
    const int twoAdjacentVerts = oneBlockVerts * 2 - 12;  // 各少一面
    std::printf("  两个相邻石头顶点数 = %d（期望 %d）\n",
                (int)(verts.size() / kFloats), twoAdjacentVerts);
    check((int)(verts.size() / kFloats) == twoAdjacentVerts,
          "相邻石头之间不生成面（少 2 面 = 12 顶点）");
}

// 5. 空气不产生顶点
static void testAirNoVertices() {
    std::printf("[test] 空气不产生顶点\n");
    world::Chunk c;
    c.pos = world::ChunkPos{0, 0, 0};
    std::vector<float> verts;
    world::buildChunkVertices(c, verts, nullptr);
    check(verts.empty(), "全空气 chunk 顶点数为 0");
}

int main() {
    std::printf("=== 方块渲染链路自检 ===\n\n");
    testEachBlockRendersOwnLayer();    std::printf("\n");
    testDifferentBlocksDifferentLayers(); std::printf("\n");
    testGrassUsesThreeLayers();        std::printf("\n");
    testNeighborCullingWithNewBlocks();std::printf("\n");
    testAirNoVertices();               std::printf("\n");

    std::printf("=== 结果：%s（失败 %d 项）===\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
