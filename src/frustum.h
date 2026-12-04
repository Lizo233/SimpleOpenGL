// frustum.h —— 视锥剔除（frustum culling）
//
// 为什么需要：
//   R=16 时有 2044 个非空 chunk，原来的 drawChunks() 对每一个都发一次
//   glBindVertexArray + glDrawArrays，一帧 2044 次 draw call。实测帧时 4.7ms，
//   其中 65% 是「背对相机或被地形挡住」的 chunk——它们根本不可见，提交出去
//   只是把 GPU 命令队列塞满，反过来拖慢 CPU。
//
// 为什么独立成文件：
//   这里只有数学（矩阵 → 六个平面 → AABB 判定），不碰 GL、不碰 World。
//   抽出来才能在没有 OpenGL 上下文的情况下自检（见 experiments/frustum_selftest.cpp）。
//   若写在 renderer.h 里，自检就必须先建窗口和 GL 上下文，那是另一回事。
//
// 算法：Gribb–Hartmann 平面提取
//   clip = P * V * worldPos。裁剪空间里点可见的充要条件是
//   -w <= x,y,z <= w。把 w 用矩阵第四行代入，六个不等式直接给出六个平面方程。
//   这样不用算逆矩阵，也不用求视锥的八个角点。
//
// glm 是列主序：mat[col][row]。所以「矩阵的第 r 行」是
//   (m[0][r], m[1][r], m[2][r], m[3][r])。
#pragma once

#include <glm/glm.hpp>

namespace cull {

// 一个平面：dot(n, p) + d >= 0 表示 p 在正面（可见侧）
struct Plane {
    glm::vec3 n{ 0.0f, 0.0f, 0.0f };
    float     d = 0.0f;
};

// 六个平面，顺序固定为 左/右/下/上/近/远
struct Frustum {
    Plane p[6];
};

// 取 viewProj 矩阵的第 r 行（列主序矩阵按行读）
inline glm::vec4 rowOf(const glm::mat4& m, int r) {
    return glm::vec4(m[0][r], m[1][r], m[2][r], m[3][r]);
}

// 从 projection * view 矩阵提取视锥
inline Frustum fromViewProj(const glm::mat4& viewProj) {
    const glm::vec4 r0 = rowOf(viewProj, 0);
    const glm::vec4 r1 = rowOf(viewProj, 1);
    const glm::vec4 r2 = rowOf(viewProj, 2);
    const glm::vec4 r3 = rowOf(viewProj, 3);

    const glm::vec4 src[6] = {
        r3 + r0,   // 左:   x >= -w
        r3 - r0,   // 右:   x <=  w
        r3 + r1,   // 下:   y >= -w
        r3 - r1,   // 上:   y <=  w
        r3 + r2,   // 近:   z >= -w
        r3 - r2,   // 远:   z <=  w
    };

    Frustum f;
    for (int i = 0; i < 6; ++i) {
        // 平面方程 a*x + b*y + c*z + d = 0，法线取 (a,b,c)。
        // 必须归一化：否则不同平面的 d 量纲不同，AABB 判定会把
        // 「距离」和「原始系数」混在一起比较，结果随视野角变化而漂移。
        const glm::vec3 n(src[i].x, src[i].y, src[i].z);
        const float len = glm::length(n);
        if (len > 1e-8f) {
            f.p[i].n = n / len;
            f.p[i].d = src[i].w / len;
        } else {
            // 退化平面（理论上不会出现）：当成不裁剪，宁可多画不能漏画
            f.p[i].n = glm::vec3(0.0f);
            f.p[i].d = 1e30f;
        }
    }
    return f;
}

// AABB 是否与视锥相交（保守判定：返回 true 不代表一定可见，但绝不会漏掉可见的）
//
// 做法：对每个平面，取 AABB 上沿法线方向最远的那个角（positive vertex）。
// 若连这个最远角都在平面背面，说明整个盒子在平面外侧，可以剔除。
// 反之若最远角在正面，盒子可能跨平面，保守起见算可见。
inline bool aabbVisible(const Frustum& f, const glm::vec3& mn, const glm::vec3& mx) {
    for (int i = 0; i < 6; ++i) {
        const Plane& pl = f.p[i];
        // 沿法线最远的角：法线分量为正就取 max，为负就取 min。
        // 注意：变量名不能叫 far —— windows.h 里 far/near 是空宏，
        // 写了会变成「glm::vec3 ;」这种语法错误。
        const glm::vec3 vFar(
            pl.n.x >= 0.0f ? mx.x : mn.x,
            pl.n.y >= 0.0f ? mx.y : mn.y,
            pl.n.z >= 0.0f ? mx.z : mn.z);
        if (glm::dot(pl.n, vFar) + pl.d < 0.0f) {
            return false;   // 最远角都在背面 → 整个盒子在视锥外
        }
    }
    return true;
}

} // namespace cull
