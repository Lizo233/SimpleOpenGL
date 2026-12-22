// gctl_cli.cpp —— Agent 侧控制客户端
//
// 设计目标：让 Agent 调用时不需要处理任何引号转义。
// PowerShell / bash / cmd 对 JSON 里的双引号转义规则各不相同，反复踩坑，
// 所以这里提供一套「无引号简洁语法」，由客户端自己翻译成 JSON 发给游戏。
//
// 简洁语法（推荐）：
//   gctl state
//   gctl set yaw=45 pitch=-20 z=4
//   gctl set yaw=45,pitch=-20,z=4
//   gctl capture shots/a.png
//   gctl input key=W action=press
//   gctl spin angle=30
//   gctl quit
//
// 原始 JSON 仍支持（需要引号时用）：
//   gctl --json '{"cmd":"state"}'
//
// 其它：
//   gctl --port 12345 state
//   gctl --port-file control/port.txt state
//   gctl --verbose state
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "paths.h"

#pragma comment(lib, "ws2_32.lib")

static int readPortFile(const char* path) {
    FILE* fp = std::fopen(path, "rb");
    if (!fp) return 0;
    char buf[64] = {};
    size_t n = std::fread(buf, 1, sizeof(buf) - 1, fp);
    std::fclose(fp);
    if (n == 0) return 0;
    return std::atoi(buf);
}

static std::string jsonEscape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (char c : in) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:   out += c;      break;
        }
    }
    return out;
}

// 判断字符串是否是数字（用于决定 JSON 里是否加引号）
static bool looksNumeric(const std::string& s) {
    if (s.empty()) return false;
    char* end = nullptr;
    std::strtod(s.c_str(), &end);
    return end && *end == '\0';
}

// 把 "k=v" 列表拼成 JSON 对象体
static std::string kvToJson(const std::vector<std::string>& kvs) {
    std::string body;
    for (const auto& kv : kvs) {
        size_t eq = kv.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        const std::string k = kv.substr(0, eq);
        const std::string v = kv.substr(eq + 1);
        if (!body.empty()) body += ",";
        body += "\"" + jsonEscape(k) + "\":";
        if (looksNumeric(v)) {
            body += v;                                   // 数字不加引号
        } else {
            body += "\"" + jsonEscape(v) + "\"";         // 其它按字符串
        }
    }
    return body;
}

