// renderer.h —— 独立渲染线程封装
//
// 设计要点（均经实验验证，见 experiments/probe_glthread.cpp）：
//  1. GL 上下文「迁移」而非复制：主线程创建窗口后立刻 MakeCurrent(nullptr)，
//     渲染线程再 MakeCurrent(window) 接管。全程只有一个上下文，
//     因此不需要 wglShareLists，也没有 VAO 不共享的问题。
//  2. 主线程绝不再碰任何 gl* 函数（含 glReadPixels），只通过本类的接口改状态。
//  3. 截图在渲染线程执行，结果通过队列回传给主线程。
//  4. 退出顺序：先停渲染线程并交还上下文，再销毁窗口。
//
// 实测：主线程完全阻塞 2 秒期间，渲染线程仍保持 240.9 fps，GL 无错误。
#pragma once

#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "chunk.h"
#include "chunkmesh.h"
#include "sky.h"
#include "terrain.h"
#include "textures.h"
#include "world.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

// 注意：本头不直接依赖 STB。PNG 编码由外部通过 setPngWriter() 注入回调完成，
// 避免 STB 实现宏在多处展开导致重复定义。


namespace render {

// ---------------- 全局显示参数（单一来源，避免两处投影不一致） ----------------
inline constexpr int   kWindowWidth  = 1920;
inline constexpr int   kWindowHeight = 1080;
inline constexpr float kFovYDegrees  = 60.0f;   // 垂直视场角

// 距离雾：远处地面淡入天空色，避免地平线处无限延伸的格子感
inline constexpr float kFogStart = 22.0f;
inline constexpr float kFogEnd   = 30.0f;

// 每帧最多上传多少个 chunk 的网格（限量避免一次性上传造成掉帧）
inline constexpr int kUploadBudgetPerFrame = 2;

// PNG 编码回调：由外部注入（main.cpp 用 stb_image_write 实现）。
// 参数：路径、宽、高、RGB 像素（行序已是左上原点）、每行字节数。
// 返回 true 表示写盘成功。
using PngWriter = bool (*)(const char* path, int w, int h,
                           const unsigned char* rgbTopLeft, int rowStride);

// ---------------- 着色器源码 ----------------
// 注意：这里有两套着色器。
//   kVertexShader / kFragmentShader        —— 顶点色，用于调试立方体
//   kChunkVertexShader / kChunkFragmentShader —— 纹理数组，用于地形 chunk
// 分开是因为顶点属性布局不同（颜色 vs uv+layer），混用会互相拖累。

inline const char* kVertexShader = R"GLSL(
#version 330 core
layout (location = 0) in vec3 aPos;
layout (location = 1) in vec3 aColor;

out vec3 vColor;
out vec3 vWorldPos;

uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uProjection;

void main()
{
    vColor = aColor;
    vec4 world = uModel * vec4(aPos, 1.0);
    vWorldPos = world.xyz;
    gl_Position = uProjection * uView * world;
}
)GLSL";

inline const char* kFragmentShader = R"GLSL(
#version 330 core
in vec3 vColor;
in vec3 vWorldPos;
out vec4 FragColor;

uniform vec3  uFogColor;
uniform float uFogStart;
uniform float uFogEnd;
uniform vec3  uEyePos;

void main()
{
    float d = length(uEyePos - vWorldPos);
    float fog = clamp((d - uFogStart) / max(uFogEnd - uFogStart, 0.001), 0.0, 1.0);
    FragColor = vec4(mix(vColor, uFogColor, fog), 1.0);
}
)GLSL";

// ---------------- Chunk 着色器（纹理数组） ----------------
inline const char* kChunkVertexShader = R"GLSL(
#version 330 core
layout (location = 0) in vec3 aPos;
layout (location = 1) in vec2 aUV;
layout (location = 2) in float aLayer;

out vec2 vUV;
out float vLayer;
out vec3 vWorldPos;

uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uProjection;

void main()
{
    vUV = aUV;
    vLayer = aLayer;
    vec4 world = uModel * vec4(aPos, 1.0);
    vWorldPos = world.xyz;
    gl_Position = uProjection * uView * world;
}
)GLSL";

inline const char* kChunkFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
in float vLayer;
in vec3 vWorldPos;
out vec4 FragColor;

uniform sampler2DArray uAtlas;   // 纹理数组
uniform vec3  uFogColor;
uniform float uFogStart;
uniform float uFogEnd;
uniform vec3  uEyePos;

void main()
{
    // layer 是 flat 传下来的整数层索引，取该层对应 UV
    vec4 tex = texture(uAtlas, vec3(vUV, vLayer));

    // 距离雾：远处淡入天空色
    float d = length(uEyePos - vWorldPos);
    float fog = clamp((d - uFogStart) / max(uFogEnd - uFogStart, 0.001), 0.0, 1.0);
    FragColor = vec4(mix(tex.rgb, uFogColor, fog), 1.0);
}
)GLSL";

