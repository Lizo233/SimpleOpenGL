// terrain.h —— 草方块地面
//
// 设计：
//  1. 地面由 N×N 个 1×1 草方块拼成，只生成顶面与四周边缘的侧面，
//     内部面全部剔除（N=64 时省掉绝大部分几何）。
//  2. 顶点色区分草皮与泥土，不依赖贴图：顶面草绿；侧面从上到下为
//     一条窄草边 + 泥土色，模拟 Minecraft 草方块的侧视。
//  3. 每个方块按世界坐标哈希做轻微明暗扰动，避免整片纯色像塑料。
#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace terrain {

// 地面参数
inline constexpr int   kGroundSize  = 64;      // 每边方块数
inline constexpr float kGroundY     = 0.0f;    // 地面顶面高度（y=0 为地表）
inline constexpr float kGrassEdge   = 0.22f;   // 侧面草边占方块高度的比例
inline constexpr float kEyeHeight   = 1.6f;    // 第一人称眼高

// 颜色（取自 assets/textures 里 grass_* 的实际平均色）
inline constexpr glm::vec3 kGrassColor(109.0f / 255.0f, 147.0f / 255.0f, 34.0f / 255.0f);
inline constexpr glm::vec3 kDirtColor (111.0f / 255.0f,  87.0f / 255.0f, 56.0f / 255.0f);

// 确定性哈希：让每个方块有极轻微的明暗差异，但不随时间变化。
// 幅度必须很小：跨度稍大整片地面就像棋盘。这里只保留 ±2%，
// 近处能看出方块边界，远处被雾吞掉后完全看不出。
inline float blockShade(int bx, int bz) {
    uint32_t h = (uint32_t)(bx * 73856093) ^ (uint32_t)(bz * 19349663);
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return 0.98f + (float)(h & 0xFFFF) / 65535.0f * 0.04f;   // [0.98, 1.02]
}

inline std::vector<float> buildGroundVertices() {
    std::vector<float> v;
    const int N = kGroundSize;
    const float half = N * 0.5f;
    const float yTop = kGroundY;

    auto push = [&](float x, float y, float z, const glm::vec3& c) {
        v.push_back(x); v.push_back(y); v.push_back(z);
        v.push_back(c.r); v.push_back(c.g); v.push_back(c.b);
    };

    // ---------------- 顶面 ----------------
    // 逐方块铺，颜色带哈希扰动，看起来像一块块草方块而非一整片
    for (int bx = 0; bx < N; ++bx) {
        for (int bz = 0; bz < N; ++bz) {
            const float x0 = -half + (float)bx;
            const float x1 = x0 + 1.0f;
            const float z0 = -half + (float)bz;
            const float z1 = z0 + 1.0f;
            const glm::vec3 c = kGrassColor * blockShade(bx, bz);

            // 法线朝上（+Y）：从上方看逆时针
            push(x0, yTop, z0, c);
            push(x0, yTop, z1, c);
            push(x1, yTop, z1, c);

            push(x1, yTop, z1, c);
            push(x1, yTop, z0, c);
            push(x0, yTop, z0, c);
        }
    }

    // ---------------- 四周侧面 ----------------
    // 传两个水平端点 a->b（沿该侧边走），生成 上草边 + 下泥土 两段四边形。
    // 顶点顺序已按外法线校验，保证 CCW：
    //   北(z-) 叉积朝 -Z、南(z+) 朝 +Z、西(x-) 朝 -X、东(x+) 朝 +X
    const float yMid = yTop - kGrassEdge;
    const float yBot = yTop - 1.0f;

    auto side = [&](float ax, float az, float bx, float bz, const glm::vec3& shade) {
        const glm::vec3 grass = kGrassColor * shade;
        const glm::vec3 dirt = kDirtColor * shade;

        // 上段：草边
        push(ax, yTop, az, grass);
        push(bx, yTop, bz, grass);
        push(bx, yMid, bz, grass);

        push(bx, yMid, bz, grass);
        push(ax, yMid, az, grass);
        push(ax, yTop, az, grass);

        // 下段：泥土
        push(ax, yMid, az, dirt);
        push(bx, yMid, bz, dirt);
        push(bx, yBot, bz, dirt);

        push(bx, yBot, bz, dirt);
        push(ax, yBot, az, dirt);
        push(ax, yMid, az, dirt);
    };

    // 北侧 z = -half：a=(x0) -> b=(x1)，法线 -Z
    for (int bx = 0; bx < N; ++bx) {
        const float x0 = -half + (float)bx;
        const float x1 = x0 + 1.0f;
        side(x0, -half, x1, -half, glm::vec3(blockShade(bx, 0)));
    }
    // 南侧 z = +half：a=(x1) -> b=(x0)，法线 +Z
    for (int bx = 0; bx < N; ++bx) {
        const float x0 = -half + (float)bx;
        const float x1 = x0 + 1.0f;
        side(x1, half, x0, half, glm::vec3(blockShade(bx, N - 1)));
    }
    // 西侧 x = -half：a=(z1) -> b=(z0)，法线 -X
    for (int bz = 0; bz < N; ++bz) {
        const float z0 = -half + (float)bz;
        const float z1 = z0 + 1.0f;
        side(-half, z1, -half, z0, glm::vec3(blockShade(0, bz)));
    }
    // 东侧 x = +half：a=(z0) -> b=(z1)，法线 +X
    for (int bz = 0; bz < N; ++bz) {
        const float z0 = -half + (float)bz;
        const float z1 = z0 + 1.0f;
        side(half, z0, half, z1, glm::vec3(blockShade(N - 1, bz)));
    }

    return v;
}

} // namespace terrain
