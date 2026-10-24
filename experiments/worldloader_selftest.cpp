// worldloader_selftest.cpp —— 区块流式加载的数值自检（不依赖 GL）
//
// 覆盖：
//  1. 加载范围是 11×11×11，且以玩家 chunk 为中心
//  2. 单 chunk 地形生成正确（只有地表那几层有方块）
//  3. 空 chunk 存在但不含方块
//  4. 玩家移动后自动加载新区域
//  5. 迟滞带：刚出加载范围不卸载，超出卸载半径才卸
//  6. 走远再回来，chunk 数回到稳定值（不泄漏）
//  7. 卸载的 chunk 标了 removed 标志
#include <cmath>
#include <cstdio>

#include "worldloader.h"

static int g_fail = 0;

static void check(bool cond, const char* what) {
    if (!cond) {
        std::printf("  [FAIL] %s\n", what);
        ++g_fail;
    }
}

static game::TerrainConfig makeCfg() {
    game::TerrainConfig c;
    c.groundY = 0;    // 地表顶面 y=0，方块占 y=-1
    c.depth = 4;      // y=-4..-1 实心
    return c;
}

// 1. 加载范围与规模
static void testLoadRange() {
    std::printf("[test] 加载范围 11x11x11\n");

    check(game::kLoadRadius == 5, "加载半径应为 5");
    check(game::kUnloadRadius == 6, "卸载半径应为 6");
    check(game::WorldLoader::expectedChunkCount() == 1331,
          "11^3 = 1331");

    const world::ChunkPos center{ 0, 0, 0 };
    check(game::WorldLoader::inLoadRange({ 0, 0, 0 }, center), "中心在范围内");
    check(game::WorldLoader::inLoadRange({ 5, 5, 5 }, center), "角落 (5,5,5) 在范围内");
    check(game::WorldLoader::inLoadRange({ -5, -5, -5 }, center), "(-5,-5,-5) 在范围内");
    check(!game::WorldLoader::inLoadRange({ 6, 0, 0 }, center), "(6,0,0) 超出");
    check(!game::WorldLoader::inLoadRange({ 0, -6, 0 }, center), "(0,-6,0) 超出");
}

// 2. 单 chunk 地形生成
static void testChunkTerrain() {
    std::printf("[test] 单 chunk 地形生成\n");
    world::World w;
    const game::TerrainConfig cfg = makeCfg();

    // 地表 chunk：cy = -1（方块占 y=-16..-1），地表顶面 y=0 落在这一层顶部
    const world::ChunkPos groundChunk{ 0, -1, 0 };
    auto chunk = w.ensureChunk(groundChunk, cfg.groundY, cfg.depth);
    check(chunk != nullptr, "应创建成功");

    // cy=-1 这一层里，y=-4..-1 是实心，y=-16..-5 是空气
    int solid = chunk->solidCount.load();
    std::printf("  地表 chunk (0,-1,0) solid=%d（期望 16*16*4=1024）\n", solid);
    check(solid == 16 * 16 * 4, "应恰好 4 层实心 = 1024");

    // 最顶层应是草
    std::printf("  顶层 ly=15 -> %d（期望 1=草）\n", (int)chunk->get(0, 15, 0));
    check(chunk->get(0, 15, 0) == world::kBlockGrass, "最顶层应是草");

    // 往下第二层应是泥土
    check(chunk->get(0, 14, 0) == world::kBlockDirt, "第二层应是泥土");

    // 再往下一格（y=-5）应该是空气
    check(chunk->get(0, 11, 0) == world::kBlockAir, "y=-5 应是空气");
}

// 3. 空 chunk
static void testEmptyChunk() {
    std::printf("[test] 空 chunk\n");
    world::World w;
    const game::TerrainConfig cfg = makeCfg();

    // 高空 chunk（cy=3，y=48..63）应该完全没方块
    auto high = w.ensureChunk({ 0, 3, 0 }, cfg.groundY, cfg.depth);
    check(high != nullptr, "空 chunk 也应存在（保留空间）");
    check(high->solidCount.load() == 0, "高空 chunk 应无方块");
    std::printf("  高空 chunk (0,3,0) solid=%d（期望 0）\n", high->solidCount.load());

    check(w.emptyChunkCount() == 1, "空 chunk 计数应为 1");
}

