// blocktable_selftest.cpp —— 方块表的自检
//
// 这张表的问题不是「会不会算错」，而是「会不会悄悄错位」：
//  - ID 与数组下标错位（加一格忘了对齐）→ 挖石头掉出泥土
//  - 层索引越界（写了 kLayerCount 之外的数）→ glTexSubImage3D 读越界
//  - 层数少于实际用到的最大层+1 → 渲染时那一层是黑的
//  - 两个方块共用一层却要不同染色 → 预乘方案失效
// 这些错在编译期都不会报，跑起来也未必立刻崩，所以必须显式断言。
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <set>

#include "blocktable.h"
#include "tools.h"
#include "terrain.h"
#include "chunkgen.h"

static int g_fail = 0;

static void check(bool cond, const char* what) {
    std::printf("  [%s] %s\n", cond ? "ok" : "FAIL", what);
    if (!cond) ++g_fail;
}

// 1. ID 与下标必须一一对应
static void testIdMatchesIndex() {
    std::printf("[test] ID 与数组下标对齐\n");
    check(world::kBlockDefs[world::kBlockAir].name != nullptr, "空气有名字");

    for (int id = 0; id < world::kBlockTypeCount; ++id) {
        const char* n = world::kBlockDefs[id].name;
        const bool ok = (n != nullptr && n[0] != '\0');
        if (!ok) {
            std::printf("  [FAIL] id=%d 名字为空\n", id);
            ++g_fail;
        }
    }
    check(g_fail == 0, "每个 ID 都有非空名字");

    // 逐条核对「常量值 == 它在表里的位置」，这是最容易错位的地方
    check(static_cast<int>(world::kBlockGrass)       == 1,  "kBlockGrass = 1（不能改，老存档）");
    check(static_cast<int>(world::kBlockDirt)        == 2,  "kBlockDirt = 2（不能改，老存档）");
    check(world::kBlockDefs[1].faces[0] == world::kLayerGrassTop, "id 1 的顶面确实是草顶");

    std::printf("  表内共 %d 项：\n", world::kBlockTypeCount);
    for (int id = 0; id < world::kBlockTypeCount; ++id) {
        std::printf("    id=%-2d %s\n", id, world::kBlockDefs[id].name);
    }
}

// 2. 层索引必须落在 [0, kLayerCount)
static void testLayersInRange() {
    std::printf("[test] 层索引范围\n");
    bool ok = true;
    for (int id = 1; id < world::kBlockTypeCount; ++id) {
        for (int f = 0; f < 6; ++f) {
            const int layer = world::kBlockDefs[id].faces[f];
            if (layer < 0 || layer >= world::kLayerCount) {
                std::printf("  [FAIL] id=%d(%s) face=%d layer=%d 越界 [0,%d)\n",
                            id, world::kBlockDefs[id].name, f, layer, world::kLayerCount);
                ok = false;
            }
        }
    }
    check(ok, "所有方块所有面的层索引都在 [0, kLayerCount) 内");

    // 反向：每个层都必须至少被一个方块用到，否则那张图白加载了
    std::set<int> used;
    for (int id = 1; id < world::kBlockTypeCount; ++id) {
        for (int f = 0; f < 6; ++f) used.insert(world::kBlockDefs[id].faces[f]);
    }
    // 工具图标层也占图集层（HUD/背包/掉落物用），不算白加载
    for (int i = 0; i < game::kToolCount; ++i) used.insert(game::kToolDefs[i].iconLayer);
    std::printf("  实际用到 %d 层（kLayerCount = %d）\n",
                (int)used.size(), world::kLayerCount);
    check((int)used.size() == world::kLayerCount, "每一层都被用到（没有白加载的图）");

    bool continuous = true;
    int expect = 0;
    for (int l : used) { if (l != expect) continuous = false; ++expect; }
    check(continuous, "用到的层号连续无空洞");
}

