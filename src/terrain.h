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

#include "blocktable.h"
#include "noise.h"

namespace terrain {

// 海平面高度，同时作为地形起伏的基线。
// 地形以它为中线上下波动，将来加水时 y < kSeaLevel 即水下。
inline constexpr int kSeaLevel = 64;

// ---------------- 洞穴参数 ----------------
// 洞穴用「两张零值面相交」的方式生成，这是隧道型洞穴的标准做法：
//
//   单张噪声的 |n| < t 是零值面附近的一层**壳**——它是一张二维曲面，
//   挖出来是一条条薄裂缝，不是隧道。
//   两张独立噪声的壳相交，交集退化成**一维曲线**——这才是隧道。
//
// 所以判定是「两个噪声同时接近 0」，不是「一个噪声小于阈值」。
// 只用一个噪声也能挖出洞，但形状是一片片薄饼，走进去会看到顶和底贴得很近。
struct CaveConfig {
    bool  enabled   = true;

    // 阈值：|noise| 小于它才算「落在壳上」。
    // 实测 fbm3(3 倍频) 的 sd ≈ 0.19，阈值 0.05 对应单张壳约占 21%，
    // 两张独立取交集约 4.4% —— 地下大约 4% 的方块被挖空。
    // 调大 → 隧道变粗、更容易撞见；调小 → 细长迷宫，容易走丢。
    float threshold = 0.05f;

    // 噪声尺度（方块数/一个噪声周期）。水平尺度决定隧道多宽，
    // 竖直尺度比水平小 → 噪声在竖直方向变化更快 → 洞穴偏扁平，像岩层里的缝。
    float scaleXZ = 72.0f;
    float scaleY  = 40.0f;

    // 第二张噪声的尺度系数。必须和第一张不同，否则两张壳平行、
    // 交集是一条条无限长的直筒，而不是分叉的网络。
    float secondScaleFactor = 0.63f;

    // 两个独立种子。同种子会让两张噪声完全相关，交集退化成单张壳。
    uint32_t seedA = 9001u;
    uint32_t seedB = 9002u;

    // fBm 层数。洞穴不需要地表那么细的细节，3 层足够，
    // 而且生成成本直接和它成正比（每个采样点 3 次 perlin3）。
    int octaves = 3;

    // 地表往下这么多格之内不挖，保证地表不被挖穿成麻子脸。
    // 4 格 = 草 + 3 层泥土，正好护住整个表层。
    int surfaceGuard = 4;

    // 基岩层上方留这么多格不挖，避免洞穴把基岩顶穿、露出世界底部。
    int bedrockGuard = 2;
};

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

    // 地下材质。原来只有草/泥土两种方块时统一用泥土，
    // 现在拆成了「泥土层 + 石头层」，这两个字段保留给需要覆盖默认分层的场景
    // （比如以后做恶地/沙滩生物群系，整列换成别的材质）。
    // 默认值已改成石头：地下 90% 的方块是石头，泥土只是地表薄薄一层。
    uint8_t undergroundBlock = world::kBlockStone;
    uint8_t surfaceBlock     = world::kBlockDirt;      // 草方块脚下那一层
    uint8_t baseBlock        = world::kBlockBedrock;

    // 草方块脚下的泥土厚度。MC 是「随机 3~4 层」，这里取 3 层固定值：
    // 随机值会让「同一种地形」在存档里看起来每次不一样，
    // 而地形生成必须是纯函数（同样的种子永远同样的结果），
    // 3 层足以在剖面上看出分层，也不至于挖两下就露石。
    int dirtDepth = 3;

    // fBm 参数。改 octaves / gain 后必须重测 noise::kFbmPeak4，
    // 否则归一化失真、实际起伏不等于 amplitude。
    int   octaves    = 4;
    float lacunarity = 2.0f;
    float gain       = 0.5f;

