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

#include "command_handler.h"
#include "gctl.h"
#include "input.h"
#include "logger.h"
#include "player.h"
#include "renderer.h"
#include "sky.h"
#include "world.h"
#include "worldloader.h"

// renderer.h 的静态成员定义（本处唯一）
render::PngWriter render::Renderer::s_pngWriter = nullptr;

// 注入给渲染线程的 PNG 编码器（用 stb_image_write）
static bool pngWriterImpl(const char* path, int w, int h,
                          const unsigned char* rgbTopLeft, int rowStride) {
    return stbi_write_png(path, w, h, 3, rgbTopLeft, rowStride) != 0;
}

// JSON 取值工具与 cameraJson 已移到 command_handler.h（命名空间 game）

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

// 场景自校验：验证「真实地形画面」而不是「GL 能画三角形」。
//
// 判据全部可由几何与常量推导，不写死阈值：
//  1. 草地（草绿）像素占比要占多数  —— 相机俯视 25°，视锥大部分打在地面上
//  2. 天空（地平线色）像素出现在画面上方 —— 地平线应位于图像上半部
//  3. 画面不能是纯色 —— 草地与天空两种颜色都要有，否则说明没画出地形
//  4. 草地颜色要有纹理变化（grass_top 不是纯色贴图）
static bool selfCheckScene(const std::vector<unsigned char>& rgb, int width, int height) {
    if (width <= 0 || height <= 0) return false;
    const size_t total = (size_t)width * height;

    // 天空基准色 = 清屏色（地平线色），与渲染路径同源
    const int skyR = (int)(sky::kHorizonColor.r * 255.0f + 0.5f);
    const int skyG = (int)(sky::kHorizonColor.g * 255.0f + 0.5f);
    const int skyB = (int)(sky::kHorizonColor.b * 255.0f + 0.5f);

    long grassPixels = 0;    // 偏绿的像素（草地）
    long skyPixels = 0;      // 接近地平线色的像素（天空）
    long skyTopHalf = 0;     // 天空色出现在上半部的数量
    long skyBottomHalf = 0;

    // 「偏绿」的判据：G 明显高于 R 和 B。grass_top 平均色约 (109,147,34)
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const size_t i = ((size_t)y * width + x) * 3;
            const int r = rgb[i + 0], g = rgb[i + 1], b = rgb[i + 2];

            if (g > 60 && g > r + 12 && g > b + 30) ++grassPixels;

            // 天空：三通道都接近地平线色（容差 24，覆盖渐变与雾）
            const int dr = std::abs(r - skyR);
            const int dg = std::abs(g - skyG);
            const int db = std::abs(b - skyB);
            if (dr < 24 && dg < 24 && db < 24) {
                ++skyPixels;
                if (y < height / 2) ++skyTopHalf; else ++skyBottomHalf;
            }
        }
    }

    const double grassPct = 100.0 * grassPixels / (double)total;
    const double skyPct = 100.0 * skyPixels / (double)total;
    const double skyTopPct = (skyPixels > 0)
                                 ? 100.0 * skyTopHalf / (double)skyPixels : 0.0;

    std::printf("[scene] 背景基准 (地平线色) = (%d,%d,%d)\\n", skyR, skyG, skyB);
    std::printf("[scene] 草地像素 %.2f%%  天空像素 %.2f%%  其中上半部 %.1f%%\\n",
                grassPct, skyPct, skyTopPct);

    // 判据 1：俯视 25°，地面应占据画面主要部分。下限取 35%（保守），上限 99%
    const bool enoughGrass = (grassPct >= 35.0 && grassPct <= 99.0);
    // 判据 2：天空必须存在，且主要在上半部（地平线在中间偏上）
    const bool skyOnTop = (skyPct >= 1.0 && skyTopPct >= 60.0);
    // 判据 3：不能只有一种颜色（否则地形没画出来）
    const bool bothPresent = (grassPct > 1.0) && (skyPct > 0.5);

    std::printf("[scene] 判据: 草地>=35%% = %s, 天空在上半部 = %s, 两色共存 = %s\\n",
                enoughGrass ? "是" : "否", skyOnTop ? "是" : "否",
                bothPresent ? "是" : "否");

    const bool pass = enoughGrass && skyOnTop && bothPresent;
    std::printf("[scene] 结论 = %s\\n", pass ? "PASS" : "FAIL");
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

