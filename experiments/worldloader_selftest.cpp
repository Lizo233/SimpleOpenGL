// worldloader_selftest.cpp —— 区块流式加载的数值自检（不依赖 GL）
//
// 覆盖：
//  1. 圆柱形加载范围（水平圆形 + 竖直方形）与规模
//  2. RenderConfig 的派生量与约束链
//  3. 单 chunk 地形生成正确
//  4. 空 chunk 存在但不含方块
//  5. 移动加载、迟滞带、分帧加载预算
//  6. 走远再回来的有界性、重复路径不增长
//  7. 卸载标记
#include <cmath>
#include <cstdio>

#include "renderconfig.h"
#include "worldloader.h"

static int g_fail = 0;

static void check(bool cond, const char* what) {
    if (!cond) {
        std::printf("  [FAIL] %s\n", what);
        ++g_fail;
    }
}

// 自检用平坦地形：amplitude=0 时 heightAt 恒等于 baseHeight，
// 实心区间恒为 [bedrockY, baseHeight)。
// 取 bedrockY=-4、baseHeight=0，就是「实心 y=-4..-1」，
// 与原来自检的期望值（1024 个方块、顶层是草等）完全一致。
static terrain::Config makeCfg() {
    terrain::Config c;
    c.baseHeight = 0;    // 地表顶面 y=0，方块占 y=-1
    c.amplitude  = 0;    // 平坦：不起伏
    c.bedrockY   = -4;   // 实心 y=-4..-1，共 4 层
    return c;
}

// 1. 圆柱形范围
static void testLoadRange() {
    std::printf("[test] 圆柱形加载范围\n");

    // 圆柱判定：水平圆形 + 竖直方形
    const world::ChunkPos c{ 0, 0, 0 };
    const int R = 5;

    check(game::WorldLoader::inLoadRange({ 0, 0, 0 }, c, R), "中心在范围内");
    check(game::WorldLoader::inLoadRange({ 5, 0, 0 }, c, R), "(5,0,0) 在水平半径上");
    check(game::WorldLoader::inLoadRange({ 0, 5, 0 }, c, R), "(0,5,0) 竖直边界内");
    check(!game::WorldLoader::inLoadRange({ 6, 0, 0 }, c, R), "(6,0,0) 水平超出");

    // 角落 (5,5,0)：方形会在范围内，圆形不在（5²+5²=50 > 25）
    check(!game::WorldLoader::inLoadRange({ 5, 0, 5 }, c, R),
          "(5,0,5) 角落应排除（圆柱 vs 方形 的关键差别）");
    // 但 (3,0,4)：3²+4²=25 = R²，恰好在边界上
    check(game::WorldLoader::inLoadRange({ 3, 0, 4 }, c, R),
          "(3,0,4) 恰在圆边界上，应包含");

    // 规模：水平 81 格/层 × 11 层 = 891
    const int n = game::WorldLoader::expectedChunkCount(R);
    std::printf("  R=%d 期望 chunk 数 = %d（水平 81 格/层 × 11 层）\n", R, n);
    check(n == 891, "R=5 圆柱应为 891");

    // 对比方形：11³ = 1331，圆形应更少
    check(n < 1331, "圆柱应比方形的 1331 少");
    std::printf("  相比方形 1331 省 %.0f%%\n", 100.0 * (1331 - n) / 1331.0);

    // 其他半径
    std::printf("  R=2 -> %d, R=3 -> %d, R=8 -> %d\n",
                game::WorldLoader::expectedChunkCount(2),
                game::WorldLoader::expectedChunkCount(3),
                game::WorldLoader::expectedChunkCount(8));
    check(game::WorldLoader::expectedChunkCount(2) == 65, "R=2 应为 65");
    check(game::WorldLoader::expectedChunkCount(3) == 203, "R=3 应为 203");
}

