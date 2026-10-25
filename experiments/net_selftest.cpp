// net 端到端自检：真实 TCP 回环，验证 Server + Client 收发
#include <cstdio>
#include <thread>
#include <chrono>
#include <vector>
#include <cstring>
#include "net/wire_server.h"
#include "net/wire_client.h"

static int g_fail = 0;
static void check(bool c, const char* w) {
    std::printf("  %s %s\n", c ? "[ok]  " : "[FAIL]", w);
    if (!c) ++g_fail;
}

// 轮询等待条件成立
template <typename F>
static bool waitFor(F pred, int ms = 3000) {
    for (int i = 0; i < ms / 5; ++i) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return pred();
}

int main() {
    std::printf("=== 网络层端到端自检 ===\n\n");

    net::Server srv;
    std::printf("[test] 服务端启动\n");
    check(srv.start(0), "启动成功");
    check(srv.port() != 0, "分配到端口");
    std::printf("  端口 = %u\n", srv.port());

    net::Client cli;
    std::printf("\n[test] 客户端连接\n");
    check(cli.connect("127.0.0.1", srv.port()), "连接成功");
    check(waitFor([&]{ return srv.connectionCount() == 1; }), "服务端看到 1 个连接");
    std::printf("  服务端连接数 = %d\n", srv.connectionCount());

    std::printf("\n[test] 客户端 -> 服务端\n");
    cli.send(net::makeHello(1));
    check(waitFor([&]{ return srv.incomingCount() >= 1; }), "服务端收到消息");
    {
        auto msgs = srv.takeIncoming();
        check(msgs.size() == 1, "收到 1 条");
        check(msgs[0].msg.type == net::MsgType::Hello, "类型 Hello");
        net::Reader r(msgs[0].msg.payload.data(), msgs[0].msg.payload.size());
        check(r.u32() == 1, "内容正确（协议版本 1）");
    }

    std::printf("\n[test] 服务端 -> 客户端\n");
    {
        // 服务端回一条 Welcome 给该连接
        auto in = srv.takeIncoming();   // 清空
        (void)in;
        // 需要知道 connId，这里直接广播更简单
        srv.broadcast(net::makeWelcome(1, 1.0f, 2.0f, 3.0f, 1337, 16));
        check(waitFor([&]{ return cli.incomingCount() >= 1; }), "客户端收到消息");
        auto msgs = cli.takeIncoming();
        check(msgs.size() == 1, "收到 1 条");
        check(msgs[0].type == net::MsgType::Welcome, "类型 Welcome");
        net::Reader r(msgs[0].payload.data(), msgs[0].payload.size());
        check(r.u32()==1, "协议版本");
        check(r.f32()==1.0f && r.f32()==2.0f && r.f32()==3.0f, "出生点");
        check(r.u32()==1337, "种子");
        check(r.i32()==16, "渲染距离");
    }

    std::printf("\n[test] 大包（chunk 4096 字节）\n");
    {
        std::vector<uint8_t> blocks(4096);
        for (int i=0;i<4096;++i) blocks[i]=(uint8_t)((i*7)&0xFF);
        srv.broadcast(net::makeChunkData(2,-3,4, blocks.data(), 4096));
        check(waitFor([&]{ return cli.incomingCount() >= 1; }), "收到大包");
        auto msgs = cli.takeIncoming();
        check(msgs.size()==1, "1 条消息");
        check(msgs[0].type==net::MsgType::ChunkData, "类型 ChunkData");
        net::Reader r(msgs[0].payload.data(), msgs[0].payload.size());
        check(r.i32()==2 && r.i32()==-3 && r.i32()==4, "坐标正确");
        std::vector<uint8_t> out(4096);
        check(r.rawBytes(out.data(), 4096), "读回数据");
        check(std::memcmp(out.data(), blocks.data(), 4096)==0, "逐字节一致");
    }

    std::printf("\n[test] 连发 100 条（考验粘包与队列）\n");
    {
        const int N = 100;
        for (int i = 0; i < N; ++i) {
            cli.send(net::makeInput((uint16_t)i, (float)i, -(float)i, i%2==0));
        }
        check(waitFor([&]{ return srv.incomingCount() >= (size_t)N; }, 5000),
              "服务端收齐 100 条");
        auto msgs = srv.takeIncoming();
        std::printf("  实际收到 %zu 条\n", msgs.size());
        check(msgs.size() == (size_t)N, "数量正确");
        // 校验顺序与内容
        bool orderOk = true;
        for (int i = 0; i < N && i < (int)msgs.size(); ++i) {
            if (msgs[i].msg.type != net::MsgType::InputState) { orderOk=false; break; }
            net::Reader r(msgs[i].msg.payload.data(), msgs[i].msg.payload.size());
            if (r.u16() != (uint16_t)i) { orderOk=false; break; }
        }
        check(orderOk, "顺序与内容完全一致（TCP 保序 + 分帧正确）");
    }

    std::printf("\n[test] 双向同时收发\n");
    {
        std::atomic<bool> stop{false};
        std::atomic<int> cliGot{0}, srvGot{0};
        // 客户端持续发
        std::thread t1([&]{
            int i = 0;
            while (!stop.load()) {
                cli.send(net::makeInput((uint16_t)(i++ & 0xFFFF), 0,0,false));
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        // 服务端持续广播
        std::thread t2([&]{
            int i = 0;
            while (!stop.load()) {
                srv.broadcast(net::makeStateSync((uint32_t)i++, 1,2,3, 0,0, 0, 0, 0,0,0));
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        stop.store(true);
        t1.join(); t2.join();
        // 收尾
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        auto s = srv.takeIncoming();
        auto c = cli.takeIncoming();
        srvGot = (int)s.size();
        cliGot = (int)c.size();
        std::printf("  双向各收到: 服务端 %d 条, 客户端 %d 条\n",
                    srvGot.load(), cliGot.load());
        check(srvGot.load() > 0, "服务端收到数据");
        check(cliGot.load() > 0, "客户端收到数据");
        check(cli.connected(), "双向压测后连接仍正常");
    }

    std::printf("\n[test] 断开\n");
    {
        cli.stop();
        check(waitFor([&]{ return srv.connectionCount() == 0; }, 2000),
              "客户端断开后服务端移除连接");
    }

    srv.stop();
    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail==0?"PASS":"FAIL", g_fail);
    return g_fail==0?0:1;
}
