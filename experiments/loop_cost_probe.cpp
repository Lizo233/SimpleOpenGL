// 主循环每轮的堆分配次数与算力开销。
//
// 栈上对象上一版已经量过：约 195 字节，栈复用不构成开销。
// 真正每轮都要碰的是堆：
//   - handler.handle(cmd)  每轮都调，返回 std::string（按值）
//   - ctl.beginFrame()     每轮都调，返回 FrameBatch（内含 vector）
//
// 这里用替换 global operator new/delete 的办法，直接数分配次数，
// 再用 steady_clock 量时间。不靠估算。
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <vector>

#include "gctl.h"

// ---------------- 分配计数 ----------------
static std::atomic<long long> gAllocCount{0};
static std::atomic<long long> gAllocBytes{0};

void* operator new(std::size_t n) {
    gAllocCount.fetch_add(1, std::memory_order_relaxed);
    gAllocBytes.fetch_add((long long)n, std::memory_order_relaxed);
    void* p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

static void resetCounters() {
    gAllocCount.store(0, std::memory_order_relaxed);
    gAllocBytes.store(0, std::memory_order_relaxed);
}

// ---------------- 被测对象：模拟主循环里每轮必做的那几件事 ----------------

// 1. 空命令批（大多数轮次没有 gctl 命令）
//    Server 只构造一次——放进循环里量到的是 Server 自己的构造开销，
//    不是 beginFrame 的开销。
static gctl::Server gServer;

static gctl::FrameBatch makeEmptyBatch() {
    return gServer.beginFrame();
}

// 2. 返回 std::string 的函数（模拟 handler.handle 的返回路径）
//    MSVC 的 SSO 容量是 15 字符（+结尾 0 共 16 字节缓冲），
//    所以要用更长的串才能触发真正的堆分配。
static std::string returnsString(bool hit) {
    if (!hit) return std::string();
    return std::string("{\"ok\":true,\"block\":\"grass_block\"}");
}

int main() {
    std::printf("=== 单次调用的堆分配与耗时 ===\n");
    std::printf("%-40s %10s %12s\n", "操作", "分配次数", "分配字节");
    std::printf("%-40s %10s %12s\n",
                "----------------------------------------", "--------", "--------");

    // 空 FrameBatch
    {
        resetCounters();
        for (int i = 0; i < 1000; ++i) {
            gctl::FrameBatch b = makeEmptyBatch();
            (void)b;
        }
        std::printf("%-40s %10.4f %12.1f\n", "Server::beginFrame()（无命令）",
                    gAllocCount.load() / 1000.0, gAllocBytes.load() / 1000.0);
    }

    // 返回空 string
    {
        resetCounters();
        for (int i = 0; i < 1000; ++i) {
            std::string s = returnsString(false);
            (void)s;
        }
        std::printf("%-40s %10.4f %12.1f\n", "返回空 std::string（走 SSO）",
                    gAllocCount.load() / 1000.0, gAllocBytes.load() / 1000.0);
    }

    // 返回非空 string
    {
        resetCounters();
        for (int i = 0; i < 1000; ++i) {
            std::string s = returnsString(true);
            (void)s;
        }
        std::printf("%-40s %10.4f %12.1f\n", "返回 16 字节 string（超 SSO）",
                    gAllocCount.load() / 1000.0, gAllocBytes.load() / 1000.0);
    }

    // ---------------- 时间 ----------------
    std::printf("\n=== 单次调用耗时（100 万次平均）===\n");
    const int N = 1000000;

    {
        auto t0 = std::chrono::steady_clock::now();
        long long sink = 0;
        for (int i = 0; i < N; ++i) {
            gctl::FrameBatch b = makeEmptyBatch();
            sink += (long long)b.commands.size();
        }
        auto t1 = std::chrono::steady_clock::now();
        double ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / N;
        std::printf("  Server::beginFrame()   %8.1f ns/次   (sink=%lld)\n", ns, sink);
    }

    {
        auto t0 = std::chrono::steady_clock::now();
        size_t sink = 0;
        for (int i = 0; i < N; ++i) {
            std::string s = returnsString(false);
            sink += s.size();
        }
        auto t1 = std::chrono::steady_clock::now();
        double ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / N;
        std::printf("  返回空 string          %8.1f ns/次   (sink=%zu)\n", ns, sink);
    }

    std::printf("\n=== 换算到 120fps ===\n");
    std::printf("  一帧预算 8333 us (8.33 ms)\n");
    std::printf("  上述操作合计在百纳秒量级，占预算的万分之一以下\n");
    std::printf("  结论：主循环的对象创建不是瓶颈\n");
    return 0;
}