// 2. RenderConfig 派生量与约束
static void testRenderConfig() {
    std::printf("[test] RenderConfig 派生量\n");

    render::RenderConfig cfg;   // 默认渲染距离（见 kDefaultRenderDistance）
    std::printf("  R=%d: 加载半径=%.0f 雾=%.0f~%.0f 远平面=%.0f\n",
                cfg.renderDistance, (double)cfg.loadRadiusBlocks,
                (double)cfg.fogStart, (double)cfg.fogEnd, (double)cfg.farPlane);

    // 默认值从 kDefaultRenderDistance 推导，不写死数字。
    // 之前这里写死 R=5 / 80 / 76 / 68 / 120，默认改成 12 后全部失效，
    // 但当时没重跑这个自检，直到一次全量回归才暴露。
    // 断言应该校验「派生关系」，而不是「某个历史快照的具体数值」。
    const int R0 = render::kDefaultRenderDistance;
    const float radius0 = (float)(R0 * render::kBlocksPerChunkSide);
    const float fogEnd0 = radius0 - render::kFogEndInset;
    const float fogStart0 = radius0 - render::kFogStartInset;
    const float far0 = radius0 * render::kFarPlaneScale;

    check(cfg.renderDistance == R0,
          "默认渲染距离应等于 kDefaultRenderDistance");
    check(std::fabs(cfg.loadRadiusBlocks - radius0) < 0.01f,
          "加载半径应为 R × 16");
    check(std::fabs(cfg.fogEnd - fogEnd0) < 0.01f,
          "雾终点应为 加载半径 - kFogEndInset");
    check(std::fabs(cfg.fogStart - fogStart0) < 0.01f,
          "雾起点应为 加载半径 - kFogStartInset");
    check(std::fabs(cfg.farPlane - far0) < 0.01f,
          "远平面应为 加载半径 × kFarPlaneScale");
    check(cfg.constraintsHold(), "约束链应成立");

    // 改渲染距离
    check(cfg.setRenderDistance(3), "改成 3 应返回 changed=true");
    std::printf("  R=3: 加载半径=%.0f 雾=%.0f~%.0f 远平面=%.0f\n",
                (double)cfg.loadRadiusBlocks, (double)cfg.fogStart,
                (double)cfg.fogEnd, (double)cfg.farPlane);
    check(std::fabs(cfg.loadRadiusBlocks - 48.0f) < 0.01f, "R=3 加载半径 48");
    check(std::fabs(cfg.fogEnd - 44.0f) < 0.01f, "R=3 雾终点 44");
    check(std::fabs(cfg.fogStart - 36.0f) < 0.01f, "R=3 雾起点 36");
    check(std::fabs(cfg.farPlane - 72.0f) < 0.01f, "R=3 远平面 72（48 × 1.5）");
    check(cfg.constraintsHold(), "R=3 约束链应成立");

    // 比例关系：远平面恒为加载半径的 1.5 倍（对所有合法半径都成立）
    {
        bool ratioOk = true;
        for (int r = render::kMinRenderDistance; r <= render::kMaxRenderDistance; ++r) {
            render::RenderConfig c;
            c.setRenderDistance(r);
            const float expect = c.loadRadiusBlocks * render::kFarPlaneScale;
            if (std::fabs(c.farPlane - expect) > 0.01f) {
                std::printf("  [FAIL] R=%d 远平面 %.1f != 加载半径 %.1f x %.1f\n",
                            r, (double)c.farPlane,
                            (double)c.loadRadiusBlocks,
                            (double)render::kFarPlaneScale);
                ratioOk = false;
            }
        }
        check(ratioOk, "远平面应恒为加载半径的 1.5 倍");
        std::printf("  远平面 = 加载半径 × %.1f（R=2..32 全部成立）\n",
                    (double)render::kFarPlaneScale);
    }

    // 钳制：下限 2
    cfg.setRenderDistance(1);
    std::printf("  setRenderDistance(1) -> R=%d（应钳到 2）\n", cfg.renderDistance);
    check(cfg.renderDistance == 2, "低于下限应钳到 2");
    check(cfg.constraintsHold(), "R=2 约束链应成立");
    std::printf("  R=2: 雾=%.0f~%.0f（起点必须 > 0）\n",
                (double)cfg.fogStart, (double)cfg.fogEnd);
    check(cfg.fogStart > 0.0f, "R=2 雾起点应 > 0（否则除零）");

    // 钳制：上限 32
    cfg.setRenderDistance(999);
    std::printf("  setRenderDistance(999) -> R=%d（应钳到 32）\n", cfg.renderDistance);
    check(cfg.renderDistance == 32, "超过上限应钳到 32");
    check(cfg.constraintsHold(), "R=32 约束链应成立");

    // 全部合法半径的约束链都成立
    bool allOk = true;
    for (int r = render::kMinRenderDistance; r <= render::kMaxRenderDistance; ++r) {
        render::RenderConfig c;
        c.setRenderDistance(r);
        if (!c.constraintsHold()) {
            std::printf("  [FAIL] R=%d 约束链不成立: fog %.1f~%.1f far %.1f\n",
                        r, (double)c.fogStart, (double)c.fogEnd, (double)c.farPlane);
            allOk = false;
        }
    }
    check(allOk, "所有合法半径的约束链都应成立");
    std::printf("  R=2..32 全部约束链检查完成\n");
}

