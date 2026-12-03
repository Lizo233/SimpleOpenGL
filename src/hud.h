// hud.h —— 屏幕空间 HUD：面板 + 文字 + 方块图标（不依赖外部 UI 库）
//
// 设计：
//   - 所有图元都是「屏幕空间四边形」，顶点带 位置(2) + 颜色(4) + uv(2) + 层(1)，
//     一个动态 VBO 每帧重建，一次 glDrawArrays 画完。
//   - 文字用 hud_font.h 的 5×7 点阵，每个亮像素展开成一个 quad。
//     一个字符最多 35 个 quad，HUD 文本通常几十字符，量很小。
//   - 坐标原点在左上角，单位是像素，便于按「几行几列」摆放。
//
// 关于纹理（物品栏图标要用）：
//   着色器里 layer < 0 表示「这个图元不采样纹理，直接用顶点色」，
//   layer >= 0 时采样 uAtlas 的第 layer 层并乘以顶点色。
//   这样纯色面板、文字、准星（layer = -1）和方块图标（layer >= 0）
//   共用同一条绘制路径，不必开第二个着色器和第二套 VBO。
//   用 -1 而不是「额外一个 bool 属性」是因为浮点层索引本来就要传，
//   复用它当开关不增加任何顶点数据。
//
// 为什么不做成真 GUI（按钮、滑动条、可拖拽窗口）：
//   这个 HUD 的用途是「看一眼当前状态」，不是交互式编辑器。
//   交互式控件需要命中测试、焦点管理、布局系统，成本远超收益；
//   而 gctl 已经能改所有参数，HUD 只需负责显示。
//   物品栏也遵循这个原则：数字键和滚轮改选中格，HUD 只负责画出来。
#pragma once

#include <glad/glad.h>

#include <cstdio>
#include <string>
#include <vector>

#include "hud_font.h"

namespace hud {

// 顶点格式：pos(2) + rgba(4) + uv(2) + layer(1) = 9 float
inline constexpr int kFloatsPerVertex = 9;

// layer 取这个值表示「不采样纹理」
inline constexpr float kNoTexture = -1.0f;

// ---------------- 颜色 ----------------
struct Color {
    float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
    Color() = default;
    Color(float rr, float gg, float bb, float aa = 1.0f) : r(rr), g(gg), b(bb), a(aa) {}
};

// 常用配色（与天空/雾色系协调，半透明深底 + 浅字，保证在草地和天空上都看得清）
inline const Color kPanelBg    (0.05f, 0.07f, 0.10f, 0.62f);
inline const Color kPanelEdge  (1.00f, 1.00f, 1.00f, 0.16f);
inline const Color kTextMain   (0.95f, 0.97f, 1.00f, 1.00f);
inline const Color kTextDim    (0.68f, 0.74f, 0.84f, 1.00f);
inline const Color kTextGood   (0.55f, 0.92f, 0.60f, 1.00f);
inline const Color kTextWarn   (1.00f, 0.82f, 0.35f, 1.00f);
inline const Color kCrosshair  (1.00f, 1.00f, 1.00f, 0.85f);
inline const Color kSlotBg     (0.10f, 0.12f, 0.16f, 0.72f);
inline const Color kSlotSelect (1.00f, 1.00f, 1.00f, 0.95f);
inline const Color kWhite      (1.00f, 1.00f, 1.00f, 1.00f);
// 序号底板：物品栏格子里有亮色贴图（草/土），数字直接叠上去看不清，
// 垫一块近黑半透明底板把对比度拉起来。
inline const Color kNumPlate   (0.00f, 0.00f, 0.00f, 0.68f);

// ---------------- 顶点构建器 ----------------
class Builder {
public:
    void clear() { v_.clear(); }

    const std::vector<float>& vertices() const { return v_; }
    bool empty() const { return v_.empty(); }

    // 一个不透明/半透明矩形（不采样纹理）
    void rect(float x, float y, float w, float h, const Color& c) {
        texRect(x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, kNoTexture, c);
    }