    // 洞穴。放在 Config 里而不是单独传，是为了让「地形长什么样」
    // 依然只有一个来源——调用方不用记住额外还要传一份洞穴参数。
    CaveConfig cave;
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

// ---------------- 洞穴噪声场（粗格点 + 三线性插值）----------------
// 为什么需要它：直接对每个方块调 isCave 要 2×fbm3 = 6 次 perlin3。
// 一个 chunk 几千个石头方块就是上万次 3D 噪声，实测 0.5 ms/chunk；
// R=16 初始加载 26301 块会变成 13 秒，不可接受。
//
// 做法：噪声本身是低频的（scaleXZ=72 格，约 4.5 个 chunk 才一个周期），
// 每 4 格采样一次再插值，误差远小于阈值 0.05，形状几乎看不出差别。
// 格点按**世界坐标**对齐（chunk 边长 16 是 4 的整数倍，baseY 也是 16 的倍数），
// 所以相邻 chunk 共用同一批格点、算出的值逐位相同，接缝不会裂开。
//
// 注意：插值的是**噪声值**，不是「是不是洞穴」这个布尔结果。
// 先插值再和阈值比较，得到的是连续曲面的等值面，隧道是光滑的；
// 若先判布尔再插值，边界会出现阶梯状的锯齿。
struct CaveField {
    // 采样步长（格）与每轴格点数。16/4+1 = 5 个点覆盖 0..16 含两端，
    // 相邻 chunk 的首尾格点重合，正是「共用格点」的体现。
    static constexpr int kStride = 4;
    static constexpr int kSide   = 16;
    static constexpr int kGrid   = kSide / kStride + 1;   // 5

    float n1[kGrid][kGrid][kGrid] = {};
    float n2[kGrid][kGrid][kGrid] = {};
    int   baseX = 0, baseY = 0, baseZ = 0;

    // 在 chunk 的粗格点上求值。只需在生成一个 chunk 前调一次。
    void build(int bx, int by, int bz, const Config& cfg) {
        baseX = bx; baseY = by; baseZ = bz;
        const CaveConfig& cv = cfg.cave;

        const float s2x = cv.scaleXZ * cv.secondScaleFactor;
        const float s2y = cv.scaleY  * cv.secondScaleFactor;

        for (int i = 0; i < kGrid; ++i) {
            const int wx = bx + i * kStride;
            for (int j = 0; j < kGrid; ++j) {
                const int wy = by + j * kStride;
                for (int k = 0; k < kGrid; ++k) {
                    const int wz = bz + k * kStride;
                    n1[i][j][k] = noise::fbm3((float)wx / cv.scaleXZ,
                                              (float)wy / cv.scaleY,
                                              (float)wz / cv.scaleXZ,
                                              cv.seedA, cv.octaves, 2.0f, 0.5f);
                    n2[i][j][k] = noise::fbm3((float)wx / s2x,
                                              (float)wy / s2y,
                                              (float)wz / s2x,
                                              cv.seedB, cv.octaves, 2.0f, 0.5f);
                }
            }
        }
    }

    // 三线性插值取 (lx,ly,lz) 处的两张噪声值。
    // lx/ly/lz 是 chunk 内坐标 [0,16)。
    static float lerpF(float a, float b, float t) { return a + (b - a) * t; }

    void sample(int lx, int ly, int lz, float& v1, float& v2) const {
        const int i0 = lx / kStride, j0 = ly / kStride, k0 = lz / kStride;
        const float tx = (float)(lx - i0 * kStride) / (float)kStride;
        const float ty = (float)(ly - j0 * kStride) / (float)kStride;
        const float tz = (float)(lz - k0 * kStride) / (float)kStride;

        auto tri = [&](const float f[kGrid][kGrid][kGrid]) -> float {
            const float c000 = f[i0][j0][k0],         c100 = f[i0+1][j0][k0];
            const float c010 = f[i0][j0+1][k0],       c110 = f[i0+1][j0+1][k0];
            const float c001 = f[i0][j0][k0+1],       c101 = f[i0+1][j0][k0+1];
            const float c011 = f[i0][j0+1][k0+1],     c111 = f[i0+1][j0+1][k0+1];
            const float x00 = lerpF(c000, c100, tx);
            const float x10 = lerpF(c010, c110, tx);
            const float x01 = lerpF(c001, c101, tx);
            const float x11 = lerpF(c011, c111, tx);
            return lerpF(lerpF(x00, x10, ty), lerpF(x01, x11, ty), tz);
        };
        v1 = tri(n1);
        v2 = tri(n2);
    }

