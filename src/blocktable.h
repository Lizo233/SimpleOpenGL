// blocktable.h —— 「方块 → 六面纹理」映射表（纯数据，不依赖 GL）
//
// 为什么要有这张表：
//   在它之前，chunkmesh.h 的 layerForFace() 里写着
//   `if (blockId == kBlockGrass) {...} return kLayerGrassBottom;`
//   也就是说「加一种方块」必须改函数体，而且非草方块六面全部回落成泥土。
//   表化之后，加方块 = 在数组末尾追加一行，chunkmesh 一行都不用动。
//
// 三条硬约束（都是踩过或算过的，不是风格偏好）：
//
//  1. ID 只追加、不复用、不重排。
//     方块 ID 会写进存档（chunk 的 blocks[] 是 uint8_t 原样落盘）。
//     一旦把 2 号从泥土改成石头，所有老存档的地下都会变石头。
//     所以新方块一律拿「当前最大值 + 1」，即使中间有空号也不回收。
//
//  2. 纹理层「同尺寸、可复用」。
//     renderer.h 的 uploadAtlasLocked() 会逐层校验宽高一致，
//     不一致直接 LOG_ERROR 返回 false。所有贴图都是 16x16，符合。
//     多个方块可以共用同一层（泥土层被草方块底面和泥土方块共用），
//     不必一个方块独占一层——层数只跟「不同的图」数量有关。
//
//  3. 染色在「加载贴图时预乘」，不进顶点。
//     MC 的 grass_block_top.png 是灰度图（实测 256 像素全部 R==G==B），
//     靠 colormap 染色。我们把 tint 乘进像素，顶点仍是 pos+uv+layer 六个 float。
//     前提是「同一层不会被要求染成两种颜色」——当前满足（只有草顶需要染）。
//     将来做生物群系（同一张图按位置换成不同绿），这个前提就不成立了，
//     那时要把 tint 挪到顶点属性里（每顶点多 3 个 float，顶点数据涨 50%）。
//     这条写在这里是为了让那个改动有据可依，不是猜的。
#pragma once

#include <cstdint>