// 3. 染色只作用于需要染的方块，且不冲突
static void testTint() {
    std::printf("[test] 染色规则\n");

    // 草方块顶面必须是染色项，其余必须是白色
    const world::BlockDef& grass = world::kBlockDefs[world::kBlockGrass];
    const bool grassTinted =
        grass.tint[0] < 0.999f || grass.tint[1] < 0.999f || grass.tint[2] < 0.999f;
    check(grassTinted, "草方块是染色方块");

    // 草色 tint 的判据：**不再断言某个固定十六进制值**，而是断言
    // 「顶面染色后的颜色 == 侧面绿带的颜色」这个真正要满足的性质。
    //
    // 为什么改：原来这里写死 #91BD59（MC colormap 的平原草色），但那个值
    // 配上我们的侧面贴图（已上色的成品图，不经 tint）会让顶面暗 30%，
    // 接缝处出现一道明显的色差横线。tint 必须由「让两个面相等」反推，
    // 而不是照抄别处的常量——所以断言也该检查这个等式，不是那个数字。
    //
    // 两个输入都是实测常量（experiments/grass_probe 直接从 PNG 算出来）：
    //   草顶灰度图均值        (147.4, 147.4, 147.4)
    //   草侧绿带(y=0..2)均值  (110.9, 160.2,  67.0)
    const double kTopGrayMean   = 147.4;
    const double kSideGreen[3]  = { 110.9, 160.2, 67.0 };

    std::printf("  草色 tint = (%.3f, %.3f, %.3f) ≈ #%02X%02X%02X\n",
                grass.tint[0], grass.tint[1], grass.tint[2],
                (int)(grass.tint[0] * 255 + 0.5f),
                (int)(grass.tint[1] * 255 + 0.5f),
                (int)(grass.tint[2] * 255 + 0.5f));

    // 染色后的顶面颜色
    const double topTinted[3] = {
        kTopGrayMean * grass.tint[0],
        kTopGrayMean * grass.tint[1],
        kTopGrayMean * grass.tint[2],
    };
    std::printf("  顶面染色后 = (%.1f, %.1f, %.1f)，侧面绿带 = (%.1f, %.1f, %.1f)\n",
                topTinted[0], topTinted[1], topTinted[2],
                kSideGreen[0], kSideGreen[1], kSideGreen[2]);

    // 欧氏距离 < 8：这是图集层面的口径（不含 mipmap/雾/过滤，
    // 那些留到截图层的 experiments/grass_seam 去验，那里阈值是 20）。
    {
        double d2 = 0.0;
        for (int c = 0; c < 3; ++c) {
            const double d = topTinted[c] - kSideGreen[c];
            d2 += d * d;
        }
        const double dist = std::sqrt(d2);
        std::printf("  欧氏距离 %.2f\n", dist);
        check(dist < 8.0, "顶面染色后与侧面绿带一致");
    }

    // 绿色通道必须是最大分量：草是绿的。这条防「tint 抄错行」这类
    // 会把草染成灰或蓝的低级错误。
    check(grass.tint[1] > grass.tint[0] && grass.tint[0] > grass.tint[2],
          "tint 分量满足 G > R > B（草是绿的）");

    // 染色不得把任何像素推出 255：预乘是在 8bit 上做的，溢出会截断成白斑。
    // 灰度图实测最大值约 200（grass_probe 输出），乘 G 分量后必须仍在界内。
    check(200.0 * grass.tint[1] <= 255.0, "tint 不会让最亮像素溢出");

    // 除草方块外，其余全部不染色。
    // 这条断言保护的是「预乘方案的前提」：只有草顶是灰度图需要染，
    // 别的图本身就有颜色，再乘一次会变暗。
    bool othersClear = true;
    for (int id = 1; id < world::kBlockTypeCount; ++id) {
        if (id == world::kBlockGrass) continue;
        const world::BlockDef& d = world::kBlockDefs[id];
        if (d.tint[0] < 0.999f || d.tint[1] < 0.999f || d.tint[2] < 0.999f) {
            std::printf("  [FAIL] id=%d(%s) 也在染色\n", id, d.name);
            othersClear = false;
        }
    }
    check(othersClear, "只有草方块染色，其余全部乘 1");
}

// 4. 查表函数的安全性
static void testLookup() {
    std::printf("[test] 查表安全性\n");

    // 越界 ID 必须当空气，不能越界读
    check(world::blockDef(200).name == world::kBlockDefs[world::kBlockAir].name,
          "越界 ID 200 返回空气定义");
    check(world::blockDef(255).name == world::kBlockDefs[world::kBlockAir].name,
          "越界 ID 255 返回空气定义");
    check(world::layerForFace(world::kBlockGrass, 99) == 0, "非法面索引返回 0 层，不越界");
    check(world::layerForFace(world::kBlockGrass, -1) == 0, "负面索引返回 0 层");

    // 名字反查
    check(world::blockIdFromName("stone") == world::kBlockStone, "\"stone\" -> kBlockStone");
    check(world::blockIdFromName("grass_block") == world::kBlockGrass, "\"grass_block\" -> 1");
    check(world::blockIdFromName("nope") == world::kBlockAir, "未知名字 -> 空气");
    check(world::blockIdFromName(nullptr) == world::kBlockAir, "nullptr -> 空气");

    // 每个名字都能被反查回自己（名字必须唯一）
    bool roundTrip = true;
    for (int id = 1; id < world::kBlockTypeCount; ++id) {
        const uint8_t back = world::blockIdFromName(world::kBlockDefs[id].name);
        if (back != (uint8_t)id) {
            std::printf("  [FAIL] id=%d(%s) 反查得到 %d\n",
                        id, world::kBlockDefs[id].name, (int)back);
            roundTrip = false;
        }
    }
    check(roundTrip, "所有名字反查回原 ID（名字唯一）");
}

