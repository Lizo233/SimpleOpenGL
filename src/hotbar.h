// hotbar.h —— 物品栏（快捷栏）的纯数据模型
//
// 设计取舍：
//   - 这里只管「有哪些格子、选中哪个」，不碰 GL、不碰 Player、不碰 World。
//     物品栏是纯状态机，把它和渲染/物理解耦才能单独自检。
//   - 格子存的是方块 ID（chunk.h 的 kBlock*），不是物品对象。
//     现在的方块是无数量、无耐久的「类型」，一个 uint8_t 就够；
//     将来要加数量/耐久时再换成 struct Slot { id, count } 即可，
//     select()/scroll()/current() 这些接口不用动。
//   - 空格用 kBlockAir 表示。放置时空格什么都不做，这是有意为之：
//     让「空槽」和「没定义」是同一种状态，少一个分支。
//
// 为什么固定 9 格：对齐 Minecraft 的数字键 1-9，键位一一对应，
// 不需要额外的映射表，也不需要把 UI 布局和逻辑索引分开。
#pragma once

#include <cstdint>

#include "chunk.h"

namespace game {

// 物品栏格数。选 9 是为了让数字键 1-9 直接对应槽位（键值 - GLFW_KEY_1 = 索引）。
inline constexpr int kHotbarSlots = 9;

struct Hotbar {
    // 初始内容：9 格装满最常用的建造方块，不再留空。
    //
    // 顺序按「使用频率」排，不是按 ID：草/泥土/石头放前三位，
    // 对应 1/2/3 键，这三个是挖地形和搭平台时反复切换的。
    // 后面依次是沙子、圆石、木板、原木、砖、石砖——建筑向的组合。
    //
    // 注意这里存的是「方块 ID」，而方块 ID 只追加不改值，
    // 所以以后加新方块只要往后挪一格，不会打乱已有按键习惯……
    // 除非像这次一样明确要重排前 9 格，那属于用户可见的行为变更。
    uint8_t slots[kHotbarSlots] = {
        world::kBlockGrass,        // 1
        world::kBlockDirt,         // 2
        world::kBlockStone,        // 3
        world::kBlockCobblestone,  // 4
        world::kBlockSand,         // 5
        world::kBlockOakPlanks,    // 6
        world::kBlockOakLog,       // 7
        world::kBlockBricks,       // 8
        world::kBlockStoneBricks,  // 9
    };

    int selected = 0;

    // 选中指定槽位。越界直接忽略（不改 selected），
    // 而不是夹到边界——夹边界会让「按 0」意外跳到第 9 格，违反直觉。
    void select(int i) {
        if (i < 0 || i >= kHotbarSlots) return;
        selected = i;
    }

    // 按方向滚动（-1 上一格 / +1 下一格），首尾循环。
    // 循环而不是夹边界：滚轮在两端继续滚应该绕回去，
    // 这是所有带物品栏的游戏的一致行为。
    void scroll(int dir) {
        if (dir == 0) return;
        // 先取模到 [0, kHotbarSlots) 再加，避免负数取模的符号问题
        selected = ((selected + dir) % kHotbarSlots + kHotbarSlots) % kHotbarSlots;
    }

    // 当前选中的方块 ID。空格返回 kBlockAir。
    uint8_t current() const { return slots[selected]; }

    // 当前槽位是否为空（放置时应直接跳过）
    bool currentEmpty() const { return current() == world::kBlockAir; }
};

} // namespace game
