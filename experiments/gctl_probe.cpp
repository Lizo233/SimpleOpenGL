// gctl 性能探针：量化一条 gctl 命令的时间、CPU 周期和链路分段。
//
// 口径分四段（不混算，全部用 QueryPerformanceCounter 同一时钟 + __rdtsc 周期）：
//   send->seen  : 客户端发出 -> 主线程 beginFrame 取到（回环 TCP + 队列 + 调度等待）
//   seen->done  : 主线程解析/执行/拼 JSON（真正的"命令处理"成本）
//   done->recv  : complete -> 客户端 recv 收到整行（回包 TCP + 条件变量唤醒）
//   rtt         : 客户端 send -> recv（端到端）
//
// 说明：
//  - TSC 频率先用 QPC 标定，不假设 CPU 标称频率。
//  - 指令条数（retired instructions）在默认 Windows 用户态没有可靠计数来源，
//    本探针不报指令数，只报时间 + 周期；换算口径见输出。
//  - 真实游戏进程里渲染线程调了 timeBeginPeriod(1)，所以 1ms sleep 实际约 1ms；
//    本探针用 timeBeginPeriod(1) 模拟这一点（否则 Windows 默认 15.6ms 粒度）。
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <intrin.h>
#include <xmmintrin.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "gctl.h"

static long long gQpcFreq = 0;

static long long qpcNow() {
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}

static double msBetween(long long a, long long b) {
    return 1000.0 * (double)(b - a) / (double)gQpcFreq;
}

struct Sample {
    double queueMs = 0.0;   // send -> seen
    double handleMs = 0.0;  // seen -> done
    double backMs = 0.0;    // done -> recv
    double rttMs = 0.0;     // send -> recv
    long long queueCycles = 0;
    long long handleCycles = 0;
    long long backCycles = 0;
    long long rttCycles = 0;
    int bytes = 0;
};

struct Stats {
    double avg = 0, p50 = 0, p95 = 0, mx = 0;
};

static Stats summarize(std::vector<double> v) {
    Stats st{};
    if (v.empty()) return st;
    double sum = 0;
    for (double x : v) sum += x;
    st.avg = sum / v.size();
    std::sort(v.begin(), v.end());
    st.p50 = v[v.size() / 2];
    st.p95 = v[(size_t)(v.size() * 0.95)];
    st.mx = v.back();
    return st;
}

static void row(const char* label, const std::vector<Sample>& ss,
                double Sample::* timeField, long long Sample::* cycField) {
    std::vector<double> t, c;
    for (const auto& s : ss) {
        t.push_back(s.*timeField);
        c.push_back((double)(s.*cycField));
    }
    const Stats a = summarize(t), b = summarize(c);
    std::printf("  %-12s  avg=%8.4f ms  p50=%8.4f  p95=%8.4f  max=%8.4f"
                "  | cycles avg=%10.0f p95=%10.0f\n",
                label, a.avg, a.p50, a.p95, a.mx, b.avg, b.p95);
}

static SOCKET connectTo(int port) {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return s;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (::connect(s, (sockaddr*)&addr, sizeof(addr)) != 0) {
        ::closesocket(s);
        return INVALID_SOCKET;
    }
    DWORD to = 3000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof(to));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&to, sizeof(to));
    return s;
}

static bool sendLine(SOCKET s, const std::string& line) {
    int n = ::send(s, line.c_str(), (int)line.size(), 0);
    return n == (int)line.size();
}

static bool recvLine(SOCKET s, std::string& out) {
    out.clear();
    char buf[4096];
    for (;;) {
        int n = ::recv(s, buf, sizeof(buf), 0);
        if (n <= 0) return false;
        out.append(buf, (size_t)n);
        if (out.find('\n') != std::string::npos) {
            while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
            return true;
        }
    }
}

// 模拟各命令的响应（与真实 gctl 响应字节数量级一致）
static std::string mockState(long long id);

