// drops_selftest.cpp —— 掉落物系统自检（纯逻辑：World + DropSystem + Inventory）
//
// 验证：
//  1. 重力与碰撞：掉落物从空中落到地面，停在方块顶面（底部中心 y = 方块顶）
//  2. 拾取延迟：刚掉出来 kPickupDelay 内不被捡起
//  3. 自动拾取：靠近后进物品栏，数量正确
//  4. 物品栏满：拾取不完整时留在原地，数量为剩余
//  5. 过期清理：超过 kDropLifetime 自动消失
//  6. 确定性：同一种子同一初始状态 -> 同一落点
#include <cstdio>
#include <cstdint>
#include <cmath>

#include "drops.h"
#include "inventory.h"
#include "world.h"

static int g_fail = 0;
static void check(bool c, const char* what) {
    std::printf("  %s %s\n", c ? "[ok]  " : "[FAIL]", what);
    if (!c) ++g_fail;
}

static void makeFloor(world::World& w) {
    for (int x = -4; x <= 4; ++x)
        for (int z = -4; z <= 4; ++z)
            w.setBlockAt(x, 0, z, world::kBlockStone);
}

// 1. 重力与碰撞
static void testGravity() {
    std::printf("[test] 重力与碰撞\n");
    world::World w;
    makeFloor(w);
    game::DropSystem ds;
    ds.spawn(0, 3, 0, world::kBlockDirt, 1);   // 底部中心 (0.5, 3.5, 0.5)
    const glm::vec3 farPlayer(50.0f, 10.0f, 50.0f);
    game::Inventory inv;
    for (int i = 0; i < 240; ++i) ds.update(w, farPlayer, 1.0f / 60.0f, inv);
    check(ds.drops.size() == 1, "掉落物仍存在");
    if (!ds.drops.empty()) {
        const float y = ds.drops[0].pos.y;
        std::printf("  落地 y=%.4f（期望 1.0 = 方块顶面）\n", (double)y);
        check(std::fabs(y - 1.0f) < 0.02f, "停在方块顶面 y=1.0");
        check(ds.drops[0].onGround, "onGround 为真");
        // 落地摩擦：水平初速度要衰减掉，不能一直滑（实测曾 20 秒滑出 14 格）
        const float dx = std::fabs(ds.drops[0].pos.x - 0.5f);
        const float dz = std::fabs(ds.drops[0].pos.z - 0.5f);
        std::printf("  落地后水平偏移 dx=%.3f dz=%.3f，速度 vx=%.4f vz=%.4f\n",
                    (double)dx, (double)dz,
                    (double)ds.drops[0].vel.x, (double)ds.drops[0].vel.z);
        check(dx < 0.7f && dz < 0.7f, "落地后停在原地附近（只保留下落期间的水平漂移）");
        check(ds.drops[0].vel.x == 0.0f && ds.drops[0].vel.z == 0.0f,
              "落地摩擦把水平速度衰减到 0（不持续滑行）");
    }
}

