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
    // 初始内容：只有草方块和泥土两种可用方块，其余留空。
    // 顺序不是随手排的——第 1 格放草（最常用），第 2 格放泥土，
    // 让「按 1 拿草、按 2 拿土」成为默认肌肉记忆。
    uint8_t slots[kHotbarSlots] = {
        world::kBlockGrass,   // 1
        world::kBlockDirt,    // 2
        world::kBlockAir,     // 3
        world::kBlockAir,     // 4
        world::kBlockAir,     // 5
        world::kBlockAir,     // 6
        world::kBlockAir,     // 7
        world::kBlockAir,     // 8
        world::kBlockAir,     // 9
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