static std::string mockResp(const std::string& verb, long long id) {
    if (verb == "setblock") return "{\"ok\":true}";
    if (verb == "input")    return "{\"ok\":true}";
    if (verb == "blocks") {
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "{\"ok\":true,\"id\":%lld,\"chunks\":26301,\"emptyChunks\":22582,"
                      "\"solidBlocks\":13209288,\"dirtyChunks\":0}", id);
        return buf;
    }
    if (verb == "chunks") {
        char buf[512];
        std::snprintf(buf, sizeof(buf),
                      "{\"ok\":true,\"id\":%lld,\"chunks\":26301,\"loaded\":26301,"
                      "\"drawn\":2044,\"gpu\":2044,\"verts\":3586200,"
                      "\"dataMB\":82.1,\"vertexMB\":41.1}", id);
        return buf;
    }
    if (verb == "pick") return "{\"ok\":true,\"id\":1,\"hit\":false}";
    return mockState(id);
}

// 与真实 gctl state 同量级的响应（约 430 字节）。
static std::string mockState(long long id) {
    char buf[768];
    std::snprintf(buf, sizeof(buf),
                  "{\"ok\":true,\"id\":%lld,\"fps\":120.00,\"frame\":1041,\"angle\":43.89,"
                  "\"speed\":45.00,\"mainLoops\":1252,\"moveSpeed\":3.00,\"speedScale\":1.0000,"
                  "\"effectiveSpeed\":3.000,\"debugcube\":true,"
                  "\"input\":{\"fwd\":0,\"back\":0,\"left\":0,\"right\":0,\"up\":0,\"down\":0,"
                  "\"fast\":0,\"captured\":0},"
                  "\"cam\":{\"yaw\":-3.7200,\"pitch\":-11.0400,\"roll\":0.0000,"
                  "\"x\":-32.1128,\"y\":61.0000,\"z\":6.1157,\"eyeY\":62.6200,"
                  "\"vy\":0.000,\"onGround\":true,\"fly\":false},"
                  "\"menu\":{\"open\":false,\"screen\":\"none\",\"cursor\":0,\"scroll\":0,"
                  "\"blocksGameplay\":false}}",
                  id);
    return buf;
}

