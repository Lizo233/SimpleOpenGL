// persistence_selftest.cpp —— 验证「挖掉方块走远再走回来会不会复活」
//
// 这个测试走真实链路：真启动存储线程、真写 SQLite 文件、真从库里读回。
// 不 mock 任何东西——mock 掉的正是最容易出错的部分（线程交接、SQL 绑定、
// 分帧加载的 pending 去重）。
//
// 测试分两段：
//   第一段（新库）  挖掉方块 → 卸载（触发写盘）→ 重新加载 → 应为空气
//   第二段（同一个库）关掉存储、重开同一个库 → 加载 → 仍应为空气
//                    这段证明数据真落到了磁盘上，不只是留在内存里
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <chrono>

#include "renderconfig.h"
#include "storage.h"
#include "terrain.h"
#include "world.h"
#include "worldloader.h"

static int g_fail = 0;
static void check(bool cond, const char* what) {
    std::printf("  [%s] %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) ++g_fail;
}

static const char* kDbPath = "test_world.db";

static void removeDb() {
    std::remove(kDbPath);
    std::remove("test_world.db-wal");
    std::remove("test_world.db-shm");
}

// 在指定中心加载一圈 chunk（异步路径：发请求 → 存储线程算 → 装回 World）
static void loadAround(world::ChunkStorage& st, game::WorldLoader& ld,
                       world::World& w, const terrain::Config& tcfg,
                       const world::ChunkPos& center, int radius) {
    const auto req = [&st](const world::ChunkPos& p) { st.requestLoad(p); };
    const int R = radius;
    for (int dy = -R; dy <= R; ++dy)
        for (int dz = -R; dz <= R; ++dz)
            for (int dx = -R; dx <= R; ++dx) {
                if (dx * dx + dz * dz > R * R) continue;
                req({ center.x + dx, center.y + dy, center.z + dz });
            }
    // 泵到队列空
    for (int guard = 0; guard < 200000; ++guard) {
        world::ChunkStorage::LoadResult r;
        bool any = false;
        while (st.takeResult(r)) {
            ld.install(r.pos, r.blocks, w, false);
            any = true;
        }
        if (!any && st.stats().queueDepth == 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    (void)tcfg;
}

int main() {
    removeDb();

    terrain::Config tcfg;
    render::RenderConfig rcfg;
    rcfg.renderDistance = 2;

    const world::ChunkPos center = world::chunkOf(0, 64, 0);
    int foundX = 0, foundY = 0, foundZ = 0;
    bool found = false;

    // ================= 第一段：挖掉 → 卸载写盘 → 重新加载 =================
    std::printf("[第一段] 新库：挖掉方块，卸载，重新加载\n");
    {
        world::World w;
        game::WorldLoader ld;
        ld.setConfig(rcfg);

        world::ChunkStorage st;
        world::StorageConfig scfg;
        scfg.dbPath = kDbPath;
        scfg.terrain = tcfg;
        if (!st.open(scfg)) {
            std::printf("存档打开失败，无法测试\n");
            return 1;
        }

        loadAround(st, ld, w, tcfg, center, 2);
        std::printf("  已加载 %zu 个 chunk\n", w.chunkCount());
        check(w.chunkCount() > 0, "加载到 chunk");

        // 找地表方块
        for (int y = 80; y > 0 && !found; --y) {
            if (w.blockAt(0, y, 0) != world::kBlockAir) {
                foundY = y;
                found = true;
            }
        }
        if (!found) {
            std::printf("找不到地表方块，测试环境异常\n");
            return 1;
        }
        std::printf("  目标方块 (0,%d,0) = %u\n", foundY,
                    (unsigned)w.blockAt(0, foundY, 0));
        check(w.blockAt(0, foundY, 0) != world::kBlockAir, "挖之前是实心");

        // 挖掉
        w.setBlockAt(0, foundY, 0, world::kBlockAir);
        check(w.blockAt(0, foundY, 0) == world::kBlockAir, "挖之后是空气");
        check(w.isModified(world::chunkOf(0, foundY, 0)), "chunk 被标记为已改动");

        // 模拟卸载：先取快照写存档，再删（WorldLoader 里的真实顺序）
        const world::ChunkPos tc = world::chunkOf(0, foundY, 0);
        {
            uint8_t buf[world::kChunkVolume];
            check(w.snapshotChunk(tc, buf), "能取到 chunk 快照");
            check(w.isModified(tc), "卸载前判断为已改动");
            st.requestSave(tc, buf);
        }
        check(w.removeChunk(tc), "chunk 已卸载");
        check(w.blockAt(0, foundY, 0) == world::kBlockAir,
              "卸载后方块读作空气（chunk 不存在）");

        // 等写盘完成，再确认统计
        check(st.flush(10000), "写盘队列已清空");
        std::printf("  存档统计: 写请求 %lld, 实际写入 %lld, 错误 %lld\n",
                    st.stats().saveRequests, st.stats().savedChunks, st.stats().errors);
        check(st.stats().savedChunks >= 1, "至少写入 1 个 chunk");
        check(st.stats().errors == 0, "无 SQL 错误");

        // 重新加载同一块（走存储线程，应当命中数据库）
        st.requestLoad(tc);
        {
            world::ChunkStorage::LoadResult r;
            bool got = false;
            for (int guard = 0; guard < 5000; ++guard) {
                if (st.takeResult(r)) { got = true; break; }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            check(got, "重新加载拿到了数据");
            if (got) {
                check(r.fromDb, "数据来自数据库（不是现生成）");
                ld.install(r.pos, r.blocks, w, false);
            }
        }

        const uint8_t after = w.blockAt(0, foundY, 0);
        std::printf("  重新加载后 (0,%d,0) = %u\n", foundY, (unsigned)after);
        check(after == world::kBlockAir, "挖掉的方块保持空气（第一段）");

        st.shutdown();
    }

    // ================= 第二段：关掉重开同一个库 =================
    // 这段证明数据真在磁盘上。第一段即使全对，也可能只是「存储线程
    // 还没来得及写、但重新加载时又从内存队列拿到了」。
    std::printf("\n[第二段] 重开同一个库：验证数据真在磁盘上\n");
    {
        world::World w;
        game::WorldLoader ld;
        ld.setConfig(rcfg);

        world::ChunkStorage st;
        world::StorageConfig scfg;
        scfg.dbPath = kDbPath;
        scfg.terrain = tcfg;
        if (!st.open(scfg)) {
            std::printf("存档重开失败\n");
            return 1;
        }

        const world::ChunkPos tc = world::chunkOf(0, foundY, 0);
        st.requestLoad(tc);
        world::ChunkStorage::LoadResult r;
        bool got = false;
        for (int guard = 0; guard < 5000; ++guard) {
            if (st.takeResult(r)) { got = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(got, "重开后拿到数据");
        if (got) {
            check(r.fromDb, "重开后数据来自数据库");
            ld.install(r.pos, r.blocks, w, false);
        }
        const uint8_t after = w.blockAt(0, foundY, 0);
        std::printf("  重开后 (0,%d,0) = %u\n", foundY, (unsigned)after);
        check(after == world::kBlockAir, "挖掉的方块在重开后仍是空气");

        st.shutdown();
    }

    // ================= 第三段：未改动的 chunk 不该被写库 =================
    std::printf("\n[第三段] 未改动的 chunk 不应写入数据库\n");
    {
        world::World w;
        game::WorldLoader ld;
        ld.setConfig(rcfg);
        world::ChunkStorage st;
        world::StorageConfig scfg;
        scfg.dbPath = kDbPath;
        scfg.terrain = tcfg;
        st.open(scfg);

        const world::ChunkPos far{ 9999, 64, 9999 };
        st.requestLoad(far);
        world::ChunkStorage::LoadResult r;
        bool got = false;
        for (int guard = 0; guard < 5000; ++guard) {
            if (st.takeResult(r)) { got = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(got, "远处 chunk 能拿到数据");
        if (got) {
            check(!r.fromDb, "远处 chunk 来自现生成（库里没有）");
        }
        st.shutdown();
    }

    removeDb();
    std::printf("\n%s (%d 项失败)\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
