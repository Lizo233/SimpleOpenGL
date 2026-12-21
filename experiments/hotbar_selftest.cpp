// hotbar_selftest.cpp —— 物品栏状态机自检
//
// 物品栏是纯数据（不碰 GL / Player / World），所以这里能把它的
// 全部行为穷举验证，不需要起窗口。验证：
//  1. 初始内容：快捷栏 9 格各 64 个方块，背包前 3 格各一把满耐久镐，其余空，默认选第 1 格
//  2. select / scroll：范围、循环、负数取模
//  3. current / currentEmpty / consumeSelected
//  4. 堆叠：add 先合并同 id 未满堆叠再占空格，超上限返回剩余
//  5. 背包界面点击：左键拿整组/放下/合并/交换，右键拿一半/放一个
//  6. 图标纹理层合法
//  7. 输入接线：数字键/滚轮 -> takeHotbarInput -> Inventory
#include <cstdio>
#include <cstdint>

#include "inventory.h"
#include "chunkmesh.h"   // layerForFace / kLayer*：物品栏图标取层用
#include "input.h"       // Controller::takeHotbarInput：键盘/滚轮 -> 物品栏的接线

static int g_fail = 0;
static void check(bool c, const char* what) {
    std::printf("  %s %s\n", c ? "[ok]  " : "[FAIL]", what);
    if (!c) ++g_fail;
}

// 1. 初始内容
static void testInitial() {
    std::printf("[test] 初始内容\n");
    game::Inventory h;

    std::printf("  槽位 ID: ");
    for (int i = 0; i < game::kHotbarSlots; ++i) std::printf("%d ", (int)h.slots[i].id);
    std::printf("\n");

    check(h.slots[0].id == world::kBlockGrass, "第 1 格是草方块");
    check(h.slots[1].id == world::kBlockDirt,  "第 2 格是泥土");
    check(h.selected == 0, "默认选中第 1 格");

    bool allSolid = true, allFull = true;
    for (int i = 0; i < game::kHotbarSlots; ++i) {
        const uint8_t id = h.slots[i].id;
        if (id == world::kBlockAir || id >= world::kBlockTypeCount) allSolid = false;
        if (h.slots[i].count != game::kMaxStack) allFull = false;
    }
    check(allSolid, "九格全是已定义的实心方块（无空槽、无越界 ID）");
    check(allFull, "九格初始都是满堆叠（64）");

    bool noDup = true;
    for (int i = 0; i < game::kHotbarSlots && noDup; ++i) {
        for (int j = i + 1; j < game::kHotbarSlots; ++j) {
            if (h.slots[i].id == h.slots[j].id) { noDup = false; break; }
        }
    }
    check(noDup, "九格互不重复");

    bool backEmpty = true;
    for (int i = game::kHotbarSlots + 3; i < game::kInventorySlots; ++i) {
        if (!h.slots[i].empty()) backEmpty = false;
    }
    check(backEmpty, "背包其余 24 格初始为空");
    check(h.slots[9].id == game::kItemWoodenPickaxe && h.slots[9].count == 1 &&
          h.slots[9].durability == game::maxDurabilityFor(game::kItemWoodenPickaxe),
          "背包第 1 格是满耐久木镐");
    check(h.slots[10].id == game::kItemStonePickaxe && h.slots[11].id == game::kItemIronPickaxe,
          "背包第 2/3 格是石镐/铁镐");

    check(h.slots[2].id == world::kBlockStone, "第 3 格是石头");
    check(game::kHotbarSlots == 9, "快捷栏格数 = 9");
    check(game::kInventorySlots == 36, "物品栏总格数 = 36");
    check(game::kMaxStack == 64, "最大堆叠 = 64");
}

// 2. select 边界
static void testSelect() {
    std::printf("[test] select 边界\n");
    game::Inventory h;

    h.select(1);
    check(h.selected == 1, "select(1) 生效");

    h.select(game::kHotbarSlots - 1);
    check(h.selected == 8, "select(8) 生效（最后一格）");

    h.select(99);
    check(h.selected == 8, "select(99) 越界被忽略（保持 8，不夹到 8）");

    h.select(-1);
    check(h.selected == 8, "select(-1) 越界被忽略（保持 8）");

    h.select(0);
    h.select(-5);
    check(h.selected == 0, "select(-5) 从第 0 格出发也被忽略");
}