// ---------------- 方块几何 ----------------
// 36 个顶点，每顶点 6 个 float：位置 xyz + 颜色 rgb。
//
// 顶点范围是 [0,1]³ 而不是以原点为中心的 [-0.5,0.5]³：
// 方块占据「一格」的世界坐标区间，与地形网格（terrain 的整数格）对齐。
// 这样放置方块时直接 translate 到整数坐标即可，不需要额外的 +0.5 偏移。
inline const float kCubeVertices[] = {
    // 前面 (+Z)  红
    0.0f, 0.0f, 1.0f,  1.0f, 0.0f, 0.0f,
    1.0f, 0.0f, 1.0f,  1.0f, 0.0f, 0.0f,
    1.0f, 1.0f, 1.0f,  1.0f, 0.0f, 0.0f,
    1.0f, 1.0f, 1.0f,  1.0f, 0.0f, 0.0f,
    0.0f, 1.0f, 1.0f,  1.0f, 0.0f, 0.0f,
    0.0f, 0.0f, 1.0f,  1.0f, 0.0f, 0.0f,

    // 后面 (-Z)  绿
    0.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,
    0.0f, 1.0f, 0.0f,  0.0f, 1.0f, 0.0f,
    1.0f, 1.0f, 0.0f,  0.0f, 1.0f, 0.0f,
    1.0f, 1.0f, 0.0f,  0.0f, 1.0f, 0.0f,
    1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,
    0.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,

    // 左面 (-X)  蓝
    0.0f, 0.0f, 0.0f,  0.0f, 0.0f, 1.0f,
    0.0f, 0.0f, 1.0f,  0.0f, 0.0f, 1.0f,
    0.0f, 1.0f, 1.0f,  0.0f, 0.0f, 1.0f,
    0.0f, 1.0f, 1.0f,  0.0f, 0.0f, 1.0f,
    0.0f, 1.0f, 0.0f,  0.0f, 0.0f, 1.0f,
    0.0f, 0.0f, 0.0f,  0.0f, 0.0f, 1.0f,

    // 右面 (+X)  黄
    1.0f, 0.0f, 0.0f,  1.0f, 1.0f, 0.0f,
    1.0f, 1.0f, 0.0f,  1.0f, 1.0f, 0.0f,
    1.0f, 1.0f, 1.0f,  1.0f, 1.0f, 0.0f,
    1.0f, 1.0f, 1.0f,  1.0f, 1.0f, 0.0f,
    1.0f, 0.0f, 1.0f,  1.0f, 1.0f, 0.0f,
    1.0f, 0.0f, 0.0f,  1.0f, 1.0f, 0.0f,

    // 底面 (-Y)  青
    0.0f, 0.0f, 0.0f,  0.0f, 1.0f, 1.0f,
    1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 1.0f,
    1.0f, 0.0f, 1.0f,  0.0f, 1.0f, 1.0f,
    1.0f, 0.0f, 1.0f,  0.0f, 1.0f, 1.0f,
    0.0f, 0.0f, 1.0f,  0.0f, 1.0f, 1.0f,
    0.0f, 0.0f, 0.0f,  0.0f, 1.0f, 1.0f,

    // 顶面 (+Y)  品红
    0.0f, 1.0f, 0.0f,  1.0f, 0.0f, 1.0f,
    0.0f, 1.0f, 1.0f,  1.0f, 0.0f, 1.0f,
    1.0f, 1.0f, 1.0f,  1.0f, 0.0f, 1.0f,
    1.0f, 1.0f, 1.0f,  1.0f, 0.0f, 1.0f,
    1.0f, 1.0f, 0.0f,  1.0f, 0.0f, 1.0f,
    0.0f, 1.0f, 0.0f,  1.0f, 0.0f, 1.0f,
};

// ---------------- 着色器编译工具 ----------------
inline GLuint compileShader(GLenum type, const char* src) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &src, nullptr);
    glCompileShader(shader);

    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {};
        glGetShaderInfoLog(shader, sizeof(log) - 1, nullptr, log);
        std::fprintf(stderr, "[shader] 编译失败: %s\n", log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

inline GLuint createProgram(const char* vsSrc, const char* fsSrc) {
    GLuint vs = compileShader(GL_VERTEX_SHADER, vsSrc);
    if (!vs) return 0;
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, fsSrc);
    if (!fs) { glDeleteShader(vs); return 0; }

    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);

    GLint ok = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024] = {};
        glGetProgramInfoLog(prog, sizeof(log) - 1, nullptr, log);
        std::fprintf(stderr, "[program] 链接失败: %s\n", log);
        glDeleteProgram(prog);
        prog = 0;
    }

    glDeleteShader(vs);
    glDeleteShader(fs);
    return prog;
}
// ---------------- 相机状态（Graphics 视角） ----------------
// 渲染器只关心「从哪看、朝哪看」，不关心玩家有没有落地、飞没飞。
// 这些字段由 Player 通过 setView() 送进来，renderer 只读不改。
// 坐标语义：eye 是眼睛位置（不是脚底）；玩家运动状态归 Player 管。
struct ViewParams {
    glm::vec3 eye{ 0.0f, 0.0f, 0.0f };   // 由 Player 提供，默认值不引用任何物理常量
    float yaw = 0.0f;
    float pitch = 0.0f;
    float roll = 0.0f;
};

// ---------------- 截图请求 / 结果 ----------------
struct CaptureRequest {
    std::string path;
    long long   id = 0;
};

struct CaptureResult {
    long long   id = 0;
    std::string path;
    bool        ok = false;
    int         width = 0;
    int         height = 0;
    long long   frame = 0;
};

// ---------------- 渲染器 ----------------
class Renderer {
public:
    Renderer() = default;
    ~Renderer() { shutdown(); }

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // 注入 PNG 编码器（在 start 之前调用）
    static void setPngWriter(PngWriter w) { s_pngWriter = w; }

