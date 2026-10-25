// protocol.h —— 客户端/服务端之间的线协议（纯数据，不依赖 GL / ASIO）
//
// 设计要点：
//
// 1. **定长包头 + 二进制负载**
//    包头固定 12 字节，小端序，便于手工解析与抓包核对：
//       偏移  0  uint32  magic      固定 0x4D435750 ("MCWP" = Minecraft-like World Protocol)
//       偏移  4  uint16  type       消息类型，见 MsgType
//       偏移  6  uint16  flags      预留（压缩/分片），当前恒 0
//       偏移  8  uint32  length     负载字节数（不含包头）
//    为什么不用 JSON：chunk 一次要传 4096 字节方块数组，转 JSON 会膨胀十几倍，
//    而且编解码要跑字符串解析。二进制在这里是明显更合适的选择。
//
// 2. **显式小端序**
//    不直接 memcpy 结构体：那样依赖编译器对齐和主机字节序，换个平台/换编译器就崩。
//    所有整数都经过 put/get 手写序列化，字节顺序确定，抓包也能看懂。
//
// 3. **长度上限**
//    收到 length 先做上限检查再分配内存，避免恶意/损坏的包让服务端 OOM。
//
// 4. **不含任何游戏逻辑**
//    本文件只定义「字节怎么排」，不认识 Player / World / Chunk。
//    上层的语义（这个包是什么意思、该怎么处理）在 server/ 与 client/ 里。
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace net {

// ---------------- 常量 ----------------
inline constexpr uint32_t kMagic = 0x4D435750u;   // "MCWP"
inline constexpr size_t   kHeaderSize = 12;

// 负载上限。chunk 包是 4096 + 少量字段，留足余量但防止异常包撑爆内存。
// 取 1 MiB：远大于任何合法包，又远小于会被误判为攻击的规模。
inline constexpr uint32_t kMaxPayload = 1024u * 1024u;

// ---------------- 消息类型 ----------------
// 分两类：
//   客户端 -> 服务端（C2S）：请求、输入
//   服务端 -> 客户端（S2C）：世界数据、状态同步、回包
enum class MsgType : uint16_t {
    // ---- 握手 ----
    Hello        = 1,    // C2S: 客户端报到，带协议版本
    Welcome      = 2,    // S2C: 服务端接受，带玩家初始位置与世界参数
    Disconnect   = 3,    // 双向: 主动断开，带原因字符串

    // ---- 世界数据 ----
    ChunkData    = 10,   // S2C: 一个 chunk 的完整方块数组（4096 字节）
    ChunkUnload  = 11,   // S2C: 客户端应丢弃该 chunk

    // ---- 状态同步 ----
    StateSync    = 20,   // S2C: 每 tick 的权威状态（位置/视角/统计）
    InputState   = 21,   // C2S: 客户端每帧上报的按键状态

    // ---- 命令（对应原 gctl） ----
    Command      = 30,   // C2S: 一条命令（verb + 参数）
    CommandReply = 31,   // S2C: 命令结果

    // ---- 方块变更 ----
    BlockChanged = 40,   // S2C: 某方块变了（挖/放后广播给客户端）
};

// ---------------- 小端序读写 ----------------
// 手写而不是 memcpy：不依赖主机字节序与结构体对齐。
namespace detail {

inline void putU16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back((uint8_t)(v & 0xFF));
    b.push_back((uint8_t)((v >> 8) & 0xFF));
}

inline void putU32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back((uint8_t)(v & 0xFF));
    b.push_back((uint8_t)((v >> 8) & 0xFF));
    b.push_back((uint8_t)((v >> 16) & 0xFF));
    b.push_back((uint8_t)((v >> 24) & 0xFF));
}

inline void putI32(std::vector<uint8_t>& b, int32_t v) {
    putU32(b, (uint32_t)v);
}

inline void putF32(std::vector<uint8_t>& b, float v) {
    uint32_t u = 0;
    std::memcpy(&u, &v, 4);
    putU32(b, u);
}

inline uint16_t getU16(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

inline uint32_t getU32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

inline int32_t getI32(const uint8_t* p) { return (int32_t)getU32(p); }

inline float getF32(const uint8_t* p) {
    const uint32_t u = getU32(p);
    float v = 0.0f;
    std::memcpy(&v, &u, 4);
    return v;
}

} // namespace detail

// ---------------- 负载写入器 ----------------
// 用法：Writer w; w.u32(x).i32(y).f32(z).str(s).bytes(arr, n);
// 链式调用让构造负载的代码保持紧凑。
class Writer {
public:
    Writer() = default;
    explicit Writer(MsgType t) { type_ = t; }

