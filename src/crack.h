// crack.h —— 挖掘裂纹叠加层（纯数据，不依赖 GL）
//
// 参考 Minecraft 的挖掘反馈：按住左键时，目标方块表面逐渐出现裂纹，
// 越接近挖掉裂纹越密。做法是给每个像素存一个「出现阶段」，
// 着色器只画阶段 <= 当前进度的像素——进度涨、裂纹就一层层长出来。
//
// 纹理是程序化生成的，不引入新素材：固定种子的随机游走，从方块边缘
// 往中心分叉，阶段随步数递增。确定性由 crack_selftest 验证。
#pragma once

#include <cstdint>
#include <vector>

namespace crack {

inline constexpr int kSize = 16;               // 16x16，与方块贴图同分辨率
inline constexpr int kMaxStage = 200;          // alpha 通道存阶段 1..200，0 = 永不出现
inline constexpr int kFaces = 6;

// 生成裂纹纹理（RGBA，行序自下而上由 OpenGL 的 v 坐标决定，
// 但图案是随机的，方向不影响观感）。RGB 恒为 0（黑色），A = 阶段。
inline std::vector<uint8_t> buildTexture() {
    std::vector<uint8_t> px(kSize * kSize * 4, 0);

    // 固定种子的 LCG：不同平台、不同次运行结果完全一致
    uint32_t seed = 0x13579BDFu;
    auto rnd = [&seed]() {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 8) & 0xFFFFu;
    };

    auto setStage = [&](int x, int y, int stage) {
        if (x < 0 || y < 0 || x >= kSize || y >= kSize) return;
        if (stage < 1) stage = 1;
        if (stage > kMaxStage) stage = kMaxStage;
        uint8_t& a = px[(y * kSize + x) * 4 + 3];
        if (a == 0 || stage < a) a = (uint8_t)stage;
    };

    // 6 条主裂纹：从四条边中点 + 两个角出发向中心游走，每条最多分叉两次。
    // 阶段从 1 起随步数线性增长到 kMaxStage，所以进度 0.1 时只出现
    // 靠近边缘的短裂纹，进度 1 时全部裂纹连成网。
    const int starts[6][2] = {
        { 0, 8 }, { 15, 7 }, { 8, 0 }, { 7, 15 }, { 2, 2 }, { 13, 13 }
    };
    for (int s = 0; s < 6; ++s) {
        int x = starts[s][0];
        int y = starts[s][1];
        // 朝中心方向的粗方向
        int dx = (x < 8) ? 1 : -1;
        int dy = (y < 8) ? 1 : -1;
        const int steps = 20 + (int)(rnd() % 8);
        int branch = 0;
        for (int i = 0; i < steps; ++i) {
            const int stage = 1 + (int)((long long)i * (kMaxStage - 1) / (steps - 1));
            setStage(x, y, stage);
            // 方向扰动：偶尔换轴
            const uint32_t r = rnd() % 100u;
            if (r < 35u) x += dx;
            else if (r < 70u) y += dy;
            else { x += dx; y += dy; }
            // 越界就折回
            if (x < 0) { x = 0; dx = 1; }
            if (x >= kSize) { x = kSize - 1; dx = -1; }
            if (y < 0) { y = 0; dy = 1; }
            if (y >= kSize) { y = kSize - 1; dy = -1; }
            // 分叉
            if (branch < 2 && (rnd() % 6u) == 0) {
                ++branch;
                int bx = x, by = y;
                int bdx = (rnd() & 1u) ? 1 : -1;
                int bdy = (rnd() & 1u) ? 1 : -1;
                const int blen = 5 + (int)(rnd() % 5);
                for (int j = 0; j < blen; ++j) {
                    const int bstage = stage + (int)((long long)j * (kMaxStage - stage) / blen);
                    setStage(bx, by, bstage);
                    if (rnd() & 1u) bx += bdx; else by += bdy;
                }
            }
        }
    }

    // 后期补一些零散碎裂纹（只在进度后半段出现），让满进度时更像龟裂的方块。
    for (int i = 0; i < 60; ++i) {
        const int x = (int)(rnd() % (uint32_t)kSize);
        const int y = (int)(rnd() % (uint32_t)kSize);
        const int stage = (int)(kMaxStage * 0.55f) + (int)(rnd() % (uint32_t)(kMaxStage / 2));
        setStage(x, y, stage);
    }
    return px;
}

// 裂纹叠加立方体的顶点：每顶点 5 个 float（位置 xyz + uv）。
// 范围 [0,1]^3，与方块世界坐标对齐；渲染时平移/微放大到目标方块上。
// 6 面 × 2 三角 × 3 顶点 = 36 顶点。
inline std::vector<float> buildCubeVertices() {
    std::vector<float> v;
    v.reserve(36 * 5);
    auto quad = [&](float ax, float ay, float az,
                    float bx, float by, float bz,
                    float cx, float cy, float cz,
                    float dx, float dy, float dz) {
        // 两个三角形 (a,b,c) (a,c,d)，uv 对应 (0,0)(1,0)(1,1)(0,1)
        const float pts[4][3] = {
            { ax, ay, az }, { bx, by, bz }, { cx, cy, cz }, { dx, dy, dz }
        };
        const float uvs[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
        const int idx[6] = { 0, 1, 2, 0, 2, 3 };
        for (int i = 0; i < 6; ++i) {
            const int k = idx[i];
            v.push_back(pts[k][0]); v.push_back(pts[k][1]); v.push_back(pts[k][2]);
            v.push_back(uvs[k][0]); v.push_back(uvs[k][1]);
        }
    };
    // +Z
    quad(0, 0, 1,  1, 0, 1,  1, 1, 1,  0, 1, 1);
    // -Z
    quad(0, 0, 0,  0, 1, 0,  1, 1, 0,  1, 0, 0);
    // +X
    quad(1, 0, 0,  1, 0, 1,  1, 1, 1,  1, 1, 0);
    // -X
    quad(0, 0, 0,  0, 1, 0,  0, 1, 1,  0, 0, 1);
    // +Y
    quad(0, 1, 0,  1, 1, 0,  1, 1, 1,  0, 1, 1);
    // -Y
    quad(0, 0, 0,  0, 0, 1,  1, 0, 1,  1, 0, 0);
    return v;
}

inline constexpr int kFloatsPerVertex = 5;
inline constexpr int kVertexCount = 36;

inline const char* kVertexShader = R"GLSL(
#version 330 core
layout (location = 0) in vec3 aPos;
layout (location = 1) in vec2 aUV;

out vec2 vUV;

uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uProjection;

void main()
{
    vUV = aUV;
    gl_Position = uProjection * uView * uModel * vec4(aPos, 1.0);
}
)GLSL";

// 阶段比较在片元里做：alpha 通道存的是 1..200 的阶段值（0 = 不出现），
// 采样后是 0..1 的归一化值，乘 255 还原成阶段再比较。
inline const char* kFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
out vec4 FragColor;

uniform sampler2D uCrack;
uniform float uStage;   // 0..200

void main()
{
    vec4 t = texture(uCrack, vUV);
    float stage = t.a * 255.0;
    if (stage <= 0.0 || stage > uStage + 0.5) discard;
    FragColor = vec4(0.02, 0.02, 0.02, 0.78);
}
)GLSL";

} // namespace crack