    // 带纹理的矩形。u0/v0/u1/v1 是纹理坐标，layer 是纹理数组层索引。
    // 顶点顺序固定：左上 -> 右上 -> 右下 -> 左下（拆成两个三角形）。
    void texRect(float x, float y, float w, float h,
                 float u0, float v0, float u1, float v1,
                 float layer, const Color& c) {
        const float x1 = x + w, y1 = y + h;
        auto push = [&](float px, float py, float u, float v) {
            v_.push_back(px); v_.push_back(py);
            v_.push_back(c.r); v_.push_back(c.g); v_.push_back(c.b); v_.push_back(c.a);
            v_.push_back(u); v_.push_back(v);
            v_.push_back(layer);
        };
        push(x,  y,  u0, v0);  push(x1, y,  u1, v0);  push(x1, y1, u1, v1);
        push(x,  y,  u0, v0);  push(x1, y1, u1, v1);  push(x,  y1, u0, v1);
    }

    // 描边（四条细边，避免用线框模式——线宽在不同驱动上不一致）
    void border(float x, float y, float w, float h, float t, const Color& c) {
        rect(x, y, w, t, c);                 // 上
        rect(x, y + h - t, w, t, c);         // 下
        rect(x, y, t, h, c);                 // 左
        rect(x + w - t, y, t, h, c);         // 右
    }

    // 文字。scale 是像素放大倍数（1 = 5×7 原始大小）
    void text(float x, float y, const char* s, int scale, const Color& c) {
        float cx = x;
        for (const char* p = s; *p; ++p) {
            const uint8_t* rows = glyphRows(*p);
            for (int ry = 0; ry < kGlyphH; ++ry) {
                const uint8_t bits = rows[ry];
                for (int rx = 0; rx < kGlyphW; ++rx) {
                    // bit4 是最左像素
                    if (bits & (1u << (kGlyphW - 1 - rx))) {
                        rect(cx + rx * scale, y + ry * scale,
                             (float)scale, (float)scale, c);
                    }
                }
            }
            cx += (kGlyphW + 1) * scale;   // 字间 1 像素
        }
    }

    // 带阴影的文字：在草地上纯白字容易糊，加一层深色偏移提高可读性
    void textShadow(float x, float y, const char* s, int scale, const Color& c) {
        text(x + scale, y + scale, s, scale, Color(0.0f, 0.0f, 0.0f, 0.55f));
        text(x, y, s, scale, c);
    }

private:
    std::vector<float> v_;
};

// ---------------- GPU 侧 ----------------
// 只在渲染线程使用。一个 VAO + 一个动态 VBO，每帧上传一次。
class Renderer {
public:
    bool init() {
        vs_ = compile(GL_VERTEX_SHADER, kVs);
        if (!vs_) return false;
        fs_ = compile(GL_FRAGMENT_SHADER, kFs);
        if (!fs_) return false;

        program_ = glCreateProgram();
        glAttachShader(program_, vs_);
        glAttachShader(program_, fs_);
        glLinkProgram(program_);
        GLint ok = GL_FALSE;
        glGetProgramiv(program_, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[1024] = {};
            glGetProgramInfoLog(program_, sizeof(log) - 1, nullptr, log);
            std::fprintf(stderr, "[hud] 着色器链接失败: %s\n", log);
            return false;
        }
        glDeleteShader(vs_); vs_ = 0;
        glDeleteShader(fs_); fs_ = 0;

        uViewport_ = glGetUniformLocation(program_, "uViewport");
        uAtlas_    = glGetUniformLocation(program_, "uAtlas");
        uHasAtlas_ = glGetUniformLocation(program_, "uHasAtlas");

        glGenVertexArrays(1, &vao_);
        glGenBuffers(1, &vbo_);
        glBindVertexArray(vao_);
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        const GLsizei stride = kFloatsPerVertex * sizeof(float);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, stride, (void*)0);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, stride,
                              (void*)(2 * sizeof(float)));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride,
                              (void*)(6 * sizeof(float)));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, stride,
                              (void*)(8 * sizeof(float)));
        glEnableVertexAttribArray(3);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindVertexArray(0);
        return true;
    }

    // 画一帧 HUD。fbw/fbh 是当前 framebuffer 尺寸（像素）。
    // atlasTex 是 GL_TEXTURE_2D_ARRAY；传 0 表示没有纹理可用，
    // 此时所有带 layer 的图元退化成纯色（不会采样到无效纹理）。
    void draw(const Builder& b, int fbw, int fbh, GLuint atlasTex = 0) {
        if (!program_ || b.empty() || fbw <= 0 || fbh <= 0) return;

        glUseProgram(program_);
        glUniform2f(uViewport_, (float)fbw, (float)fbh);
        glUniform1i(uHasAtlas_, atlasTex != 0 ? 1 : 0);
        if (atlasTex != 0) {
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D_ARRAY, atlasTex);
            glUniform1i(uAtlas_, 0);
        }

        // HUD 是 2D 覆盖层：关深度测试（不被地形挡）、关剔除（quad 只有一面）、
        // 开混合（半透明面板）。画完全部恢复，不能污染后续绘制。
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

        glBindVertexArray(vao_);
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        glBufferData(GL_ARRAY_BUFFER,
                     (GLsizeiptr)(b.vertices().size() * sizeof(float)),
                     b.vertices().data(), GL_DYNAMIC_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(b.vertices().size() / kFloatsPerVertex));
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindVertexArray(0);

        if (atlasTex != 0) {
            glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        }

        glDisable(GL_BLEND);
        glEnable(GL_CULL_FACE);
        glEnable(GL_DEPTH_TEST);
    }

    void destroy() {
        if (vbo_) { glDeleteBuffers(1, &vbo_); vbo_ = 0; }
        if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
        if (program_) { glDeleteProgram(program_); program_ = 0; }
    }

