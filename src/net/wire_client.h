// net/client.h —— ASIO TCP 客户端（网络层，不含游戏逻辑）
//
// 与服务端对称：收字节 → 切帧 → 队列；要发的帧 → 队列 → 发。
// 不认识 World / Player，只处理字节与消息。
//
// 线程模型：
//   - io_context 跑在自己的网络线程
//   - 收发的队列由游戏主线程访问，加锁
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
#include <vector>

#include "wire_framing.h"
#include "wire_protocol.h"

namespace net {

class Client {
public:
    Client() = default;
    ~Client() { stop(); }

    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    // 连接到 127.0.0.1:port。同步连接，失败返回 false。
    bool connect(const std::string& host, uint16_t port, int timeoutMs = 3000) {
        try {
            asio::ip::tcp::resolver resolver(io_);
            auto endpoints = resolver.resolve(host, std::to_string(port));

            socket_ = std::make_unique<asio::ip::tcp::socket>(io_);
            asio::error_code ec;
            asio::connect(*socket_, endpoints, ec);
            if (ec) {
                std::fprintf(stderr, "[net] 客户端连接失败: %s\n", ec.message().c_str());
                return false;
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[net] 客户端连接异常: %s\n", e.what());
            return false;
        }

        connected_.store(true);
        doRead();
        netThread_ = std::thread([this] {
            auto guard = asio::make_work_guard(io_);
            try {
                io_.run();
            } catch (const std::exception& e) {
                std::fprintf(stderr, "[net] 客户端 io 异常: %s\n", e.what());
            }
        });
        return true;
    }

    void stop() {
        if (!connected_.exchange(false)) return;
        asio::post(io_, [this] {
            asio::error_code ec;
            if (socket_) socket_->close(ec);
        });
        io_.stop();
        if (netThread_.joinable()) netThread_.join();
    }

    bool connected() const { return connected_.load(); }

    // ---------------- 收：网络线程写，游戏线程读 ----------------
    std::vector<Message> takeIncoming() {
        std::vector<Message> out;
        std::lock_guard<std::mutex> lk(inMutex_);
        out.swap(incoming_);
        return out;
    }

    size_t incomingCount() const {
        std::lock_guard<std::mutex> lk(inMutex_);
        return incoming_.size();
    }

    // ---------------- 发：游戏线程写，网络线程发 ----------------
    void send(std::vector<uint8_t> frame) {
        if (!connected_.load()) return;
        std::lock_guard<std::mutex> lk(outMutex_);
        outgoing_.push_back(std::move(frame));
        asio::post(io_, [this] { flushOutgoing(); });
    }

    long long bytesIn() const { return bytesIn_.load(); }
    long long bytesOut() const { return bytesOut_.load(); }

private:
    void doRead() {
        auto buf = std::make_shared<std::vector<uint8_t>>(8192);
        socket_->async_read_some(asio::buffer(*buf),
            [this, buf](const asio::error_code& ec, size_t n) {
                if (ec) {
                    connected_.store(false);
                    return;
                }
                bytesIn_.fetch_add((long long)n);
                if (!parser_.append(buf->data(), n)) {
                    connected_.store(false);
                    asio::error_code e2;
                    socket_->close(e2);
                    return;
                }
                std::vector<Message> msgs;
                parser_.parse(msgs);
                if (parser_.error()) {
                    connected_.store(false);
                    asio::error_code e2;
                    socket_->close(e2);
                    return;
                }
                if (!msgs.empty()) {
                    std::lock_guard<std::mutex> lk(inMutex_);
                    for (auto& m : msgs) incoming_.push_back(std::move(m));
                }
                doRead();
            });
    }

    void flushOutgoing() {
        std::deque<std::vector<uint8_t>> todo;
        {
            std::lock_guard<std::mutex> lk(outMutex_);
            todo.swap(outgoing_);
        }
        if (todo.empty()) return;
        {
            std::lock_guard<std::mutex> lk(writeMutex_);
            for (auto& f : todo) writeQueue_.push_back(std::move(f));
        }
        doWrite();
    }

    void doWrite() {
        if (writing_.load()) return;
        std::vector<uint8_t> frame;
        {
            std::lock_guard<std::mutex> lk(writeMutex_);
            if (writeQueue_.empty()) return;
            frame = std::move(writeQueue_.front());
            writeQueue_.pop_front();
        }
        writing_.store(true);
        auto data = std::make_shared<std::vector<uint8_t>>(std::move(frame));
        const size_t n = data->size();
        asio::async_write(*socket_, asio::buffer(*data),
            [this, data, n](const asio::error_code& ec, size_t) {
                writing_.store(false);
                if (ec) {
                    connected_.store(false);
                    return;
                }
                bytesOut_.fetch_add((long long)n);
                doWrite();
            });
    }

    asio::io_context io_;
    std::unique_ptr<asio::ip::tcp::socket> socket_;
    std::thread netThread_;
    std::atomic<bool> connected_{false};
    FrameParser parser_;

    mutable std::mutex inMutex_;
    std::vector<Message> incoming_;

    std::mutex outMutex_;
    std::deque<std::vector<uint8_t>> outgoing_;

    std::mutex writeMutex_;
    std::deque<std::vector<uint8_t>> writeQueue_;
    std::atomic<bool> writing_{false};

    std::atomic<long long> bytesIn_{0};
    std::atomic<long long> bytesOut_{0};
};

} // namespace net
