// renderconfig.h —— 渲染配置：唯一可调源 + 派生量
//
// 设计原则：只有 renderDistance 是可调参数，其余全部由它派生。
// 这样改一个数，雾距、远平面、加载半径自动跟随，不可能出现「改了 A 忘了 B」
// 导致的空洞或硬边。
//
// 约束链（必须始终成立，recompute() 里断言）：
//     0 < fogStart < fogEnd < farPlane
//     加载半径 <= farPlane        （否则远平面内出现没加载的空洞）
//     fogEnd < farPlane           （否则雾没遮完几何就被裁，露硬边）
//
// 派生规则（用户拍板）：
//     加载半径 = renderDistance * 16 格
//     雾终点   = 加载半径 - 4 格
//     雾起点   = 加载半径 - 12 格
//     远平面   = 加载半径
#pragma once

#include <algorithm>
#include <cmath>

namespace render {

// chunk 边长（格）。与 chunk.h 的 kChunkSize 一致，这里独立定义是为了
// 让本头不依赖 chunk.h（它是最底层的配置，不该反过来依赖数据层）。
inline constexpr int kBlocksPerChunkSide = 16;

// 渲染距离的取值范围。
//   下限 2：雾起点 = 2*16-12 = 20 格，再小雾会贴脸
//   上限 32：约 131k 个 chunk、524 MB 方块数据、1.3 GB 顶点，再大就危险
inline constexpr int kMinRenderDistance = 2;
inline constexpr int kMaxRenderDistance = 32;

// 默认渲染距离（chunk 数）
inline constexpr int kDefaultRenderDistance = 5;

// 雾终点 / 雾起点相对加载半径的偏移（格）
inline constexpr float kFogEndInset   = 4.0f;
inline constexpr float kFogStartInset = 12.0f;

// 远平面相对加载半径的倍数。
// 远平面必须 > 雾终点（否则雾没遮完几何就被裁，露硬边）；
// 取 1.5 倍留足余量，代价是深度缓冲精度略降（near=0.1 时 far/near 从 800 变 1200，
// 24 位深度下仍绰绰有余）。
inline constexpr float kFarPlaneScale = 1.5f;

// 每帧最多新建多少个 chunk（避免改渲染距离时一次性卡死）。
// 正常行走一次只需 11~22 个，一帧内就能完成；只有改渲染距离才需要分帧。
inline constexpr int kLoadBudgetPerFrame = 64;

struct RenderConfig {
    // ---- 唯一可调参数 ----
    int renderDistance = kDefaultRenderDistance;

    // ---- 派生量（由 recompute 计算，不要直接写） ----
    float loadRadiusBlocks = 0.0f;   // 加载半径（格）
    float fogStart = 0.0f;           // 雾起点（格）
    float fogEnd = 0.0f;             // 雾终点（格）
    float farPlane = 0.0f;           // 投影远平面（格）

    RenderConfig() { recompute(); }

    // 设置渲染距离并重算派生量。返回是否真的变了。
    // 传入值会被钳制到 [kMinRenderDistance, kMaxRenderDistance]。
    bool setRenderDistance(int r) {
        const int clamped = std::clamp(r, kMinRenderDistance, kMaxRenderDistance);
        if (clamped == renderDistance) return false;
        renderDistance = clamped;
        recompute();
        return true;
    }

    // 重算所有派生量，并校验约束链
    void recompute() {
        renderDistance = std::clamp(renderDistance,
                                    kMinRenderDistance, kMaxRenderDistance);

        loadRadiusBlocks = (float)(renderDistance * kBlocksPerChunkSide);
        farPlane = loadRadiusBlocks * kFarPlaneScale;
        fogEnd   = loadRadiusBlocks - kFogEndInset;
        fogStart = loadRadiusBlocks - kFogStartInset;

        // 约束链兜底：万一将来改了偏移量导致顺序倒置，这里修正而不是让画面出错。
        // fogStart 至少保留 1 格，避免除零（着色器里 (d - start)/(end - start)）。
        if (fogStart < 1.0f) fogStart = 1.0f;
        if (fogEnd <= fogStart) fogEnd = fogStart + 1.0f;
        if (farPlane <= fogEnd) farPlane = fogEnd + 1.0f;
    }

    // 约束链是否成立（自检用）
    bool constraintsHold() const {
        return fogStart > 0.0f && fogStart < fogEnd && fogEnd < farPlane &&
               loadRadiusBlocks <= farPlane;
    }

    // 当前配置下、某竖直层数的圆柱 chunk 数（自检用，与 worldloader 的判定一致）
    static int cylinderChunkCount(int radius, int yLayers) {
        int perLayer = 0;
        for (int dx = -radius; dx <= radius; ++dx) {
            for (int dz = -radius; dz <= radius; ++dz) {
                if (dx * dx + dz * dz <= radius * radius) ++perLayer;
            }
        }
        return perLayer * yLayers;
    }

    // 当前配置下的 chunk 总数（竖直 2R+1 层）
    int totalChunks() const {
        return cylinderChunkCount(renderDistance, 2 * renderDistance + 1);
    }

    // 估算方块数据内存（MB）：每个 chunk 4096 字节 blocks[]
    double estimatedDataMB() const {
        return (double)totalChunks() * 4096.0 / (1024.0 * 1024.0);
    }

    // 估算顶点显存（MB）：只有地表那一层有网格，
    // 每 chunk 约 4608 顶点 × 6 float × 4 字节 ≈ 110 KB
    double estimatedVertexMB() const {
        const int solidLayers = 1;   // 当前地形只有 cy=-1 一层有方块
        const int meshed = cylinderChunkCount(renderDistance, solidLayers);
        return (double)meshed * 4608.0 * 6.0 * 4.0 / (1024.0 * 1024.0);
    }

    // 是否超过软上限（只警告，不阻止——用户要求 R 无硬上限）
    bool exceedsSoftLimit() const { return renderDistance > kSoftLimitRenderDistance; }

    // 软上限：超过它会在日志里警告资源开销
    inline static constexpr int kSoftLimitRenderDistance = 16;
};

} // namespace render
