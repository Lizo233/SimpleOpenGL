// inventory.h —— 物品栏模型（纯数据，不碰 GL / World / Player）
//
// 结构：
//   - 36 格：0..8 是快捷栏（hotbar），9..35 是背包（3 行 × 9 列）。
//   - 每格是一个 ItemStack { id, count }，id 是方块 ID（0=空气=空），
//     count 是数量，1..kMaxStack(64)。count==0 或 id==0 都视为空。
//   - 选中格只对快捷栏（0..8）有意义。
//
// 为什么把数量和 ID 放一起：放置消耗数量、拾取合并堆叠都要同时看两者，
// 拆成两个平行数组容易在交换/移动时只搬一半。
//
// 为什么最大堆叠是 64：与 Minecraft 一致，也是 uint8_t 能直接存的常见值。
#pragma once

#include <cstdint>

#include "chunk.h"

namespace game {

inline constexpr int kMaxStack = 64;
inline constexpr int kHotbarSlots = 9;
inline constexpr int kBackpackSlots = 27;
inline constexpr int kInventorySlots = kHotbarSlots + kBackpackSlots;   // 36

struct ItemStack {
    uint8_t id = 0;       // 0 = kBlockAir = 空
    uint8_t count = 0;    // 0 = 空；非空时 1..kMaxStack

    bool empty() const { return id == 0 || count == 0; }
    void clear() { id = 0; count = 0; }
};

// 初始快捷栏内容（与旧 Hotbar 保持一致的 9 种建造方块），每格一组满堆叠。
// 背包初始为空。
inline constexpr uint8_t kDefaultHotbarBlocks[kHotbarSlots] = {
    world::kBlockGrass,
    world::kBlockDirt,
    world::kBlockStone,
    world::kBlockCobblestone,
    world::kBlockSand,
    world::kBlockOakPlanks,
    world::kBlockOakLog,
    world::kBlockBricks,
    world::kBlockStoneBricks,
};

struct Inventory {
    ItemStack slots[kInventorySlots];
    int selected = 0;

    Inventory() {
        for (int i = 0; i < kHotbarSlots; ++i) {
            slots[i].id = kDefaultHotbarBlocks[i];
            slots[i].count = (uint8_t)kMaxStack;
        }
    }

    // ---------------- 选中（仅快捷栏） ----------------
    void select(int i) {
        if (i < 0 || i >= kHotbarSlots) return;
        selected = i;
    }

    // 滚轮：首尾循环
    void scroll(int dir) {
        if (dir == 0) return;
        selected = ((selected + dir) % kHotbarSlots + kHotbarSlots) % kHotbarSlots;
    }

    uint8_t current() const { return slots[selected].id; }
    int currentCount() const { return slots[selected].count; }
    bool currentEmpty() const { return slots[selected].empty(); }

    // ---------------- 堆叠 ----------------
    // 往物品栏里加 count 个 id。先补同 id 的未满堆叠，再占空格。
    // 返回放不下的剩余数量（0 表示全部放入）。
    int add(uint8_t id, int count) {
        if (id == 0 || count <= 0) return 0;
        int left = count;

        // 1) 先合并到已有同 id 堆叠（从快捷栏到背包）
        for (int i = 0; i < kInventorySlots && left > 0; ++i) {
            ItemStack& s = slots[i];
            if (s.empty() || s.id != id) continue;
            const int space = kMaxStack - s.count;
            if (space <= 0) continue;
            const int take = (left < space) ? left : space;
            s.count = (uint8_t)(s.count + take);
            left -= take;
        }
        // 2) 再放到空格
        for (int i = 0; i < kInventorySlots && left > 0; ++i) {
            ItemStack& s = slots[i];
            if (!s.empty()) continue;
            const int take = (left < kMaxStack) ? left : kMaxStack;
            s.id = id;
            s.count = (uint8_t)take;
            left -= take;
        }
        return left;
    }

    // 从选中格消耗 n 个（放置用）。数量不足返回 false 且不修改。
    bool consumeSelected(int n = 1) {
        if (n <= 0) return true;
        ItemStack& s = slots[selected];
        if (s.empty() || s.count < n) return false;
        s.count = (uint8_t)(s.count - n);
        if (s.count == 0) s.clear();
        return true;
    }
};

// ---------------- 背包界面点击（纯逻辑，供主循环与自检共用） ----------------
// 左键：拿起整组 / 放下 / 合并 / 交换。
// 右键：拿起一半 / 放下一个 / 合并一个。
inline void clickInventorySlot(ItemStack& held, ItemStack& slot, bool rightClick) {
    if (!rightClick) {
        if (held.empty()) {
            held = slot;
            slot.clear();
        } else if (slot.empty()) {
            slot = held;
            held.clear();
        } else if (slot.id == held.id) {
            const int space = kMaxStack - slot.count;
            if (space > 0) {
                const int take = (held.count < space) ? held.count : space;
                slot.count = (uint8_t)(slot.count + take);
                held.count = (uint8_t)(held.count - take);
                if (held.count == 0) held.clear();
            }
        } else {
            const ItemStack tmp = slot;
            slot = held;
            held = tmp;
        }
        return;
    }

    // 右键
    if (held.empty()) {
        if (slot.empty()) return;
        const int take = (slot.count + 1) / 2;   // 向上取整，至少 1
        held.id = slot.id;
        held.count = (uint8_t)take;
        slot.count = (uint8_t)(slot.count - take);
        if (slot.count == 0) slot.clear();
    } else if (slot.empty()) {
        slot.id = held.id;
        slot.count = 1;
        held.count = (uint8_t)(held.count - 1);
        if (held.count == 0) held.clear();
    } else if (slot.id == held.id) {
        if (slot.count < kMaxStack) {
            slot.count = (uint8_t)(slot.count + 1);
            held.count = (uint8_t)(held.count - 1);
            if (held.count == 0) held.clear();
        }
    } else {
        const ItemStack tmp = slot;
        slot = held;
        held = tmp;
    }
}

} // namespace game
