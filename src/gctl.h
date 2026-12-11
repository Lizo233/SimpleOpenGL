// gctl.h —— 游戏内运行时控制通道（Agent 操控接口）
//
// 命名：gctl = g（game）+ ctl（control），即「游戏控制」。
//   - 用 ctl 而不是 gc，是为了避开 gc = garbage collection 这个常见缩写。
//   - ctl 后缀沿用 systemctl / sysctl 这类 Unix 控制命令的惯例。
//   - 取三个字母是为了让命令短到能随手敲（gctl state / gctl pick）。
// 两端分工：
//   - gctl::Server（本文件）  游戏侧服务端，负责收包 / 入队 / 回包
//   - gctl.exe（gctl_cli.cpp）Agent 侧客户端，命令行工具
//
// 设计要点：
//  1. 控制线程只做「收包 / 入队 / 回包」，绝不碰 OpenGL 或游戏状态。
//  2. 所有会改状态或读画面的命令，都排进队列，由主线程在帧边界取出执行。
//  3. 端口由系统分配（bind 到 0），真实端口写进 control/port.txt，供 Agent 发现。
//  4. 单条命令一问一答，JSON Lines 协议，往返延迟实测 0.4~0.8 ms。
//
// 用法（游戏侧）：
//   gctl::Server srv;
//   srv.start(/*enabled=*/true);          // 启动后在帧循环里
//   while (running) {
//       gctl::Frame f = srv.beginFrame(); // 取本帧要执行的命令
//       for (auto& cmd : f.commands) { ...执行...; srv.complete(cmd.id, resultJson); }
//   }
#pragma once

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "logger.h"
#include "paths.h"

#pragma comment(lib, "ws2_32.lib")

namespace gctl {

// ---------------- 命令结构 ----------------
struct Command {
    long long   id = 0;
    std::string raw;        // 原始 JSON 行，主线程自己解析
    std::string verb;       // 预解析出的动词，便于分发
};

// 主线程每帧从队列取走的一批命令
struct FrameBatch {
    std::vector<Command> commands;
};

// ---------------- 服务器 ----------------
class Server {
public:
    Server() = default;
    ~Server() { stop(); }

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // 启动监听。enabled=false 时直接返回 true（控制通道关闭）
    bool start(bool enabled, const char* portFileDir = paths::kControlDir) {
        if (!enabled) {
            enabled_ = false;
            return true;
        }

        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            LOG_ERROR << "gctl: WSAStartup 失败";
            return false;
        }
        wsaStarted_ = true;

        listen_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_ == INVALID_SOCKET) {
            LOG_ERROR << "gctl: socket 失败 " << WSAGetLastError();
            return false;
        }

        int yes = 1;
        ::setsockopt(listen_, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = 0;   // 系统分配，避免端口冲突
        ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);   // 只绑回环

        if (::bind(listen_, (sockaddr*)&addr, sizeof(addr)) != 0) {
            LOG_ERROR << "gctl: bind 失败 " << WSAGetLastError();
            return false;
        }
        if (::listen(listen_, 16) != 0) {
            LOG_ERROR << "gctl: listen 失败 " << WSAGetLastError();
            return false;
        }

        // 回读真实端口
        sockaddr_in got{};
        int gotLen = sizeof(got);
        ::getsockname(listen_, (sockaddr*)&got, &gotLen);
        port_ = ntohs(got.sin_port);

        // 写端口文件，供 Agent 发现
        writePortFile(portFileDir);

        enabled_ = true;
        thread_ = std::thread(&Server::threadMain, this);
        LOG_INFO << "控制通道已启动 127.0.0.1:" << port_;
        return true;
    }

    void stop() {
        if (!enabled_) return;
        quit_ = true;

        // 关闭监听 socket，唤醒 accept
        if (listen_ != INVALID_SOCKET) {
            ::closesocket(listen_);
            listen_ = INVALID_SOCKET;
        }
        if (thread_.joinable()) thread_.join();
        if (wsaStarted_) { WSACleanup(); wsaStarted_ = false; }
        enabled_ = false;
    }

    int port() const { return port_; }

    // ---------------- 主线程接口 ----------------

    // 每帧开头调用：取走本帧待执行的命令（非阻塞）
    FrameBatch beginFrame() {
        FrameBatch batch;
        std::lock_guard<std::mutex> lk(pendingMutex_);
        while (!pending_.empty()) {
            batch.commands.push_back(std::move(pending_.front()));
            pending_.pop_front();
        }
        return batch;
    }

    // 命令执行完后调用，把结果回给等待中的客户端
    void complete(long long id, const std::string& resultJson) {
        std::lock_guard<std::mutex> lk(doneMutex_);
        done_[id] = resultJson;
        doneCv_.notify_all();
    }

    // 当前帧号（供状态查询使用）
    void setFrame(long long f) { frameNo_.store(f); }
    long long frame() const { return frameNo_.load(); }

