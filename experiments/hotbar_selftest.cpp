// hotbar_selftest.cpp —— 物品栏状态机自检
//
// 物品栏是纯数据（不碰 GL / Player / World），所以这里能把它的
// 全部行为穷举验证，不需要起窗口。验证四件事：
//  1. 初始内容：第 1 格草、第 2 格土、其余空，默认选第 1 格
//  2. select：正常范围内生效，越界忽略（不改原值，不夹边界）
//  3. scroll：首尾循环，正负方向都正确，滚满一圈回到原处
//  4. current / currentEmpty：空槽判定与放置跳过逻辑一致
//
// 为什么要单独测 scroll 的负数取模：C++ 的 % 对负数向零截断，
// (-1) % 9 == -1 而不是 8。scroll(-1) 从第 0 格往上滚应到第 8 格，
// 若写成 selected = (selected + dir) % n 就会得到 -1（越界），
// 这是最容易写错也最容易漏测的一处。
#include <cstdio>
#include <cstdint>

#include "hotbar.h"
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
    game::Hotbar h;

    std::printf("  槽位: ");
    for (int i = 0; i < game::kHotbarSlots; ++i) std::printf("%d ", (int)h.slots[i]);
    std::printf("\n");

    check(h.slots[0] == world::kBlockGrass, "第 1 格是草方块");
    check(h.slots[1] == world::kBlockDirt,  "第 2 格是泥土");
    check(h.selected == 0, "默认选中第 1 格");

    // 2026-12-04：方块表落地后，9 格改成全满（原来只有前 2 格有东西）。
    // 这里不再断言「其余为空」，改为断言「每一格都是合法的实心方块」、
    // 且「九格互不重复」——不重复比逐格硬编码更能表达设计意图：
    // 快捷栏的意义就是九个不同的方块各一个，重复占格是配置错误。
    bool allSolid = true;
    for (int i = 0; i < game::kHotbarSlots; ++i) {
        const uint8_t id = h.slots[i];
        if (id == world::kBlockAir || id >= world::kBlockTypeCount) allSolid = false;
    }
    check(allSolid, "九格全是已定义的实心方块（无空槽、无越界 ID）");

    bool noDup = true;
    for (int i = 0; i < game::kHotbarSlots && noDup; ++i) {
        for (int j = i + 1; j < game::kHotbarSlots; ++j) {
            if (h.slots[i] == h.slots[j]) { noDup = false; break; }
        }
    }
    check(noDup, "九格互不重复");

    // 前三种必须是最常用的建造方块——这是排序意图，写死断言防止被无意改掉
    check(h.slots[2] == world::kBlockStone, "第 3 格是石头");

    // 格数与数字键数量一致（1-9），这是键位映射的前提
    std::printf("  kHotbarSlots = %d（期望 9，对应数字键 1-9）\n", game::kHotbarSlots);
    check(game::kHotbarSlots == 9, "格数 = 9");
}

// 2. select 边界
static void testSelect() {
    std::printf("[test] select 边界\n");
    game::Hotbar h;

    h.select(1);
    check(h.selected == 1, "select(1) 生效");

    h.select(game::kHotbarSlots - 1);
    check(h.selected == 8, "select(8) 生效（最后一格）");

    // 越界必须忽略，而不是夹边界：
    // 若实现成夹边界，select(99) 会变成第 9 格，用户按错键会莫名跳格。
    h.select(99);
    check(h.selected == 8, "select(99) 越界被忽略（保持 8，不夹到 8）");

    h.select(-1);
    check(h.selected == 8, "select(-1) 越界被忽略（保持 8）");

    // 从第 0 格测一次负向越界
    h.select(0);
    h.select(-5);
    check(h.selected == 0, "select(-5) 从第 0 格出发也被忽略");
}

// 3. scroll 循环
static void testScroll() {
    std::printf("[test] scroll 循环\n");
    game::Hotbar h;

    // 正向：0 -> 1 -> 2
    h.select(0);
    h.scroll(+1);
    check(h.selected == 1, "scroll(+1): 0 -> 1");
    h.scroll(+1);
    check(h.selected == 2, "scroll(+1): 1 -> 2");

    // 正向跨尾：8 -> 0（这里是最容易写错的一处）
    h.select(8);
    h.scroll(+1);
    check(h.selected == 0, "scroll(+1): 8 -> 0（尾部绕回）");

    // 负向跨头：0 -> 8（负数取模的经典陷阱）
    h.select(0);
    h.scroll(-1);
    std::printf("  从 0 滚 -1 -> %d（期望 8；若为 -1 说明用了裸 %）\n", h.selected);
    check(h.selected == 8, "scroll(-1): 0 -> 8（头部绕回）");

    // 负向常规：5 -> 4
    h.select(5);
    h.scroll(-1);
    check(h.selected == 4, "scroll(-1): 5 -> 4");

    // scroll(0) 不应改变任何东西
    h.select(3);
    h.scroll(0);
    check(h.selected == 3, "scroll(0) 无效果");

    // 滚满一圈（9 次）应回到原处
    h.select(4);
    for (int i = 0; i < game::kHotbarSlots; ++i) h.scroll(+1);
    check(h.selected == 4, "正向滚 9 次回到原处");

    h.select(4);
    for (int i = 0; i < game::kHotbarSlots; ++i) h.scroll(-1);
    check(h.selected == 4, "负向滚 9 次回到原处");
}