// 3. scroll 循环
static void testScroll() {
    std::printf("[test] scroll 循环\n");
    game::Inventory h;

    h.select(0);
    h.scroll(+1);
    check(h.selected == 1, "scroll(+1): 0 -> 1");
    h.scroll(+1);
    check(h.selected == 2, "scroll(+1): 1 -> 2");

    h.select(8);
    h.scroll(+1);
    check(h.selected == 0, "scroll(+1): 8 -> 0（尾部绕回）");

    h.select(0);
    h.scroll(-1);
    std::printf("  从 0 滚 -1 -> %d（期望 8）\n", h.selected);
    check(h.selected == 8, "scroll(-1): 0 -> 8（头部绕回）");

    h.select(5);
    h.scroll(-1);
    check(h.selected == 4, "scroll(-1): 5 -> 4");

    h.select(3);
    h.scroll(0);
    check(h.selected == 3, "scroll(0) 无效果");

    h.select(4);
    for (int i = 0; i < game::kHotbarSlots; ++i) h.scroll(+1);
    check(h.selected == 4, "正向滚 9 次回到原处");

    h.select(4);
    for (int i = 0; i < game::kHotbarSlots; ++i) h.scroll(-1);
    check(h.selected == 4, "负向滚 9 次回到原处");
}

// 4. current / currentEmpty / consumeSelected
static void testCurrent() {
    std::printf("[test] current / currentEmpty / consumeSelected\n");
    game::Inventory h;

    h.select(0);
    check(h.current() == world::kBlockGrass, "第 1 格 current = 草");
    check(!h.currentEmpty(), "第 1 格非空");
    check(h.currentCount() == 64, "第 1 格数量 64");

    h.select(1);
    check(h.current() == world::kBlockDirt, "第 2 格 current = 泥土");

    h.slots[4].clear();
    h.select(4);
    check(h.current() == world::kBlockAir, "手动置空后第 5 格 current = 空气");
    check(h.currentEmpty(), "第 5 格为空（放置应跳过）");

    h.slots[4].id = world::kBlockDirt;
    h.slots[4].count = 1;
    check(!h.currentEmpty(), "写入泥土后第 5 格非空");
    check(h.consumeSelected(1), "consumeSelected(1) 成功");
    check(h.currentEmpty(), "消耗到 0 后自动清空");

    h.slots[4].id = world::kBlockDirt;
    h.slots[4].count = 3;
    check(!h.consumeSelected(5), "数量不足时 consumeSelected 返回 false");
    check(h.currentCount() == 3, "数量不足时不扣数量");

    bool consistent = true;
    for (int i = 0; i < game::kHotbarSlots; ++i) {
        h.select(i);
        if (h.current() != h.slots[i].id) consistent = false;
    }
    check(consistent, "current() 恒等于 slots[selected].id");
}

// 5. 堆叠：add
static void testStacking() {
    std::printf("[test] 堆叠 add\n");
    game::Inventory h;
    // 清空物品栏，单独测 add 行为
    for (int i = 0; i < game::kInventorySlots; ++i) h.slots[i].clear();

    check(h.add(world::kBlockDirt, 10) == 0, "空物品栏 add 10 个泥土：全部放入");
    check(h.slots[0].id == world::kBlockDirt && h.slots[0].count == 10, "落在第 1 格，数量 10");

    check(h.add(world::kBlockDirt, 60) == 0, "再 add 60 个泥土：先补满第 1 格再占第 2 格");
    check(h.slots[0].count == 64, "第 1 格补满到 64");
    check(h.slots[1].id == world::kBlockDirt && h.slots[1].count == 6, "第 2 格 6 个");

    check(h.add(world::kBlockStone, 1) == 0, "不同 id 另占一格");
    check(h.slots[2].id == world::kBlockStone && h.slots[2].count == 1, "石头落在第 3 格");

    // 填满整个物品栏，再 add 应返回剩余
    for (int i = 0; i < game::kInventorySlots; ++i) {
        h.slots[i].id = world::kBlockSand;
        h.slots[i].count = game::kMaxStack;
    }
    check(h.add(world::kBlockSand, 5) == 5, "物品栏全满时 add 返回全部剩余");
    check(h.add(world::kBlockSand, 0) == 0, "add 0 个返回 0");
    check(h.add(world::kBlockAir, 5) == 0, "add 空气返回 0");
}