// 3. 单 chunk 地形生成
static void testChunkTerrain() {
    std::printf("[test] 单 chunk 地形生成\n");
    world::World w;
    const terrain::Config cfg = makeCfg();

    const world::ChunkPos groundChunk{ 0, -1, 0 };
    auto chunk = w.ensureChunk(groundChunk, cfg);
    check(chunk != nullptr, "应创建成功");

    int solid = chunk->solidCount.load();
    std::printf("  地表 chunk (0,-1,0) solid=%d（期望 16*16*4=1024）\n", solid);
    check(solid == 16 * 16 * 4, "应恰好 4 层实心 = 1024");
    check(chunk->get(0, 15, 0) == world::kBlockGrass, "最顶层应是草");
    check(chunk->get(0, 14, 0) == world::kBlockDirt, "第二层应是泥土");
    check(chunk->get(0, 11, 0) == world::kBlockAir, "y=-5 应是空气");
}

// 4. 空 chunk
static void testEmptyChunk() {
    std::printf("[test] 空 chunk\n");
    world::World w;
    const terrain::Config cfg = makeCfg();

    auto high = w.ensureChunk({ 0, 3, 0 }, cfg);
    check(high != nullptr, "空 chunk 也应存在（保留空间）");
    check(high->solidCount.load() == 0, "高空 chunk 应无方块");
    check(w.emptyChunkCount() == 1, "空 chunk 计数应为 1");
}

// 5. 移动加载、迟滞带、分帧预算
static void testLoadUnload() {
    std::printf("[test] 移动加载与迟滞带\n");
    world::World w;
    const terrain::Config cfg = makeCfg();
    game::WorldLoader loader;

    render::RenderConfig rc;   // R=5
    loader.setConfig(rc);

    int unloadCalls = 0;
    auto onUnload = [&](const world::ChunkPos&) { ++unloadCalls; };

    // 首次：受每帧预算限制，要循环若干次才加载完
    const world::ChunkPos origin{ 0, 0, 0 };
    int frames = 0;
    for (int i = 0; i < 1000; ++i) {
        loader.update(origin, w, cfg, onUnload);
        ++frames;
        if (loader.stats().pendingLoad == 0) break;
    }
    const int expected = game::WorldLoader::expectedChunkCount(rc.renderDistance);
    std::printf("  首次加载用 %d 帧，chunks=%zu（期望 %d）\n",
                frames, w.chunkCount(), expected);
    check((int)w.chunkCount() == expected, "首次应加载满圆柱范围");
    // 891 个 / 每帧 64 -> 至少 14 帧
    check(frames >= 14, "应受每帧预算限制（891/64 ≈ 14 帧）");
    check(frames < 1000, "不应无限循环");

    // 同 chunk 内不应变化
    const int before = (int)w.chunkCount();
    loader.update(origin, w, cfg, onUnload);
    check((int)w.chunkCount() == before, "同 chunk 内不应变化");

    // 前进 1 chunk：应加载新的一列，迟滞带内不卸载
    loader.update({ 1, 0, 0 }, w, cfg, onUnload);
    std::printf("  前进 1 chunk 后 chunks=%zu unloadCalls=%d\n",
                w.chunkCount(), unloadCalls);
    check(unloadCalls == 0, "前进 1 chunk 不应触发卸载（迟滞带内）");

    // 走远：应卸载
    for (int i = 2; i <= 10; ++i) loader.update({ i, 0, 0 }, w, cfg, onUnload);
    std::printf("  前进 10 chunk 后 chunks=%zu unloadCalls=%d\n",
                w.chunkCount(), unloadCalls);
    check(unloadCalls > 0, "走远后应触发卸载");
}

// 6. 无泄漏
static void testNoLeak() {
    std::printf("[test] 走远再回来（无泄漏）\n");
    world::World w;
    const terrain::Config cfg = makeCfg();
    game::WorldLoader loader;
    render::RenderConfig rc;
    loader.setConfig(rc);

    // 辅助：跑完整一轮同步（受预算限制可能要多帧）
    auto sync = [&](const world::ChunkPos& c) {
        for (int i = 0; i < 200; ++i) {
            loader.update(c, w, cfg);
            if (loader.stats().pendingLoad == 0) break;
        }
    };

    sync({ 0, 0, 0 });
    const int startCount = (int)w.chunkCount();

    for (int i = 1; i <= 12; ++i) sync({ i, 0, 0 });
    for (int i = 11; i >= 0; --i) sync({ i, 0, 0 });
    for (int i = 1; i <= 12; ++i) sync({ 0, 0, i });
    for (int i = 11; i >= 0; --i) sync({ 0, 0, i });

    const int endCount = (int)w.chunkCount();
    std::printf("  起始 %d -> 绕行后回到原点 %d\n", startCount, endCount);
    check(endCount >= startCount, "回到原点后应至少加载满完整范围");

    // 残留上界按几何推导，不用「startCount × 常数」这种拍脑袋倍数。
    //
    // 迟滞带保留的范围 = 当前范围 + 走过的轨迹带。
    // 保守上界：起点范围与终点范围各自是 R 的圆柱，两者中心相距最远
    // 12 格，所以并集不超过「半径 R+12 的圆柱」。
    // 用 expectedChunkCount(R + 12) 当上界，它随 R 自动伸缩，
    // 不会再像固定 2 倍那样在大半径下失效。
    {
        const int R = rc.renderDistance;
        const int upper = game::WorldLoader::expectedChunkCount(R + 12);
        std::printf("  残留上界 = 半径 %d 的圆柱 = %d（实际 %d）\n",
                    R + 12, upper, endCount);
        check(endCount <= upper, "残留不应超过「半径 R+12 圆柱」上界");
    }

    // 真正的泄漏判据：再走一遍同样路径，不应继续增长
    for (int i = 1; i <= 12; ++i) sync({ i, 0, 0 });
    for (int i = 11; i >= 0; --i) sync({ i, 0, 0 });
    for (int i = 1; i <= 12; ++i) sync({ 0, 0, i });
    for (int i = 11; i >= 0; --i) sync({ 0, 0, i });
    const int secondPass = (int)w.chunkCount();
    std::printf("  再走一遍同样路径 -> %d（应与上次数相同）\n", secondPass);
    check(secondPass == endCount, "重复同一路径不应继续增长（无泄漏）");
}