// 4. current / currentEmpty
static void testCurrent() {
    std::printf("[test] current / currentEmpty\n");
    game::Hotbar h;

    h.select(0);
    check(h.current() == world::kBlockGrass, "第 1 格 current = 草");
    check(!h.currentEmpty(), "第 1 格非空");

    h.select(1);
    check(h.current() == world::kBlockDirt, "第 2 格 current = 泥土");
    check(!h.currentEmpty(), "第 2 格非空");

    h.select(4);
    check(!h.currentEmpty(), "第 5 格默认非空（默认九格全满）");

    // 空槽的行为必须单独验：默认内容全满，所以这里自己把一个格子设空，
    // 而不是依赖默认值。测的是 currentEmpty 的语义，不是默认配置。
    h.slots[4] = world::kBlockAir;
    check(h.current() == world::kBlockAir, "手动置空后第 5 格 current = 空气");
    check(h.currentEmpty(), "第 5 格为空（放置应跳过）");

    // 空槽写入一个方块后应变为非空——验证放置逻辑读的是同一份数据
    h.slots[4] = world::kBlockDirt;
    check(!h.currentEmpty(), "写入泥土后第 5 格非空");

    // 遍历所有槽位，current 必须恒等于 slots[selected]
    bool consistent = true;
    for (int i = 0; i < game::kHotbarSlots; ++i) {
        h.select(i);
        if (h.current() != h.slots[i]) consistent = false;
    }
    check(consistent, "current() 恒等于 slots[selected]");
}

// 5. 与纹理层的对应：物品栏图标用的 layerForFace 必须对所有方块返回有效层
static void testIconLayer() {
    std::printf("[test] 图标纹理层\n");
    // 物品栏图标用 +X 侧面（faceIndex=2），因为草方块侧面有草+土两层，辨识度最高。
    // 验证两种方块都能拿到落在 [0, kLayerCount) 的合法层号。
    const int grassSide = world::layerForFace(world::kBlockGrass, 2);
    const int dirtSide  = world::layerForFace(world::kBlockDirt, 2);
    std::printf("  草(+X) = %d, 土(+X) = %d, kLayerCount = %d\n",
                grassSide, dirtSide, world::kLayerCount);

    check(grassSide >= 0 && grassSide < world::kLayerCount, "草的侧面层号合法");
    check(dirtSide  >= 0 && dirtSide  < world::kLayerCount, "土的侧面层号合法");

    // 草方块侧面应取 side 层（不是 top，也不是 bottom）
    check(grassSide == world::kLayerGrassSide, "草方块 +X 面取 grass_side 层");
}

// 6. 输入接线：键盘/滚轮 -> takeHotbarInput -> Hotbar
//
// 这一层是最容易断的地方：Hotbar 自身逻辑对，但 Controller 没把事件
// 写进 hotbarSelect_/scrollDelta_，或者 takeHotbarInput 忘了清零，
// 表现就是「按 1 没反应」或「滚一次跳好几格」。所以单独测。
static void testInputWiring() {
    std::printf("[test] 输入接线（Controller -> Hotbar）\n");

    // 数字键到索引的映射：GLFW_KEY_1..9 必须连续，否则 key - GLFW_KEY_1 会错位
    std::printf("  GLFW_KEY_1=%d GLFW_KEY_9=%d 差=%d（期望 8）\n",
                GLFW_KEY_1, GLFW_KEY_9, GLFW_KEY_9 - GLFW_KEY_1);
    check(GLFW_KEY_9 - GLFW_KEY_1 == 8, "数字键 1-9 连续，键值差 = 索引差");

    // 默认状态：什么都没按，取出来应是「无操作」
    {
        input::Controller c;
        const input::Controller::HotbarInput hb = c.takeHotbarInput();
        check(!hb.any(), "初始状态 takeHotbarInput 无操作");
        check(hb.select == -1, "初始 select = -1（无）");
        check(hb.scroll == 0, "初始 scroll = 0（无）");
    }

    // 数字键：写入 -> 取出 -> 自动清零（不能重复触发）
    {
        input::Controller c;
        c.requestHotbarSelect(3);
        input::Controller::HotbarInput hb = c.takeHotbarInput();
        check(hb.select == 3, "requestHotbarSelect(3) 能被取出");
        check(hb.scroll == 0, "纯数字键不产生 scroll");

        hb = c.takeHotbarInput();
        check(!hb.any(), "取走后再次取出应为空（已清零）");
    }

    // 滚轮：累加语义。一帧内滚 3 格应取出 3，而不是 1 或 -1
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

    // 正负混合累加
    {
        input::Controller c;
        c.requestHotbarScroll(+1);
        c.requestHotbarScroll(-1);
        c.requestHotbarScroll(+1);
        input::Controller::HotbarInput hb = c.takeHotbarInput();
        std::printf("  +1 -1 +1 -> scroll = %d（期望 1）\n", hb.scroll);
        check(hb.scroll == 1, "正负滚轮增量正确抵消");
    }

    // 优先级：同帧既有数字键又有滚轮时，数字键赢，且滚轮累积被丢弃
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

    // 端到端：接线 + 状态机，模拟「按 3 键」和「滚一格」
    {
        input::Controller c;
        game::Hotbar h;

        c.requestHotbarSelect(2);              // 按数字键 3
        input::Controller::HotbarInput hb = c.takeHotbarInput();
        if (hb.select >= 0) h.select(hb.select);
        std::printf("  按 3 后 selected = %d（期望 2）\n", h.selected);
        check(h.selected == 2, "端到端：按数字键 3 -> 选中第 3 格");

        c.requestHotbarScroll(+1);             // 滚轮向下一格
        hb = c.takeHotbarInput();
        if (hb.scroll != 0) h.scroll(hb.scroll);
        std::printf("  再滚 +1 后 selected = %d（期望 3）\n", h.selected);
        check(h.selected == 3, "端到端：滚轮 +1 -> 下一格");
    }
}

int main() {
    std::printf("=== 物品栏自检 ===\n\n");
    testInitial();
    testSelect();
    testScroll();
    testCurrent();
    testIconLayer();
    testInputWiring();
    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
