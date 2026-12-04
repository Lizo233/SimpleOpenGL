// 测量「把光标拽回窗口中心」这一次系统调用到底要多久。
//
// 背景：GLFW 在 GLFW_CURSOR_DISABLED 模式下，每收到一次 WM_MOUSEMOVE
// 就要 SetCursorPos 把光标拖回窗口中心，否则光标会跑出窗口。
// 如果 SetCursorPos 在本机需要 ~2ms，那 1000Hz 鼠标每帧就能把主线程堵死。
//
// 这个探针不依赖游戏、不依赖 GLFW 的回调链，只测 Win32 本身。
#include <windows.h>
#include <cstdio>
#include <chrono>

static LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(h, m, w, l);
}

int main() {
    WNDCLASSA wc = {};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "probe";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowA("probe", "probe", WS_OVERLAPPEDWINDOW,
                              100, 100, 800, 600, nullptr, nullptr,
                              GetModuleHandleA(nullptr), nullptr);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    RECT rc;
    GetClientRect(hwnd, &rc);
    POINT center{ (rc.right - rc.left) / 2, (rc.bottom - rc.top) / 2 };
    ClientToScreen(hwnd, &center);

    const int N = 500;

    // --- A：空循环基线（GetCursorPos 只读，不移动光标） ---
    {
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < N; ++i) {
            POINT p;
            GetCursorPos(&p);
        }
        auto t1 = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        std::printf("A GetCursorPos x%d      : %8.2f ms  每次 %.4f ms\n", N, ms, ms / N);
    }

    // --- B：SetCursorPos 到同一个点（真正的重定心动作） ---
    {
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < N; ++i) {
            SetCursorPos(center.x, center.y);
        }
        auto t1 = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        std::printf("B SetCursorPos x%d      : %8.2f ms  每次 %.4f ms\n", N, ms, ms / N);
    }

    // --- C：SetCursorPos 交替挪动 1 像素（模拟真实光标位移后重定心） ---
    {
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < N; ++i) {
            SetCursorPos(center.x + (i & 1), center.y);
        }
        auto t1 = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        std::printf("C SetCursorPos 交替 x%d : %8.2f ms  每次 %.4f ms\n", N, ms, ms / N);
    }

    // --- D：Pump 消息（模拟 glfwPollEvents 处理 WM_MOUSEMOVE） ---
    {
        auto t0 = std::chrono::steady_clock::now();
        int seen = 0;
        for (int i = 0; i < N; ++i) {
            PostMessageA(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(center.x, center.y));
            MSG msg;
            while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageA(&msg);
                ++seen;
            }
        }
        auto t1 = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        std::printf("D PostMessage+Pump x%d  : %8.2f ms  每次 %.4f ms  (处理 %d 条)\n",
                    N, ms, ms / N, seen);
    }

    // --- E：SetForegroundWindow 相关 —— 顺带看窗口是否被判定为活跃 ---
    std::printf("是否前台窗口: %s\n", GetForegroundWindow() == hwnd ? "是" : "否");

    DestroyWindow(hwnd);
    return 0;
}