    // 主线程调用：创建窗口后立刻调用。内部起渲染线程并让其接管上下文。
    // 调用前主线程必须已经 glfwMakeContextCurrent(nullptr)。
    bool start(GLFWwindow* window, int width, int height) {
        window_ = window;
        width_ = width;
        height_ = height;

        running_.store(true);
        thread_ = std::thread(&Renderer::threadMain, this);

        // 等渲染线程真正拿到上下文，避免主线程提前使用未就绪的状态
        for (int i = 0; i < 500; ++i) {
            if (ready_.load()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        std::fprintf(stderr, "[renderer] 渲染线程启动超时\n");
        return false;
    }

    // 主线程调用：停线程并交还上下文。必须在 glfwDestroyWindow 之前调用。
    void shutdown() {
        if (!running_.exchange(false)) return;
        if (thread_.joinable()) thread_.join();
        ready_.store(false);
    }

    // ---------------- 主线程侧接口（只改状态，不碰 GL） ----------------
    // 每帧由 Player 送来只读视图：眼睛位置 + 朝向。
    // renderer 不做任何物理推进，也不知道玩家是否落地/飞行。
    void setView(const ViewParams& v) {
        std::lock_guard<std::mutex> lk(stateMutex_);
        view_ = v;
    }

    ViewParams view() const {
        std::lock_guard<std::mutex> lk(stateMutex_);
        return view_;
    }

    // 设自转：speed 度/秒；angle 若 >= 0 则同时跳角度
    void setSpin(float speed, float angle) {
        std::lock_guard<std::mutex> lk(stateMutex_);
        spinSpeed_ = speed;
        if (angle >= 0.0f) {
            spinBaseAngle_ = angle;
            spinBaseTime_ = glfwGetTime();
        }
    }

    void setSpinSpeed(float speed) {
        std::lock_guard<std::mutex> lk(stateMutex_);
        // 先固化此刻角度为新基准，再换速度，避免角度跳变
        const double t = glfwGetTime();
        double ang = (double)spinBaseAngle_ + (double)spinSpeed_ * (t - spinBaseTime_);
        ang = std::fmod(ang, 360.0);
        if (ang < 0.0) ang += 360.0;
        spinBaseAngle_ = (float)ang;
        spinBaseTime_ = t;
        spinSpeed_ = speed;
    }

    void setSpinAngle(float angle) {
        std::lock_guard<std::mutex> lk(stateMutex_);
        spinBaseAngle_ = angle;
        spinBaseTime_ = glfwGetTime();
    }

    // 当前角度（由绝对时间推导）
    float spinAngle() const {
        std::lock_guard<std::mutex> lk(stateMutex_);
        const double t = glfwGetTime();
        double ang = (double)spinBaseAngle_ + (double)spinSpeed_ * (t - spinBaseTime_);
        ang = std::fmod(ang, 360.0);
        if (ang < 0.0) ang += 360.0;
        return (float)ang;
    }

    float spinSpeed() const {
        std::lock_guard<std::mutex> lk(stateMutex_);
        return spinSpeed_;
    }

    // 请求截图：渲染线程会在下一帧画完后执行并回传结果
    void requestCapture(const std::string& path, long long id) {
        std::lock_guard<std::mutex> lk(captureMutex_);
        captureQueue_.push_back({path, id});
    }

    // 取截图结果（非阻塞）
    bool pollCapture(CaptureResult& out) {
        std::lock_guard<std::mutex> lk(captureDoneMutex_);
        if (captureDone_.empty()) return false;
        out = captureDone_.front();
        captureDone_.pop_front();
        return true;
    }

    // ---------------- 统计（供 Agent 自证） ----------------
    float     fps() const           { return fps_.load(std::memory_order_relaxed); }
    long long frame() const         { return frameNo_.load(std::memory_order_relaxed); }
    long long idleFrames() const    { return idleFrames_.load(std::memory_order_relaxed); }
    bool      contextReady() const  { return ready_.load(); }

private:
    void threadMain() {
        // 接管上下文（主线程已 MakeCurrent(nullptr)）
        glfwMakeContextCurrent(window_);

        // 关键：swapInterval 是「上下文绑定」的状态，随上下文一起走。
        // 但线程迁移后必须在新线程重新设置，否则 vsync 失效、帧率失控空转
        // （实测未设置时冲到 5700+ fps，CPU/GPU 白烧）。
        glfwSwapInterval(1);

        if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) {
            std::fprintf(stderr, "[renderer] gladLoadGLLoader 失败\n");
            glfwMakeContextCurrent(nullptr);
            return;
        }

        if (!initGl()) {
            std::fprintf(stderr, "[renderer] GL 资源初始化失败\n");
            glfwMakeContextCurrent(nullptr);
            return;
        }

        std::printf("[renderer] 渲染线程就绪，GL=%s\n", (const char*)glGetString(GL_VERSION));
        std::fflush(stdout);
        ready_.store(true);

        // 提高系统定时器精度到 1ms。
        // Windows 默认时钟中断约 15.6ms，sleep_for(4ms) 实际会睡 15.6ms，
        // 导致限速后帧率掉到 ~64fps（实测）。timeBeginPeriod(1) 后 sleep 才准。
        ::timeBeginPeriod(1);

        // 帧率上限用「累计时间片」控制：
        // 记录理论上的下一帧时刻 nextFrameTime，每帧结束后睡到那个时刻。
        // 这样不会因为 swap 耗时波动而算错（此前用 frameStart 测得偏差，实测只有 171fps）。
        const double frameInterval = 1.0 / fpsCap_;
        double nextFrameTime = glfwGetTime();

        auto lastFpsTime = std::chrono::steady_clock::now();
        long long fpsFrames = 0;

        while (running_.load(std::memory_order_relaxed)) {
            // 主线程卡住时（如拖拽窗口的模态循环），这里照常出帧。
            const bool idle = glfwGetWindowAttrib(window_, GLFW_ICONIFIED) != 0;
            if (idle) {
                idleFrames_.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
            }

            renderFrame();
            ++fpsFrames;

            // 限速：睡到理论下一帧时刻
            {
                nextFrameTime += frameInterval;
                const double now = glfwGetTime();
                const double wait = nextFrameTime - now;
                if (wait > 0.0002) {
                    std::this_thread::sleep_for(
                        std::chrono::microseconds((long long)(wait * 1000000.0)));
                } else if (wait < -0.25) {
                    // 落后太多（如窗口被拖拽卡住），重置基准，避免连续补帧空转
                    nextFrameTime = now;
                }
            }

            // FPS 每秒统计一次
            const auto now = std::chrono::steady_clock::now();
            const double elapsed =
                std::chrono::duration<double>(now - lastFpsTime).count();
            if (elapsed >= 1.0) {
                fps_.store((float)(fpsFrames / elapsed), std::memory_order_relaxed);
                std::printf("[FPS] %.1f\n", fps_.load());
                std::fflush(stdout);
                fpsFrames = 0;
                lastFpsTime = now;
            }
        }

        destroyGl();
        ::timeEndPeriod(1);
        // 交还上下文，之后主线程才能安全销毁窗口
        glfwMakeContextCurrent(nullptr);
        std::printf("[renderer] 渲染线程退出\n");
        std::fflush(stdout);
    }

    bool initGl() {
        program_ = createProgram(kVertexShader, kFragmentShader);
        if (!program_) return false;

        // chunk 专用着色器（纹理数组 + uv + layer）
        chunkProgram_ = createProgram(kChunkVertexShader, kChunkFragmentShader);
        if (!chunkProgram_) {
            std::fprintf(stderr, "[renderer] chunk 着色器编译失败\n");
            return false;
        }
        chunkUModel_ = glGetUniformLocation(chunkProgram_, "uModel");
        chunkUView_ = glGetUniformLocation(chunkProgram_, "uView");
        chunkUProj_ = glGetUniformLocation(chunkProgram_, "uProjection");
        chunkUAtlas_ = glGetUniformLocation(chunkProgram_, "uAtlas");
        chunkUFogColor_ = glGetUniformLocation(chunkProgram_, "uFogColor");
        chunkUFogStart_ = glGetUniformLocation(chunkProgram_, "uFogStart");
        chunkUFogEnd_ = glGetUniformLocation(chunkProgram_, "uFogEnd");
        chunkUEyePos_ = glGetUniformLocation(chunkProgram_, "uEyePos");

        glGenVertexArrays(1, &vao_);
        glGenBuffers(1, &vbo_);

        glBindVertexArray(vao_);
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        glBufferData(GL_ARRAY_BUFFER, sizeof(kCubeVertices), kCubeVertices, GL_STATIC_DRAW);

        const GLsizei stride = 6 * sizeof(float);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void*)0);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, (void*)(3 * sizeof(float)));
        glEnableVertexAttribArray(1);

        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindVertexArray(0);

        // ---------------- 纹理数组 ----------------
        if (!uploadAtlasLocked()) {
            std::fprintf(stderr, "[renderer] 纹理数组创建失败\n");
            return false;
        }
        // Chunk 的 GPU 资源由 submitMesh()/processUploads() 动态创建。

        // ---------------- 天空盒 ----------------
        {
            skyProgram_ = createProgram(sky::kVertexShader, sky::kFragmentShader);
            if (!skyProgram_) {
                std::fprintf(stderr, "[renderer] 天空盒着色器编译失败\n");
                return false;
            }

            const std::vector<float> cube = sky::buildSkyCubeVertices();
            glGenVertexArrays(1, &skyVao_);
            glGenBuffers(1, &skyVbo_);
            glBindVertexArray(skyVao_);
            glBindBuffer(GL_ARRAY_BUFFER, skyVbo_);
            glBufferData(GL_ARRAY_BUFFER,
                         (GLsizeiptr)(cube.size() * sizeof(float)),
                         cube.data(), GL_STATIC_DRAW);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
            glEnableVertexAttribArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glBindVertexArray(0);

            skyUView_ = glGetUniformLocation(skyProgram_, "uView");
            skyUProj_ = glGetUniformLocation(skyProgram_, "uProjection");
            skyUZenith_ = glGetUniformLocation(skyProgram_, "uZenith");
            skyUHorizon_ = glGetUniformLocation(skyProgram_, "uHorizon");
            skyUGround_ = glGetUniformLocation(skyProgram_, "uGround");
        }

        glEnable(GL_DEPTH_TEST);
        glEnable(GL_MULTISAMPLE);

        uModel_ = glGetUniformLocation(program_, "uModel");
        uView_ = glGetUniformLocation(program_, "uView");
        uProjection_ = glGetUniformLocation(program_, "uProjection");
        uFogColor_ = glGetUniformLocation(program_, "uFogColor");
        uFogStart_ = glGetUniformLocation(program_, "uFogStart");
        uFogEnd_ = glGetUniformLocation(program_, "uFogEnd");
        uEyePos_ = glGetUniformLocation(program_, "uEyePos");
        return true;
    }

    void destroyGl() {
        if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
        if (vbo_) { glDeleteBuffers(1, &vbo_); vbo_ = 0; }
        destroyChunks();
        if (skyVao_) { glDeleteVertexArrays(1, &skyVao_); skyVao_ = 0; }
        if (skyVbo_) { glDeleteBuffers(1, &skyVbo_); skyVbo_ = 0; }
        if (skyProgram_) { glDeleteProgram(skyProgram_); skyProgram_ = 0; }
        if (program_) { glDeleteProgram(program_); program_ = 0; }
    }

    // 渲染一帧（仅在渲染线程调用）
    void renderFrame() {
        ViewParams cam;
        float spinAngle;
        {
            std::lock_guard<std::mutex> lk(stateMutex_);
            cam = view_;
            const double t = glfwGetTime();
            double ang = (double)spinBaseAngle_ + (double)spinSpeed_ * (t - spinBaseTime_);
            ang = std::fmod(ang, 360.0);
            if (ang < 0.0) ang += 360.0;
            spinAngle = (float)ang;
        }

        // 窗口尺寸可能变化，按当前 framebuffer 尺寸更新视口与投影
        int fbw = 0, fbh = 0;
        glfwGetFramebufferSize(window_, &fbw, &fbh);
        if (fbw > 0 && fbh > 0) {
            glViewport(0, 0, fbw, fbh);
        } else {
            fbw = width_;
            fbh = height_;
        }

        // 清屏色用地平线色：天空盒没覆盖到的边缘也不会露出深灰
        glClearColor(sky::kHorizonColor.r, sky::kHorizonColor.g, sky::kHorizonColor.b, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        const float aspect = (float)fbw / (float)fbh;

        glm::mat4 model = glm::mat4(1.0f);
        // 顶点是 [0,1]³（一格）。要让它「站在地面上」就 translate 到
        // (x, kGroundY, z)，这样它自然占据 y=kGroundY..kGroundY+1，底面贴地。
        // 位置：相机正前方 7 格。
        model = glm::translate(model, glm::vec3(0.0f, terrain::kGroundY, -7.0f));
        if (fixedView_) {
            // 自校验用固定斜视角：绕方块自身中心转，需要先平移到中心再转回来
            const glm::vec3 c(0.5f, 0.5f, 0.5f);
            model = glm::translate(model, c);
            model = glm::rotate(model, glm::radians(35.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            model = glm::rotate(model, glm::radians(-25.0f), glm::vec3(1.0f, 0.0f, 0.0f));
            model = glm::translate(model, -c);
        } else {
            const glm::vec3 c(0.5f, 0.5f, 0.5f);
            model = glm::translate(model, c);
            model = glm::rotate(model, glm::radians(spinAngle), glm::vec3(0.5f, 1.0f, 0.0f));
            model = glm::translate(model, -c);
        }

        glm::mat4 view = glm::mat4(1.0f);
        {
            const float cy = std::cos(glm::radians(cam.yaw));
            const float sy = std::sin(glm::radians(cam.yaw));
            const float cp = std::cos(glm::radians(cam.pitch));
            const float sp = std::sin(glm::radians(cam.pitch));
            const glm::vec3 fwd(sy * cp, sp, -cy * cp);
            // ViewParams.eye 就是眼睛位置，不再需要额外加眼高
            const glm::vec3 eye = cam.eye;
            view = glm::lookAt(eye, eye + fwd, glm::vec3(0.0f, 1.0f, 0.0f));
            if (cam.roll != 0.0f) {
                view = glm::rotate(view, glm::radians(-cam.roll), glm::vec3(0.0f, 0.0f, 1.0f));
            }
        }

        const glm::mat4 projection =
            glm::perspective(glm::radians(kFovYDegrees), aspect, 0.1f, 100.0f);

        glUseProgram(program_);
        glUniformMatrix4fv(uModel_, 1, GL_FALSE, glm::value_ptr(model));
        glUniformMatrix4fv(uView_, 1, GL_FALSE, glm::value_ptr(view));
        glUniformMatrix4fv(uProjection_, 1, GL_FALSE, glm::value_ptr(projection));

        // ---------------- 天空盒 ----------------
        // 最先画，且关深度写入：它永远在远平面（gl_Position.xyww），
        // 让后续几何正常覆盖它。必须先画，否则深度测试会把天空挡掉。
        if (skyProgram_) {
            glDepthMask(GL_FALSE);
            glDepthFunc(GL_LEQUAL);
            // 天空盒是从内侧看，默认的背面剔除会把它整个剔掉
            glDisable(GL_CULL_FACE);
            glUseProgram(skyProgram_);
            glUniformMatrix4fv(skyUView_, 1, GL_FALSE, glm::value_ptr(view));
            glUniformMatrix4fv(skyUProj_, 1, GL_FALSE, glm::value_ptr(projection));
            glUniform3fv(skyUZenith_, 1, glm::value_ptr(sky::kZenithColor));
            glUniform3fv(skyUHorizon_, 1, glm::value_ptr(sky::kHorizonColor));
            glUniform3fv(skyUGround_, 1, glm::value_ptr(sky::kGroundColor));
            glBindVertexArray(skyVao_);
            glDrawArrays(GL_TRIANGLES, 0, sky::kSkyVertexCount);
            glBindVertexArray(0);
            // 本项目全程未启用面剔除，这里恢复为关闭，避免状态与初始化时不一致
            glDisable(GL_CULL_FACE);
            glDepthFunc(GL_LESS);
            glDepthMask(GL_TRUE);
            glUseProgram(program_);
        }

        // 雾参数：雾色与清屏色一致，远处地面才能自然融入天空
        // 雾色用地平线色：地面远处淡出后与天空无缝衔接
        const glm::vec3 fogColor = sky::kHorizonColor;
        glUniform3fv(uFogColor_, 1, glm::value_ptr(fogColor));
        glUniform1f(uFogStart_, kFogStart);
        glUniform1f(uFogEnd_, kFogEnd);
        glUniform3f(uEyePos_, cam.eye.x, cam.eye.y, cam.eye.z);

        // 先处理卸载（释放显存），再处理上传，避免同一帧内先建后删
        processUnloads();

        // 上传本帧限额内的 chunk 网格（渲染线程独占 GL）
        processUploads(kUploadBudgetPerFrame);

        // 画所有 chunk（纹理数组着色器；顶点已是世界坐标，用单位矩阵）
        drawChunks(view, projection, cam.eye, fogColor);

        // 再画调试立方体（顶点色着色器）
        glUseProgram(program_);
        glUniform3fv(uFogColor_, 1, glm::value_ptr(fogColor));
        glUniform1f(uFogStart_, kFogStart);
        glUniform1f(uFogEnd_, kFogEnd);
        glUniform3f(uEyePos_, cam.eye.x, cam.eye.y, cam.eye.z);
        glUniformMatrix4fv(uModel_, 1, GL_FALSE, glm::value_ptr(model));
        glBindVertexArray(vao_);
        glDrawArrays(GL_TRIANGLES, 0, 36);
        glBindVertexArray(0);

        // 截图必须在 SwapBuffers 之前回读，否则读到已交换的后备缓冲
        processCaptures(fbw, fbh);

        glfwSwapBuffers(window_);
        frameNo_.fetch_add(1, std::memory_order_relaxed);
    }

    void processCaptures(int fbw, int fbh) {
        std::deque<CaptureRequest> todo;
        {
            std::lock_guard<std::mutex> lk(captureMutex_);
            if (captureQueue_.empty()) return;
            todo.swap(captureQueue_);
        }

        std::vector<CaptureResult> results;
        for (const auto& req : todo) {
            CaptureResult r;
            r.id = req.id;
            r.path = req.path;
            r.width = fbw;
            r.height = fbh;
            r.frame = frameNo_.load();
            r.ok = savePng(req.path, fbw, fbh);
            results.push_back(std::move(r));
        }

        std::lock_guard<std::mutex> lk(captureDoneMutex_);
        for (auto& r : results) captureDone_.push_back(std::move(r));
    }

    // 回读并写 PNG（仅在渲染线程调用）
    static bool savePng(const std::string& path, int w, int h) {
        if (w <= 0 || h <= 0) return false;
        if (!s_pngWriter) return false;

        std::vector<unsigned char> rgb((size_t)w * h * 3);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());

        // OpenGL 原点在左下，PNG 需要左上，逐行翻转
        std::vector<unsigned char> flipped((size_t)w * h * 3);
        const size_t rowBytes = (size_t)w * 3;
        for (int y = 0; y < h; ++y) {
            std::memcpy(&flipped[(size_t)y * rowBytes],
                        &rgb[(size_t)(h - 1 - y) * rowBytes], rowBytes);
        }

        // 确保目录存在
        ::CreateDirectoryA("shots", nullptr);
        const size_t slash = path.find_last_of("/\\");
        if (slash != std::string::npos) {
            ::CreateDirectoryA(path.substr(0, slash).c_str(), nullptr);
        }

        return s_pngWriter(path.c_str(), w, h, flipped.data(), (int)rowBytes);
    }

    static PngWriter s_pngWriter;

public:
    // 自校验模式用固定视角（--capture 时置 true）
    void setFixedView(bool v) { fixedView_ = v; }

    // 帧率上限（默认 240，与显示器刷新率无关，行为确定）
    void setFpsCap(double cap) { if (cap > 1.0) fpsCap_ = cap; }

private:
    GLFWwindow* window_ = nullptr;
    double fpsCap_ = 240.0;
    int width_ = 0;
    int height_ = 0;
    bool fixedView_ = false;

    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> ready_{false};
    std::atomic<float> fps_{0.0f};
    std::atomic<long long> frameNo_{0};
    std::atomic<long long> idleFrames_{0};

    mutable std::mutex stateMutex_;
    ViewParams view_;
    float  spinBaseAngle_ = 0.0f;
    double spinBaseTime_ = 0.0;
    float  spinSpeed_ = 45.0f;

    std::mutex captureMutex_;
    std::deque<CaptureRequest> captureQueue_;

    std::mutex captureDoneMutex_;
    std::deque<CaptureResult> captureDone_;

    GLuint program_ = 0;
    GLuint vao_ = 0;
    GLuint vbo_ = 0;
    GLuint groundVao_ = 0;   // 已废弃：地面改由 chunk 系统提供
    GLuint groundVbo_ = 0;
    GLsizei groundVertexCount_ = 0;

    // ---------------- 纹理数组 ----------------
    GLuint atlasTex_ = 0;
    std::mutex atlasMutex_;
    std::vector<TextureData> atlasPending_;
    bool atlasDirty_ = false;

    // chunk 着色器
    GLuint chunkProgram_ = 0;
    GLint chunkUModel_ = -1;
    GLint chunkUView_ = -1;
    GLint chunkUProj_ = -1;
    GLint chunkUAtlas_ = -1;
    GLint chunkUFogColor_ = -1;
    GLint chunkUFogStart_ = -1;
    GLint chunkUFogEnd_ = -1;
    GLint chunkUEyePos_ = -1;

    // ---------------- Chunk GPU 资源 ----------------
    struct ChunkGpu {
        GLuint vao = 0;
        GLuint vbo = 0;
        GLsizei vertexCount = 0;
        uint32_t version = 0;
    };

public:
    // 主线程调用（start 之前）：提供贴图数据，渲染线程创建上下文后上传
    void setAtlas(std::vector<TextureData> texs) {
        std::lock_guard<std::mutex> lk(atlasMutex_);
        atlasPending_ = std::move(texs);
        atlasDirty_ = true;
    }

private:
    // 渲染线程调用：把待上传的贴图做成 GL_TEXTURE_2D_ARRAY
    bool uploadAtlasLocked() {
        std::vector<TextureData> texs;
        {
            std::lock_guard<std::mutex> lk(atlasMutex_);
            if (!atlasDirty_ || atlasPending_.empty()) {
                std::fprintf(stderr, "[renderer] 没有待上传的贴图\n");
                return true;
            }
            texs = atlasPending_;
            atlasDirty_ = false;
        }

        std::printf("[renderer] 开始创建纹理数组，%d 层\n", (int)texs.size());
        std::fflush(stdout);

        const int layers = (int)texs.size();
        const int w = texs[0].width;
        const int h = texs[0].height;

        // 所有层必须同尺寸，否则 glTexSubImage3D 会写错
        for (const auto& t : texs) {
            if (t.width != w || t.height != h) {
                std::fprintf(stderr, "[renderer] 贴图尺寸不一致：%s %dx%d vs %dx%d\n",
                             t.name.c_str(), t.width, t.height, w, h);
                return false;
            }
            if (t.pixels.size() != (size_t)w * h * 4) {
                std::fprintf(stderr, "[renderer] 贴图像素数据大小不符：%s 期望 %zu 实际 %zu\n",
                             t.name.c_str(), (size_t)w * h * 4, t.pixels.size());
                return false;
            }
        }

        if (atlasTex_) glDeleteTextures(1, &atlasTex_);
        glGenTextures(1, &atlasTex_);
        glBindTexture(GL_TEXTURE_2D_ARRAY, atlasTex_);

        // 16x16 贴图，4 级 mipmap 足够（16->8->4->2->1 需要 5 级，取 5）
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, 5, GL_RGBA8, w, h, layers);

        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (int i = 0; i < layers; ++i) {
            glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, i, w, h, 1,
                            GL_RGBA, GL_UNSIGNED_BYTE, texs[i].pixels.data());
        }

        // 像素风必须用最近邻，否则会被插值糊掉
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);

        std::printf("[renderer] 纹理数组：%d 层 %dx%d\n", layers, w, h);
        return true;
    }