// 4/5/6. 移动加载、迟滞带、无泄漏
static void testLoadUnload() {
    std::printf("[test] 移动加载与迟滞带\n");
    world::World w;
    const game::TerrainConfig cfg = makeCfg();
    game::WorldLoader loader;

    int unloadCalls = 0;

    // 首次 update 在原点
    loader.update({ 0, 0, 0 }, w, cfg, [&](const world::ChunkPos&) { ++unloadCalls; });
    std::printf("  原点加载后 chunks=%zu（期望 %d）\n",
                w.chunkCount(), game::WorldLoader::expectedChunkCount());
    check((int)w.chunkCount() == game::WorldLoader::expectedChunkCount(),
          "首次应加载满 1331 个");

    // 同 chunk 内移动不应触发重新计算
    const int before = (int)w.chunkCount();
    loader.update({ 0, 0, 0 }, w, cfg, [&](const world::ChunkPos&) { ++unloadCalls; });
    check((int)w.chunkCount() == before, "同 chunk 内不应变化");

    // 移动 1 个 chunk：应加载新的一列，但卸载范围还没到
    loader.update({ 1, 0, 0 }, w, cfg, [&](const world::ChunkPos&) { ++unloadCalls; });
    std::printf("  前进 1 chunk 后 chunks=%zu unloadCalls=%d\n",
                w.chunkCount(), unloadCalls);
    check(unloadCalls == 0, "前进 1 chunk 不应触发卸载（迟滞带内）");

    // 移动 10 个 chunk（远超卸载半径）：应卸载一部分
    for (int i = 2; i <= 10; ++i) {
        loader.update({ i, 0, 0 }, w, cfg, [&](const world::ChunkPos&) { ++unloadCalls; });
    }
    std::printf("  前进 10 chunk 后 chunks=%zu unloadCalls=%d\n",
                w.chunkCount(), unloadCalls);
    check(unloadCalls > 0, "走远后应触发卸载");

    // chunk 数应稳定在 1331 附近（不是线性增长）
    const int stable = (int)w.chunkCount();
    std::printf("  稳定后 chunks=%d（期望接近 1331）\n", stable);
    check(stable >= 1331 && stable <= 1331 + 400,
          "chunk 数应稳定，不随距离线性增长");
}

// 6b. 走一圈回到原点，chunk 数应回到起始值
static void testNoLeak() {
    std::printf("[test] 走远再回来（无泄漏）\n");
    world::World w;
    const game::TerrainConfig cfg = makeCfg();
    game::WorldLoader loader;

    loader.update({ 0, 0, 0 }, w, cfg);
    const int startCount = (int)w.chunkCount();

    // 走一个 8 字：先往 +X 走 12 格，再回来，再往 +Z
    for (int i = 1; i <= 12; ++i) loader.update({ i, 0, 0 }, w, cfg);
    for (int i = 11; i >= 0; --i) loader.update({ i, 0, 0 }, w, cfg);
    for (int i = 1; i <= 12; ++i) loader.update({ 0, 0, i }, w, cfg);
    for (int i = 11; i >= 0; --i) loader.update({ 0, 0, i }, w, cfg);

    const int endCount = (int)w.chunkCount();
    std::printf("  起始 %d -> 绕行后回到原点 %d\n", startCount, endCount);
    // 注意：不能要求「完全等于起始值」。迟滞带会保留刚走过的区域，
    // 所以回到原点后会残留一圈（|d|<=6 的都留着）——这是设计目的，
    // 来回走动不必反复重建。判据改成「稳定有界」：
    //   上界 = (2*R_unload+1) * (2*R_load+1)^2 = 13*11*11 = 1573
    //   下界 = 1331（完整加载范围）
    const int upper = (2 * game::kUnloadRadius + 1) *
                      (2 * game::kLoadRadius + 1) *
                      (2 * game::kLoadRadius + 1);
    std::printf("  允许范围 [%d, %d]（含迟滞带残留）\n", startCount, upper);
    check(endCount >= startCount, "回到原点后应至少加载满完整范围");
    check(endCount <= upper, "残留不应超过迟滞带上界（否则是泄漏）");

    // 真正的泄漏判据：再走一遍完全相同的路径，chunk 数不应继续增长
    for (int i = 1; i <= 12; ++i) loader.update({ i, 0, 0 }, w, cfg);
    for (int i = 11; i >= 0; --i) loader.update({ i, 0, 0 }, w, cfg);
    for (int i = 1; i <= 12; ++i) loader.update({ 0, 0, i }, w, cfg);
    for (int i = 11; i >= 0; --i) loader.update({ 0, 0, i }, w, cfg);
    const int secondPass = (int)w.chunkCount();
    std::printf("  再走一遍同样路径 -> %d（应与上次数相同，不增长）\n", secondPass);
    check(secondPass == endCount, "重复同一路径不应继续增长（无泄漏）");
}

// 7. 卸载标记
static void testRemovedFlag() {
    std::printf("[test] 卸载标记\n");
    world::World w;
    const game::TerrainConfig cfg = makeCfg();

    auto c = w.ensureChunk({ 0, -1, 0 }, cfg.groundY, cfg.depth);
    check(!c->removed.load(), "新建时 removed 应为 false");

    const bool ok = w.removeChunk({ 0, -1, 0 });
    check(ok, "卸载应返回 true");
    check(c->removed.load(), "卸载后 removed 应为 true（工作线程据此丢弃结果）");
    check(!w.contains({ 0, -1, 0 }), "卸载后不应还在 map 里");

    const bool again = w.removeChunk({ 0, -1, 0 });
    check(!again, "重复卸载应返回 false");
}

int main() {
    std::printf("=== 区块流式加载自检 ===\n\n");
    testLoadRange();   std::printf("\n");
    testChunkTerrain();std::printf("\n");
    testEmptyChunk();  std::printf("\n");
    testLoadUnload();  std::printf("\n");
    testNoLeak();      std::printf("\n");
    testRemovedFlag();

    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