// 5. 六面语义：草方块和原木的顶/底/侧面必须真的不同
static void testFaceSemantics() {
    std::printf("[test] 六面语义\n");

    const world::BlockDef& g = world::kBlockDefs[world::kBlockGrass];
    check(g.faces[0] == world::kLayerGrassTop, "草方块 +Y 是草顶");
    check(g.faces[1] == world::kLayerDirt,     "草方块 -Y 是泥土（不是草底）");
    for (int f = 2; f <= 5; ++f) {
        if (g.faces[f] != world::kLayerGrassSide) {
            std::printf("  [FAIL] 草方块面 %d 不是草侧面\n", f);
            ++g_fail;
        }
    }
    check(true, "草方块 ±X/±Z 四面都是草侧面");

    const world::BlockDef& log = world::kBlockDefs[world::kBlockOakLog];
    check(log.faces[0] == world::kLayerOakLogTop, "原木 +Y 是年轮");
    check(log.faces[1] == world::kLayerOakLogTop, "原木 -Y 也是年轮");
    check(log.faces[2] == world::kLayerOakLog,    "原木 +X 是树皮");

    // 六面同图的方块：所有面必须一致
    for (int id : { (int)world::kBlockStone, (int)world::kBlockDirt,
                    (int)world::kBlockSand,  (int)world::kBlockBricks }) {
        const world::BlockDef& d = world::kBlockDefs[id];
        bool same = true;
        for (int f = 1; f < 6; ++f) if (d.faces[f] != d.faces[0]) same = false;
        if (!same) std::printf("  [FAIL] id=%d(%s) 六面不一致\n", id, d.name);
        check(same, "六面同图方块的六面一致");
    }
}

// 6. 与地形生成的联动：分层里出现的每种方块都必须查得到合理纹理
static void testTerrainIntegration() {
    std::printf("[test] 地形分层用到的方块\n");

    terrain::Config cfg;

    // 必须扫两个高度：y=4 是地表附近（草+泥土），y=0 是深层（石头+基岩）。
    // 只扫 y=4 会得到「没有石头」的假失败——这不是生成错了，是采样点选错了。
    std::set<int> present;
    for (int cy : { 0, 4 }) {
        world::Chunk c;
        c.pos = world::ChunkPos{0, cy, 0};
        world::generateChunkTerrain(c, cfg);
        for (int i = 0; i < world::kChunkVolume; ++i) {
            if (c.blocks[i] != world::kBlockAir) present.insert(c.blocks[i]);
        }
    }
    std::printf("  chunk(0,0,0)+chunk(0,4,0) 里出现的方块：");
    for (int id : present) std::printf("%s(%d) ", world::blockName((uint8_t)id), id);
    std::printf("\n");

    // 地表和深层加起来必须同时有草、泥土、石头、基岩
    check(present.count(world::kBlockGrass)   > 0, "有草方块");
    check(present.count(world::kBlockDirt)    > 0, "有泥土");
    check(present.count(world::kBlockStone)   > 0, "有石头");
    check(present.count(world::kBlockBedrock) > 0, "有基岩");

    // 每种出现的方块，六个面都必须能查到合法层
    bool allResolvable = true;
    for (int id : present) {
        for (int f = 0; f < 6; ++f) {
            const int l = world::layerForFace((uint8_t)id, f);
            if (l < 0 || l >= world::kLayerCount) allResolvable = false;
        }
    }
    check(allResolvable, "出现的每种方块六面都有合法层");
}

int main() {
    std::printf("=== 方块表自检 ===\n\n");
    testIdMatchesIndex();     std::printf("\n");
    testLayersInRange();      std::printf("\n");
    testTint();               std::printf("\n");
    testLookup();             std::printf("\n");
    testFaceSemantics();      std::printf("\n");
    testTerrainIntegration(); std::printf("\n");

    std::printf("=== 结果：%s（失败 %d 项）===\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
