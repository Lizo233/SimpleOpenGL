// tools_selftest.cpp —— 工具/耐久/床 纯逻辑自检（不碰 GL）
//
// 验证：
//  1. 工具定义表：ID 接在方块后、名字反查、图标层合法且互不重复、耐久/速度
//  2. miningSpeedFor：正确工具加速、错误工具/徒手 1x、非镐类方块 1x
//  3. 物品栏：初始三把镐、add 工具逐把占格不堆叠、damageSelectedTool 扣耐久/损坏清空
//  4. 背包点击：工具右键整把拿/放、同 id 不合并
//  5. 床方块：ID 16、六面同一层、硬度可破坏
//  6. 工具/方块统一命名与 ID 反查
#include <cstdio>
#include <cstdint>
#include <string>

#include "inventory.h"
#include "tools.h"

static int g_fail = 0;
static void check(bool c, const char* what) {
    std::printf("  %s %s\n", c ? "[ok]  " : "[FAIL]", what);
    if (!c) ++g_fail;
}

static void testDefs() {
    std::printf("[test] 工具定义表\n");
    check(game::kToolCount == 3, "镐共 3 种");
    check(game::kItemWoodenPickaxe == world::kBlockTypeCount, "木镐 ID 紧接方块 ID");
    check(game::isTool(game::kItemWoodenPickaxe) && game::isTool(game::kItemStonePickaxe) &&
          game::isTool(game::kItemIronPickaxe), "三种镐都被识别为工具");
    check(!game::isTool(world::kBlockStone), "方块不是工具");
    check(!game::isBlockItem(game::kItemWoodenPickaxe), "工具不是方块物品");
    check(game::maxStackFor(game::kItemWoodenPickaxe) == 1, "工具不可堆叠（maxStack=1）");
    check(game::maxStackFor(world::kBlockStone) == 64, "方块堆叠 64");
    check(game::maxDurabilityFor(game::kItemWoodenPickaxe) == 59 &&
          game::maxDurabilityFor(game::kItemStonePickaxe) == 131 &&
          game::maxDurabilityFor(game::kItemIronPickaxe) == 250, "耐久 59/131/250");

    bool iconsOk = true;
    for (int i = 0; i < game::kToolCount; ++i) {
        const int l = game::kToolDefs[i].iconLayer;
        if (l < 0 || l >= world::kLayerCount) iconsOk = false;
    }
    check(iconsOk, "工具图标层都在 [0, kLayerCount) 内");
    check(game::kToolDefs[0].iconLayer != game::kToolDefs[1].iconLayer &&
          game::kToolDefs[1].iconLayer != game::kToolDefs[2].iconLayer &&
          game::kToolDefs[0].iconLayer != game::kToolDefs[2].iconLayer, "三种镐图标层互不相同");

    check(game::itemIdFromName("wooden_pickaxe") == game::kItemWoodenPickaxe &&
          game::itemIdFromName("stone_pickaxe") == game::kItemStonePickaxe &&
          game::itemIdFromName("iron_pickaxe") == game::kItemIronPickaxe, "工具名字反查 ID");
    check(game::itemIdFromName("stone") == world::kBlockStone, "方块名字仍可反查");
    check(game::itemIdFromName("nonsense") == 0, "未知名返回 0");
    check(std::string(game::itemName(game::kItemIronPickaxe)) == "iron_pickaxe",
          "itemName 返回工具名");
    check(std::string(game::itemName(world::kBlockStone)) == "stone", "itemName 返回方块名");
}

static void testMiningSpeed() {
    std::printf("[test] 挖掘速度倍率\n");
    check(game::miningSpeedFor(game::kItemWoodenPickaxe, world::kBlockStone) == 2.0f, "木镐挖石头 2x");
    check(game::miningSpeedFor(game::kItemStonePickaxe, world::kBlockStone) == 4.0f, "石镐挖石头 4x");
    check(game::miningSpeedFor(game::kItemIronPickaxe, world::kBlockStone) == 6.0f, "铁镐挖石头 6x");
    check(game::miningSpeedFor(0, world::kBlockStone) == 1.0f, "徒手挖石头 1x");
    check(game::miningSpeedFor(world::kBlockStone, world::kBlockStone) == 1.0f, "拿方块当工具 1x");
    check(game::miningSpeedFor(game::kItemIronPickaxe, world::kBlockDirt) == 1.0f, "镐挖泥土 1x（非镐类方块）");
    check(game::miningSpeedFor(game::kItemIronPickaxe, world::kBlockCoalOre) == 6.0f, "镐挖煤矿石 6x");
    check(game::miningSpeedFor(game::kItemWoodenPickaxe, world::kBlockBedrock) == 2.0f,
          "基岩算镐类（倍率有效，但硬度不可破坏）");
}

