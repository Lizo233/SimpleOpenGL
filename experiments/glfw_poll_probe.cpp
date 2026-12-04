// 用裸 GLFW 复现「每个鼠标事件 1.7ms」——把 GLFW 从游戏里隔离出来。
//
// 游戏里实测：glfwPollEvents 每处理一个鼠标事件要 1.7~2.0ms，
// 但我们自己的 onCursor 只花 0.000ms。中间这 1.7ms 到底在哪？
//
// 这个探针建一个和游戏一样的窗口（GLFW_CURSOR_DISABLED），
// 用 PostMessage 灌入 WM_MOUSEMOVE，然后测 glfwPollEvents 的耗时。
//
// 三种场景对照：
//   1. 光标 NORMAL + 灌 WM_MOUSEMOVE
//   2. 光标 DISABLED + 灌 WM_MOUSEMOVE   <- 游戏用的就是这个
//   3. 光标 DISABLED + RAW_MOUSE_MOTION
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <windows.h>
#include <cstdio>
#include <chrono>

static long long gCursorEvents = 0;

static void onCursor(GLFWwindow*, double, double) { ++gCursorEvents; }

static double pumpOnce() {
    auto t0 = std::chrono::steady_clock::now();
    glfwPollEvents();
    auto t1 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(t1 - t0).count();
}

int main() {
    if (!glfwInit()) { std::printf("glfwInit 失败\n"); return 1; }
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_VISIBLE, GLFW_TRUE);

    GLFWwindow* w = glfwCreateWindow(1280, 720, "glfw_probe", nullptr, nullptr);
    if (!w) { std::printf("建窗口失败\n"); glfwTerminate(); return 1; }
    glfwMakeContextCurrent(w);
    glfwSwapInterval(0);
    glfwSetCursorPosCallback(w, onCursor);

    HWND hwnd = glfwGetWin32Window(w);
    RECT rc; GetClientRect(hwnd, &rc);
    const int cx = (rc.right - rc.left) / 2;
    const int cy = (rc.bottom - rc.top) / 2;

    std::printf("raw motion 支持: %s\n\n",
                glfwRawMouseMotionSupported() ? "是" : "否");

    struct Case { const char* name; int mode; bool raw; };
    const Case cases[] = {
        { "1 光标 NORMAL   灌事件", GLFW_CURSOR_NORMAL,   false },
        { "2 光标 DISABLED 灌事件", GLFW_CURSOR_DISABLED, false },
        { "3 DISABLED + RAW     ", GLFW_CURSOR_DISABLED, true  },
    };

    const int N = 300;
    for (const auto& c : cases) {
        glfwSetInputMode(w, GLFW_CURSOR, c.mode);
        if (c.mode == GLFW_CURSOR_DISABLED && glfwRawMouseMotionSupported()) {
            glfwSetInputMode(w, GLFW_RAW_MOUSE_MOTION, c.raw ? GLFW_TRUE : GLFW_FALSE);
        }

        // 先把队列清空，避免上一轮残留
        for (int i = 0; i < 20; ++i) glfwPollEvents();
        gCursorEvents = 0;

        // 逐条灌入并立即泵，模拟「一次 poll 处理一个事件」
        double total = 0.0;
        for (int i = 0; i < N; ++i) {
            // 位置故意在中心附近抖动 1 像素，模拟真实的光标位移
            int px = cx + (i % 3) - 1;
            int py = cy + ((i / 3) % 3) - 1;
            PostMessageA(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(px, py));
            total += pumpOnce();
        }
        std::printf("%s : %8.1f ms 泵 %d 次，回调 %lld 次，每次 %.4f ms\n",
                    c.name, total, N, gCursorEvents, total / N);
    }

    glfwDestroyWindow(w);
    glfwTerminate();
    return 0;
}