// 7. 卸载标记
static void testRemovedFlag() {
    std::printf("[test] 卸载标记\n");
    world::World w;
    const terrain::Config cfg = makeCfg();

    auto c = w.ensureChunk({ 0, -1, 0 }, cfg);
    check(!c->removed.load(), "新建时 removed 应为 false");

    check(w.removeChunk({ 0, -1, 0 }), "卸载应返回 true");
    check(c->removed.load(), "卸载后 removed 应为 true");
    check(!w.contains({ 0, -1, 0 }), "卸载后不应还在 map 里");
    check(!w.removeChunk({ 0, -1, 0 }), "重复卸载应返回 false");
}

// 8. 扫描表跨 chunk 复用
//
// 不变量：扫描表存的是「相对中心的偏移」，排序键与中心位置无关，
// 所以玩家跨 chunk 只应拨游标、绝不重建整表。
//
// 为什么单独测它：旧实现每次 centerChanged 都重建 26301 条并 stable_sort，
// 实测单帧 8~9ms（240fps 预算只有 4.17ms），表现为「一走位就卡一下」。
// 这条断言把「跨 chunk 不重建」钉成不变量，防止以后又改回重建。
static void testScanTableReuse() {
    std::printf("[test] 扫描表跨 chunk 复用\n");
    world::World w;
    const terrain::Config cfg = makeCfg();
    game::WorldLoader loader;
    render::RenderConfig rc;
    loader.setConfig(rc);

    // 首次加载完，记下建表次数
    for (int i = 0; i < 1000; ++i) {
        loader.update({ 0, 0, 0 }, w, cfg);
        if (loader.stats().pendingLoad == 0) break;
    }
    const long long buildsAfterFirst = loader.stats().scanBuilds;
    check(buildsAfterFirst == 1, "首次加载应恰好建表 1 次");

    // 走 40 个 chunk（远超加载半径 R=5，会反复卸载+重载）
    int centers = 0;
    for (int i = 1; i <= 40; ++i) {
        loader.update({ i, 0, 0 }, w, cfg);
        ++centers;
    }
    const game::LoaderStats& s = loader.stats();
    std::printf("  走过 %d 个 chunk：scanBuilds=%lld centerChanges=%lld rewinds=%lld\n",
                centers, s.scanBuilds, s.centerChanges, s.scanRewinds);
    check(s.scanBuilds == 1, "跨 40 个 chunk 后仍应只有 1 次建表（不重建）");
    check(s.centerChanges == 40, "中心应变化 40 次（被正确检测到）");
    check(s.scanRewinds >= 40, "每次中心变化都应拨回游标");

    // 半径变了才该重建
    render::RenderConfig wider;
    wider.setRenderDistance(rc.renderDistance + 1);
    loader.setConfig(wider);
    for (int i = 0; i < 1000; ++i) {
        loader.update({ 40, 0, 0 }, w, cfg);
        if (loader.stats().pendingLoad == 0) break;
    }
    std::printf("  改半径后 scanBuilds=%lld\n", loader.stats().scanBuilds);
    check(loader.stats().scanBuilds == 2, "只有半径变化才应重建（第 2 次）");
}

int main() {
    std::printf("=== 区块流式加载自检 ===\n\n");
    testLoadRange();    std::printf("\n");
    testRenderConfig(); std::printf("\n");
    testChunkTerrain(); std::printf("\n");
    testEmptyChunk();   std::printf("\n");
    testLoadUnload();   std::printf("\n");
    testNoLeak();       std::printf("\n");
    testRemovedFlag();  std::printf("\n");
    testScanTableReuse();

    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
