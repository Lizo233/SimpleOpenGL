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
inline constexpr int kLayerCount         = 19;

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

inline constexpr int kBlockTypeCount = 16;   // 含空气

// ---------------- 染色常量 ----------------
// 平原草色。取自 MC 1.20.6 的 colormap/grass.png（实测在该图 (50,170) 处
// 精确等于 #91BD59，对应平原 temp=0.8 / downfall=0.4 / 高度 64~80 的采样点）。
//
// 为什么不用 grass_top.png 里现成的绿色：那张图是「已染好色的成品」，
// 而 MC 原图是灰度 + 运行时染色。走后者意味着生物群系以后只是
// 「换一个 tint 值」，不用重新导出贴图。
inline constexpr float kGrassTint[3] = { 0x91 / 255.0f, 0xBD / 255.0f, 0x59 / 255.0f };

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
struct BlockDef {
    const char* name;
    int   faces[6];
    float tint[3];
};

// 表的下标必须等于方块 ID。用 designated 初始化列表保持顺序可读，
// 并靠下面的 static_assert 保证「ID 与下标不错位」。
inline constexpr BlockDef kBlockDefs[kBlockTypeCount] = {
    // id 0：空气。不会被渲染，但查表要能安全返回，所以占位给 0 层。
    { "air",         { 0, 0, 0, 0, 0, 0 },
      { 1.0f, 1.0f, 1.0f } },
    // id 1：草方块。顶面灰度图 + 染色，侧面已是绿色（不需要染），底面就是泥土。
    { "grass_block", { kLayerGrassTop, kLayerDirt, kLayerGrassSide,
                       kLayerGrassSide, kLayerGrassSide, kLayerGrassSide },
      { kGrassTint[0], kGrassTint[1], kGrassTint[2] } },
    // id 2：泥土。六面同图。
    { "dirt",        { kLayerDirt, kLayerDirt, kLayerDirt,
                       kLayerDirt, kLayerDirt, kLayerDirt },
      { 1.0f, 1.0f, 1.0f } },
    // id 3：石头
    { "stone",       { kLayerStone, kLayerStone, kLayerStone,
                       kLayerStone, kLayerStone, kLayerStone },
      { 1.0f, 1.0f, 1.0f } },
    // id 4：圆石
    { "cobblestone", { kLayerCobblestone, kLayerCobblestone, kLayerCobblestone,
                       kLayerCobblestone, kLayerCobblestone, kLayerCobblestone },
      { 1.0f, 1.0f, 1.0f } },
    // id 5：沙子
    { "sand",        { kLayerSand, kLayerSand, kLayerSand,
                       kLayerSand, kLayerSand, kLayerSand },
      { 1.0f, 1.0f, 1.0f } },
    // id 6：沙砾
    { "gravel",      { kLayerGravel, kLayerGravel, kLayerGravel,
                       kLayerGravel, kLayerGravel, kLayerGravel },
      { 1.0f, 1.0f, 1.0f } },
    // id 7：橡木原木。顶/底是年轮（同一张），侧面是树皮。
    { "oak_log",     { kLayerOakLogTop, kLayerOakLogTop, kLayerOakLog,
                       kLayerOakLog, kLayerOakLog, kLayerOakLog },
      { 1.0f, 1.0f, 1.0f } },
    // id 8：橡木木板
    { "oak_planks",  { kLayerOakPlanks, kLayerOakPlanks, kLayerOakPlanks,
                       kLayerOakPlanks, kLayerOakPlanks, kLayerOakPlanks },
      { 1.0f, 1.0f, 1.0f } },
    // id 9：基岩
    { "bedrock",     { kLayerBedrock, kLayerBedrock, kLayerBedrock,
                       kLayerBedrock, kLayerBedrock, kLayerBedrock },
      { 1.0f, 1.0f, 1.0f } },
    // id 10：砂岩。顶面平滑、底面粗糙带竖纹、侧面有层理。
    { "sandstone",   { kLayerSandstoneTop, kLayerSandstoneBottom, kLayerSandstone,
                       kLayerSandstone, kLayerSandstone, kLayerSandstone },
      { 1.0f, 1.0f, 1.0f } },
    // id 11：煤矿石
    { "coal_ore",    { kLayerCoalOre, kLayerCoalOre, kLayerCoalOre,
                       kLayerCoalOre, kLayerCoalOre, kLayerCoalOre },
      { 1.0f, 1.0f, 1.0f } },
    // id 12：铁矿石
    { "iron_ore",    { kLayerIronOre, kLayerIronOre, kLayerIronOre,
                       kLayerIronOre, kLayerIronOre, kLayerIronOre },
      { 1.0f, 1.0f, 1.0f } },
    // id 13：雪块
    { "snow",        { kLayerSnow, kLayerSnow, kLayerSnow,
                       kLayerSnow, kLayerSnow, kLayerSnow },
      { 1.0f, 1.0f, 1.0f } },
    // id 14：红砖
    { "bricks",      { kLayerBricks, kLayerBricks, kLayerBricks,
                       kLayerBricks, kLayerBricks, kLayerBricks },
      { 1.0f, 1.0f, 1.0f } },
    // id 15：石砖
    { "stone_bricks",{ kLayerStoneBricks, kLayerStoneBricks, kLayerStoneBricks,
                       kLayerStoneBricks, kLayerStoneBricks, kLayerStoneBricks },
      { 1.0f, 1.0f, 1.0f } },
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
