// main.cpp —— 主线程：窗口消息 + 控制通道；渲染交给 render::Renderer 的独立线程
//
// 架构（重构后）：
//   主线程  ── glfwPollEvents / 窗口消息 / 控制通道命令分发
//   渲染线程 ── 独占 GL 上下文，全速渲染
//
// 关键点：GL 上下文「迁移」而非复制，全程只有一个上下文，不需要 wglShareLists。
// 实测主线程完全阻塞 2 秒期间，渲染线程仍保持 240.9 fps。
//
// 命令行：
//   simplegl.exe --control              开启控制通道（默认关闭）
//   simplegl.exe --seconds N            N 秒后自退
//   simplegl.exe --frames N             N 帧后自退
//   simplegl.exe --capture              离屏渲染 + 自校验 + 存 output.png
#define _CRT_SECURE_NO_WARNINGS
// STBI 的实现必须在包含头文件之前定义，且全项目只在一处定义。
// 放在所有 include 之前，保证 main.cpp 与 renderer.h 里引入的 stb 头都走同一份实现。
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
// winsock2.h 必须在 windows.h 之前，否则 winsock.h 会先被引入导致大量重定义
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <locale>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <stb_image.h>
#include <stb_image_write.h>

#include "gctl.h"
#include "input.h"
#include "logger.h"
#include "renderer.h"
#include "sky.h"
#include "world.h"

// renderer.h 的静态成员定义（本处唯一）
render::PngWriter render::Renderer::s_pngWriter = nullptr;

// 注入给渲染线程的 PNG 编码器（用 stb_image_write）
static bool pngWriterImpl(const char* path, int w, int h,
                          const unsigned char* rgbTopLeft, int rowStride) {
    return stbi_write_png(path, w, h, 3, rgbTopLeft, rowStride) != 0;
}

// ---------------- 极简 JSON 取值 ----------------
static bool jsonFindNumber(const std::string& s, const char* key, double& out) {
    const std::string k = std::string("\"") + key + "\"";
    size_t p = s.find(k);
    if (p == std::string::npos) return false;
    p = s.find(':', p + k.size());
    if (p == std::string::npos) return false;
    out = std::atof(s.c_str() + p + 1);
    return true;
}

static bool jsonFindString(const std::string& s, const char* key, std::string& out) {
    const std::string k = std::string("\"") + key + "\"";
    size_t p = s.find(k);
    if (p == std::string::npos) return false;
    p = s.find(':', p + k.size());
    if (p == std::string::npos) return false;
    p = s.find('"', p);
    if (p == std::string::npos) return false;
    size_t e = s.find('"', p + 1);
    if (e == std::string::npos) return false;
    out = s.substr(p + 1, e - p - 1);
    return true;
}

// 读回缓冲并写 PNG（仅用于 --capture 自校验路径，此时无渲染线程）
// outRgb 返回的是「已翻转为左上原点」的像素，与 PNG 内容一致，便于直接比对
static bool captureRawToPng(const char* path, int width, int height,
                            std::vector<unsigned char>& outRgb) {
    std::vector<unsigned char> raw((size_t)width * height * 3, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE, raw.data());

    outRgb.assign((size_t)width * height * 3, 0);
    const size_t rowBytes = (size_t)width * 3;
    for (int y = 0; y < height; ++y) {
        std::memcpy(&outRgb[(size_t)y * rowBytes],
                    &raw[(size_t)(height - 1 - y) * rowBytes], rowBytes);
    }
    return stbi_write_png(path, width, height, 3, outRgb.data(), (int)rowBytes) != 0;
}

