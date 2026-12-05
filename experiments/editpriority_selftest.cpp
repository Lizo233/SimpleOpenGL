// editpriority_selftest.cpp —— 玩家编辑的 chunk 必须插队重建/上传
//
// 用户实测 bug：跨 chunk 放方块，只听到声音看不到方块，
// 等 Vertices 稳定（几千个新 chunk 全传完）才出现。
// 根因两处：
//   1. World::takeDirty() 按 unordered_map 顺序，编辑块混在新块里
//   2. Renderer 的 uploadMap_ 同样按 unordered_map 顺序，2 个/帧预算
// 本自检对第 1 处做可证伪判据；第 2 处由 renderer.h 的 min_element 保证。
#include <cstdio>
#include <memory>

#include "world.h"

static int g_fail = 0;
static void check(bool cond, const char* what) {
    if (!cond) { std::printf("  [FAIL] %s\n", what); ++g_fail; }
}

int main() {
    std::printf("[test] 玩家编辑的 chunk 在 takeDirty 中排最前\n");

    world::World w;
    terrain::Config cfg;
    cfg.baseHeight = 0; cfg.amplitude = 0; cfg.bedrockY = -4;

    // 先造 40 个新 chunk（模拟跨 chunk 后新进入视距的地形）
    for (int i = 0; i < 40; ++i) {
        w.ensureChunk(world::ChunkPos{ i + 1, 0, 0 }, cfg);
    }
    // 再造一个玩家编辑过的 chunk：放在最后插入，若按 map 顺序一定排末尾
    auto edited = w.ensureChunk(world::ChunkPos{ 0, 0, 0 }, cfg);
    // y=0 在 baseHeight=0 之上，原本是空气；放一格草 -> modified=true。
    // 注意不能用 y=-1：floorDiv(-1,16)=-1，那属于 chunk y=-1，不是这里。
    w.setBlockAt(8, 0, 8, 2);

    const bool modified = edited->modified.load(std::memory_order_relaxed);
    check(modified, "setBlockAt 应把 chunk 标为 modified");

    auto dirty = w.takeDirty();
    check(!dirty.empty(), "应有脏 chunk");
    check(dirty.front()->pos == world::ChunkPos{0,0,0},
          "玩家编辑的 chunk 必须排在 takeDirty 第一位");

    // 取走后手动清脏（模拟 worker 处理完），第二次调用不应再出现
    for (auto& c : dirty) c->dirty.store(false, std::memory_order_relaxed);
    auto dirty2 = w.takeDirty();
    for (auto& c : dirty2) {
        check(!(c->pos == world::ChunkPos{0,0,0}), "已处理的 chunk 不应再出现");
    }

    std::printf("%s\n", g_fail == 0 ? "[PASS] 编辑优先自检通过" : "[FAIL] 编辑优先自检失败");
    return g_fail == 0 ? 0 : 1;
}