int main(int argc, char** argv) {
    const int N = argc > 1 ? std::atoi(argv[1]) : 500;
    const int mode = argc > 2 ? std::atoi(argv[2]) : 1;   // 1=sleep 1ms, 0=busy
    const std::string verb = argc > 3 ? argv[3] : "state";
    const bool idleSleep = (mode != 0);
    const char* label = idleSleep ? "主循环 sleep 1ms（timeBeginPeriod(1)，模拟真实节奏）"
                                  : "主循环忙等（只测纯处理成本，不含调度等待）";

    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    gQpcFreq = f.QuadPart;

    ::timeBeginPeriod(1);

    const long long t0 = qpcNow();
    const long long c0 = __rdtsc();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const long long t1 = qpcNow();
    const long long c1 = __rdtsc();
    const double tscHz = (double)(c1 - c0) / ((double)(t1 - t0) / (double)gQpcFreq);
    std::printf("QPC=%.3f MHz, TSC 实测=%.3f MHz（%.2f cycles/ns）\n",
                (double)gQpcFreq / 1e6, tscHz / 1e6, tscHz / 1e9);
    std::printf("模式: %s；样本 %d 条；响应约 430 字节\n", label, N);

    gctl::Server srv;
    if (!srv.start(true, ".local/work")) {
        std::printf("gctl::Server 启动失败\n");
        return 1;
    }
    const int port = srv.port();

    std::atomic<bool> quit{false};
    // 按命令 id 存四段时刻（QPC + TSC 各一份）
    std::vector<long long> seenQ(N + 1), seenC(N + 1), doneQ(N + 1), doneC(N + 1);
    std::atomic<int> processed{0};

    std::thread loop([&]() {
        for (;;) {
            if (quit.load(std::memory_order_relaxed)) break;
            gctl::FrameBatch batch = srv.beginFrame();
            if (batch.commands.empty()) {
                if (idleSleep) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                else _mm_pause();
                continue;
            }
            for (const auto& cmd : batch.commands) {
                const long long hs = qpcNow();
                const long long hc = __rdtsc();
                const int idx = (int)cmd.id;
                if (idx >= 0 && idx <= N) {
                    seenQ[idx] = hs;
                    seenC[idx] = hc;
                }

                std::string result = mockResp(cmd.verb, cmd.id);

                const long long he = qpcNow();
                const long long hce = __rdtsc();
                if (idx >= 0 && idx <= N) {
                    doneQ[idx] = he;
                    doneC[idx] = hce;
                }
                srv.complete(cmd.id, result);
                processed.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });

    SOCKET s = connectTo(port);
    if (s == INVALID_SOCKET) { std::printf("connect 失败\n"); return 1; }

    // 预热（不计入样本）
    for (int i = 0; i < 20; ++i) {
        const std::string line = "{\"id\":1,\"cmd\":\"state\"}\n";
        sendLine(s, line);
        std::string r;
        recvLine(s, r);
    }

    std::vector<long long> sendQ(N + 1), sendC(N + 1), recvQ(N + 1), recvC(N + 1);
    std::vector<Sample> samples(N);
    int okCount = 0;
    for (int i = 0; i < N; ++i) {
        const int id = i + 1;
        const std::string line = "{\"id\":" + std::to_string(id) +
                                 ",\"cmd\":\"" + verb + "\"}\n";
        const long long sq = qpcNow();
        const long long sc = __rdtsc();
        if (!sendLine(s, line)) { std::printf("send 失败 i=%d\n", i); break; }
        std::string resp;
        if (!recvLine(s, resp)) { std::printf("recv 失败 i=%d\n", i); break; }
        const long long rq = qpcNow();
        const long long rc = __rdtsc();
        sendQ[id] = sq; sendC[id] = sc; recvQ[id] = rq; recvC[id] = rc;
        samples[i].bytes = (int)resp.size();
        ++okCount;
    }
    quit = true;
    srv.stop();
    if (loop.joinable()) loop.join();
    closesocket(s);
    WSACleanup();

    std::printf("成功 %d / %d 条（server processed=%d）\n", okCount, N,
                processed.load());
    for (int i = 0; i < okCount; ++i) {
        const int id = i + 1;
        Sample& sm = samples[i];
        sm.queueMs = msBetween(sendQ[id], seenQ[id]);
        sm.handleMs = msBetween(seenQ[id], doneQ[id]);
        sm.backMs = msBetween(doneQ[id], recvQ[id]);
        sm.rttMs = msBetween(sendQ[id], recvQ[id]);
        sm.queueCycles = seenC[id] - sendC[id];
        sm.handleCycles = doneC[id] - seenC[id];
        sm.backCycles = recvC[id] - doneC[id];
        sm.rttCycles = recvC[id] - sendC[id];
    }

    std::printf("\n=== 分段耗时（%zu 条，单位 ms；周期为 TSC）===\n", (size_t)okCount);
    row("rtt", samples, &Sample::rttMs, &Sample::rttCycles);
    row("send->seen", samples, &Sample::queueMs, &Sample::queueCycles);
    row("seen->done", samples, &Sample::handleMs, &Sample::handleCycles);
    row("done->recv", samples, &Sample::backMs, &Sample::backCycles);
    std::printf("  响应字节=%d\n", samples[0].bytes);
    // 周期换算：TSC 2.495 GHz 下 1 ms = 2,495,000 cycles；按 CPU 主频 2.5 GHz 标称
    // 单条 gctl 命令的 cpu 时间 ≈ handle cycles / TSC 频率。
    std::printf("  换算: handle 周期 / TSC 频率 = cpu 时间；主频 4.3GHz 时 busy 周期/4.3 = ns\n");

    ::timeEndPeriod(1);
    return 0;
}