// 6. 背包点击（纯逻辑）
static void testClick() {
    std::printf("[test] 背包点击\n");
    game::ItemStack held, slot;

    // 左键：空手拿整组
    slot.id = world::kBlockDirt; slot.count = 20;
    game::clickInventorySlot(held, slot, false);
    check(held.id == world::kBlockDirt && held.count == 20, "左键空手拿起整组");
    check(slot.empty(), "原格被清空");

    // 左键：放进空格
    game::ItemStack empty;
    game::clickInventorySlot(held, empty, false);
    check(empty.id == world::kBlockDirt && empty.count == 20, "左键把整组放进空格");
    check(held.empty(), "手上清空");

    // 左键：同 id 合并
    held.id = world::kBlockDirt; held.count = 50;
    slot.id = world::kBlockDirt; slot.count = 30;
    game::clickInventorySlot(held, slot, false);
    check(slot.count == 64, "同 id 合并到满堆叠 64");
    check(held.id == world::kBlockDirt && held.count == 16, "手上剩 16");

    // 左键：不同 id 交换
    held.id = world::kBlockStone; held.count = 5;
    slot.id = world::kBlockDirt; slot.count = 10;
    game::clickInventorySlot(held, slot, false);
    check(slot.id == world::kBlockStone && slot.count == 5, "不同 id 交换：格子拿到手上的");
    check(held.id == world::kBlockDirt && held.count == 10, "手上拿到格子里的");

    // 右键：拿一半（向上取整）
    held.clear();
    slot.id = world::kBlockDirt; slot.count = 9;
    game::clickInventorySlot(held, slot, true);
    check(held.count == 5 && slot.count == 4, "右键拿一半：9 -> 手 5 格 4（向上取整）");

    // 右键：放一个
    held.id = world::kBlockStone; held.count = 3;
    empty.clear();
    game::clickInventorySlot(held, empty, true);
    check(empty.id == world::kBlockStone && empty.count == 1, "右键往空格放一个");
    check(held.count == 2, "手上少一个");

    // 右键：同 id 合并一个
    held.id = world::kBlockDirt; held.count = 5;
    slot.id = world::kBlockDirt; slot.count = 63;
    game::clickInventorySlot(held, slot, true);
    check(slot.count == 64 && held.count == 4, "右键同 id 合并一个");

    // 右键：不同 id 交换
    held.id = world::kBlockStone; held.count = 2;
    slot.id = world::kBlockDirt; slot.count = 7;
    game::clickInventorySlot(held, slot, true);
    check(slot.id == world::kBlockStone && slot.count == 2, "右键不同 id 交换");
    check(held.id == world::kBlockDirt && held.count == 7, "右键交换后手上是格子里的");
}

// 7. 与纹理层的对应
static void testIconLayer() {
    std::printf("[test] 图标纹理层\n");
    const int grassSide = world::layerForFace(world::kBlockGrass, 2);
    const int dirtSide  = world::layerForFace(world::kBlockDirt, 2);
    std::printf("  草(+X) = %d, 土(+X) = %d, kLayerCount = %d\n",
                grassSide, dirtSide, world::kLayerCount);

    check(grassSide >= 0 && grassSide < world::kLayerCount, "草的侧面层号合法");
    check(dirtSide  >= 0 && dirtSide  < world::kLayerCount, "土的侧面层号合法");
    check(grassSide == world::kLayerGrassSide, "草方块 +X 面取 grass_side 层");
    check(game::itemIconLayer(world::kBlockGrass) == world::kLayerGrassSide,
          "方块物品图标取 +X 侧面");
    check(game::itemIconLayer(game::kItemWoodenPickaxe) == world::kLayerWoodenPickaxe &&
          game::itemIconLayer(game::kItemIronPickaxe) == world::kLayerIronPickaxe,
          "工具物品图标取工具图标层");
}