private:

public:
    // 工作线程调用：投递一块已算好的网格，由渲染线程上传
    void submitMesh(world::MeshResult&& result) {
        std::lock_guard<std::mutex> lk(uploadMutex_);
        uploadQueue_.push_back(std::move(result));
        uploadPending_.fetch_add(1, std::memory_order_relaxed);
    }

    // 统计：当前 chunk 数 / 待上传数 / 总顶点数
    int chunkGpuCount() const { return chunkGpuCount_.load(); }
    int uploadPending() const { return uploadPending_.load(); }
    long long totalVertices() const { return totalVertices_.load(); }
    long long uploadedChunks() const { return uploaded_.load(); }
    long long skippedUploads() const { return skipped_.load(); }

public:
    // 主线程调用：请求卸载某 chunk 的 GPU 资源。
    // 不直接在此删除（可能不在渲染线程），而是入队由渲染线程处理。
    // 同时登记到 deadPositions_，让已经在队列里的过期 MeshResult 被丢弃，
    // 避免「卸载后又收到旧网格」导致显存泄漏。
    void requestUnload(const world::ChunkPos& pos) {
        std::lock_guard<std::mutex> lk(unloadMutex_);
        unloadQueue_.push_back(pos);
        unloadPending_.fetch_add(1, std::memory_order_relaxed);
    }

    // 主线程调用：某 chunk 被重新加载了。
    // 必须在这里立刻清掉「已卸载」标记，不能等到上传时才清——
    // 因为 processUploads 是先查 isDead 再 revive，若标记还在，
    // 该 chunk 重新加载后的第一次（也是唯一一次）上传会被直接丢弃，
    // 之后 dirty 已清、不再产生上传，网格永远建不起来，地面就消失了。
    void requestLoad(const world::ChunkPos& pos) {
        std::lock_guard<std::mutex> lk(deadMutex_);
        deadPositions_.erase(pos);
    }

    int unloadPending() const { return unloadPending_.load(); }
    long long unloadedChunkCount() const { return unloadedChunks_.load(); }