static void testInventoryTools() {
    std::printf("[test] 物品栏工具与耐久\n");
    game::Inventory h;
    check(h.slots[9].id == game::kItemWoodenPickaxe &&
          h.slots[9].durability == game::maxDurabilityFor(game::kItemWoodenPickaxe),
          "初始背包第 1 格是满耐久木镐");

    // 逐把占格、不堆叠
    for (int i = 0; i < game::kInventorySlots; ++i) h.slots[i].clear();
    check(h.add(game::kItemWoodenPickaxe, 2) == 0, "空背包 add 2 把木镐全部放入");
    check(h.slots[0].id == game::kItemWoodenPickaxe && h.slots[0].count == 1 &&
          h.slots[1].id == game::kItemWoodenPickaxe && h.slots[1].count == 1,
          "两把木镐各占一格（不合并堆叠）");
    check(h.slots[0].durability == 59 && h.slots[1].durability == 59, "新镐满耐久");

    // 带指定耐久
    for (int i = 0; i < game::kInventorySlots; ++i) h.slots[i].clear();
    check(h.add(game::kItemStonePickaxe, 1, 10) == 0, "add 指定耐久 10");
    check(h.slots[0].durability == 10, "指定耐久被写入");

    // 扣耐久直到损坏
    h.select(0);
    for (int i = 0; i < 9; ++i) check(!h.damageSelectedTool(), "扣 1 点耐久（未损坏）");
    check(h.slots[0].durability == 1, "剩 1 点耐久");
    check(h.damageSelectedTool(), "最后一次扣耐久返回 true（损坏）");
    check(h.slots[0].empty(), "耐久归零后工具消失");

    // 非工具不扣耐久
    h.slots[0].id = world::kBlockStone;
    h.slots[0].count = 10;
    check(!h.damageSelectedTool() && h.slots[0].count == 10, "对非工具 damageSelectedTool 不改动");

    // 工具右键整把拿/放
    game::ItemStack held, slot;
    slot.id = game::kItemIronPickaxe; slot.count = 1; slot.durability = 200;
    game::clickInventorySlot(held, slot, true);
    check(held.id == game::kItemIronPickaxe && held.count == 1 && held.durability == 200,
          "右键空手整把拿起工具（带耐久）");
    check(slot.empty(), "原格清空");
    game::ItemStack empty;
    game::clickInventorySlot(held, empty, true);
    check(empty.id == game::kItemIronPickaxe && empty.durability == 200 && held.empty(),
          "右键把工具放进空格");
    // 同 id 工具左键不合并而是交换
    held.id = game::kItemIronPickaxe; held.count = 1; held.durability = 50;
    slot.id = game::kItemIronPickaxe; slot.count = 1; slot.durability = 100;
    game::clickInventorySlot(held, slot, false);
    check(slot.durability == 50 && held.durability == 100, "同 id 工具左键交换（不合并）");
}

static void testBedBlock() {
    std::printf("[test] 床方块\n");
    check(world::kBlockBed == 16, "床 ID = 16");
    check(world::kBlockTypeCount == 17, "方块总数 17");
    check(std::string(world::kBlockDefs[world::kBlockBed].name) == "bed", "床名字 = bed");
    bool sameLayer = true;
    for (int f = 0; f < 6; ++f) {
        if (world::kBlockDefs[world::kBlockBed].faces[f] != world::kLayerBed) sameLayer = false;
    }
    check(sameLayer, "床六面同一层");
    check(world::blockDef(world::kBlockBed).hardness > 0.0f &&
          world::blockDef(world::kBlockBed).hardness < 1.0f, "床硬度可破坏（<1s）");
}

int main() {
    std::printf("=== 工具/耐久/床 自检 ===\n\n");
    testDefs();
    testMiningSpeed();
    testInventoryTools();
    testBedBlock();
    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