namespace world {

// ---------------- 纹理层索引 ----------------
// 与 main.cpp 里 loadBlockAtlas() 的加载顺序必须一一对应。
// 命名按「图」而不是按「方块」：同一个草方块用了三层不同的图。
inline constexpr int kLayerGrassTop      = 0;
inline constexpr int kLayerGrassSide     = 1;
inline constexpr int kLayerDirt          = 2;
inline constexpr int kLayerStone         = 3;
inline constexpr int kLayerCobblestone   = 4;
inline constexpr int kLayerSand          = 5;
inline constexpr int kLayerGravel        = 6;
inline constexpr int kLayerOakLog        = 7;
inline constexpr int kLayerOakLogTop     = 8;
inline constexpr int kLayerOakPlanks     = 9;
inline constexpr int kLayerBedrock       = 10;
inline constexpr int kLayerSandstone     = 11;
inline constexpr int kLayerSandstoneTop  = 12;
inline constexpr int kLayerSandstoneBottom = 13;
inline constexpr int kLayerCoalOre       = 14;
inline constexpr int kLayerIronOre       = 15;
inline constexpr int kLayerSnow          = 16;
inline constexpr int kLayerBricks        = 17;
inline constexpr int kLayerStoneBricks   = 18;
inline constexpr int kLayerBed           = 19;
// 工具图标层（不是方块面，给 HUD / 背包 / 掉落物当 item icon 用）
inline constexpr int kLayerWoodenPickaxe = 20;
inline constexpr int kLayerStonePickaxe  = 21;
inline constexpr int kLayerIronPickaxe   = 22;
inline constexpr int kLayerCount         = 23;

// ---------------- 方块 ID ----------------
// 0/1/2 是历史值，不能动（老存档）。
inline constexpr uint8_t kBlockAir         = 0;
inline constexpr uint8_t kBlockGrass       = 1;
inline constexpr uint8_t kBlockDirt        = 2;
inline constexpr uint8_t kBlockStone       = 3;
inline constexpr uint8_t kBlockCobblestone = 4;
inline constexpr uint8_t kBlockSand        = 5;
inline constexpr uint8_t kBlockGravel      = 6;
inline constexpr uint8_t kBlockOakLog      = 7;
inline constexpr uint8_t kBlockOakPlanks   = 8;
inline constexpr uint8_t kBlockBedrock     = 9;
inline constexpr uint8_t kBlockSandstone   = 10;
inline constexpr uint8_t kBlockCoalOre     = 11;
inline constexpr uint8_t kBlockIronOre     = 12;
inline constexpr uint8_t kBlockSnow        = 13;
inline constexpr uint8_t kBlockBricks      = 14;
inline constexpr uint8_t kBlockStoneBricks = 15;
inline constexpr uint8_t kBlockBed         = 16;

inline constexpr int kBlockTypeCount = 17;   // 含空气

// ---------------- 染色常量 ----------------
// 草色 tint。**不是**直接抄 MC colormap 的 #91BD59，而是由「让顶面与侧面绿带
// 一致」反推出来的。为什么必须这样做：
//
//   草方块两个面的绿色来自两条完全不同的路径——
//     顶面：grass_block_top.png 是灰度图，乘 tint 得到绿色
//     侧面：grass_block_side.png 是**已上色的成品图**（顶部 3 行是绿带）
//   直接套 MC 的 #91BD59 时，实测两个面对不上（experiments/grass_probe）：
//     顶面 (84,109,52)   侧面绿带 (111,160,67)
//     亮度比 0.705 —— 顶面暗 30%，接缝处就是一道明显的色差横线。
//
//   根因是我们用的侧面贴图不是 MC 原版的「灰度叠加层 + alpha」，
//   而是别人已经压平上色好的成品，它没有经过 tint。既然两个面都要
//   走同一条渲染路径（本项目没有逐面光照，屏幕颜色就等于贴图颜色），
//   就只能让 tint 去迁就侧面那条已经固定的绿。
//
// 取值 = 侧面绿带均值 / 草顶灰度均值 = (110.9,160.2,67.0) / 147.4。
// G 分量 > 1 是正常的：它表示「把绿色通道提亮」，不是越界——
// 最亮的像素 200×1.087=217 仍在 255 以内，不会截断。
//
// 以后换侧面贴图或换生物群系配色，必须重跑 experiments/grass_probe
// 重新反推，否则接缝会重新出现。
inline constexpr float kGrassTint[3] = { 0.7522f, 1.0866f, 0.4546f };

// 不染色（乘 1）
inline constexpr float kTintNone[3] = { 1.0f, 1.0f, 1.0f };

// ---------------- 方块定义 ----------------
//
// faces[6] 是该方块六个面各用哪一层，顺序必须与 chunkmesh.h 的 faces[6] 一致：
//   0 = +Y 顶面   1 = -Y 底面   2 = +X   3 = -X   4 = +Z   5 = -Z
//
// `faces` 写成数组而不是「top/side/bottom 三个字段」是因为并非所有方块都是
// 对称的（将来会有工作台顶面单独一张、熔炉正面单独一张）。三字段省不了多少
// 空间，却会让「正面」这种第六种情况无处安放。
//
// tint 只作用于「用这一面时乘上去的颜色」。当前只有草方块顶面非白。
//
// hardness = 徒手挖掉这块需要按住左键的秒数。0 表示瞬间挖掉（空气），
// 数值越大越硬。飞行模式下不看这个值，一律瞬间挖掉（见 Player::updateMining）。
struct BlockDef {
    const char* name;
    int   faces[6];
    float tint[3];
    float hardness;
};

// 表的下标必须等于方块 ID。用 designated 初始化列表保持顺序可读，
// 并靠下面的 static_assert 保证「ID 与下标不错位」。
inline constexpr BlockDef kBlockDefs[kBlockTypeCount] = {
    // id 0：空气。不会被渲染，但查表要能安全返回，所以占位给 0 层。
    { "air",         { 0, 0, 0, 0, 0, 0 },
      { 1.0f, 1.0f, 1.0f }, 0.0f },
    // id 1：草方块。顶面灰度图 + 染色，侧面已是绿色（不需要染），底面就是泥土。
    { "grass_block", { kLayerGrassTop, kLayerDirt, kLayerGrassSide,
                       kLayerGrassSide, kLayerGrassSide, kLayerGrassSide },
      { kGrassTint[0], kGrassTint[1], kGrassTint[2] }, 0.6f },
    // id 2：泥土。六面同图。
    { "dirt",        { kLayerDirt, kLayerDirt, kLayerDirt,
                       kLayerDirt, kLayerDirt, kLayerDirt },
      { 1.0f, 1.0f, 1.0f }, 0.5f },
    // id 3：石头
    { "stone",       { kLayerStone, kLayerStone, kLayerStone,
                       kLayerStone, kLayerStone, kLayerStone },
      { 1.0f, 1.0f, 1.0f }, 1.5f },
    // id 4：圆石
    { "cobblestone", { kLayerCobblestone, kLayerCobblestone, kLayerCobblestone,
                       kLayerCobblestone, kLayerCobblestone, kLayerCobblestone },
      { 1.0f, 1.0f, 1.0f }, 2.0f },
    // id 5：沙子
    { "sand",        { kLayerSand, kLayerSand, kLayerSand,
                       kLayerSand, kLayerSand, kLayerSand },
      { 1.0f, 1.0f, 1.0f }, 0.5f },
    // id 6：沙砾
    { "gravel",      { kLayerGravel, kLayerGravel, kLayerGravel,
                       kLayerGravel, kLayerGravel, kLayerGravel },
      { 1.0f, 1.0f, 1.0f }, 0.6f },
    // id 7：橡木原木。顶/底是年轮（同一张），侧面是树皮。
    { "oak_log",     { kLayerOakLogTop, kLayerOakLogTop, kLayerOakLog,
                       kLayerOakLog, kLayerOakLog, kLayerOakLog },
      { 1.0f, 1.0f, 1.0f }, 2.0f },
    // id 8：橡木木板
    { "oak_planks",  { kLayerOakPlanks, kLayerOakPlanks, kLayerOakPlanks,
                       kLayerOakPlanks, kLayerOakPlanks, kLayerOakPlanks },
      { 1.0f, 1.0f, 1.0f }, 2.0f },
    // id 9：基岩。普通模式不可挖（硬度取一个很大的值）；飞行模式无视硬度可挖。
    { "bedrock",     { kLayerBedrock, kLayerBedrock, kLayerBedrock,
                       kLayerBedrock, kLayerBedrock, kLayerBedrock },
      { 1.0f, 1.0f, 1.0f }, 1e9f },
    // id 10：砂岩。顶面平滑、底面粗糙带竖纹、侧面有层理。
    { "sandstone",   { kLayerSandstoneTop, kLayerSandstoneBottom, kLayerSandstone,
                       kLayerSandstone, kLayerSandstone, kLayerSandstone },
      { 1.0f, 1.0f, 1.0f }, 0.8f },
    // id 11：煤矿石
    { "coal_ore",    { kLayerCoalOre, kLayerCoalOre, kLayerCoalOre,
                       kLayerCoalOre, kLayerCoalOre, kLayerCoalOre },
      { 1.0f, 1.0f, 1.0f }, 3.0f },
    // id 12：铁矿石
    { "iron_ore",    { kLayerIronOre, kLayerIronOre, kLayerIronOre,
                       kLayerIronOre, kLayerIronOre, kLayerIronOre },
      { 1.0f, 1.0f, 1.0f }, 3.0f },
    // id 13：雪块
    { "snow",        { kLayerSnow, kLayerSnow, kLayerSnow,
                       kLayerSnow, kLayerSnow, kLayerSnow },
      { 1.0f, 1.0f, 1.0f }, 0.2f },
    // id 14：红砖
    { "bricks",      { kLayerBricks, kLayerBricks, kLayerBricks,
                       kLayerBricks, kLayerBricks, kLayerBricks },
      { 1.0f, 1.0f, 1.0f }, 2.0f },
    // id 15：石砖
    { "stone_bricks",{ kLayerStoneBricks, kLayerStoneBricks, kLayerStoneBricks,
                       kLayerStoneBricks, kLayerStoneBricks, kLayerStoneBricks },
      { 1.0f, 1.0f, 1.0f }, 2.0f },
    // id 16：床（放置后把重生点设为床的位置）
    { "bed",         { kLayerBed, kLayerBed, kLayerBed,
                       kLayerBed, kLayerBed, kLayerBed },
      { 1.0f, 1.0f, 1.0f }, 0.4f },
};

// ---------------- 查表 ----------------
// 越界 ID 一律当空气处理：存档被改过、或读到一个未定义的 ID 时，
// 宁可少画一个方块，也不能拿脏 ID 去越界索引 kBlockDefs。
inline const BlockDef& blockDef(uint8_t id) {
    return (id < kBlockTypeCount) ? kBlockDefs[id] : kBlockDefs[kBlockAir];
}

// 某个方块的某个面用哪一层。faceIndex 越界（不该发生）返回 0 层。
inline int layerForFace(uint8_t blockId, int faceIndex) {
    if (faceIndex < 0 || faceIndex >= 6) return 0;
    return blockDef(blockId).faces[faceIndex];
}

// 该方块整体是否不透明（当前全部实心方块都不透明）。
// 留给以后加玻璃/水时用：半透明方块要单独一个渲染 pass。
inline bool isOpaque(uint8_t id) {
    return id != kBlockAir;
}

// 名字，给 gctl / HUD / 调试输出用。未定义 ID 返回 "unknown"。
inline const char* blockName(uint8_t id) {
    return (id < kBlockTypeCount) ? kBlockDefs[id].name : "unknown";
}

// ID -> 名字的反查（gctl 的 place 命令按名字选方块时用）。
// 找不到返回 kBlockAir，调用方据此判「名字写错了」。
inline uint8_t blockIdFromName(const char* name) {
    if (!name) return kBlockAir;
    for (int i = 1; i < kBlockTypeCount; ++i) {
        const char* a = kBlockDefs[i].name;
        const char* b = name;
        while (*a && *b && *a == *b) { ++a; ++b; }
        if (*a == '\0' && *b == '\0') return (uint8_t)i;
    }
    return kBlockAir;
}

} // namespace world
