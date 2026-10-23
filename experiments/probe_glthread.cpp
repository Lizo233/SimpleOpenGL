// probe_glthread.cpp —— 验证「GL 上下文迁移到独立渲染线程」是否可行
//
// 要回答三个问题：
//   1. 窗口在主线程创建后，能否把 GL 上下文「释放」再让另一个线程「接管」？
//   2. 渲染线程能否独立 glfwSwapBuffers（不需要主线程参与）？
//   3. 主线程被阻塞时（模拟拖拽的模态循环），渲染线程是否仍满速运行？
//
// 如果三条都成立，那么「主线程只管消息 + 渲染线程独占 GL」就是可行的，
// 而且不需要 wglShareLists（只有一个上下文，只是换了持有线程）。
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>

#include <glad/glad.h>
#include <GLFW/glfw3.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

static GLFWwindow* g_window = nullptr;
static std::atomic<bool> g_run{true};
static std::atomic<long long> g_frames{0};
static std::atomic<int> g_glError{0};
static std::atomic<bool> g_contextTaken{false};

static double nowSec() {
    static LARGE_INTEGER freq{};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)freq.QuadPart;
}

// ---------------- 渲染线程 ----------------
static void renderThreadMain() {
    // 关键一步：在渲染线程接管上下文
    glfwMakeContextCurrent(g_window);
    g_contextTaken = true;

    if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) {
        std::printf("[render] gladLoadGLLoader FAILED\n");
        std::fflush(stdout);
        return;
    }

    std::printf("[render] 上下文已在渲染线程生效\n");
    std::printf("[render] GL_VERSION  = %s\n", (const char*)glGetString(GL_VERSION));
    std::printf("[render] GL_RENDERER = %s\n", (const char*)glGetString(GL_RENDERER));
    std::fflush(stdout);

    int w = 0, h = 0;
    glfwGetFramebufferSize(g_window, &w, &h);
    glViewport(0, 0, w, h);

    // 简单清屏+交换，测吞吐
    while (g_run.load(std::memory_order_relaxed)) {
        glClearColor(0.1f, 0.2f, 0.3f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        glfwSwapBuffers(g_window);   // 交换缓冲由持有上下文的线程做

        const GLenum err = glGetError();
        if (err != GL_NO_ERROR) g_glError.store((int)err);

        g_frames.fetch_add(1, std::memory_order_relaxed);
    }

    // 退出前把上下文交还，避免主线程销毁窗口时上下文仍挂在已退出的线程上
    glfwMakeContextCurrent(nullptr);
    std::printf("[render] 已交还上下文，渲染线程退出\n");
    std::fflush(stdout);
}

int main() {
    if (!glfwInit()) {
        std::printf("glfwInit failed\n");
        return 1;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);

    g_window = glfwCreateWindow(640, 480, "GL thread probe", nullptr, nullptr);
    if (!g_window) {
        std::printf("glfwCreateWindow failed\n");
        glfwTerminate();
        return 1;
    }

    // 主线程此刻持有上下文（GLFW 创建时自动 current），立即释放，
    // 这样渲染线程才能接管。必须先释放，否则「同一上下文在两个线程 current」是未定义行为。
    glfwMakeContextCurrent(nullptr);

    std::thread renderThread(renderThreadMain);

    // 等渲染线程真正拿到上下文
    while (!g_contextTaken.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    // ---- 阶段 1：主线程正常泵消息 ----
    long long f0 = g_frames.load();
    double t0 = nowSec();
    while (nowSec() - t0 < 1.0) {
        glfwPollEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    long long f1 = g_frames.load();
    double t1 = nowSec();
    const double fps1 = (double)(f1 - f0) / (t1 - t0);

    // ---- 阶段 2：主线程被完全阻塞 2 秒（模拟拖拽的模态循环，不泵消息）----
    long long f2 = g_frames.load();
    double t2 = nowSec();
    std::this_thread::sleep_for(std::chrono::seconds(2));   // 主线程卡住，不 pollEvents
    long long f3 = g_frames.load();
    double t3 = nowSec();
    const double fps2 = (double)(f3 - f2) / (t3 - t2);

    std::printf("\n========== 结果 ==========\n");
    std::printf("[phase1] 主线程正常泵消息      %.2f s -> %lld 帧，%.1f fps\n", t1 - t0, f1 - f0, fps1);
    std::printf("[phase2] 主线程完全阻塞(模拟拖拽) %.2f s -> %lld 帧，%.1f fps\n", t3 - t2, f3 - f2, fps2);
    std::printf("[结论] 渲染线程是否不受主线程阻塞影响: %s\n", (fps2 > fps1 * 0.5) ? "是（保持运转）" : "否（被拖慢）");
    std::printf("[结论] GL 错误码: 0x%X (%s)\n", g_glError.load(), g_glError.load() == 0 ? "无错误" : "有错误");
    std::printf("==========================\n");
    std::fflush(stdout);

    // ---- 收尾：先停渲染线程，再销毁窗口 ----
    g_run.store(false);
    renderThread.join();
    glfwDestroyWindow(g_window);
    glfwTerminate();

    std::printf("[exit] 正常退出\n");
    return 0;
}
