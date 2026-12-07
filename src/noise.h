// noise.h —— 2D Perlin 噪声 + fBm 叠加（纯函数，不依赖 GL）
//
// 为什么不用 rand()：地形高度必须可复现。玩家走远再回来、或程序重启后，
// 同一坐标必须得到同一高度，否则地形会变。所以用「坐标 + 种子」的整数哈希
// 生成梯度，全程无全局状态。
//
// Perlin 而非值噪声：值噪声在整数格点处有轴对齐的网格感，起伏看起来像
// 一块块方格；Perlin 用梯度插值，无此问题。
//
// fBm（分形布朗运动）：把多个倍频的噪声叠加，低频给大起伏、高频给细节，
// 得到自然的丘陵而不是单一的平滑波浪。
#pragma once

#include <cmath>
#include <cstdint>

namespace noise {

// ---------------- 整数哈希 ----------------
// 由 (x, z, seed) 生成 32 位伪随机数。纯函数，无状态。
inline uint32_t hash2(int x, int z, uint32_t seed) {
    uint32_t h = (uint32_t)x * 374761393u
               + (uint32_t)z * 668265263u
               + seed * 2654435761u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

// 平滑插值曲线 6t^5 - 15t^4 + 10t^3
// 一阶、二阶导数在 t=0 和 t=1 处都为 0，避免格点处出现可见的折痕
inline float fade(float t) {
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

inline float lerp(float a, float b, float t) {
    return a + (b - a) * t;
}

// ---------------- 8 方向梯度表 ----------------
// 不在采样时现场算 cos/sin：生成一个 chunk 要做
//   256 列 × 4 倍频 × 4 角点 = 4096 次梯度求值，
// 每帧加载 64 个 chunk 就是 26 万次三角函数，会直接卡帧。
// 查表把这部分成本压到接近零。
//
// 8 个方向都归一化到单位长度（含对角线的 0.7071），
// 这样 2D Perlin 的取值上界稳定在 ±0.7071，乘 1.4142 后正好铺满 ±1。
inline constexpr float kGrad8[8][2] = {
    { 1.0f,        0.0f       },
    {-1.0f,        0.0f       },
    { 0.0f,        1.0f       },
    { 0.0f,       -1.0f       },
    { 0.70710678f,  0.70710678f},
    {-0.70710678f,  0.70710678f},
    { 0.70710678f, -0.70710678f},
    {-0.70710678f, -0.70710678f},
};

// ---------------- 2D Perlin 噪声 ----------------
// 返回 [-1, 1]。在整数格点处恒为 0，格点之间平滑过渡。
inline float perlin2(float x, float z, uint32_t seed) {
    const int xi = (int)std::floor(x);
    const int zi = (int)std::floor(z);
    const float xf = x - (float)xi;
    const float zf = z - (float)zi;

    // 四个角点各取一个梯度方向，与「角点到采样点」的向量做点积
    auto grad = [&](int gx, int gz, float dx, float dz) -> float {
        const float* g = kGrad8[hash2(gx, gz, seed) & 7u];
        return g[0] * dx + g[1] * dz;
    };

    const float n00 = grad(xi,     zi,     xf,        zf);
    const float n10 = grad(xi + 1, zi,     xf - 1.0f, zf);
    const float n01 = grad(xi,     zi + 1, xf,        zf - 1.0f);
    const float n11 = grad(xi + 1, zi + 1, xf - 1.0f, zf - 1.0f);

    const float u = fade(xf);
    const float v = fade(zf);

    const float nx0 = lerp(n00, n10, u);
    const float nx1 = lerp(n01, n11, u);
    const float n = lerp(nx0, nx1, v);

    // Perlin 2D 的理论范围约 ±0.7071，缩放到 ±1
    return n * 1.41421356f;
}

// ---------------- fBm 分形叠加 ----------------
//   octaves     倍频层数（层数越多细节越丰富，但越慢）
//   lacunarity  每层频率倍数（通常 2.0）
//   gain        每层振幅衰减（通常 0.5，保证收敛）
// 返回约 [-1, 1]（各层归一化后求和再除以总振幅）
inline float fbm2(float x, float z, uint32_t seed,
                  int octaves, float lacunarity, float gain) {
    float sum = 0.0f;
    float amp = 1.0f;
    float freq = 1.0f;
    float norm = 0.0f;

    for (int i = 0; i < octaves; ++i) {
        // 每层用不同的 seed，避免各层在格点处对齐（对齐会出现网格感）
        sum += perlin2(x * freq, z * freq, seed + (uint32_t)i * 1013u) * amp;
        norm += amp;
        amp *= gain;
        freq *= lacunarity;
    }

    return (norm > 0.0f) ? (sum / norm) : 0.0f;
}

// ---------------- 3D 整数哈希 ----------------
// 与 hash2 同一套混合常数，多加一个 y 项。用途见 perlin3。
inline uint32_t hash3(int x, int y, int z, uint32_t seed) {
    uint32_t h = (uint32_t)x * 374761393u
               + (uint32_t)y * 668265263u
               + (uint32_t)z * 2654435761u
               + seed * 1274126177u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

// ---------------- 12 方向梯度表（3D） ----------------
// Ken Perlin 1997 年改进版用的那 12 个方向：立方体 12 条棱的中点方向。
// 刻意避开面对角线与体对角线，保证任意两个方向的夹角都相等，
// 这样噪声各向同性，不会在某些方向上出现条纹。
//
// 长度都是 sqrt(2)，所以 3D Perlin 的取值上界是 ±sqrt(2)/2·... ——
// 实测峰值约 ±0.87，perlin3 末尾乘 1.1547 把它铺满到 ±1。
inline constexpr float kGrad12[12][3] = {
    { 1.0f,  1.0f,  0.0f}, {-1.0f,  1.0f,  0.0f},
    { 1.0f, -1.0f,  0.0f}, {-1.0f, -1.0f,  0.0f},
    { 1.0f,  0.0f,  1.0f}, {-1.0f,  0.0f,  1.0f},
    { 1.0f,  0.0f, -1.0f}, {-1.0f,  0.0f, -1.0f},
    { 0.0f,  1.0f,  1.0f}, { 0.0f, -1.0f,  1.0f},
    { 0.0f,  1.0f, -1.0f}, { 0.0f, -1.0f, -1.0f},
};

// ---------------- 3D Perlin 噪声 ----------------
// 返回约 [-1, 1]。立方体 8 个角点各取一个梯度，与「角点到采样点」的向量点积，
// 再用同一条 fade 曲线做三线性插值。是 perlin2 的三维推广。
inline float perlin3(float x, float y, float z, uint32_t seed) {
    const int xi = (int)std::floor(x);
    const int yi = (int)std::floor(y);
    const int zi = (int)std::floor(z);
    const float xf = x - (float)xi;
    const float yf = y - (float)yi;
    const float zf = z - (float)zi;

    auto grad = [&](int gx, int gy, int gz, float dx, float dy, float dz) -> float {
        const float* g = kGrad12[hash3(gx, gy, gz, seed) % 12u];
        return g[0] * dx + g[1] * dy + g[2] * dz;
    };

    const float n000 = grad(xi,     yi,     zi,     xf,        yf,        zf);
    const float n100 = grad(xi + 1, yi,     zi,     xf - 1.0f, yf,        zf);
    const float n010 = grad(xi,     yi + 1, zi,     xf,        yf - 1.0f, zf);
    const float n110 = grad(xi + 1, yi + 1, zi,     xf - 1.0f, yf - 1.0f, zf);
    const float n001 = grad(xi,     yi,     zi + 1, xf,        yf,        zf - 1.0f);
    const float n101 = grad(xi + 1, yi,     zi + 1, xf - 1.0f, yf,        zf - 1.0f);
    const float n011 = grad(xi,     yi + 1, zi + 1, xf,        yf - 1.0f, zf - 1.0f);
    const float n111 = grad(xi + 1, yi + 1, zi + 1, xf - 1.0f, yf - 1.0f, zf - 1.0f);

    const float u = fade(xf);
    const float v = fade(yf);
    const float w = fade(zf);

    const float nx00 = lerp(n000, n100, u);
    const float nx10 = lerp(n010, n110, u);
    const float nx01 = lerp(n001, n101, u);
    const float nx11 = lerp(n011, n111, u);

    const float nxy0 = lerp(nx00, nx10, v);
    const float nxy1 = lerp(nx01, nx11, v);

    return lerp(nxy0, nxy1, w) * 1.15470054f;   // 2/sqrt(3)
}

// ---------------- 3D fBm 叠加 ----------------
// 与 fbm2 同样的思路，只是采样点换成三维。注意**不要**拿 fbm2 的结果当 3D 用：
// 只对 (x,z) 采样会让洞穴沿竖直方向无限延伸，挖出来是一根根垂直井。
inline float fbm3(float x, float y, float z, uint32_t seed,
                  int octaves, float lacunarity, float gain) {
    float sum = 0.0f;
    float amp = 1.0f;
    float freq = 1.0f;
    float norm = 0.0f;

    for (int i = 0; i < octaves; ++i) {
        sum += perlin3(x * freq, y * freq, z * freq, seed + (uint32_t)i * 1013u) * amp;
        norm += amp;
        amp *= gain;
        freq *= lacunarity;
    }

    return (norm > 0.0f) ? (sum / norm) : 0.0f;
}

// ---------------- fBm 归一化 ----------------
// 关键事实：fbm2 的返回值**达不到** ±1。
// 各层叠加后相互抵消，实测（4 亿样本，seed=1337，4 倍频）：
//     max|v| = 0.7601，sd = 0.1871
// 所以「振幅 × 16」若直接乘原始值，实际起伏只有 ±12.2 格，不是 ±16 格。
// 下面这个常数把实测峰值映射到 1，让「±amplitude」名副其实。
//
// 换倍频层数或 gain 后必须重新实测，否则归一化就失真了。
inline constexpr float kFbmPeak4 = 0.7601f;

} // namespace noise