    Writer& u16(uint16_t v) { detail::putU16(buf_, v); return *this; }
    Writer& u32(uint32_t v) { detail::putU32(buf_, v); return *this; }
    Writer& i32(int32_t v)  { detail::putI32(buf_, v); return *this; }
    Writer& f32(float v)    { detail::putF32(buf_, v); return *this; }
    Writer& u8(uint8_t v)   { buf_.push_back(v); return *this; }

    // 字符串：先 u16 长度，再字节（不含结尾 0）
    Writer& str(const std::string& s) {
        const uint16_t n = (uint16_t)(s.size() > 0xFFFF ? 0xFFFF : s.size());
        u16(n);
        buf_.insert(buf_.end(), s.begin(), s.begin() + n);
        return *this;
    }

    // 裸字节块：先 u32 长度，再内容（chunk 的 4096 字节就走这里）
    Writer& bytes(const void* p, uint32_t n) {
        u32(n);
        const uint8_t* q = (const uint8_t*)p;
        buf_.insert(buf_.end(), q, q + n);
        return *this;
    }

    // 已经知道长度的裸字节（不再写长度前缀），用于定长块
    Writer& rawBytes(const void* p, uint32_t n) {
        const uint8_t* q = (const uint8_t*)p;
        buf_.insert(buf_.end(), q, q + n);
        return *this;
    }

    const std::vector<uint8_t>& data() const { return buf_; }
    size_t size() const { return buf_.size(); }
    void setType(MsgType t) { type_ = t; }
    MsgType type() const { return type_; }

    // 拼出完整帧（包头 + 负载）
    std::vector<uint8_t> frame() const {
        std::vector<uint8_t> out;
        out.reserve(kHeaderSize + buf_.size());
        detail::putU32(out, kMagic);
        detail::putU16(out, (uint16_t)type_);
        detail::putU16(out, 0);                      // flags
        detail::putU32(out, (uint32_t)buf_.size());
        out.insert(out.end(), buf_.begin(), buf_.end());
        return out;
    }

private:
    std::vector<uint8_t> buf_;
    MsgType type_ = MsgType::Hello;
};

// ---------------- 负载读取器 ----------------
// 每次读取都检查剩余长度，越界就置 failed 标志而不是崩溃。
// 这是必要的：网络数据可能被截断或损坏，不能假设它一定合法。
class Reader {
public:
    Reader(const uint8_t* p, size_t n) : p_(p), n_(n) {}

    bool ok() const { return !failed_; }
    size_t remaining() const { return failed_ ? 0 : (n_ - pos_); }

    uint8_t u8() {
        if (!need(1)) return 0;
        return p_[pos_++];
    }

    uint16_t u16() {
        if (!need(2)) return 0;
        const uint16_t v = detail::getU16(p_ + pos_);
        pos_ += 2;
        return v;
    }

    uint32_t u32() {
        if (!need(4)) return 0;
        const uint32_t v = detail::getU32(p_ + pos_);
        pos_ += 4;
        return v;
    }

    int32_t i32() {
        if (!need(4)) return 0;
        const int32_t v = detail::getI32(p_ + pos_);
        pos_ += 4;
        return v;
    }

    float f32() {
        if (!need(4)) return 0.0f;
        const float v = detail::getF32(p_ + pos_);
        pos_ += 4;
        return v;
    }

    std::string str() {
        const uint16_t n = u16();
        if (!need(n)) return {};
        std::string s((const char*)(p_ + pos_), n);
        pos_ += n;
        return s;
    }

    // 读长度前缀 + 字节块。目标缓冲区必须足够大，由调用方保证。
    bool bytes(void* dst, uint32_t cap, uint32_t* got) {
        const uint32_t n = u32();
        if (!ok()) return false;
        if (n > cap) { failed_ = true; return false; }
        if (!need(n)) return false;
        std::memcpy(dst, p_ + pos_, n);
        pos_ += n;
        if (got) *got = n;
        return true;
    }

    // 定长裸字节
    bool rawBytes(void* dst, uint32_t n) {
        if (!need(n)) return false;
        std::memcpy(dst, p_ + pos_, n);
        pos_ += n;
        return true;
    }

    // 跳过若干字节
    bool skip(uint32_t n) {
        if (!need(n)) return false;
        pos_ += n;
        return true;
    }

private:
    bool need(size_t n) {
        if (failed_) return false;
        if (pos_ + n > n_) { failed_ = true; return false; }
        return true;
    }

    const uint8_t* p_ = nullptr;
    size_t n_ = 0;
    size_t pos_ = 0;
    bool failed_ = false;
};