// 2/3. 拾取延迟与自动拾取
static void testPickup() {
    std::printf("[test] 拾取延迟与自动拾取\n");
    world::World w;
    makeFloor(w);
    game::DropSystem ds;
    ds.spawn(0, 0, 0, world::kBlockDirt, 3);
    game::Inventory inv;
    for (int i = 0; i < game::kInventorySlots; ++i) inv.slots[i].clear();
    const glm::vec3 player(0.5f, 1.0f, 0.5f);

    // 第一帧 age 很小，不该被捡
    ds.update(w, player, 0.05f, inv);
    check(inv.slots[0].empty(), "拾取延迟内不被捡起");
    check(ds.drops.size() == 1, "掉落物仍在原地");

    // 推进超过 kPickupDelay：物品进包，但掉落物进入拾取动画（不立即删除）
    bool animStarted = false;
    for (int i = 0; i < 30 && !animStarted; ++i) {
        ds.update(w, player, 1.0f / 60.0f, inv);
        if (!ds.drops.empty() && ds.drops[0].pickupT >= 0.0f) animStarted = true;
    }
    check(animStarted, "拾取触发后进入拾取动画（pickupT >= 0）");
    check(inv.slots[0].id == world::kBlockDirt && inv.slots[0].count == 3, "物品栏收到 3 个泥土");
    if (!ds.drops.empty()) {
        check(ds.drops[0].pickupT >= 0.0f && ds.drops[0].pickupT < 1.0f,
              "动画进行中 pickupT 在 0..1 之间");
        const glm::vec3 center = player + glm::vec3(0.0f, 0.9f, 0.0f);
        const float d0 = glm::length(ds.drops[0].pos - center);
        // 再推进几帧，应该向玩家中心靠近
        for (int i = 0; i < 5; ++i) ds.update(w, player, 1.0f / 60.0f, inv);
        if (!ds.drops.empty()) {
            const float d1 = glm::length(ds.drops[0].pos - center);
            std::printf("  动画中距玩家中心 %.3f -> %.3f\n", (double)d0, (double)d1);
            check(d1 < d0, "动画期间掉落物飞向玩家");
        }
    }
    // 走完动画（kPickupAnimTime 秒）后移除
    for (int i = 0; i < 60; ++i) ds.update(w, player, 1.0f / 60.0f, inv);
    check(ds.drops.empty(), "动画结束后掉落物被移除");
    check(inv.slots[0].count == 3, "动画期间不重复入包（仍是 3 个）");
}

// 4. 物品栏满时拾取不完整
static void testFullInventory() {
    std::printf("[test] 物品栏满\n");
    world::World w;
    makeFloor(w);
    game::DropSystem ds;
    ds.spawn(0, 0, 0, world::kBlockDirt, 10);
    game::Inventory inv;
    for (int i = 0; i < game::kInventorySlots; ++i) {
        inv.slots[i].id = world::kBlockSand;
        inv.slots[i].count = game::kMaxStack;
    }
    const glm::vec3 player(0.5f, 1.0f, 0.5f);
    for (int i = 0; i < 60; ++i) ds.update(w, player, 1.0f / 60.0f, inv);
    check(ds.drops.size() == 1, "物品栏满时掉落物留在原地");
    if (!ds.drops.empty()) {
        std::printf("  剩余 count=%d（期望 10）\n", (int)ds.drops[0].count);
        check(ds.drops[0].count == 10, "剩余数量仍为 10");
    }
}

// 5. 过期清理
static void testLifetime() {
    std::printf("[test] 过期清理\n");
    world::World w;
    makeFloor(w);
    game::DropSystem ds;
    ds.spawn(0, 0, 0, world::kBlockDirt, 1);
    game::Inventory inv;
    const glm::vec3 farPlayer(50.0f, 10.0f, 50.0f);
    // 每次 1 秒，推进 kDropLifetime + 2 秒
    for (int i = 0; i < (int)game::kDropLifetime + 2; ++i) {
        ds.update(w, farPlayer, 1.0f, inv);
    }
    check(ds.drops.empty(), "超过 kDropLifetime 后自动消失");
}

// 6. 确定性
static void testDeterminism() {
    std::printf("[test] 确定性\n");
    world::World w;
    makeFloor(w);
    game::DropSystem a, b;
    a.spawn(0, 2, 0, world::kBlockDirt, 1);
    b.spawn(0, 2, 0, world::kBlockDirt, 1);
    game::Inventory inv;
    const glm::vec3 farPlayer(50.0f, 10.0f, 50.0f);
    for (int i = 0; i < 120; ++i) {
        a.update(w, farPlayer, 1.0f / 60.0f, inv);
        b.update(w, farPlayer, 1.0f / 60.0f, inv);
    }
    check(a.drops.size() == 1 && b.drops.size() == 1, "两边都剩一个掉落物");
    if (!a.drops.empty() && !b.drops.empty()) {
        check(a.drops[0].pos == b.drops[0].pos, "同初始状态落点完全一致");
    }
}

int main() {
    std::printf("=== 掉落物自检 ===\n\n");
    testGravity();
    testPickup();
    testFullInventory();
    testLifetime();
    testDeterminism();
    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