// 把命令行参数切成 "k=v" 列表，同时支持逗号分隔的单个参数
static std::vector<std::string> collectKv(int argc, char** argv, int start) {
    std::vector<std::string> out;
    for (int i = start; i < argc; ++i) {
        std::string a = argv[i];
        // 按逗号再切一次，支持 yaw=45,pitch=-20
        size_t pos = 0;
        while (pos <= a.size()) {
            size_t comma = a.find(',', pos);
            std::string piece = (comma == std::string::npos)
                                    ? a.substr(pos)
                                    : a.substr(pos, comma - pos);
            if (!piece.empty()) out.push_back(piece);
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
    }
    return out;
}

int main(int argc, char** argv) {
    int port = 0;
    bool verbose = false;
    bool rawJson = false;
    std::string portFile;
    std::vector<std::string> positional;

    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (std::strcmp(a, "--port") == 0 && i + 1 < argc) {
            port = std::atoi(argv[++i]);
        } else if (std::strcmp(a, "--port-file") == 0 && i + 1 < argc) {
            portFile = argv[++i];
        } else if (std::strcmp(a, "--verbose") == 0) {
            verbose = true;
        } else if (std::strcmp(a, "--json") == 0) {
            rawJson = true;
        } else {
            positional.push_back(a);
        }
    }

    // 端口发现顺序：--port > --port-file > 默认位置
    // 默认位置从 paths.h 取，不在这里另写字符串；额外再试一次
    // 上一级目录，方便从 experiments/ 或别的子目录里直接调用。
    if (port <= 0 && !portFile.empty()) port = readPortFile(portFile.c_str());
    if (port <= 0) port = readPortFile((std::string(paths::kControlDir) + "/port.txt").c_str());
    if (port <= 0) port = readPortFile((std::string("../") + paths::kControlDir + "/port.txt").c_str());

    if (port <= 0) {
        std::fprintf(stderr, "{\"ok\":false,\"error\":\"port_not_found\"}\n");
        return 2;
    }
    if (positional.empty()) {
        std::fprintf(stderr, "{\"ok\":false,\"error\":\"no_command\"}\n");
        return 2;
    }

    // ---- 构造请求 JSON ----
    std::string payload;
    if (rawJson) {
        // 原样发送（用户自己负责引号）
        std::string s = positional[0];
        if (s.find("\"id\"") == std::string::npos) s.insert(1, "\"id\":1,");
        payload = s + "\n";
    } else {
        const std::string verb = positional[0];
        std::vector<std::string> kvs = collectKv(argc, argv, 0);

        // 从 positional 里剔除第一个（动词），其余可能含 k=v
        std::vector<std::string> kvOnly;
        for (size_t i = 1; i < positional.size(); ++i) {
            const std::string& a = positional[i];
            if (a.find('=') != std::string::npos) {
                // 可能是 "yaw=45,pitch=-20"
                size_t pos = 0;
                while (pos <= a.size()) {
                    size_t comma = a.find(',', pos);
                    std::string piece = (comma == std::string::npos)
                                            ? a.substr(pos)
                                            : a.substr(pos, comma - pos);
                    if (!piece.empty() && piece.find('=') != std::string::npos) kvOnly.push_back(piece);
                    if (comma == std::string::npos) break;
                    pos = comma + 1;
                }
            }
        }

        std::string body = kvToJson(kvOnly);

        // fly 支持裸词 on/off：gctl fly on  =>  {"on":1}
        // speed 支持裸词 up/down/reset：gctl speed up => {"up":1}
        // 裸词不含 '='，不会被 kvOnly 收集，所以这里单独处理。
        // 不处理的话 "gctl fly on" 会发出没有 on 参数的请求，服务端按「切换」处理，
        // 结果是「想开启却切换掉了」——文档写的是 fly on，行为必须一致。
        if (kvOnly.empty() && positional.size() >= 2) {
            const std::string& a = positional[1];
            if (verb == "fly") {
                if (a == "on" || a == "1" || a == "true")        body = "\"on\":1";
                else if (a == "off" || a == "0" || a == "false") body = "\"on\":0";
            } else if (verb == "debugcube") {
                if (a == "on" || a == "1" || a == "true")        body = "\"on\":1";
                else if (a == "off" || a == "0" || a == "false") body = "\"on\":0";
            } else if (verb == "hud") {
                if (a == "on" || a == "1" || a == "true")        body = "\"on\":1";
                else if (a == "off" || a == "0" || a == "false") body = "\"on\":0";
            } else if (verb == "clouds") {
                if (a == "on" || a == "1" || a == "true")        body = "\"on\":1";
                else if (a == "off" || a == "0" || a == "false") body = "\"on\":0";
            } else if (verb == "speed") {
                if (a == "up" || a == "inc")         body = "\"up\":1";
                else if (a == "down" || a == "dec")  body = "\"down\":1";
                else if (a == "reset" || a == "0")   body = "\"reset\":1";
            }
        }

        // capture 的路径是位置参数：capture shots/a.png
        if (verb == "capture" && kvOnly.empty() && positional.size() >= 2) {
            body = "\"path\":\"" + jsonEscape(positional[1]) + "\"";
        }

        // mouse 是 input 的简写：mouse 120,-40 或 mouse mdx=120 mdy=-40
        if (verb == "mouse") {
            if (kvOnly.empty() && positional.size() >= 2) {
                const std::string arg = positional[1];
                const size_t comma = arg.find(',');
                const std::string dx = (comma == std::string::npos) ? arg : arg.substr(0, comma);
                const std::string dy = (comma == std::string::npos) ? "0" : arg.substr(comma + 1);
                body = "\"mdx\":" + dx + ",\"mdy\":" + dy;
            }
            payload = "{\"id\":1,\"cmd\":\"input\"," + body + "}\n";
        } else {
            payload = "{\"id\":1,\"cmd\":\"" + jsonEscape(verb) + "\"";
            if (!body.empty()) payload += "," + body;
            payload += "}\n";
        }
    }

    if (verbose) {
        std::fprintf(stderr, "[gctl] send: %s", payload.c_str());
    }

    // ---- 连接并发送 ----
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::fprintf(stderr, "{\"ok\":false,\"error\":\"wsa_startup\"}\n");
        return 2;
    }

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        std::fprintf(stderr, "{\"ok\":false,\"error\":\"socket\"}\n");
        WSACleanup();
        return 2;
    }

    DWORD timeoutMs = 3000;
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeoutMs, sizeof(timeoutMs));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeoutMs, sizeof(timeoutMs));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (::connect(s, (sockaddr*)&addr, sizeof(addr)) != 0) {
        std::fprintf(stderr, "{\"ok\":false,\"error\":\"connect_failed\",\"port\":%d}\n", port);
        ::closesocket(s);
        WSACleanup();
        return 3;
    }

    ::send(s, payload.c_str(), (int)payload.size(), 0);

    std::string resp;
    char buf[8192];
    for (;;) {
        int n = ::recv(s, buf, sizeof(buf) - 1, 0);
        if (n <= 0) break;
        buf[n] = 0;
        resp += buf;
        if (resp.find('\n') != std::string::npos) break;
    }

    QueryPerformanceCounter(&t1);
    const double ms = 1000.0 * (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart;

    ::closesocket(s);
    WSACleanup();

    if (resp.empty()) {
        std::fprintf(stderr, "{\"ok\":false,\"error\":\"empty_response\"}\n");
        return 4;
    }

    while (!resp.empty() && (resp.back() == '\n' || resp.back() == '\r')) resp.pop_back();
    std::printf("%s\n", resp.c_str());

    if (verbose) {
        std::fprintf(stderr, "[gctl] rtt=%.3f ms port=%d\n", ms, port);
    }

    if (resp.find("\"ok\":false") != std::string::npos) return 5;
    return 0;
}
