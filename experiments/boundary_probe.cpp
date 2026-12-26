// boundary_probe.cpp —— 复现「区块边界挖方块不更新」
#include <cstdio>
#include <thread>
#include <chrono>
#include <mutex>
#include <unordered_map>
#include <atomic>
#include "world.h"
#include "chunkmesh.h"

using namespace world;

int main() {
    World w;
    uint8_t a[kChunkVolume] = {}, b[kChunkVolume] = {};
    a[blockIndex(15, 8, 8)] = kBlockStone;   // A 的 +X 边界块
    b[blockIndex(0, 8, 8)] = kBlockStone;    // B 的 -X 边界块，紧贴 A
    w.installChunk({0, 0, 0}, a, true, false);
    w.installChunk({1, 0, 0}, b, true, false);

    std::mutex m;
    std::unordered_map<int, int> verts;
    std::atomic<int> built{0};
    w.startWorkers(1, [&](MeshResult&& r) {
        std::lock_guard<std::mutex> lk(m);
        verts[r.pos.x] = (int)(r.vertices.size() / 7);
        built.fetch_add(1);
    });

    auto waitIdle = [&](int want) {
        for (int i = 0; i < 300; ++i) {
            if (built.load() >= want && w.dirtyChunkCount() == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
                if (w.dirtyChunkCount() == 0) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    };
    waitIdle(2);
    {
        std::lock_guard<std::mutex> lk(m);
        std::printf("initial: A(%d,0,0)=%d verts  B(1,0,0)=%d verts  built=%d\n",
                    0, verts.count(0) ? verts[0] : -1,
                    verts.count(1) ? verts[1] : -1, built.load());
    }

    // 模拟在 B 的边界块上挖掉（世界坐标 x=16, y=8, z=8）
    w.setBlockAt(16, 8, 8, kBlockAir);
    std::printf("after setBlockAt: dirty=%d\n", w.dirtyChunkCount());
    waitIdle(built.load() + 2);
    {
        std::lock_guard<std::mutex> lk(m);
        std::printf("after dig: A=%d verts  B=%d verts  built=%d dirty=%d\n",
                    verts.count(0) ? verts[0] : -1,
                    verts.count(1) ? verts[1] : -1,
                    built.load(), w.dirtyChunkCount());
    }
    w.shutdown();
    return 0;
}