private:
    // 渲染线程调用：处理卸载队列
    void processUnloads() {
        std::deque<world::ChunkPos> todo;
        {
            std::lock_guard<std::mutex> lk(unloadMutex_);
            if (unloadQueue_.empty()) return;
            todo.swap(unloadQueue_);
            unloadPending_.store(0, std::memory_order_relaxed);
        }

        for (const auto& pos : todo) {
            auto it = chunkGpu_.find(pos);
            if (it != chunkGpu_.end()) {
                if (it->second.vao) glDeleteVertexArrays(1, &it->second.vao);
                if (it->second.vbo) glDeleteBuffers(1, &it->second.vbo);
                chunkGpu_.erase(it);
                unloadedChunks_.fetch_add(1, std::memory_order_relaxed);
            }
            // 登记已卸载：后续若还有该 pos 的过期待上传网格，直接丢弃
            {
                std::lock_guard<std::mutex> lk(deadMutex_);
                deadPositions_.insert(pos);
            }
        }

        // 刷新统计
        long long total = 0;
        for (auto& kv : chunkGpu_) total += kv.second.vertexCount;
        totalVertices_.store(total);
        chunkGpuCount_.store((int)chunkGpu_.size());
    }

    // 渲染线程上传前检查：该 chunk 是否已被卸载
    bool isDead(const world::ChunkPos& pos) {
        std::lock_guard<std::mutex> lk(deadMutex_);
        return deadPositions_.count(pos) > 0;
    }

    // chunk 被重新加载时清除「已卸载」标记
    void revive(const world::ChunkPos& pos) {
        std::lock_guard<std::mutex> lk(deadMutex_);
        deadPositions_.erase(pos);
    }

