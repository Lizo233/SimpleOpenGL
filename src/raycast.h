// raycast.h —— 体素射线拾取（DDA）
//
// 用 Amanatides & Woo 的 DDA 算法：沿射线逐格前进，每步只跨越一个体素边界，
// 因此不会漏格（采样法会漏掉薄墙）。复杂度 O(距离)，与体素数无关。
//
// 纯函数，不依赖 GL，可单独做数值自检。
#pragma once

#include <glm/glm.hpp>

#include <cmath>
#include <limits>

#include "chunk.h"
#include "world.h"

namespace world {

// 射线命中结果
struct RayHit {
    bool  hit = false;
    int   bx = 0, by = 0, bz = 0;    // 命中的方块坐标
    int   nx = 0, ny = 0, nz = 0;    // 命中面的外法线（用于放置方块：放在 方块+法线 处）
    uint8_t block = 0;               // 方块类型
    float distance = 0.0f;           // 从起点到命中点的距离
};

// 按世界坐标读方块；chunk 不存在视为空气
inline uint8_t getBlockAt(const World& w, int wx, int wy, int wz) {
    auto chunk = w.find(chunkOf(wx, wy, wz));
    if (!chunk) return kBlockAir;
    int lx, ly, lz;
    localOf(wx, wy, wz, lx, ly, lz);
    return chunk->get(lx, ly, lz);
}

// 由 yaw / pitch（度）求视线方向，与渲染用的相机方向保持一致
inline glm::vec3 forwardFromAngles(float yawDeg, float pitchDeg) {
    const float cy = std::cos(glm::radians(yawDeg));
    const float sy = std::sin(glm::radians(yawDeg));
    const float cp = std::cos(glm::radians(pitchDeg));
    const float sp = std::sin(glm::radians(pitchDeg));
    return glm::vec3(sy * cp, sp, -cy * cp);
}

// 沿射线找第一个实心方块。
// 起点所在的那一格会被跳过（避免站在方块里时拾取到自己脚下）。
inline RayHit raycastVoxel(const World& world, const glm::vec3& origin,
                           const glm::vec3& dir, float maxDist) {
    RayHit result;

    const float len = glm::length(dir);
    if (len < 1e-6f) return result;      // 退化方向
    const glm::vec3 d = dir / len;

    // 起点所在体素
    int bx = (int)std::floor(origin.x);
    int by = (int)std::floor(origin.y);
    int bz = (int)std::floor(origin.z);

    // 特例：起点本身就在实心方块内部（例如相机/眼点被卡进方块里）。
    // 正常情况 DDA 会跳过起点体素（避免站在方块上拾取脚下），
    // 但若起点体素是实心的，说明我们已经在方块里了 —— 此时应当直接命中它，
    // 否则射线会从方块内部穿出去，什么也打不到，玩家就永远挖不开困住自己的方块。
    {
        const uint8_t here = getBlockAt(world, bx, by, bz);
        if (here != kBlockAir) {
            result.hit = true;
            result.bx = bx; result.by = by; result.bz = bz;
            // 法线未知：取射线方向的反向（指向来处），保证放置时往外放
            result.nx = (d.x > 0.0f) ? -1 : ((d.x < 0.0f) ? 1 : 0);
            result.ny = (d.y > 0.0f) ? -1 : ((d.y < 0.0f) ? 1 : 0);
            result.nz = (d.z > 0.0f) ? -1 : ((d.z < 0.0f) ? 1 : 0);
            // 只保留主分量，避免斜方向给出三个非零法线
            const float ax = std::fabs(d.x), ay = std::fabs(d.y), az = std::fabs(d.z);
            if (ax >= ay && ax >= az)      { result.ny = 0; result.nz = 0; }
            else if (ay >= ax && ay >= az) { result.nx = 0; result.nz = 0; }
            else                           { result.nx = 0; result.ny = 0; }
            result.block = here;
            result.distance = 0.0f;
            return result;
        }
    }

    const int stepX = (d.x > 0.0f) ? 1 : ((d.x < 0.0f) ? -1 : 0);
    const int stepY = (d.y > 0.0f) ? 1 : ((d.y < 0.0f) ? -1 : 0);
    const int stepZ = (d.z > 0.0f) ? 1 : ((d.z < 0.0f) ? -1 : 0);

    const float INF = std::numeric_limits<float>::infinity();

    // 到下一个边界的 t 值
    auto firstBoundary = [](float o, float dd, int b, int step) -> float {
        if (step == 0) return INF;
        const float boundary = (step > 0) ? (float)(b + 1) : (float)b;
        return (boundary - o) / dd;      // dd 与 (boundary-o) 同号，结果为正
    };

    float tMaxX = firstBoundary(origin.x, d.x, bx, stepX);
    float tMaxY = firstBoundary(origin.y, d.y, by, stepY);
    float tMaxZ = firstBoundary(origin.z, d.z, bz, stepZ);

    // 每跨一格的 t 增量
    const float tDeltaX = (stepX != 0) ? std::abs(1.0f / d.x) : INF;
    const float tDeltaY = (stepY != 0) ? std::abs(1.0f / d.y) : INF;
    const float tDeltaZ = (stepZ != 0) ? std::abs(1.0f / d.z) : INF;

    float t = 0.0f;
    // 安全上限：最远 maxDist 最多跨 maxDist*3 格，多留余量防死循环
    const int maxSteps = (int)(maxDist * 3.0f) + 8;

    for (int i = 0; i < maxSteps; ++i) {
        // 沿最小的 tMax 方向前进一步
        int nx = 0, ny = 0, nz = 0;
        if (tMaxX < tMaxY && tMaxX < tMaxZ) {
            bx += stepX; t = tMaxX; tMaxX += tDeltaX;
            nx = -stepX;
        } else if (tMaxY < tMaxZ) {
            by += stepY; t = tMaxY; tMaxY += tDeltaY;
            ny = -stepY;
        } else {
            bz += stepZ; t = tMaxZ; tMaxZ += tDeltaZ;
            nz = -stepZ;
        }

        if (t > maxDist) break;

        const uint8_t b = getBlockAt(world, bx, by, bz);
        if (b != kBlockAir) {
            result.hit = true;
            result.bx = bx; result.by = by; result.bz = bz;
            result.nx = nx; result.ny = ny; result.nz = nz;
            result.block = b;
            result.distance = t;
            return result;
        }
    }

    return result;
}

} // namespace world
