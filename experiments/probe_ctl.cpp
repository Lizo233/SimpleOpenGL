// 探针：验证「程序内 TCP 控制通道 + 同一二进制兼任客户端」在本机沙箱是否可行
// 不是最终设计，只回答一个问题：127.0.0.1 的监听/连接/往返延迟是否可用
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>

#pragma comment(lib, "ws2_32.lib")

static int runServer(int port) {
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) { std::printf("[server] socket failed %d\n", WSAGetLastError()); return 1; }

    // 允许重绑，避免上次残留导致 TIME_WAIT 失败
    int yes = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (bind(ls, (sockaddr*)&addr, sizeof(addr)) != 0) {
        std::printf("[server] bind failed %d\n", WSAGetLastError());
        return 1;
    }
    if (listen(ls, 8) != 0) {
        std::printf("[server] listen failed %d\n", WSAGetLastError());
        return 1;
    }

    // 回读实际端口：真实设计里应写进 game.port 文件供 agent 发现
    sockaddr_in got{};
    int gotLen = sizeof(got);
    getsockname(ls, (sockaddr*)&got, &gotLen);
    std::printf("[server] listening 127.0.0.1:%d\n", ntohs(got.sin_port));
    std::fflush(stdout);

    for (;;) {
        SOCKET c = accept(ls, nullptr, nullptr);
        if (c == INVALID_SOCKET) break;

        char buf[4096];
        int n = recv(c, buf, sizeof(buf) - 1, 0);
        if (n <= 0) { closesocket(c); continue; }
        buf[n] = 0;
        for (int i = 0; i < n; ++i) {
            if (buf[i] == '\r' || buf[i] == '\n') { buf[i] = 0; break; }
        }

        std::printf("[server] recv: %s\n", buf);
        std::fflush(stdout);

        char resp[8192];
        std::snprintf(resp, sizeof(resp),
                      "{\"ok\":true,\"echo\":\"%s\",\"frame\":123,\"cam\":{\"yaw\":30.0,\"pitch\":-10.0}}\n",
                      buf);
        send(c, resp, (int)std::strlen(resp), 0);
        closesocket(c);

        if (std::strcmp(buf, "quit") == 0) break;
    }

    closesocket(ls);
    std::printf("[server] bye\n");
    return 0;
}

static int runClient(int port, const char* msg) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) { std::printf("[client] socket failed %d\n", WSAGetLastError()); return 1; }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    if (connect(s, (sockaddr*)&addr, sizeof(addr)) != 0) {
        std::printf("[client] connect failed %d\n", WSAGetLastError());
        closesocket(s);
        return 1;
    }

    std::string line = std::string(msg) + "\n";
    send(s, line.c_str(), (int)line.size(), 0);

    char buf[8192];
    int n = recv(s, buf, sizeof(buf) - 1, 0);
    QueryPerformanceCounter(&t1);

    if (n > 0) { buf[n] = 0; std::printf("[client] resp: %s", buf); }

    const double ms = 1000.0 * (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart;
    std::printf("[client] rtt: %.3f ms\n", ms);

    closesocket(s);
    return 0;
}

int main(int argc, char** argv) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::printf("WSAStartup failed\n");
        return 1;
    }

    int rc = 1;
    if (argc >= 3 && std::strcmp(argv[1], "--server") == 0) {
        rc = runServer(std::atoi(argv[2]));
    } else if (argc >= 4 && std::strcmp(argv[1], "--client") == 0) {
        rc = runClient(std::atoi(argv[2]), argv[3]);
    } else {
        std::printf("usage:\n  probe --server <port>\n  probe --client <port> <msg>\n");
    }

    WSACleanup();
    return rc;
}
