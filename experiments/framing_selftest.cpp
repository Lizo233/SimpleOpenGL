// framing_selftest.cpp —— TCP 分帧自检
//
// 重点覆盖三种真实网络情况，这些是最容易写错又最难在真机复现的：
//   1. 粘包：一次 append 包含多个完整帧
//   2. 半包：帧被切成任意多段，逐段 append
//   3. 损坏：魔数错、长度非法 → 必须置 error 而不是崩或死循环
#include <cstdio>
#include <cstring>
#include <vector>
#include <string>
#include <random>

#include "net/wire_framing.h"

static int g_fail = 0;
static void check(bool c, const char* w) {
    std::printf("  %s %s\n", c ? "[ok]  " : "[FAIL]", w);
    if (!c) ++g_fail;
}

// 造一个 Hello 帧
static std::vector<uint8_t> helloFrame(uint32_t v) { return net::makeHello(v); }

int main() {
    std::printf("=== TCP 分帧自检 ===\n\n");

    std::printf("[test] 单个完整帧\n");
    {
        net::FrameParser p;
        auto f = helloFrame(7);
        check(p.append(f.data(), f.size()), "append 成功");
        std::vector<net::Message> msgs;
        check(p.parse(msgs) == 1, "切出 1 帧");
        check(msgs.size()==1 && msgs[0].type==net::MsgType::Hello, "类型是 Hello");
        check(p.pending() == 0, "无残留");
        net::Reader r(msgs[0].payload.data(), msgs[0].payload.size());
        check(r.u32()==7, "负载内容正确");
    }

    std::printf("\n[test] 粘包：两帧一次性到达\n");
    {
        net::FrameParser p;
        auto a = helloFrame(1);
        auto b = net::makeCommand(9, "set", "yaw=1");
        std::vector<uint8_t> both;
        both.insert(both.end(), a.begin(), a.end());
        both.insert(both.end(), b.begin(), b.end());
        p.append(both.data(), both.size());

        std::vector<net::Message> msgs;
        check(p.parse(msgs) == 2, "一次切出 2 帧");
        check(msgs[0].type==net::MsgType::Hello, "第 1 帧 Hello");
        check(msgs[1].type==net::MsgType::Command, "第 2 帧 Command");
        check(p.pending() == 0, "无残留");
    }

    std::printf("\n[test] 半包：逐字节喂入\n");
    {
        net::FrameParser p;
        auto f = helloFrame(42);
        std::vector<net::Message> msgs;
        size_t produced = 0;
        for (size_t i = 0; i < f.size(); ++i) {
            p.append(&f[i], 1);                 // 每次只喂 1 字节
            produced += p.parse(msgs);
        }
        std::printf("  逐字节喂 %zu 字节，共切出 %zu 帧\n", f.size(), produced);
        check(produced == 1, "最终切出 1 帧");
        check(msgs.size()==1 && msgs[0].type==net::MsgType::Hello, "内容正确");
        net::Reader r(msgs[0].payload.data(), msgs[0].payload.size());
        check(r.u32()==42, "负载完整（值 42）");
    }

    std::printf("\n[test] 半包：随机切分成多段\n");
    {
        // 造 5 个不同类型的帧
        std::vector<std::vector<uint8_t>> frames = {
            helloFrame(1),
            net::makeChunkUnload(1,2,3),
            net::makeInput(0x1F, 1.0f, 2.0f, true),
            net::makeBlockChanged(4,5,6,1),
            net::makeCommandReply(7, true, "ok"),
        };
        std::vector<uint8_t> stream;
        for (auto& f : frames) stream.insert(stream.end(), f.begin(), f.end());

        // 随机切成 1..20 字节的小段
        std::mt19937 rng(12345);
        std::uniform_int_distribution<size_t> dist(1, 20);
        net::FrameParser p;
        std::vector<net::Message> msgs;
        size_t pos = 0;
        int rounds = 0;
        while (pos < stream.size()) {
            size_t n = dist(rng);
            if (pos + n > stream.size()) n = stream.size() - pos;
            p.append(stream.data() + pos, n);
            pos += n;
            p.parse(msgs);
            ++rounds;
        }
        std::printf("  分 %d 段喂入，切出 %zu 帧\n", rounds, msgs.size());
        check(msgs.size() == frames.size(), "帧数与发送数一致");
        bool typesOk = true;
        for (size_t i = 0; i < msgs.size() && i < frames.size(); ++i) {
            net::Header h;
            if (!net::parseHeader(frames[i].data(), frames[i].size(), h)) { typesOk=false; break; }
            if (msgs[i].type != h.type) { typesOk = false; break; }
        }
        check(typesOk, "每帧类型与发送顺序一致");
        check(p.pending() == 0, "无残留");
    }

    std::printf("\n[test] 大 chunk 帧的分段接收\n");
    {
        std::vector<uint8_t> blocks(4096);
        for (int i=0;i<4096;++i) blocks[i]=(uint8_t)(i&0xFF);
        auto f = net::makeChunkData(1,2,3, blocks.data(), 4096);

        net::FrameParser p;
        std::vector<net::Message> msgs;
        // 按 1000 字节一段喂
        size_t pos = 0;
        while (pos < f.size()) {
            size_t n = (f.size()-pos > 1000) ? 1000 : (f.size()-pos);
            p.append(f.data()+pos, n);
            pos += n;
            p.parse(msgs);
        }
        check(msgs.size()==1, "切出 1 帧");
        net::Reader r(msgs[0].payload.data(), msgs[0].payload.size());
        check(r.i32()==1 && r.i32()==2 && r.i32()==3, "坐标正确");
        std::vector<uint8_t> out(4096);
        check(r.rawBytes(out.data(), 4096), "读回 4096 字节");
        check(std::memcmp(out.data(), blocks.data(), 4096)==0, "数据逐字节一致");
    }

    std::printf("\n[test] 损坏数据：魔数错必须报错\n");
    {
        net::FrameParser p;
        std::vector<uint8_t> junk = {0xAA,0xBB,0xCC,0xDD, 1,0, 0,0, 4,0,0,0};
        p.append(junk.data(), junk.size());
        std::vector<net::Message> msgs;
        p.parse(msgs);
        check(p.error(), "魔数错误应置 error");
        check(msgs.empty(), "不应产出任何帧");
    }

    std::printf("\n[test] 损坏数据：长度超上限必须报错\n");
    {
        net::FrameParser p;
        std::vector<uint8_t> bad(net::kHeaderSize, 0);
        // 正确魔数
        bad[0]=0x50; bad[1]=0x57; bad[2]=0x43; bad[3]=0x4D;
        // 类型 Hello
        bad[4]=0x01; bad[5]=0x00;
        // 长度 0xFFFFFFFF
        bad[8]=0xFF; bad[9]=0xFF; bad[10]=0xFF; bad[11]=0xFF;
        p.append(bad.data(), bad.size());
        std::vector<net::Message> msgs;
        p.parse(msgs);
        check(p.error(), "长度超上限应置 error");
        check(msgs.empty(), "不应产出帧");
    }

    std::printf("\n[test] 缓冲超限保护\n");
    {
        net::FrameParser p;
        std::vector<uint8_t> big(net::FrameParser::kMaxBuffer + 1, 0);
        check(!p.append(big.data(), big.size()), "超过缓冲上限应返回 false");
    }

    std::printf("\n[test] 残留数据不丢\n");
    {
        net::FrameParser p;
        auto a = helloFrame(1);
        auto b = helloFrame(2);
        // 先喂 a + b 的前 5 字节
        std::vector<uint8_t> part;
        part.insert(part.end(), a.begin(), a.end());
        part.insert(part.end(), b.begin(), b.begin()+5);
        p.append(part.data(), part.size());

        std::vector<net::Message> msgs;
        check(p.parse(msgs)==1, "先切出第 1 帧");
        check(p.pending()==5, "第 2 帧的前 5 字节留在缓冲");

        // 再喂 b 的剩余部分
        p.append(b.data()+5, b.size()-5);
        check(p.parse(msgs)==1, "切出第 2 帧");
        check(msgs.size()==2, "共 2 帧");
        net::Reader r(msgs[1].payload.data(), msgs[1].payload.size());
        check(r.u32()==2, "第 2 帧内容正确（值 2）");
    }

    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail==0?"PASS":"FAIL", g_fail);
    return g_fail==0?0:1;
}