    // 用插值后的噪声做洞穴判定。保护层逻辑与 isCave 完全一致，
    // 唯一区别是噪声值来自插值而不是现场求值。
    bool isCaveAt(int lx, int ly, int lz, int surfaceH, const Config& cfg) const {
        const CaveConfig& cv = cfg.cave;
        if (!cv.enabled) return false;

        const int wy = baseY + ly;
        // 与 isCave 用同一个深度口径，避免两处差一格（见 isCave 的注释）
        const int depth = (surfaceH - 1) - wy;
        if (depth <= cv.surfaceGuard) return false;
        if (wy < cfg.bedrockY + cv.bedrockGuard) return false;

        float v1 = 0.0f, v2 = 0.0f;
        sample(lx, ly, lz, v1, v2);
        return std::fabs(v1) < cv.threshold && std::fabs(v2) < cv.threshold;
    }
};

// ---------------- 某格是不是洞穴（逐格精确版）----------------
// 纯函数：同样的 (wx, wy, wz, cfg) 永远同样的结果，
// 所以相邻 chunk 在边界处、以及重新加载时都能对上。
//
// surfaceH 是**该列的地表高度**（即 columnRange 的 hi），由调用方传入。
// 为什么不在这里自己算：heightAt 是 2D fBm，4 倍频共 4 次 perlin2。
// 一个 chunk 有 4096 个方块，若每格都重算一次就是 16384 次 perlin2，
// 而外层本来就是按列循环、每列只算一次。实测这一处重复计算
// 让 chunk 生成从 0.038ms 涨到 0.533ms —— 比洞穴噪声本身贵得多。
//
// 判定分三步：
//   1. 竖直范围保护：地表下 surfaceGuard 格内、基岩上 bedrockGuard 格内不挖
//   2. 两张独立 3D 噪声的零值面求交
//   3. 都在阈值内 → 挖空
//
// 为什么用「两张壳相交」而不是「单张噪声小于阈值」：
//   单张壳是一张连续曲面，挖出来的洞在竖直剖面上是一条细缝，
//   玩家走进去会觉得顶和底贴在一起。两张壳的交集是一维曲线，
//   剖面上是圆形/椭圆形的通道，才像隧道。
inline bool isCave(int wx, int wy, int wz, int surfaceH, const Config& cfg) {
    const CaveConfig& cv = cfg.cave;
    if (!cv.enabled) return false;

    // 1. 保护层。用「该列地表高度」而不是全局高度，
    //    否则山腰处会被挖穿、山顶反而被过度保护。
    //
    //    这里用**深度**表达而不是比较 y，是因为比较 y 极容易差一格：
    //    写成 `wy > surfaceH - 1 - guard` 实际只护住 1..guard-1 层
    //    （guard=4 只护 3 层），第 4 层石头就被挖空了。
    //    改成 depth = 地表顶层 - y，然后 `depth <= guard` 语义一目了然，
    //    也和 selfCheckUnderground 的逐层检查用同一个口径。
    const int depth = (surfaceH - 1) - wy;      // 1 = 紧贴草方块下面那格
    if (depth <= cv.surfaceGuard) return false;  // 地表附近：不挖
    if (wy < cfg.bedrockY + cv.bedrockGuard) return false;   // 基岩上方：不挖

    // 2. 两张噪声。都按世界坐标采样，chunk 边界自然连续。
    const float fx = (float)wx;
    const float fy = (float)wy;
    const float fz = (float)wz;

    const float n1 = noise::fbm3(fx / cv.scaleXZ, fy / cv.scaleY, fz / cv.scaleXZ,
                                 cv.seedA, cv.octaves, 2.0f, 0.5f);

    // 第二张用不同的尺度和种子：尺度差保证两张壳不平行，
    // 种子差保证两张噪声不相关。缺任何一个，交集都会退化成直筒。
    const float s2 = cv.scaleXZ * cv.secondScaleFactor;
    const float sy2 = cv.scaleY * cv.secondScaleFactor;
    const float n2 = noise::fbm3(fx / s2, fy / sy2, fz / s2,
                                 cv.seedB, cv.octaves, 2.0f, 0.5f);

    // 3. 同时落在两张壳上
    return std::fabs(n1) < cv.threshold && std::fabs(n2) < cv.threshold;
}

} // namespace terrain