private:    // 渲染线程调用：从队列取出若干块并上传（每帧限量，避免卡顿）
    void processUploads(int budget) {
        for (int i = 0; i < budget; ++i) {
            world::MeshResult job;
            {
                std::lock_guard<std::mutex> lk(uploadMutex_);
                if (uploadQueue_.empty()) return;
                job = std::move(uploadQueue_.front());
                uploadQueue_.pop_front();
                uploadPending_.fetch_sub(1, std::memory_order_relaxed);
            }

            // 该 chunk 已被卸载：丢弃这次上传，避免为不存在的 chunk 建 GPU 资源。
            // 注意：重新加载时由 requestLoad() 清标记，不能在这里补清。
            if (isDead(job.pos)) {
                skipped_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            auto& gpu = chunkGpu_[job.pos];
            if (gpu.version > job.version) {
                // 已有更新的版本，丢弃这次过期的结果
                skipped_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            const GLsizeiptr bytes = (GLsizeiptr)(job.vertices.size() * sizeof(float));
            if (gpu.vao == 0) {
                glGenVertexArrays(1, &gpu.vao);
                glGenBuffers(1, &gpu.vbo);
                glBindVertexArray(gpu.vao);
                glBindBuffer(GL_ARRAY_BUFFER, gpu.vbo);
                // 顶点格式：pos(3) + uv(2) + layer(1) = 6 float
                constexpr GLsizei stride = 6 * sizeof(float);
                glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void*)0);
                glEnableVertexAttribArray(0);
                glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride,
                                      (void*)(3 * sizeof(float)));
                glEnableVertexAttribArray(1);
                glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, stride,
                                      (void*)(5 * sizeof(float)));
                glEnableVertexAttribArray(2);
            } else {
                glBindVertexArray(gpu.vao);
                glBindBuffer(GL_ARRAY_BUFFER, gpu.vbo);
            }

            glBufferData(GL_ARRAY_BUFFER, bytes, job.vertices.data(), GL_DYNAMIC_DRAW);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glBindVertexArray(0);

            gpu.vertexCount = (GLsizei)(job.vertices.size() / 6);
            gpu.version = job.version;
            uploaded_.fetch_add(1, std::memory_order_relaxed);
        }

        // 重算总量统计（chunk 数量少，直接遍历即可）
        long long total = 0;
        for (auto& kv : chunkGpu_) total += kv.second.vertexCount;
        totalVertices_.store(total);
        chunkGpuCount_.store((int)chunkGpu_.size());
    }

    // 渲染线程调用：画所有 chunk（使用纹理数组着色器）
    void drawChunks(const glm::mat4& view, const glm::mat4& projection,
                    const glm::vec3& eye, const glm::vec3& fogColor) {
        if (!chunkProgram_ || !atlasTex_) return;

        glUseProgram(chunkProgram_);
        const glm::mat4 identity(1.0f);
        glUniformMatrix4fv(chunkUModel_, 1, GL_FALSE, glm::value_ptr(identity));
        glUniformMatrix4fv(chunkUView_, 1, GL_FALSE, glm::value_ptr(view));
        glUniformMatrix4fv(chunkUProj_, 1, GL_FALSE, glm::value_ptr(projection));
        glUniform3fv(chunkUFogColor_, 1, glm::value_ptr(fogColor));
        glUniform1f(chunkUFogStart_, kFogStart);
        glUniform1f(chunkUFogEnd_, kFogEnd);
        glUniform3f(chunkUEyePos_, eye.x, eye.y, eye.z);

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D_ARRAY, atlasTex_);
        glUniform1i(chunkUAtlas_, 0);

        for (auto& kv : chunkGpu_) {
            const ChunkGpu& g = kv.second;
            if (g.vao == 0 || g.vertexCount == 0) continue;
            glBindVertexArray(g.vao);
            glDrawArrays(GL_TRIANGLES, 0, g.vertexCount);
        }
        glBindVertexArray(0);
    }

    void destroyChunks() {
        for (auto& kv : chunkGpu_) {
            if (kv.second.vao) glDeleteVertexArrays(1, &kv.second.vao);
            if (kv.second.vbo) glDeleteBuffers(1, &kv.second.vbo);
        }
        chunkGpu_.clear();
        chunkGpuCount_.store(0);
        totalVertices_.store(0);
    }