// ---------------- 包头解析 ----------------
struct Header {
    uint32_t magic = 0;
    MsgType  type = MsgType::Hello;
    uint16_t flags = 0;
    uint32_t length = 0;
};

// 从 12 字节解析包头。返回 false 表示魔数不对或长度超限。
inline bool parseHeader(const uint8_t* p, size_t avail, Header& h) {
    if (avail < kHeaderSize) return false;
    h.magic = detail::getU32(p);
    if (h.magic != kMagic) return false;
    h.type = (MsgType)detail::getU16(p + 4);
    h.flags = detail::getU16(p + 6);
    h.length = detail::getU32(p + 8);
    if (h.length > kMaxPayload) return false;
    return true;
}

// ---------------- 常用消息的便捷构造 ----------------
// 这些函数只做「字段顺序」这一件事，语义由调用方决定。

// C2S: Hello（协议版本 + 客户端标识）
inline std::vector<uint8_t> makeHello(uint32_t protoVersion) {
    Writer w(MsgType::Hello);
    w.u32(protoVersion);
    return w.frame();
}

// S2C: Welcome（协议版本 + 出生点 + 世界参数）
inline std::vector<uint8_t> makeWelcome(uint32_t protoVersion,
                                        float x, float y, float z,
                                        uint32_t seed, int renderDistance) {
    Writer w(MsgType::Welcome);
    w.u32(protoVersion).f32(x).f32(y).f32(z).u32(seed).i32(renderDistance);
    return w.frame();
}

// S2C: ChunkData（坐标 + 4096 字节方块）
inline std::vector<uint8_t> makeChunkData(int cx, int cy, int cz,
                                          const uint8_t* blocks, uint32_t n) {
    Writer w(MsgType::ChunkData);
    w.i32(cx).i32(cy).i32(cz);
    w.rawBytes(blocks, n);          // 长度由包头 length 界定，不再写一遍
    return w.frame();
}

// S2C: ChunkUnload（坐标）
inline std::vector<uint8_t> makeChunkUnload(int cx, int cy, int cz) {
    Writer w(MsgType::ChunkUnload);
    w.i32(cx).i32(cy).i32(cz);
    return w.frame();
}

// C2S: InputState（按键位掩码 + 鼠标增量 + 跳跃沿）
inline std::vector<uint8_t> makeInput(uint16_t keys, float mdx, float mdy, bool jump) {
    Writer w(MsgType::InputState);
    w.u16(keys).f32(mdx).f32(mdy).u8(jump ? 1 : 0);
    return w.frame();
}

// S2C: StateSync（权威位置 + 视角 + 常用统计）
inline std::vector<uint8_t> makeStateSync(uint32_t tick,
                                          float px, float py, float pz,
                                          float yaw, float pitch,
                                          float vy, uint8_t flags,
                                          uint32_t chunks, uint32_t gpuChunks,
                                          uint64_t vertices) {
    Writer w(MsgType::StateSync);
    w.u32(tick)
     .f32(px).f32(py).f32(pz)
     .f32(yaw).f32(pitch)
     .f32(vy).u8(flags)
     .u32(chunks).u32(gpuChunks)
     .u32((uint32_t)(vertices & 0xFFFFFFFFu))
     .u32((uint32_t)(vertices >> 32));
    return w.frame();
}

// StateSync 的 flags 位定义
inline constexpr uint8_t kFlagFly      = 1u << 0;
inline constexpr uint8_t kFlagOnGround = 1u << 1;

// C2S: Command（verb + 参数串）
inline std::vector<uint8_t> makeCommand(uint64_t id, const std::string& verb,
                                        const std::string& args) {
    Writer w(MsgType::Command);
    w.u32((uint32_t)(id & 0xFFFFFFFFu))
     .u32((uint32_t)(id >> 32))
     .str(verb)
     .str(args);
    return w.frame();
}

// S2C: CommandReply（id + 是否成功 + 文本）
inline std::vector<uint8_t> makeCommandReply(uint64_t id, bool ok, const std::string& text) {
    Writer w(MsgType::CommandReply);
    w.u32((uint32_t)(id & 0xFFFFFFFFu))
     .u32((uint32_t)(id >> 32))
     .u8(ok ? 1 : 0)
     .str(text);
    return w.frame();
}

// S2C: BlockChanged（世界坐标 + 新方块 ID）
inline std::vector<uint8_t> makeBlockChanged(int x, int y, int z, uint8_t id) {
    Writer w(MsgType::BlockChanged);
    w.i32(x).i32(y).i32(z).u8(id);
    return w.frame();
}

} // namespace net
