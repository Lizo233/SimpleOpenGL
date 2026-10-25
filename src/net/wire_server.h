// net/server.h —— ASIO TCP 服务端（网络层，不含游戏逻辑）
//
// 职责边界：
//   本文件只负责「收字节 → 切帧 → 投递到队列」和「从队列取帧 → 发字节」。
//   它**不认识** Player / World / Chunk，也不知道命令语义。
//   游戏逻辑在 server/game_server.h，通过队列与本层交互。
//
// 线程模型：
//   - 一个 ASIO io_context 跑在自己的线程里（网络线程）
//   - io_context 内部可多线程，但这里用单线程 + strand，
//     避免回调并发带来的锁问题（连接数很少，单线程足够）
//   - 收到的完整帧放进线程安全队列，由逻辑线程取走
//   - 逻辑线程要发的东西也放队列，由网络线程发
//
// 为什么收发都走队列而不是直接调用：
//   网络线程与逻辑线程必须解耦。逻辑线程每 tick 处理命令，
//   绝不能因为某个 socket 写阻塞而被拖住；网络线程也不能直接改游戏状态。
#pragma once

#define _WIN32_WINNT 0x0601
#include <asio.hpp>

#include <atomic>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "wire_framing.h"
#include "wire_protocol.h"

namespace net {

// 一条收到的完整消息，附带来自哪个连接
struct IncomingMsg {
    uint64_t connId = 0;
    Message  msg;
};

// 服务端网络层
class Server {
public:
    Server() = default;
    ~Server() { stop(); }

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // 启动监听。port = 0 时由系统分配，真实端口通过 port() 取回。
    // 只绑 127.0.0.1（回环），不对外暴露。
    bool start(uint16_t port = 0) {
        try {
            acceptor_ = std::make_unique<asio::ip::tcp::acceptor>(io_);
            const asio::ip::tcp::endpoint ep(
                asio::ip::make_address("127.0.0.1"), port);
            acceptor_->open(ep.protocol());
            acceptor_->set_option(asio::ip::tcp::acceptor::reuse_address(true));
            acceptor_->bind(ep);
            acceptor_->listen(8);
            port_ = acceptor_->local_endpoint().port();
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[net] 服务端启动失败: %s\n", e.what());
            return false;
        }

        running_.store(true);
        doAccept();

        netThread_ = std::thread([this] {
            // 让 io_context 一直有活干，否则 run() 会立刻返回
            auto guard = asio::make_work_guard(io_);
            try {
                io_.run();
            } catch (const std::exception& e) {
                std::fprintf(stderr, "[net] 服务端 io 异常: %s\n", e.what());
            }
        });
        return true;
    }

    void stop() {
        if (!running_.exchange(false)) return;
        asio::post(io_, [this] {
            asio::error_code ec;
            if (acceptor_) {
                acceptor_->close(ec);
            }
            // 关掉所有连接
            std::lock_guard<std::mutex> lk(connMutex_);
            for (auto& kv : conns_) {
                asio::error_code e2;
                kv.second->socket.close(e2);
            }
            conns_.clear();
        });
        io_.stop();
        if (netThread_.joinable()) netThread_.join();
    }

    uint16_t port() const { return port_; }
    bool running() const { return running_.load(); }

    // ---------------- 收：网络线程写，逻辑线程读 ----------------
    // 逻辑线程每 tick 取走全部待处理消息
    std::vector<IncomingMsg> takeIncoming() {
        std::vector<IncomingMsg> out;
        std::lock_guard<std::mutex> lk(inMutex_);
        out.swap(incoming_);
        return out;
    }

    size_t incomingCount() const {
        std::lock_guard<std::mutex> lk(inMutex_);
        return incoming_.size();
    }

    // ---------------- 发：逻辑线程写，网络线程发 ----------------
    // 发一帧给某个连接（frame 是含包头的完整字节）
    void send(uint64_t connId, std::vector<uint8_t> frame) {
        std::lock_guard<std::mutex> lk(outMutex_);
        outgoing_.push_back({connId, std::move(frame)});
        // 唤醒网络线程去发（实际发送在 flushOutgoing，由 io_context 定时驱动）
        asio::post(io_, [this] { flushOutgoing(); });
    }

    // 广播给所有已连接客户端
    void broadcast(std::vector<uint8_t> frame) {
        std::vector<uint64_t> ids;
        {
            std::lock_guard<std::mutex> lk(connMutex_);
            for (auto& kv : conns_) ids.push_back(kv.first);
        }
        for (uint64_t id : ids) send(id, frame);
    }

    int connectionCount() const {
        std::lock_guard<std::mutex> lk(connMutex_);
        return (int)conns_.size();
    }

