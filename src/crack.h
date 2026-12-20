// crack.h —— 挖掘裂纹叠加层（纯数据，不依赖 GL）
//
// 参考 Minecraft 的挖掘反馈：按住左键时，目标方块表面逐级出现裂纹。
// 贴图用 Minecraft 经典 destroy_stage_0..9（10 张 16x16 PNG，
// 放在 assets/textures/crack/），按进度选其中一张叠在方块上。
//
// 这里只放「与 GL 无关的数据」：立方体顶点、着色器源码、贴图规格。
// 贴图加载在 main.cpp（stb_image），上传在 renderer.h。
#pragma once

#include <cstdint>
#include <vector>

namespace crack {

inline constexpr int kSize = 16;          // 16x16，与方块贴图同分辨率
inline constexpr int kStageCount = 10;    // destroy_stage_0..9
inline constexpr int kFaces = 6;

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

// 纹理数组 10 层，每层是一张 destroy_stage 贴图；
// uStage 是 0..kStageCount 的进度刻度，取 floor 选层。
// 贴图背景像素 alpha 约 1/255（几乎透明），裂纹像素 alpha=255、灰度
// 61/155；直接按 alpha 混合即可。
inline const char* kFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
out vec4 FragColor;

uniform sampler2DArray uCrack;
uniform float uStage;   // 0..10

void main()
{
    int layer = int(clamp(uStage, 0.0, 9.0));
    vec4 t = texture(uCrack, vec3(vUV, float(layer)));
    if (t.a < 0.02) discard;
    FragColor = t;
}
)GLSL";

} // namespace crack
