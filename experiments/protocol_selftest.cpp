// protocol 自检：包头、序列化往返、越界防护、坏包拒绝
#include <cstdio>
#include <cstring>
#include <vector>
#include <string>
#include "net/wire_protocol.h"

static int g_fail = 0;
static void check(bool c, const char* w) {
    std::printf("  %s %s\n", c ? "[ok]  " : "[FAIL]", w);
    if (!c) ++g_fail;
}

int main() {
    std::printf("=== 协议自检 ===\n\n");

    std::printf("[test] 包头\n");
    {
        auto f = net::makeHello(7);
        net::Header h;
        check(net::parseHeader(f.data(), f.size(), h), "合法包应解析成功");
        check(h.magic == net::kMagic, "魔数正确");
        check(h.type == net::MsgType::Hello, "类型正确");
        check(h.length == 4, "长度 = 4（一个 u32）");
        std::printf("  magic=0x%08X type=%u len=%u\n",
                    h.magic, (unsigned)h.type, h.length);
    }

    std::printf("\n[test] 坏包拒绝\n");
    {
        std::vector<uint8_t> bad = {1,2,3,4,5,6,7,8,9,10,11,12};
        net::Header h;
        check(!net::parseHeader(bad.data(), bad.size(), h), "魔数错误应拒绝");

        auto f = net::makeHello(7);
        check(!net::parseHeader(f.data(), 8, h), "不足 12 字节应拒绝");

        // 构造一个声称超大长度的包
        std::vector<uint8_t> huge(net::kHeaderSize, 0);
        huge[0]=0x50; huge[1]=0x57; huge[2]=0x43; huge[3]=0x4D;
        huge[8]=0xFF; huge[9]=0xFF; huge[10]=0xFF; huge[11]=0xFF;
        check(!net::parseHeader(huge.data(), huge.size(), h), "长度超上限应拒绝");
    }

    std::printf("\n[test] 小端序与往返\n");
    {
        net::Writer w(net::MsgType::Command);
        w.u16(0x1234).u32(0xDEADBEEF).i32(-12345).f32(3.5f).str("abc").u8(200);
        const auto& d = w.data();
        // 手工核对前几个字节的小端序
        check(d[0]==0x34 && d[1]==0x12, "u16 0x1234 小端 = 34 12");
        check(d[2]==0xEF && d[3]==0xBE && d[4]==0xAD && d[5]==0xDE,
              "u32 0xDEADBEEF 小端 = EF BE AD DE");

        net::Reader r(d.data(), d.size());
        check(r.u16()==0x1234, "u16 往返");
        check(r.u32()==0xDEADBEEF, "u32 往返");
        check(r.i32()==-12345, "i32 负数往返");
        check(r.f32()==3.5f, "f32 往返");
        check(r.str()=="abc", "字符串往返");
        check(r.u8()==200, "u8 往返");
        check(r.ok(), "读完仍 ok");
        check(r.remaining()==0, "无剩余");
    }

    std::printf("\n[test] 越界读取防护（不能崩，要置 failed）\n");
    {
        uint8_t tiny[2] = {1,2};
        net::Reader r(tiny, 2);
        r.u32();                                  // 需要 4 字节但只有 2
        check(!r.ok(), "读超出长度应置 failed");
        check(r.u32()==0, "failed 后继续读返回 0 而不崩");
        check(r.str().empty(), "failed 后读字符串返回空");
    }

    std::printf("\n[test] chunk 数据包（4096 字节）\n");
    {
        std::vector<uint8_t> blocks(4096);
        for (int i = 0; i < 4096; ++i) blocks[i] = (uint8_t)(i & 0xFF);
        auto f = net::makeChunkData(3, -2, 5, blocks.data(), 4096);

        net::Header h;
        check(net::parseHeader(f.data(), f.size(), h), "chunk 包头解析");
        check(h.type == net::MsgType::ChunkData, "类型是 ChunkData");
        std::printf("  帧总长 = %zu（包头 %zu + 12 字节坐标 + 4096）\n",
                    f.size(), net::kHeaderSize);
        check(f.size() == net::kHeaderSize + 12 + 4096, "帧长度正确");
        check(h.length == 12 + 4096, "负载长度 = 坐标 12 + 数据 4096");

        // 解析回来
        net::Reader r(f.data() + net::kHeaderSize, h.length);
        check(r.i32()==3 && r.i32()==-2 && r.i32()==5, "chunk 坐标往返（含负数）");
        std::vector<uint8_t> out(4096);
        uint32_t got = 0;
        check(r.rawBytes(out.data(), 4096), "读回 4096 字节");
        check(std::memcmp(out.data(), blocks.data(), 4096)==0, "方块数据逐字节一致");
    }

    std::printf("\n[test] 字符串长度上限\n");
    {
        net::Writer w(net::MsgType::Command);
        std::string big(70000, 'x');           // 超过 u16 上限
        w.str(big);
        net::Reader r(w.data().data(), w.data().size());
        const std::string back = r.str();
        std::printf("  原始 %zu -> 写回 %zu（u16 上限 65535）\n", big.size(), back.size());
        check(back.size() == 65535, "超长字符串应截到 u16 上限");
        check(r.ok(), "截断后仍能正常解析");
    }

    std::printf("\n[test] 各种消息帧都能构造\n");
    {
        struct { const char* name; std::vector<uint8_t> f; } cases[] = {
            {"Hello",     net::makeHello(1)},
            {"Welcome",   net::makeWelcome(1, 1,2,3, 1337, 16)},
            {"ChunkUnload", net::makeChunkUnload(1,2,3)},
            {"Input",     net::makeInput(0x1F, 1.5f, -2.5f, true)},
            {"StateSync", net::makeStateSync(100, 1,2,3, 45,-20, 0, 1, 26301, 2044, 3586200ull)},
            {"Command",   net::makeCommand(42, "set", "yaw=45")},
            {"CmdReply",  net::makeCommandReply(42, true, "ok")},
            {"BlockChanged", net::makeBlockChanged(1,2,3,1)},
        };
        for (auto& c : cases) {
            net::Header h;
            const bool ok = net::parseHeader(c.f.data(), c.f.size(), h)
                         && h.length == c.f.size() - net::kHeaderSize;
            std::printf("  %-13s 帧 %3zu 字节  负载 %3u  %s\n",
                        c.name, c.f.size(), h.length, ok ? "ok" : "FAIL");
            if (!ok) ++g_fail;
        }
    }

    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail==0?"PASS":"FAIL", g_fail);
    return g_fail==0?0:1;
}
