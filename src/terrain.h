// terrain.h —— 地形规则：基线高度、起伏参数、某列地表高度
//
// 注意：原来的「整体地面网格生成」已被 Chunk 系统取代，
// 顶点生成逻辑在 chunkmesh.h，方块数据在 chunk.h / world.h。
// 无限地形加载范围由 worldloader.h 的 renderDistance 决定。
//
// 本文件是「地形长什么样」的唯一来源：
//   - 常量（海平面基线）
//   - 参数结构 Config
//   - 纯函数 heightAt()（给定世界坐标算地表高度）
// world.h 用它填充 chunk，main.cpp 用它配置参数、决定出生高度。
// 它是纯头文件、不依赖 GL / 不依赖 World，可以被任意层引用。
#pragma once

#include <cmath>
#include <cstdint>

#include "noise.h"

namespace terrain {

// 海平面高度，同时作为地形起伏的基线。
// 地形以它为中线上下波动，将来加水时 y < kSeaLevel 即水下。
inline constexpr int kSeaLevel = 64;

// ---------------- 地形参数 ----------------
// 全部地形形状由这一个结构决定，没有第二处定义。
struct Config {
    int      baseHeight = kSeaLevel;  // 基线高度（起伏围绕它对称）
    int      amplitude  = 16;         // 起伏幅度：地表落在 base ± amplitude
    float    scale      = 128.0f;     // 噪声密度：一个噪声周期的方块数
    uint32_t seed       = 1337u;      // 种子：换它就换一张地图

    // 基岩层：地表以下一直填到这一层（含），下面再没有方块。
    // 0 表示「填到世界底部 y=0」，山体因此有完整厚度，
    // 而不是贴着地表的一层薄壳（薄壳挖几格就穿、侧面看是纸片）。
    //
    // 注意这**不是**「向下填几层」——厚度随地表高度变化：
    // 山峰处 h 高、填得厚，洼地处 h 低、填得薄，最低到 kBedrockY 为止。
    int bedrockY = 0;

    // 地下材质。当前只有草/泥土两种方块，地下统一用泥土。
    // 将来加石头、矿物、矿洞时，替换 generateColumn 里的这个选择即可。
    uint8_t undergroundBlock = 2;   // kBlockDirt

    // fBm 参数。改 octaves / gain 后必须重测 noise::kFbmPeak4，
    // 否则归一化失真、实际起伏不等于 amplitude。
    int   octaves    = 4;
    float lacunarity = 2.0f;
    float gain       = 0.5f;
};

// ---------------- 某列的地表顶面高度 ----------------
// 返回「地表方块上方那一层的 y」，即 h 本身是空气，h-1 是草方块。
// 实心方块从 cfg.bedrockY 一直填到这里（见 columnRange）。
//
// 为什么除以 kFbmPeak4：fbm2 的原始输出峰值只有约 0.76（实测），
// 直接乘 amplitude 会让实际起伏缩水到 ±12 格。归一化后
// 「amplitude=16」才真的等于 ±16 格。
//
// 纯函数：同样的 (wx, wz, cfg) 永远得到同样的高度，
// 所以玩家走远再回来地形不变，多线程同时算也不冲突。
inline int heightAt(int wx, int wz, const Config& cfg) {
    const float n = noise::fbm2((float)wx / cfg.scale, (float)wz / cfg.scale,
                                cfg.seed, cfg.octaves,
                                cfg.lacunarity, cfg.gain);
    const float t = n / noise::kFbmPeak4;   // 归一化到约 [-1, 1]
    const int   h = cfg.baseHeight + (int)std::lround(t * (float)cfg.amplitude);
    return h;
}

// ---------------- 某列的实心区间 ----------------
// 返回该列实心方块占据的 y 区间 [lo, hi)：
//   hi = 地表顶面（h 本身是空气，h-1 是草方块）
//   lo = 基岩层（含），即 cfg.bedrockY
// 也就是说从基岩一路填到地表，山体是实心的。
//
// 这是「地形长什么样」的唯一来源：world.h 用它填充 chunk，
// main.cpp 用它算期望层数，两边不会各算一套。
inline void columnRange(int wx, int wz, const Config& cfg, int& lo, int& hi) {
    hi = heightAt(wx, wz, cfg);
    lo = cfg.bedrockY;
    if (lo >= hi) lo = hi - 1;   // 兜底：至少留一层，避免空列
}

} // namespace terrain