    // 累计收发字节（诊断用）
    long long bytesIn() const { return bytesIn_.load(); }
    long long bytesOut() const { return bytesOut_.load(); }

private:
    struct Conn : std::enable_shared_from_this<Conn> {
        uint64_t id = 0;
        asio::ip::tcp::socket socket;
        FrameParser parser;
        std::deque<std::vector<uint8_t>> writeQueue;   // 待发字节
        bool writing = false;

        explicit Conn(asio::io_context& io) : socket(io) {}
    };

    void doAccept() {
        auto c = std::make_shared<Conn>(io_);
        acceptor_->async_accept(c->socket, [this, c](const asio::error_code& ec) {
            if (ec) {
                if (running_.load()) {
                    // 接受失败通常是被 close 打断，继续接受下一个
                    doAccept();
                }
                return;
            }
            c->id = ++nextConnId_;
            {
                std::lock_guard<std::mutex> lk(connMutex_);
                conns_[c->id] = c;
            }
            doRead(c);
            if (running_.load()) doAccept();
        });
    }

    void doRead(std::shared_ptr<Conn> c) {
        auto buf = std::make_shared<std::vector<uint8_t>>(8192);
        c->socket.async_read_some(asio::buffer(*buf),
            [this, c, buf](const asio::error_code& ec, size_t n) {
                if (ec) {
                    // 连接断开或出错：移除该连接
                    {
                        std::lock_guard<std::mutex> lk(connMutex_);
                        conns_.erase(c->id);
                    }
                    return;
                }
                bytesIn_.fetch_add((long long)n);
                if (!c->parser.append(buf->data(), n)) {
                    // 缓冲超限：视为异常连接，断开
                    asio::error_code e2;
                    c->socket.close(e2);
                    std::lock_guard<std::mutex> lk(connMutex_);
                    conns_.erase(c->id);
                    return;
                }
                std::vector<Message> msgs;
                c->parser.parse(msgs);
                if (c->parser.error()) {
                    asio::error_code e2;
                    c->socket.close(e2);
                    std::lock_guard<std::mutex> lk(connMutex_);
                    conns_.erase(c->id);
                    return;
                }
                if (!msgs.empty()) {
                    std::lock_guard<std::mutex> lk(inMutex_);
                    for (auto& m : msgs) {
                        incoming_.push_back({c->id, std::move(m)});
                    }
                }
                doRead(c);   // 继续读
            });
    }

    // 把 outgoing_ 里排队的帧分派到各连接的写队列，并触发写
    void flushOutgoing() {
        std::deque<std::pair<uint64_t, std::vector<uint8_t>>> todo;
        {
            std::lock_guard<std::mutex> lk(outMutex_);
            todo.swap(outgoing_);
        }
        if (todo.empty()) return;

        std::vector<std::shared_ptr<Conn>> toWrite;
        {
            std::lock_guard<std::mutex> lk(connMutex_);
            for (auto& item : todo) {
                auto it = conns_.find(item.first);
                if (it == conns_.end()) continue;      // 连接已断，丢弃
                it->second->writeQueue.push_back(std::move(item.second));
                toWrite.push_back(it->second);
            }
        }
        for (auto& c : toWrite) doWrite(c);
    }

    void doWrite(std::shared_ptr<Conn> c) {
        if (c->writing) return;            // 已有写在进行
        if (c->writeQueue.empty()) return;
        c->writing = true;
        auto data = std::make_shared<std::vector<uint8_t>>(std::move(c->writeQueue.front()));
        c->writeQueue.pop_front();
        const size_t n = data->size();
        asio::async_write(c->socket, asio::buffer(*data),
            [this, c, data, n](const asio::error_code& ec, size_t) {
                c->writing = false;
                if (ec) {
                    std::lock_guard<std::mutex> lk(connMutex_);
                    conns_.erase(c->id);
                    return;
                }
                bytesOut_.fetch_add((long long)n);
                doWrite(c);               // 继续写下一个
            });
    }

    asio::io_context io_;
    std::unique_ptr<asio::ip::tcp::acceptor> acceptor_;
    std::thread netThread_;
    std::atomic<bool> running_{false};
    uint16_t port_ = 0;

    mutable std::mutex connMutex_;
    std::unordered_map<uint64_t, std::shared_ptr<Conn>> conns_;
    std::atomic<uint64_t> nextConnId_{0};

    mutable std::mutex inMutex_;
    std::vector<IncomingMsg> incoming_;

    std::mutex outMutex_;
    std::deque<std::pair<uint64_t, std::vector<uint8_t>>> outgoing_;

    std::atomic<long long> bytesIn_{0};
    std::atomic<long long> bytesOut_{0};
};

} // namespace net
