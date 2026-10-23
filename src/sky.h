// sky.h —— 渐变天空盒
//
// 实现方式：一个包裹相机的大立方体，从内侧渲染（正面剔除翻转），
// 片元着色器按方向做垂直渐变。相比 6 张天空贴图，纯色渐变用几何更简单，
// 也避免引入纹理资源。
//
// 颜色：主色 (113,163,247) 天蓝，向天顶加深、向地平线泛白，
// 地平线色同时用作雾色与清屏色，保证地面与天空无缝衔接。
#pragma once

#include <glm/glm.hpp>

#include <vector>

namespace sky {

// ---------------- 配色 ----------------
// 主色调（用户指定）
inline constexpr glm::vec3 kMainColor(113.0f / 255.0f, 163.0f / 255.0f, 247.0f / 255.0f);

// 天顶：主色压暗、略偏紫，制造纵深
inline const glm::vec3 kZenithColor = kMainColor * glm::vec3(0.55f, 0.62f, 0.92f);

// 地平线：主色提亮、去饱和，接近雾霾白
inline const glm::vec3 kHorizonColor = glm::mix(kMainColor, glm::vec3(0.93f, 0.96f, 1.0f), 0.62f);

// 地面以下（相机往下看时露出的部分）：接近地平线但略暗
inline const glm::vec3 kGroundColor = glm::mix(kHorizonColor, glm::vec3(0.35f, 0.40f, 0.45f), 0.45f);

// ---------------- 几何 ----------------
// 单位立方体，从内侧看。范围 [-1,1]³，渲染时按相机位置平移、按需要缩放。
inline std::vector<float> buildSkyCubeVertices() {
    // 每顶点 3 float（位置），颜色由着色器按方向算
    const float v[] = {
        // -X
        -1, -1, -1,  -1, -1,  1,  -1,  1,  1,
        -1, -1, -1,  -1,  1,  1,  -1,  1, -1,
        // +X
         1, -1,  1,   1, -1, -1,   1,  1, -1,
         1, -1,  1,   1,  1, -1,   1,  1,  1,
        // -Y
        -1, -1,  1,   1, -1,  1,   1, -1, -1,
        -1, -1,  1,   1, -1, -1,  -1, -1, -1,
        // +Y
        -1,  1, -1,   1,  1, -1,   1,  1,  1,
        -1,  1, -1,   1,  1,  1,  -1,  1,  1,
        // -Z
        -1, -1, -1,   1, -1, -1,   1,  1, -1,
        -1, -1, -1,   1,  1, -1,  -1,  1, -1,
        // +Z
        -1, -1,  1,  -1,  1,  1,   1,  1,  1,
        -1, -1,  1,   1,  1,  1,   1, -1,  1,
    };
    return std::vector<float>(v, v + sizeof(v) / sizeof(v[0]));
}

inline constexpr int kSkyVertexCount = 36;

// 顶点着色器：输出世界方向
inline const char* kVertexShader = R"GLSL(
#version 330 core
layout (location = 0) in vec3 aPos;

out vec3 vDir;

uniform mat4 uView;
uniform mat4 uProjection;

void main()
{
    vDir = aPos;                     // 立方体在原点，方向即顶点位置
    mat4 v = mat4(mat3(uView));      // 去掉平移，天空盒始终跟着相机
    vec4 p = uProjection * v * vec4(aPos, 1.0);
    gl_Position = p.xyww;            // z=w 让它永远在远平面
}
)GLSL";

// 片元着色器：按方向的 y 分量做垂直渐变
inline const char* kFragmentShader = R"GLSL(
#version 330 core
in vec3 vDir;
out vec4 FragColor;

uniform vec3 uZenith;
uniform vec3 uHorizon;
uniform vec3 uGround;

void main()
{
    vec3 d = normalize(vDir);
    float y = d.y;

    vec3 col;
    if (y >= 0.0) {
        // 地平线 -> 天顶：用 pow 让渐变集中在地平线附近，天空上部更均匀
        float t = pow(clamp(y, 0.0, 1.0), 0.55);
        col = mix(uHorizon, uZenith, t);
    } else {
        // 地平线 -> 地面下方
        float t = pow(clamp(-y, 0.0, 1.0), 0.6);
        col = mix(uHorizon, uGround, t);
    }
    FragColor = vec4(col, 1.0);
}
)GLSL";

} // namespace sky