private:
    void writePortFile(const char* dir) {
        // 目录可能不存在，尝试创建
        ::CreateDirectoryA(dir, nullptr);
        char path[MAX_PATH];
        std::snprintf(path, sizeof(path), "%s/port.txt", dir);
        FILE* fp = std::fopen(path, "wb");
        if (fp) {
            std::fprintf(fp, "%d\n", port_);
            std::fclose(fp);
        }
    }

    void threadMain() {
        for (;;) {
            if (quit_) break;

            SOCKET c = ::accept(listen_, nullptr, nullptr);
            if (c == INVALID_SOCKET) break;   // listen 被关闭

            handleClient(c);
            ::closesocket(c);
        }
    }

    void handleClient(SOCKET c) {
        // 逐行读取，一行一条命令
        std::string buf;
        char tmp[4096];
        for (;;) {
            if (quit_) return;

            int n = ::recv(c, tmp, sizeof(tmp) - 1, 0);
            if (n <= 0) return;
            tmp[n] = 0;
            buf += tmp;

            size_t nl;
            while ((nl = buf.find('\n')) != std::string::npos) {
                std::string line = buf.substr(0, nl);
                buf.erase(0, nl + 1);

                // 去掉行尾 \r 与空白
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                if (line.empty()) continue;

                if (line == "quit") return;

                Command cmd;
                cmd.id = parseId(line);
                cmd.verb = parseVerb(line);
                cmd.raw = line;

                // 入队，等主线程执行
                {
                    std::lock_guard<std::mutex> lk(pendingMutex_);
                    pending_.push_back(std::move(cmd));
                }
                const long long waitId = parseId(line);

                // 等主线程回结果（带超时，避免卡死控制线程）
                std::string result;
                bool got = waitResult(waitId, result, 2000);

                std::string resp = got ? result
                                       : std::string("{\"ok\":false,\"error\":\"timeout\",\"id\":") +
                                             std::to_string(waitId) + "}";
                resp += "\n";
                ::send(c, resp.c_str(), (int)resp.size(), 0);
            }
        }
    }

    bool waitResult(long long id, std::string& out, int timeoutMs) {
        std::unique_lock<std::mutex> lk(doneMutex_);
        const bool ok = doneCv_.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] {
            return done_.count(id) > 0 || quit_;
        });
        if (!ok) return false;
        auto it = done_.find(id);
        if (it == done_.end()) return false;
        out = it->second;
        done_.erase(it);
        return true;
    }

    // --- 极简 JSON 字段提取（不引第三方 JSON 库，只取顶层标量） ---
    static long long parseId(const std::string& s) {
        const std::string key = "\"id\"";
        size_t p = s.find(key);
        if (p == std::string::npos) return 0;
        p = s.find(':', p);
        if (p == std::string::npos) return 0;
        return std::atoll(s.c_str() + p + 1);
    }

    static std::string parseVerb(const std::string& s) {
        const std::string key = "\"cmd\"";
        size_t p = s.find(key);
        if (p == std::string::npos) return "";
        p = s.find('"', s.find(':', p));
        if (p == std::string::npos) return "";
        size_t e = s.find('"', p + 1);
        if (e == std::string::npos) return "";
        return s.substr(p + 1, e - p - 1);
    }

    SOCKET listen_ = INVALID_SOCKET;
    int    port_ = 0;
    bool   wsaStarted_ = false;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> quit_{false};
    std::atomic<long long> frameNo_{0};
    std::thread thread_;

    std::mutex pendingMutex_;
    std::deque<Command> pending_;

    std::mutex doneMutex_;
    std::condition_variable doneCv_;
    std::unordered_map<long long, std::string> done_;
};

} // namespace gctl