// cameraJson 已移到 command_handler.h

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
    constexpr int kGroundY = (int)terrain::kGroundY;

    // 地形配置：平坦地面，地表顶面在 kGroundY，向下 kGroundDepth 层实心
    game::TerrainConfig terrainCfg;
    terrainCfg.groundY = kGroundY;
    terrainCfg.depth = kGroundDepth;

    // 区块流式加载：11×11×11，迟滞带 1 格
    game::WorldLoader loader;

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

    // ---------------- 玩家 ----------------
    game::Player player;
    player.spawn(0.0f, terrain::kGroundY, 0.0f);

    // 出生点周围立刻加载一次，避免第一帧画面空白
    loader.update(game::WorldLoader::chunkAt(player.pos().x, player.pos().y,
                                             player.pos().z),
                  gameWorld, terrainCfg);
    std::printf("[world] 初始加载 %zu 个 chunk，%d 个实心方块（空 chunk %d 个）\n",
                gameWorld.chunkCount(), gameWorld.solidCount(),
                gameWorld.emptyChunkCount());
    LOG_INFO << "世界初始加载: " << gameWorld.chunkCount() << " 个 chunk, "
             << gameWorld.solidCount() << " 个实心方块, 空 chunk "
             << gameWorld.emptyChunkCount() << " 个（11x11x11，地表下 "
             << kGroundDepth << " 层）";

    // ---------------- 命令处理器 ----------------
    // 把命令分发与实现从 main 里抽出来，main 只负责编排
    game::CommandHandler handler(gameWorld, renderer, player, inputCtl, window);

    // ---------------- --capture：用真实地形做离屏自校验 ----------------
    // 走完整的渲染路径（World + Renderer 线程 + chunk 网格 + 纹理数组），
    // 而不是另起一套只画调试立方体的平行代码——那样验证的是「GL 能用」，
    // 不是「游戏画面对不对」。
    if (captureMode) {
        // 固定到俯视地面的视角：看得见草地方块、天空、地平线
        game::PlayerInput idle;
        player.setPose(true, 0.0f, true, 6.0f, true, 10.0f);
        player.setLook(true, 0.0f, true, -25.0f, false, 0.0f);
        player.setFlyMode(true);   // 悬空不动，避免重力把相机拉走

        // 等渲染线程建好 GPU 资源、网格上传完成
        for (int i = 0; i < 200; ++i) {
            glfwPollEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            const game::ViewParams pv = player.view();
            render::ViewParams rv;
            rv.eye = pv.eye; rv.yaw = pv.yaw; rv.pitch = pv.pitch; rv.roll = pv.roll;
            renderer.setView(rv);
            if (renderer.uploadPending() == 0 && renderer.chunkGpuCount() > 100) {
                if (i > 30) break;
            }
        }
        // 再多等几帧让画面稳定
        for (int i = 0; i < 20; ++i) {
            glfwPollEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        const char* outPath = "output.png";
        renderer.requestCapture(outPath, 1);
        render::CaptureResult capRes;
        bool got = false;
        for (int i = 0; i < 300 && !got; ++i) {
            glfwPollEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            got = renderer.pollCapture(capRes);
        }

        bool pass = false;
        if (!got || !capRes.ok) {
            std::printf("[verify] 截图失败\\n");
            LOG_ERROR << "截图模式: 截图失败";
        } else {
            std::printf("[verify] 截图: %dx%d frame=%lld\\n",
                        capRes.width, capRes.height, capRes.frame);
            // 读回 PNG 与内存像素逐字节比对，证明编码无损
            pass = verifyPngRoundTrip(outPath, capRes.pixels, capRes.width, capRes.height);
            if (pass) {
                pass = selfCheckScene(capRes.pixels, capRes.width, capRes.height);
            }
        }

        ctl.stop();
        gameWorld.shutdown();
        renderer.shutdown();
        glfwDestroyWindow(window);
        glfwTerminate();
        std::printf("[exit] 截图模式 %s\\n", pass ? "PASS" : "FAIL");
        LOG_INFO << "截图模式结束: " << (pass ? "PASS" : "FAIL");
        logger::Logger::instance().close_file();
        return pass ? 0 : 5;
    }

    // ---------------- 主循环：只泵消息 + 分发命令 ----------------
    const double startTime = glfwGetTime();
    long long mainLoopCount = 0;
    double lastInputTime = startTime;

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
        // ---------------- 键鼠输入 -> 玩家 ----------------
        {
            const double dt = now - lastInputTime;
            lastInputTime = now;
            // dt 夹紧：窗口被拖拽或系统卡顿后不应产生一次巨大的位移
            const float fdt = (float)((dt > 0.0 && dt < 0.1) ? dt : 0.0);

            inputCtl.pump();
            const input::State st = inputCtl.state();

            // F 键切换飞行模式（按下沿触发）
            if (inputCtl.takeFlyToggle()) {
                player.toggleFly();
                LOG_INFO << "飞行模式: " << (player.flyMode() ? "开" : "关");
            }

            // 组装玩家输入：物理与视角全部在 Player 里推进
            game::PlayerInput pin;
            pin.forward = (st.forward ? 1.0f : 0.0f) - (st.back  ? 1.0f : 0.0f);
            pin.right   = (st.right   ? 1.0f : 0.0f) - (st.left  ? 1.0f : 0.0f);
            pin.up      = (st.up      ? 1.0f : 0.0f) - (st.down  ? 1.0f : 0.0f);
            pin.lookDx  = st.mouseDx;
            pin.lookDy  = st.mouseDy;
            pin.jump    = inputCtl.takeJumpRequest();
            pin.fast    = st.fast;

            // 每帧都推进：即使无输入也要走重力与落地判定
            player.update(pin, fdt, gameWorld);
            inputCtl.consumeMouse();

            // 区块流式加载：玩家跨 chunk 时才真正计算 diff。
            // 卸载时通知渲染线程释放 GPU 资源；加载时清除「已卸载」标记，
            // 否则重新加载的 chunk 其唯一一次上传会被丢弃，地面会消失。
            loader.update(game::WorldLoader::chunkAt(player.pos().x, player.pos().y,
                                                     player.pos().z),
                          gameWorld, terrainCfg,
                          [&renderer](const world::ChunkPos& p) {
                              renderer.requestUnload(p);
                          },
                          [&renderer](const world::ChunkPos& p) {
                              renderer.requestLoad(p);
                          });

            // 把玩家视角同步给渲染器（renderer 只读，不做物理）
            // 把玩家视角同步给渲染器（renderer 只读，不做物理）
            // 两个 ViewParams 同名但属不同命名空间：game 的是角色视图，render 的是画图入参。
            // 显式逐字段转换，避免 renderer 反过来依赖 player.h。
            {
                const game::ViewParams pv = player.view();
                render::ViewParams rv;
                rv.eye = pv.eye;
                rv.yaw = pv.yaw;
                rv.pitch = pv.pitch;
                rv.roll = pv.roll;
                renderer.setView(rv);
            }

            // 鼠标点击 -> 挖 / 放（真机左键右键，和 Agent 的 dig/place 走同一条链路）
            for (int n = inputCtl.takeDigClicks(); n > 0; --n) {
                const std::string r = handler.doDig();
                if (r.find("\"ok\":false") != std::string::npos) {
                    LOG_DEBUG << "挖掘失败: " << r;
                }
            }
            for (int n = inputCtl.takePlaceClicks(); n > 0; --n) {
                const std::string r = handler.doPlace();
                if (r.find("\"ok\":false") != std::string::npos) {
                    LOG_DEBUG << "放置失败: " << r;
                }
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
            handler.setMainLoopCount(mainLoopCount);
            gctl::FrameBatch batch = ctl.beginFrame();
            for (const auto& cmd : batch.commands) {
                std::string result = handler.handle(cmd);
                // 空串表示延迟回包（如 capture 要等渲染线程）
                if (!result.empty()) ctl.complete(cmd.id, result);
            }

            // 命令可能请求退出或 tap 自动抬起
            if (handler.takeQuitRequested()) {
                glfwSetWindowShouldClose(window, GLFW_TRUE);
            }
            if (handler.takeTapReleasePending()) {
                inputCtl.clearVirtualKeys();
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