// 像素级面片校验：统计六个面的颜色各占多少像素
static bool selfCheck(const std::vector<unsigned char>& rgb, int width, int height) {
    struct Expect { const char* name; unsigned char r, g, b; };
    const Expect expects[] = {
        {"front  red",    255,   0,   0},
        {"back   green",    0, 255,   0},
        {"left   blue",     0,   0, 255},
        {"right  yellow", 255, 255,   0},
        {"bottom cyan",     0, 255, 255},
        {"top    magenta", 255,   0, 255},
    };

    std::vector<long> counts(sizeof(expects) / sizeof(expects[0]), 0);
    long nonBackground = 0;
    const size_t total = (size_t)width * height;

    // 背景色取自天空地平线色（与清屏色一致），不能写死旧深灰色值
    const int bgR = (int)(sky::kHorizonColor.r * 255.0f + 0.5f);
    const int bgG = (int)(sky::kHorizonColor.g * 255.0f + 0.5f);
    const int bgB = (int)(sky::kHorizonColor.b * 255.0f + 0.5f);
    std::printf("[selfcheck] 背景色基准 = (%d,%d,%d)\n", bgR, bgG, bgB);

    for (size_t i = 0; i < total; ++i) {
        const unsigned char r = rgb[i * 3 + 0];
        const unsigned char g = rgb[i * 3 + 1];
        const unsigned char b = rgb[i * 3 + 2];

        const bool isBg = (std::abs(r - bgR) <= 6 && std::abs(g - bgG) <= 6 && std::abs(b - bgB) <= 6);
        if (!isBg) ++nonBackground;

        for (size_t k = 0; k < counts.size(); ++k) {
            if (std::abs(r - expects[k].r) <= 8 &&
                std::abs(g - expects[k].g) <= 8 &&
                std::abs(b - expects[k].b) <= 8) {
                ++counts[k];
                break;
            }
        }
    }

    std::printf("[selfcheck] 分辨率 %dx%d，非背景像素 %ld (%.1f%%)\n",
                width, height, nonBackground, 100.0 * nonBackground / (double)total);

    // 判定阈值按分辨率比例缩放：固定像素数在换分辨率后会失真，
    // 这里用「总像素的 0.02%」作为某个面算「可见」的最小面积。
    const long minFacePixels = (long)(total * 0.0002);
    int visibleFaces = 0;
    for (size_t k = 0; k < counts.size(); ++k) {
        const bool present = counts[k] > minFacePixels;
        if (present) ++visibleFaces;
        std::printf("[selfcheck] %-14s %8ld px  %5.2f%%  %s\n",
                    expects[k].name, counts[k],
                    100.0 * counts[k] / (double)total, present ? "VISIBLE" : "-");
    }
    std::printf("[selfcheck] 可见面数 = %d\n", visibleFaces);

    const double coverage = 100.0 * nonBackground / (double)total;

    // 覆盖率下限由几何推导，而不是写死百分比：
    // 方块边长 1，顶点占据 [0,1]³，中心在 (0.5,0.5,0.5)；
    // 自校验相机在 (0,0,3.2) 看向原点，故方块中心到相机距离 = |(0.5,0.5,3.2-0.5)|。
    // 可视高 = 2·d·tan(fovY/2)，可视宽 = 可视高·aspect。
    // 这样换 FOV、分辨率或场景布局时判据自动跟随，不会像固定 5% 那样误判。
    const glm::vec3 camPos(0.0f, 0.0f, 3.2f);
    const glm::vec3 cubeCenter(0.5f, 0.5f, 0.5f);
    const double dist = (double)glm::length(cubeCenter - camPos);
    const double tanHalf = std::tan(glm::radians(render::kFovYDegrees) * 0.5);
    const double viewH = 2.0 * dist * tanHalf;
    const double viewW = viewH * ((double)width / (double)height);
    // 斜视角能看到最多 3 个面，实际投影面积约为单面的 1~1.8 倍；取 0.6 作为保守下界
    const double expectedMin = 100.0 * (1.0 / viewH) * (1.0 / viewW) * 0.6;
    const double expectedMax = expectedMin * 4.0;

    std::printf("[selfcheck] 覆盖率 %.2f%%（几何期望区间 %.2f%% ~ %.2f%%）\n",
                coverage, expectedMin, expectedMax);

    const bool pass = (visibleFaces >= 3) &&
                      (coverage >= expectedMin) && (coverage <= expectedMax);
    std::printf("[selfcheck] 结论 = %s\n", pass ? "PASS" : "FAIL");
    return pass;
}