// 8. 输入接线
static void testInputWiring() {
    std::printf("[test] 输入接线（Controller -> Inventory）\n");

    std::printf("  GLFW_KEY_1=%d GLFW_KEY_9=%d 差=%d（期望 8）\n",
                GLFW_KEY_1, GLFW_KEY_9, GLFW_KEY_9 - GLFW_KEY_1);
    check(GLFW_KEY_9 - GLFW_KEY_1 == 8, "数字键 1-9 连续，键值差 = 索引差");

    {
        input::Controller c;
        const input::Controller::HotbarInput hb = c.takeHotbarInput();
        check(!hb.any(), "初始状态 takeHotbarInput 无操作");
        check(hb.select == -1, "初始 select = -1（无）");
        check(hb.scroll == 0, "初始 scroll = 0（无）");
    }
    {
        input::Controller c;
        c.requestHotbarSelect(3);
        input::Controller::HotbarInput hb = c.takeHotbarInput();
        check(hb.select == 3, "requestHotbarSelect(3) 能被取出");
        check(hb.scroll == 0, "纯数字键不产生 scroll");
        hb = c.takeHotbarInput();
        check(!hb.any(), "取走后再次取出应为空（已清零）");
    }
    {
        input::Controller c;
        c.requestHotbarScroll(+1);
        c.requestHotbarScroll(+1);
        c.requestHotbarScroll(+1);
        input::Controller::HotbarInput hb = c.takeHotbarInput();
        std::printf("  连续滚 3 次 -> scroll = %d（期望 3）\n", hb.scroll);
        check(hb.scroll == 3, "滚轮增量累加（不是覆盖）");
        check(hb.select == -1, "纯滚轮不产生 select");
    }
    {
        input::Controller c;
        c.requestHotbarScroll(+1);
        c.requestHotbarScroll(-1);
        c.requestHotbarScroll(+1);
        input::Controller::HotbarInput hb = c.takeHotbarInput();
        std::printf("  +1 -1 +1 -> scroll = %d（期望 1）\n", hb.scroll);
        check(hb.scroll == 1, "正负滚轮增量正确抵消");
    }
    {
        input::Controller c;
        c.requestHotbarScroll(+5);
        c.requestHotbarSelect(2);
        input::Controller::HotbarInput hb = c.takeHotbarInput();
        check(hb.select == 2, "同帧冲突时数字键优先");
        check(hb.scroll == 0, "数字键胜出时滚轮被丢弃");
        const input::Controller::HotbarInput hb2 = c.takeHotbarInput();
        check(!hb2.any(), "被丢弃的滚轮不会残留到下一帧");
    }
    {
        input::Controller c;
        game::Inventory h;

        c.requestHotbarSelect(2);
        input::Controller::HotbarInput hb = c.takeHotbarInput();
        if (hb.select >= 0) h.select(hb.select);
        std::printf("  按 3 后 selected = %d（期望 2）\n", h.selected);
        check(h.selected == 2, "端到端：按数字键 3 -> 选中第 3 格");

        c.requestHotbarScroll(+1);
        hb = c.takeHotbarInput();
        if (hb.scroll != 0) h.scroll(hb.scroll);
        std::printf("  再滚 +1 后 selected = %d（期望 3）\n", h.selected);
        check(h.selected == 3, "端到端：滚轮 +1 -> 下一格");
    }
}

// 9. E 键接线
static void testInventoryToggle() {
    std::printf("[test] E 键 -> 背包开关\n");
    input::Controller c;
    check(!c.takeInventoryToggle(), "初始无开关请求");
    check(c.injectKey("E"), "注入 E 键成功");
    check(c.takeInventoryToggle(), "takeInventoryToggle 取到一次开关");
    check(!c.takeInventoryToggle(), "取走后再次取应为 false");
}

int main() {
    std::printf("=== 物品栏自检 ===\n\n");
    testInitial();
    testSelect();
    testScroll();
    testCurrent();
    testStacking();
    testClick();
    testIconLayer();
    testInputWiring();
    testInventoryToggle();
    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
