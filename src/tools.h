// tools.h —— 工具（镐）与物品 ID 空间（纯数据，不碰 GL）
//
// 物品 ID 与方块 ID 共用 uint8_t 空间：
//   0 .. world::kBlockTypeCount-1  = 方块（含空气 0）
//   kItemWoodenPickaxe 起           = 工具
// 这样做是因为 ItemStack::id 已经是 uint8_t，存档也按 ID 落盘；
// 新增工具只要在方块 ID 之后追加，老存档不会受影响。
//
// 规则（当前版本）：
//   - 工具只做镐 × 木/石/铁三种（先验证耐久与挖掘速度闭环）。
//   - 镐对「石头类」方块（见 isPickaxeBlock）提供挖掘速度倍率：
//       木 2x / 石 4x / 铁 6x；非石头类方块按徒手 1x。
//   - 徒手/错误工具仍然可以挖（慢，1x），不强制掉落限制。
//   - 每次挖掉一个方块扣 1 点耐久（飞行模式不扣）；耐久归零工具损坏消失。
#pragma once

#include <cstdint>

#include "blocktable.h"

namespace game {

enum class ToolKind : uint8_t { None = 0, Pickaxe = 1 };
enum class ToolTier : uint8_t { None = 0, Wood = 1, Stone = 2, Iron = 3 };

// 工具物品 ID：接在方块 ID 之后（方块 0..16）
inline constexpr uint8_t kItemWoodenPickaxe = (uint8_t)world::kBlockTypeCount;
inline constexpr uint8_t kItemStonePickaxe  = (uint8_t)(world::kBlockTypeCount + 1);
inline constexpr uint8_t kItemIronPickaxe   = (uint8_t)(world::kBlockTypeCount + 2);
inline constexpr int kItemTypeCount = world::kBlockTypeCount + 3;

struct ToolDef {
    const char* name;
    ToolKind kind;
    ToolTier tier;
    int maxDurability;
    float miningSpeed;   // 对「正确方块」的挖掘速度倍率
    int iconLayer;       // 图集层号（HUD/背包/掉落物图标）
};

inline constexpr ToolDef kToolDefs[] = {
    { "wooden_pickaxe", ToolKind::Pickaxe, ToolTier::Wood,  59,  2.0f, world::kLayerWoodenPickaxe },
    { "stone_pickaxe",  ToolKind::Pickaxe, ToolTier::Stone, 131, 4.0f, world::kLayerStonePickaxe  },
    { "iron_pickaxe",   ToolKind::Pickaxe, ToolTier::Iron,  250, 6.0f, world::kLayerIronPickaxe   },
};
inline constexpr int kToolCount = (int)(sizeof(kToolDefs) / sizeof(kToolDefs[0]));

inline const ToolDef* toolDefForItem(uint8_t itemId) {
    for (int i = 0; i < kToolCount; ++i) {
        if ((uint8_t)(world::kBlockTypeCount + i) == itemId) return &kToolDefs[i];
    }
    return nullptr;
}

inline bool isTool(uint8_t itemId) { return toolDefForItem(itemId) != nullptr; }

inline bool isBlockItem(uint8_t itemId) {
    return itemId != 0 && itemId < (uint8_t)world::kBlockTypeCount;
}

// 工具 / 方块统一名字（gctl give 等用）
inline const char* itemName(uint8_t itemId) {
    if (const ToolDef* t = toolDefForItem(itemId)) return t->name;
    return world::blockName(itemId);
}

inline uint8_t itemIdFromName(const char* name) {
    if (!name) return 0;
    for (int i = 0; i < kToolCount; ++i) {
        const char* a = kToolDefs[i].name;
        const char* b = name;
        while (*a && *b && *a == *b) { ++a; ++b; }
        if (*a == '\0' && *b == '\0') return (uint8_t)(world::kBlockTypeCount + i);
    }
    return world::blockIdFromName(name);
}

// 图标层：方块取 +X 侧面（与物品栏/快捷栏原有约定一致），工具取图标层。
inline int itemIconLayer(uint8_t itemId) {
    if (const ToolDef* t = toolDefForItem(itemId)) return t->iconLayer;
    return world::layerForFace(itemId, 2);
}

// 最大堆叠：工具不可堆叠（1），方块 64。
inline int maxStackFor(uint8_t itemId) {
    return isTool(itemId) ? 1 : 64;
}

inline int maxDurabilityFor(uint8_t itemId) {
    const ToolDef* t = toolDefForItem(itemId);
    return t ? t->maxDurability : 0;
}

// 这个方块是否属于「镐类」方块（石头、圆石、砂岩、矿石、砖、石砖、基岩）。
// 基岩虽然属于镐类，但硬度不可破坏，倍率不起作用。
inline bool isPickaxeBlock(uint8_t blockId) {
    switch (blockId) {
        case world::kBlockStone:
        case world::kBlockCobblestone:
        case world::kBlockBedrock:
        case world::kBlockSandstone:
        case world::kBlockCoalOre:
        case world::kBlockIronOre:
        case world::kBlockBricks:
        case world::kBlockStoneBricks:
            return true;
        default:
            return false;
    }
}

// 手持 itemId 挖 blockId 的速度倍率。正确工具（镐 + 镐类方块）按等级加速；
// 其余（徒手 / 错误工具 / 非镐类方块）一律 1x。
inline float miningSpeedFor(uint8_t itemId, uint8_t blockId) {
    const ToolDef* t = toolDefForItem(itemId);
    if (t && t->kind == ToolKind::Pickaxe && isPickaxeBlock(blockId)) {
        return t->miningSpeed;
    }
    return 1.0f;
}

} // namespace game