// 用 STBI 把 PNG 读回来与内存像素逐字节比对
static bool verifyPngRoundTrip(const char* path, const std::vector<unsigned char>& original,
                               int width, int height) {
    int w = 0, h = 0, channels = 0;
    unsigned char* loaded = stbi_load(path, &w, &h, &channels, 3);
    if (!loaded) {
        std::printf("[verify] STBI 无法读取 %s: %s\n", path, stbi_failure_reason());
        return false;
    }
    std::printf("[verify] STBI 读回: %dx%d channels=%d\n", w, h, channels);

    bool ok = (w == width && h == height);
    if (!ok) {
        std::printf("[verify] 尺寸不符: 期望 %dx%d, 实际 %dx%d\n", width, height, w, h);
    } else {
        const size_t total = (size_t)width * height * 3;
        size_t diff = 0;
        int maxDelta = 0;
        for (size_t i = 0; i < total; ++i) {
            const int d = std::abs((int)loaded[i] - (int)original[i]);
            if (d != 0) ++diff;
            if (d > maxDelta) maxDelta = d;
        }
        std::printf("[verify] 逐像素比对: 不同 %zu / %zu (%.4f%%), 最大差值 %d\n",
                    diff, total, 100.0 * diff / (double)total, maxDelta);
        ok = (diff == 0);
    }
    stbi_image_free(loaded);
    std::printf("[verify] PNG 往返校验 = %s\n", ok ? "PASS" : "FAIL");
    return ok;
}

// 把相机状态拼成 JSON
static std::string cameraJson(const render::CameraState& cam) {
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "\"cam\":{\"yaw\":%.4f,\"pitch\":%.4f,\"roll\":%.4f,\"x\":%.4f,\"y\":%.4f,\"z\":%.4f}",
                  cam.yaw, cam.pitch, cam.roll, cam.x, cam.y, cam.z);
    return buf;
}

// 加载一张贴图为 RGBA8（供纹理数组使用）
static bool loadTextureRgba(const char* path, render::TextureData& out) {
    int w = 0, h = 0, ch = 0;
    stbi_set_flip_vertically_on_load(0);   // 纹理数组按行自上而下，不翻转
    unsigned char* data = stbi_load(path, &w, &h, &ch, 4);   // 强制 RGBA
    if (!data) {
        std::fprintf(stderr, "[texture] 加载失败 %s: %s\n", path, stbi_failure_reason());
        return false;
    }
    out.name = path;
    out.width = w;
    out.height = h;
    out.pixels.assign(data, data + (size_t)w * h * 4);
    stbi_image_free(data);
    return true;
}

// 按 chunkmesh.h 约定的层顺序加载三张草方块贴图
static bool loadBlockAtlas(std::vector<render::TextureData>& out) {
    struct Entry { const char* path; int expectLayer; };
    const Entry entries[] = {
        { "assets/textures/grass_top.png",    world::kLayerGrassTop    },
        { "assets/textures/grass_side.png",   world::kLayerGrassSide   },
        { "assets/textures/grass_bottom.png", world::kLayerGrassBottom },
    };

    out.resize(world::kLayerCount);
    for (const auto& e : entries) {
        render::TextureData tex;
        if (!loadTextureRgba(e.path, tex)) return false;
        out[e.expectLayer] = std::move(tex);
    }
    return true;
}

