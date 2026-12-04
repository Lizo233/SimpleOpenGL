// 决定性实验：glfwPollEvents 的 1.7ms 是「我们自己慢」还是「被抢了 CPU」？
//
// 上一版探针（无竞争）实测每事件 0.0156ms，比游戏内 1.743ms 小 111 倍。
// 游戏里与探针唯一的区别是：游戏还有一个 240fps 的渲染线程在抢 CPU。
//
// 假说：glfwPollEvents 里的 1.7ms 是**被抢占**，不是真的在执行。
// 它是个会进内核/让出 CPU 的调用，主线程在里面被渲染线程挤掉，
// 墙钟时间就把「排队等 CPU」也算进去了。
//
// 验证：在同一个探针里开 N 个忙等线程，看每事件耗时怎么变。
// 若耗时随忙等线程数大幅上升 -> 假说成立。
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

static long long gCursorEvents = 0;
static void onCursor(GLFWwindow*, double, double) { ++gCursorEvents; }

static std::atomic<bool> gStop{ false };

// 忙等线程：模拟渲染线程持续吃 CPU
static void spinThread() {
    volatile unsigned long long x = 0;
    while (!gStop.load(std::memory_order_relaxed)) {
        for (int i = 0; i < 2000; ++i) x += i * 3ull;
    }
}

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

    GLFWwindow* w = glfwCreateWindow(1280, 720, "contention_probe", nullptr, nullptr);
    if (!w) { std::printf("建窗口失败\n"); glfwTerminate(); return 1; }
    glfwMakeContextCurrent(w);
    glfwSwapInterval(0);
    glfwSetCursorPosCallback(w, onCursor);
    glfwSetInputMode(w, GLFW_CURSOR, GLFW_CURSOR_DISABLED);

    HWND hwnd = glfwGetWin32Window(w);
    RECT rc; GetClientRect(hwnd, &rc);
    const int cx = (rc.right - rc.left) / 2;
    const int cy = (rc.bottom - rc.top) / 2;

    unsigned hw = std::thread::hardware_concurrency();
    std::printf("逻辑核心数: %u\n\n", hw);
    std::printf("忙等线程数   每事件耗时      相对无竞争\n");
    std::printf("------------  -------------   ----------\n");

    const int N = 300;
    double baseline = 0.0;
    std::vector<std::thread> workers;

    for (int nSpin = 0; nSpin <= 8; nSpin += 2) {
        workers.clear();
        gStop.store(false);
        for (int i = 0; i < nSpin; ++i) workers.emplace_back(spinThread);

        // 让忙等线程先跑起来，进入稳态
        std::this_thread::sleep_for(std::chrono::milliseconds(80));

        gCursorEvents = 0;
        double total = 0.0;
        for (int i = 0; i < N; ++i) {
            int px = cx + (i % 3) - 1;
            int py = cy + ((i / 3) % 3) - 1;
            PostMessageA(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(px, py));
            total += pumpOnce();
        }
        double per = total / N;
        if (nSpin == 0) baseline = per;
        std::printf("%12d  %10.4f ms   %7.1fx\n", nSpin, per, baseline / per);
        (void)baseline;

        gStop.store(true);
        for (auto& t : workers) t.join();
    }

    glfwDestroyWindow(w);
    glfwTerminate();
    return 0;
}
