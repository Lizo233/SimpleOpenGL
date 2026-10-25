// framing.h —— TCP 字节流 → 消息帧（纯逻辑，不依赖 ASIO）
//
// 为什么需要这一层：TCP 是字节流，不保证「一次 read 就是一个完整包」。
// 两种边界问题都会发生：
//   粘包：一次 read 拿到 1.5 个包 —— 前一个完整 + 后半个
//   半包：一次 read 只拿到半个包头，或者包头完整但负载没到齐
// 直接按「每次 read 当一包」解析，必然在高负载下偶发解析失败。
//
// 做法：维护一个累积缓冲，每次 append 后尽可能多地切出完整帧；
// 不足一帧的残留留在缓冲里，等下一次数据到达再拼。
//
// 本类不碰 socket，只处理字节数组，所以可以用纯函数式自检覆盖，
// 不需要真的开网络。这一点很重要——粘包/半包是最容易写错、
// 又最难在真机上稳定复现的地方。
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

#include "wire_protocol.h"

namespace net {

// 一个完整的消息（已从流里切出来）
struct Message {
    MsgType type = MsgType::Hello;
    std::vector<uint8_t> payload;   // 不含包头
};

class FrameParser {
public:
    // 单连接缓冲上限。超过说明对端在发垃圾或数据损坏，应该断开而不是无限增长。
    // 取 8 MiB：允许若干大 chunk 包排队，又不至于被撑爆。
    static constexpr size_t kMaxBuffer = 8u * 1024u * 1024u;

    // 追加收到的字节。返回 false 表示缓冲超限（应断开连接）。
    bool append(const uint8_t* data, size_t n) {
        if (buf_.size() + n > kMaxBuffer) return false;
        buf_.insert(buf_.end(), data, data + n);
        return true;
    }

    // 尽可能多地切出完整帧，追加到 out。返回本次切出的帧数。
    // 解析出错（魔数错、长度非法）时置 error_，调用方应断开。
    size_t parse(std::vector<Message>& out) {
        size_t produced = 0;
        size_t consumed = 0;

        while (true) {
            const size_t avail = buf_.size() - consumed;
            if (avail < kHeaderSize) break;      // 连包头都不够，等更多数据

            Header h;
            if (!parseHeader(buf_.data() + consumed, avail, h)) {
                error_ = true;
                break;
            }
            // 负载没到齐，等更多数据
            if (avail < kHeaderSize + h.length) break;

            Message m;
            m.type = h.type;
            m.payload.assign(buf_.begin() + consumed + kHeaderSize,
                             buf_.begin() + consumed + kHeaderSize + h.length);
            out.push_back(std::move(m));
            consumed += kHeaderSize + h.length;
            ++produced;
        }

        // 把已消费的部分从缓冲里去掉（一次性搬移，避免逐个 erase 的 O(n²)）
        if (consumed > 0) {
            buf_.erase(buf_.begin(), buf_.begin() + consumed);
        }
        return produced;
    }

    bool error() const { return error_; }
    void clearError() { error_ = false; }

    // 当前残留字节数（不足一帧的部分）
    size_t pending() const { return buf_.size(); }
    void reset() { buf_.clear(); error_ = false; }

private:
    std::vector<uint8_t> buf_;
    bool error_ = false;
};

// 把一帧（含包头）直接包成可发送的字节。其实 Writer::frame() 已经给了，
// 这里只是给调用方一个语义更明确的名字。
inline std::vector<uint8_t> toWire(const std::vector<uint8_t>& frame) {
    return frame;
}

} // namespace net