private:
    static GLuint compile(GLenum type, const char* src) {
        GLuint s = glCreateShader(type);
        glShaderSource(s, 1, &src, nullptr);
        glCompileShader(s);
        GLint ok = GL_FALSE;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[1024] = {};
            glGetShaderInfoLog(s, sizeof(log) - 1, nullptr, log);
            std::fprintf(stderr, "[hud] 着色器编译失败: %s\n", log);
            glDeleteShader(s);
            return 0;
        }
        return s;
    }

    // 顶点直接是像素坐标，着色器负责转成 NDC 并翻转 Y（屏幕原点在左上）
    static constexpr const char* kVs = R"GLSL(
#version 330 core
layout (location = 0) in vec2 aPos;     // 像素坐标，原点左上
layout (location = 1) in vec4 aColor;
layout (location = 2) in vec2 aUV;
layout (location = 3) in float aLayer;  // <0 表示不采样纹理

out vec4 vColor;
out vec2 vUV;
out float vLayer;

uniform vec2 uViewport;
void main()
{
    vec2 ndc = vec2(aPos.x / uViewport.x * 2.0 - 1.0,
                    1.0 - aPos.y / uViewport.y * 2.0);   // Y 翻转
    gl_Position = vec4(ndc, 0.0, 1.0);
    vColor = aColor;
    vUV = aUV;
    vLayer = aLayer;
}
)GLSL";

    static constexpr const char* kFs = R"GLSL(
#version 330 core
in vec4 vColor;
in vec2 vUV;
in float vLayer;

out vec4 FragColor;

uniform sampler2DArray uAtlas;
uniform int uHasAtlas;

void main()
{
    // layer < 0 或没有纹理时，直接用顶点色（面板/文字/准星走这条路）
    if (vLayer < 0.0 || uHasAtlas == 0) {
        FragColor = vColor;
    } else {
        // 贴图是 16×16 像素画，用最近邻采样避免放大后糊掉
        FragColor = texture(uAtlas, vec3(vUV, vLayer)) * vColor;
    }
}
)GLSL";

    GLuint program_ = 0;
    GLuint vs_ = 0;
    GLuint fs_ = 0;
    GLuint vao_ = 0;
    GLuint vbo_ = 0;
    GLint  uViewport_ = -1;
    GLint  uAtlas_ = -1;
    GLint  uHasAtlas_ = -1;
};

} // namespace hud