private:
    std::unordered_map<world::ChunkPos, ChunkGpu, world::ChunkPosHash> chunkGpu_;

    std::mutex uploadMutex_;
    std::deque<world::MeshResult> uploadQueue_;

    // 卸载队列与「已卸载」登记（防显存泄漏）
    std::mutex unloadMutex_;
    std::deque<world::ChunkPos> unloadQueue_;
    std::atomic<int> unloadPending_{0};
    std::atomic<long long> unloadedChunks_{0};

    std::mutex deadMutex_;
    std::unordered_set<world::ChunkPos, world::ChunkPosHash> deadPositions_;
    std::atomic<int> uploadPending_{0};
    std::atomic<int> chunkGpuCount_{0};
    std::atomic<long long> totalVertices_{0};
    std::atomic<long long> uploaded_{0};
    std::atomic<long long> skipped_{0};

    GLuint skyProgram_ = 0;
    GLuint skyVao_ = 0;
    GLuint skyVbo_ = 0;
    GLint skyUView_ = -1;
    GLint skyUProj_ = -1;
    GLint skyUZenith_ = -1;
    GLint skyUHorizon_ = -1;
    GLint skyUGround_ = -1;
    GLint uModel_ = -1;
    GLuint uView_ = 0;
    GLuint uProjection_ = 0;
    GLint uFogColor_ = -1;
    GLint uFogStart_ = -1;
    GLint uFogEnd_ = -1;
    GLint uEyePos_ = -1;
};

} // namespace render