// ---------------- 主程序 ----------------
int main(int argc, char** argv) {
    // 设置控制台编码集为 UTF-8
    std::locale::global(std::locale("en_US.UTF-8"));

    // 启动日志系统：先确保 log 目录存在，再打开带时间戳的日志文件
    create_log_directory();
    logger::Logger::instance().set_level(logger::Level::Debug);
    logger::Logger::instance().open_file((std::string)"log/" + get_current_time_str() + ".log");
    LOG_INFO << "日志系统已启动";

    bool controlEnabled = false;
    bool captureMode = false;
    double autoExitSeconds = 0.0;
    long long autoExitFrames = 0;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--control") == 0) {
            controlEnabled = true;
        } else if (std::strcmp(argv[i], "--capture") == 0) {
            captureMode = true;
        } else if (std::strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            autoExitSeconds = std::atof(argv[++i]);
        } else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            autoExitFrames = std::atoll(argv[++i]);
        }
    }

    if (!glfwInit()) {
        std::fprintf(stderr, "glfwInit failed\n");
        return 1;
    }

    // 请求 4.6 Core：纹理数组本身 3.3 就有，但 glTexStorage3D 是 4.2 的函数。
    // 用 3.3 上下文时 GLAD 不会加载 4.2 的入口点，调用会直接访问空指针崩溃（实际踩过）。
    // 4.6 是 GLAD 与这块显卡（RTX 5070 Ti）共同支持的上限。
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_SAMPLES, 4);
    // 启动时不抢焦点：否则程序一开就把用户正在用的窗口顶掉，鼠标也会被拽走。
    // 用户点一下窗口即可正常操作（见 input::Controller 的点击捕获）。
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    if (captureMode) glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);

    const int kWidth = render::kWindowWidth;
    const int kHeight = render::kWindowHeight;
    GLFWwindow* window =
        glfwCreateWindow(kWidth, kHeight, "Simple OpenGL - Rotating Cube", nullptr, nullptr);
    if (!window) {
        std::fprintf(stderr, "glfwCreateWindow failed\n");
        glfwTerminate();
        return 1;
    }

    glfwMakeContextCurrent(window);

    // ---------------- --capture：单线程离屏自校验 ----------------
    if (captureMode) {
        if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) {
            std::fprintf(stderr, "gladLoadGLLoader failed\n");
            glfwDestroyWindow(window);
            glfwTerminate();
            return 1;
        }
        std::printf("[GL] Version  : %s\n", (const char*)glGetString(GL_VERSION));
        std::printf("[GL] Renderer : %s\n", (const char*)glGetString(GL_RENDERER));

        render::Renderer solo;   // 只用其静态着色器工具，不起线程
        GLuint program = render::createProgram(render::kVertexShader, render::kFragmentShader);
        if (!program) {
            glfwDestroyWindow(window);
            glfwTerminate();
            return 1;
        }

        GLuint vao = 0, vbo = 0;
        glGenVertexArrays(1, &vao);
        glGenBuffers(1, &vbo);
        glBindVertexArray(vao);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof(render::kCubeVertices),
                     render::kCubeVertices, GL_STATIC_DRAW);
        const GLsizei stride = 6 * sizeof(float);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void*)0);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, (void*)(3 * sizeof(float)));
        glEnableVertexAttribArray(1);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindVertexArray(0);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_MULTISAMPLE);

        const GLint uModel = glGetUniformLocation(program, "uModel");
        const GLint uView = glGetUniformLocation(program, "uView");
        const GLint uProjection = glGetUniformLocation(program, "uProjection");
        // 雾参数：自校验路径也用了同一个着色器，不设这些 uniform 会取到 0，
        // 导致 fog = clamp((d-0)/0.001) 直接全雾、画面全黑
        const GLint uFogColor = glGetUniformLocation(program, "uFogColor");
        const GLint uFogStart = glGetUniformLocation(program, "uFogStart");
        const GLint uFogEnd = glGetUniformLocation(program, "uFogEnd");
        const GLint uEyePos = glGetUniformLocation(program, "uEyePos");

        bool pass = false;
        for (int frame = 0; frame < 5; ++frame) {
            glViewport(0, 0, kWidth, kHeight);
            // 与主渲染路径一致的天空色背景
            glClearColor(sky::kHorizonColor.r, sky::kHorizonColor.g,
                         sky::kHorizonColor.b, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

            // 顶点是 [0,1]³（一格），要绕自身中心转需先平移到中心再转回来，
            // 最后整体放到相机前方。相机在 (0,0,3.2) 看向原点。
            glm::mat4 model(1.0f);
            {
                const glm::vec3 center(0.5f, 0.5f, 0.5f);
                model = glm::translate(model, glm::vec3(0.0f, 0.0f, 0.0f));
                model = glm::translate(model, center);
                model = glm::rotate(model, glm::radians(35.0f), glm::vec3(0.0f, 1.0f, 0.0f));
                model = glm::rotate(model, glm::radians(-25.0f), glm::vec3(1.0f, 0.0f, 0.0f));
                model = glm::translate(model, -center);
            }
            const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 0.0f, 3.2f),
                                               glm::vec3(0.0f, 0.0f, 0.0f),
                                               glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::mat4 projection = glm::perspective(
                glm::radians(render::kFovYDegrees), (float)kWidth / (float)kHeight, 0.1f, 100.0f);

            glUseProgram(program);
            glUniformMatrix4fv(uModel, 1, GL_FALSE, glm::value_ptr(model));
            glUniformMatrix4fv(uView, 1, GL_FALSE, glm::value_ptr(view));
            glUniformMatrix4fv(uProjection, 1, GL_FALSE, glm::value_ptr(projection));

            // 雾：自校验场景把雾推到很远，等价于关闭，避免影响像素统计
            const glm::vec3 fogColor(0.08f, 0.10f, 0.14f);
            glUniform3fv(uFogColor, 1, glm::value_ptr(fogColor));
            glUniform1f(uFogStart, 1.0e6f);
            glUniform1f(uFogEnd, 1.0e6f + 1.0f);
            glUniform3f(uEyePos, 0.0f, 0.0f, 3.2f);
            glBindVertexArray(vao);
            glDrawArrays(GL_TRIANGLES, 0, 36);
            glBindVertexArray(0);

            if (frame == 4) {
                std::vector<unsigned char> rgb;
                captureRawToPng("output.png", kWidth, kHeight, rgb);
                const bool pixelOk = selfCheck(rgb, kWidth, kHeight);
                const bool roundTripOk = verifyPngRoundTrip("output.png", rgb, kWidth, kHeight);
                pass = pixelOk && roundTripOk;
            }
            glfwSwapBuffers(window);
            glfwPollEvents();
        }

        glDeleteVertexArrays(1, &vao);
        glDeleteBuffers(1, &vbo);
        glDeleteProgram(program);
        glfwDestroyWindow(window);
        glfwTerminate();
        std::printf("[exit] 截图模式 %s\n", pass ? "PASS" : "FAIL");
        LOG_INFO << "截图模式结束: " << (pass ? "PASS" : "FAIL");
        logger::Logger::instance().close_file();
        return pass ? 0 : 5;
    }

    // ---------------- 正常模式：迁移上下文给渲染线程 ----------------
    // 必须先释放，否则「同一上下文在两个线程 current」是未定义行为
    glfwMakeContextCurrent(nullptr);

    render::Renderer renderer;
    render::Renderer::setPngWriter(&pngWriterImpl);

    // 加载方块贴图（纹理数组），必须在 start 之前注入
    {
        std::vector<render::TextureData> atlas;
        if (!loadBlockAtlas(atlas)) {
            std::fprintf(stderr, "贴图加载失败，无法继续\n");
            glfwDestroyWindow(window);
            glfwTerminate();
            return 1;
        }
        renderer.setAtlas(std::move(atlas));
    }

    if (!renderer.start(window, kWidth, kHeight)) {
        std::fprintf(stderr, "渲染线程启动失败\n");
        glfwDestroyWindow(window);
        glfwTerminate();
        return 1;
    }

    // ---------------- 世界（Chunk 系统） ----------------
    world::World gameWorld;
    // 地表下方 4 层实心：只有 1 层时挖穿会直接看到天空
    constexpr int kGroundDepth = 4;
    const int chunkCount = gameWorld.generateFlatGround(
        terrain::kGroundSize, terrain::kGroundSize,
        (int)terrain::kGroundY, kGroundDepth);
    std::printf("[world] 生成 %d 个 chunk，%d 个实心方块（地表下 %d 层）\n",
                chunkCount, gameWorld.solidCount(), kGroundDepth);
    LOG_INFO << "世界生成完成: " << chunkCount << " 个 chunk, "
             << gameWorld.solidCount() << " 个实心方块, 地表下 " << kGroundDepth << " 层";

    // 启动网格工作线程：算好的顶点投递给渲染线程上传
    gameWorld.startWorkers(1, [&renderer](world::MeshResult&& r) {
        renderer.submitMesh(std::move(r));
    });

    // ---------------- 控制通道 ----------------
    gctl::Server ctl;
    if (controlEnabled) {
        if (!ctl.start(true)) {
            std::fprintf(stderr, "[gctl] 启动失败，继续无控制通道运行\n");
        }
    }

    // ---------------- 输入控制器 ----------------
    input::Controller inputCtl;
    inputCtl.attach(window);

    // ---------------- 主循环：只泵消息 + 分发命令 ----------------
    const double startTime = glfwGetTime();
    long long mainLoopCount = 0;
    long long lastCaptureId = 0;
    double lastInputTime = startTime;
    bool tapReleasePending = false;

    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();
        ++mainLoopCount;

        // 自退出
        const double now = glfwGetTime();
        if (autoExitSeconds > 0.0 && (now - startTime) >= autoExitSeconds) {
            std::printf("[autoexit] 已运行 %.2f 秒，主动退出\n", now - startTime);
            glfwSetWindowShouldClose(window, GLFW_TRUE);
        }
        if (autoExitFrames > 0 && renderer.frame() >= autoExitFrames) {
            std::printf("[autoexit] 已渲染 %lld 帧，主动退出\n", renderer.frame());
            glfwSetWindowShouldClose(window, GLFW_TRUE);
        }

        // ---------------- 键鼠输入 -> 相机 ----------------
        {
            const double dt = now - lastInputTime;
            lastInputTime = now;
            // dt 夹紧：窗口被拖拽或系统卡顿后不应产生一次巨大的位移
            const float fdt = (float)((dt > 0.0 && dt < 0.1) ? dt : 0.0);

            inputCtl.pump();
            const input::State st = inputCtl.state();

            const float moveFwd   = (st.forward ? 1.0f : 0.0f) - (st.back  ? 1.0f : 0.0f);
            const float moveRight = (st.right   ? 1.0f : 0.0f) - (st.left  ? 1.0f : 0.0f);
            const float moveUp    = (st.up      ? 1.0f : 0.0f) - (st.down  ? 1.0f : 0.0f);

            if (moveFwd != 0.0f || moveRight != 0.0f || moveUp != 0.0f ||
                st.mouseDx != 0.0f || st.mouseDy != 0.0f) {
                renderer.applyInput(moveFwd, moveRight, moveUp,
                                    st.mouseDx, st.mouseDy, fdt, st.fast);
            }
            inputCtl.consumeMouse();

            // tap 的自动抬起：按下保持一帧后释放，模拟一次短按
            if (tapReleasePending) {
                inputCtl.clearVirtualKeys();
                tapReleasePending = false;
            }

            if (inputCtl.quitRequested()) {
                glfwSetWindowShouldClose(window, GLFW_TRUE);
                inputCtl.clearQuit();
            }
        }

        // 回收渲染线程产生的截图结果
        render::CaptureResult capRes;
        while (renderer.pollCapture(capRes)) {
            char res[512];
            std::snprintf(res, sizeof(res),
                          "{\"ok\":%s,\"id\":%lld,\"path\":\"%s\",\"w\":%d,\"h\":%d,\"frame\":%lld}",
                          capRes.ok ? "true" : "false", capRes.id,
                          capRes.path.c_str(), capRes.width, capRes.height, capRes.frame);
            ctl.complete(capRes.id, res);
        }

        // 处理控制通道命令
        if (controlEnabled) {
            gctl::FrameBatch batch = ctl.beginFrame();
            for (const auto& cmd : batch.commands) {
                const std::string& raw = cmd.raw;
                std::string result;

                if (cmd.verb == "set") {
                    render::CameraState cam = renderer.camera();
                    double v = 0.0;
                    if (jsonFindNumber(raw, "yaw", v))   cam.yaw = (float)v;
                    if (jsonFindNumber(raw, "pitch", v)) cam.pitch = (float)v;
                    if (jsonFindNumber(raw, "roll", v))  cam.roll = (float)v;
                    if (jsonFindNumber(raw, "x", v))     cam.x = (float)v;
                    if (jsonFindNumber(raw, "y", v))     cam.y = (float)v;
                    if (jsonFindNumber(raw, "z", v))     cam.z = (float)v;
                    renderer.setCamera(cam);
                    result = "{\"ok\":true,\"id\":" + std::to_string(cmd.id) +
                             ",\"frame\":" + std::to_string(renderer.frame()) +
                             "," + cameraJson(cam) + "}";

                } else if (cmd.verb == "state") {
                    const input::State ist = inputCtl.state();
                    char perf[512];
                    std::snprintf(perf, sizeof(perf),
                                  "\"fps\":%.2f,\"frame\":%lld,\"angle\":%.2f,\"speed\":%.2f,"
                                  "\"mainLoops\":%lld,\"moveSpeed\":%.2f,"
                                  "\"input\":{\"fwd\":%d,\"back\":%d,\"left\":%d,\"right\":%d,"
                                  "\"up\":%d,\"down\":%d,\"fast\":%d,\"captured\":%d}",
                                  (double)renderer.fps(), renderer.frame(),
                                  (double)renderer.spinAngle(), (double)renderer.spinSpeed(),
                                  mainLoopCount, (double)renderer.moveSpeed(),
                                  ist.forward ? 1 : 0, ist.back ? 1 : 0,
                                  ist.left ? 1 : 0, ist.right ? 1 : 0,
                                  ist.up ? 1 : 0, ist.down ? 1 : 0, ist.fast ? 1 : 0,
                                  inputCtl.captured() ? 1 : 0);
                    result = "{\"ok\":true,\"id\":" + std::to_string(cmd.id) + "," +
                             std::string(perf) + "," + cameraJson(renderer.camera()) + "}";

                } else if (cmd.verb == "capture") {
                    std::string path;
                    if (!jsonFindString(raw, "path", path) || path.empty()) {
                        char def[128];
                        std::snprintf(def, sizeof(def), "shots/f%06lld.png", renderer.frame());
                        path = def;
                    }
                    // 交给渲染线程执行，主线程稍后从队列取结果
                    renderer.requestCapture(path, cmd.id);
                    lastCaptureId = cmd.id;
                    continue;   // 不立即回包

                } else if (cmd.verb == "spin") {
                    double v = 0.0;
                    const bool hasAngle = jsonFindNumber(raw, "angle", v);
                    const bool hasSpeed = jsonFindNumber(raw, "speed", v);
                    if (hasAngle) renderer.setSpinAngle((float)v);
                    if (hasSpeed) renderer.setSpinSpeed((float)v);
                    char res[256];
                    std::snprintf(res, sizeof(res),
                                  "{\"ok\":true,\"id\":%lld,\"angle\":%.2f,\"speed\":%.2f}",
                                  cmd.id, (double)renderer.spinAngle(),
                                  (double)renderer.spinSpeed());
                    result = res;

                } else if (cmd.verb == "input") {
                    // 虚拟输入：写进与真实键盘相同的输入状态
                    // 支持 key=W action=press/release/tap，也支持 mouse=dx,dy
                    std::string key, action;
                    jsonFindString(raw, "key", key);
                    if (!jsonFindString(raw, "action", action)) action = "tap";

                    bool ok = true;
                    std::string detail;
                    if (!key.empty()) {
                        if (action == "press") {
                            ok = inputCtl.setVirtualKey(key, true);
                        } else if (action == "release") {
                            ok = inputCtl.setVirtualKey(key, false);
                        } else {
                            // tap：按下，由主循环下一帧自动抬起（见 keyTap 处理）
                            ok = inputCtl.setVirtualKey(key, true);
                            tapReleasePending = true;
                        }
                        detail = "\"key\":\"" + key + "\",\"action\":\"" + action + "\"";
                    }
                    // 鼠标增量：mouse=120,-40
                    double mdx = 0.0, mdy = 0.0;
                    const bool hasMouse = jsonFindNumber(raw, "mdx", mdx);
                    const bool hasMouseY = jsonFindNumber(raw, "mdy", mdy);
                    if (hasMouse || hasMouseY) {
                        inputCtl.addVirtualMouse((float)mdx, (float)mdy);
                        detail += (detail.empty() ? "" : ",");
                        char mb[96];
                        std::snprintf(mb, sizeof(mb), "\"mdx\":%.1f,\"mdy\":%.1f", mdx, mdy);
                        detail += mb;
                    }

                    result = "{\"ok\":" + std::string(ok ? "true" : "false") +
                             ",\"id\":" + std::to_string(cmd.id) + "," + detail + "}";

                } else if (cmd.verb == "clearinput") {
                    inputCtl.clearVirtualKeys();
                    result = "{\"ok\":true,\"id\":" + std::to_string(cmd.id) + "}";

                } else if (cmd.verb == "movespeed") {
                    double v = 0.0;
                    if (jsonFindNumber(raw, "speed", v)) renderer.setMoveSpeed((float)v);
                    char res[128];
                    std::snprintf(res, sizeof(res),
                                  "{\"ok\":true,\"id\":%lld,\"moveSpeed\":%.2f}",
                                  cmd.id, (double)renderer.moveSpeed());
                    result = res;

                } else if (cmd.verb == "setblock") {
                    // 改一个方块，触发脏标记 -> 工作线程重建 -> 渲染线程上传
                    //
                    // 注意：方块 id 用键名 "block" 而不是 "id"。
                    // 命令 JSON 里已有 "id"（命令序号），若方块也用 "id"，
                    // jsonFindNumber 会匹配到第一个（命令序号），导致设置错误的方块类型。
                    double wx = 0, wy = 0, wz = 0, bid = 0;
                    const bool hasX = jsonFindNumber(raw, "x", wx);
                    const bool hasY = jsonFindNumber(raw, "y", wy);
                    const bool hasZ = jsonFindNumber(raw, "z", wz);
                    const bool hasId = jsonFindNumber(raw, "block", bid);
                    if (!hasX || !hasY || !hasZ) {
                        result = "{\"ok\":false,\"id\":" + std::to_string(cmd.id) +
                                 ",\"error\":\"need x,y,z\"}";
                    } else {
                        const world::ChunkPos cp =
                            world::chunkOf((int)wx, (int)wy, (int)wz);
                        auto chunk = gameWorld.find(cp);
                        if (!chunk) {
                            result = "{\"ok\":false,\"id\":" + std::to_string(cmd.id) +
                                     ",\"error\":\"chunk_not_found\"}";
                        } else {
                            int lx, ly, lz;
                            world::localOf((int)wx, (int)wy, (int)wz, lx, ly, lz);
                            const uint8_t newId = (uint8_t)(hasId ? (int)bid : 0);
                            const uint8_t oldId = chunk->get(lx, ly, lz);
                            chunk->set(lx, ly, lz, newId);
                            char res[384];
                            std::snprintf(res, sizeof(res),
                                          "{\"ok\":true,\"id\":%lld,\"chunk\":[%d,%d,%d],"
                                          "\"local\":[%d,%d,%d],\"old\":%d,\"new\":%d,"
                                          "\"version\":%u,\"dirty\":%s}",
                                          cmd.id, cp.x, cp.y, cp.z, lx, ly, lz,
                                          (int)oldId, (int)newId,
                                          chunk->version.load(),
                                          chunk->dirty.load() ? "true" : "false");
                            result = res;
                        }
                    }

                } else if (cmd.verb == "chunks") {
                    char res[512];
                    std::snprintf(res, sizeof(res),
                                  "{\"ok\":true,\"id\":%lld,\"chunks\":%zu,\"solid\":%d,"
                                  "\"gpuChunks\":%d,\"uploadPending\":%d,\"totalVertices\":%lld,"
                                  "\"built\":%lld,\"dropped\":%lld,\"uploaded\":%lld,"
                                  "\"skipped\":%lld}",
                                  cmd.id, gameWorld.chunkCount(), gameWorld.solidCount(),
                                  renderer.chunkGpuCount(), renderer.uploadPending(),
                                  renderer.totalVertices(),
                                  gameWorld.builtChunks(), gameWorld.droppedChunks(),
                                  renderer.uploadedChunks(), renderer.skippedUploads());
                    result = res;

                } else if (cmd.verb == "quit") {
                    result = "{\"ok\":true,\"id\":" + std::to_string(cmd.id) + "}";
                    glfwSetWindowShouldClose(window, GLFW_TRUE);

                } else {
                    result = "{\"ok\":false,\"id\":" + std::to_string(cmd.id) +
                             ",\"error\":\"unknown_cmd\",\"verb\":\"" + cmd.verb + "\"}";
                }

                ctl.complete(cmd.id, result);
            }
        }

        // 主线程不再渲染，让出 CPU；渲染线程在独立核心上跑满帧
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    // ---------------- 收尾：先停工作线程，再停渲染器 ----------------
    // 顺序不能反：工作线程可能正往渲染器的上传队列投递数据，
    // 若先销毁渲染器，工作线程会访问已析构对象。
    ctl.stop();
    gameWorld.shutdown();
    renderer.shutdown();
    glfwDestroyWindow(window);
    glfwTerminate();

    std::printf("[exit] 正常退出\n");
    LOG_INFO << "正常退出";
    // 显式关闭日志文件：Logger 是函数内静态单例，析构顺序不确定，
    // 不显式 close_file() 时缓冲区里的内容可能不会落盘（实测日志文件 0 字节）。
    logger::Logger::instance().close_file();
    return 0;
}
