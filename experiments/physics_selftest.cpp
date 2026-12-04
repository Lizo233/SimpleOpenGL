// physics_selftest.cpp —— 重力与 AABB 碰撞的数值自检（不依赖 GL）
//
// 覆盖：
//  1. 静止悬空会下落并落在地面顶面（不穿透、不停在半空）
//  2. 跳跃最高点约 1.25 格，能落回原位
//  3. 站在地面时 onGround=true
//  4. 水平撞墙被卡住，但另一轴仍能移动（逐轴分离）
//  5. 走出边缘会掉落
//  6. 高速下落不穿透 1 格厚地板
//  7. 自由飞行模式无重力
#include <cmath>
#include <cstdio>

#include "physics.h"

static int g_fail = 0;

static void check(bool cond, const char* what) {
    if (!cond) {
        std::printf("  [FAIL] %s\n", what);
        ++g_fail;
    }
}

// 造一层 y=-1 的地面（方块占据 y=-1..0，顶面在 y=0）
static void makeGround(world::World& w, int size) {
    const int h = size / 2;
    for (int x = -h; x < h; ++x) {
        for (int z = -h; z < h; ++z) {
            w.setBlockAt(x, -1, z, world::kBlockGrass);
        }
    }
}

// 以固定步长模拟若干秒，返回最终状态
static physics::Body simulate(world::World& w, physics::Body body,
                              const glm::vec3& hv, bool jump,
                              float seconds, float dt,
                              bool gravity = true, float flyV = 0.0f) {
    const int steps = (int)(seconds / dt + 0.5f);
    for (int i = 0; i < steps; ++i) {
        // 跳跃只在第一帧请求
        physics::step(w, body, hv, (i == 0 && jump), dt, gravity, flyV);
    }
    return body;
}

// 1. 自由落体：从 10 格高落到地面，应停在 y=0
static void testFall() {
    std::printf("[test] 自由落体落地\n");
    world::World w;
    makeGround(w, 8);

    physics::Body b;
    b.pos = glm::vec3(0.0f, 10.0f, 0.0f);

    const physics::Body r = simulate(w, b, glm::vec3(0, 0, 0), false, 3.0f, 1.0f / 120.0f);
    std::printf("  从 y=10 落地后 y=%.4f onGround=%d vy=%.3f\n",
                r.pos.y, r.onGround ? 1 : 0, r.vel.y);
    check(std::fabs(r.pos.y - 0.0f) < 0.02f, "应恰好停在地面顶面 y=0");
    check(r.onGround, "落地后 onGround 应为 true");
    check(std::fabs(r.vel.y) < 0.01f, "落地后竖直速度应为 0");
}

// 2. 跳跃高度
static void testJump() {
    std::printf("[test] 跳跃高度\n");
    world::World w;
    makeGround(w, 8);

    physics::Body b;
    b.pos = glm::vec3(0.0f, 0.0f, 0.0f);
    // 先跑一帧让它落地
    b = simulate(w, b, glm::vec3(0, 0, 0), false, 0.1f, 1.0f / 120.0f);
    check(b.onGround, "起跳前应在地面上");

    // 逐帧跳跃，记录最高点
    float maxY = b.pos.y;
    physics::Body cur = b;
    bool jumped = false;
    for (int i = 0; i < 240; ++i) {
        physics::step(w, cur, glm::vec3(0, 0, 0), !jumped, 1.0f / 120.0f, true, 0.0f);
        if (!jumped) jumped = true;
        if (cur.pos.y > maxY) maxY = cur.pos.y;
    }
    std::printf("  跳跃最高点 y=%.3f（期望约 1.25）\n", maxY);
    // 理论高度 v²/(2g) = 81/64 = 1.266
    check(maxY > 1.1f && maxY < 1.45f, "跳跃高度应约 1.25 格");
    check(std::fabs(cur.pos.y) < 0.02f, "应落回起始高度");
}

// 3. 站立时 onGround 保持 true，且 vy 必须归零
static void testStanding() {
    std::printf("[test] 站立稳定性\n");
    world::World w;
    makeGround(w, 8);

    physics::Body b;
    b.pos = glm::vec3(0.0f, 0.0f, 0.0f);

    bool allGround = true;
    for (int i = 0; i < 120; ++i) {
        physics::step(w, b, glm::vec3(0, 0, 0), false, 1.0f / 120.0f, true, 0.0f);
        if (!b.onGround) allGround = false;
    }
    std::printf("  站立 1 秒后 y=%.4f onGround=%d vy=%.4f\n",
                b.pos.y, b.onGround ? 1 : 0, b.vel.y);
    check(allGround, "站立期间 onGround 应始终为 true");
    check(std::fabs(b.pos.y) < 0.02f, "站立时不应下陷");
    // 关键：落地探测时必须把 vy 清零，否则会累积成很大的负值
    check(std::fabs(b.vel.y) < 0.05f, "站立时 vy 应归零（不累积负速度）");
}

// 3b. 从高处落地后 vy 必须归零
static void testLandingVyZero() {
    std::printf("[test] 落地后 vy 归零\n");
    world::World w;
    makeGround(w, 8);

    physics::Body b;
    b.pos = glm::vec3(0.0f, 10.0f, 0.0f);
    // 落地后再多跑 0.5 秒，确认速度没有继续累积
    const physics::Body r = simulate(w, b, glm::vec3(0, 0, 0), false,
                                     2.0f, 1.0f / 120.0f);
    std::printf("  落地并静置后 y=%.4f vy=%.4f onGround=%d\n",
                r.pos.y, r.vel.y, r.onGround ? 1 : 0);
    check(r.onGround, "应在地面上");
    check(std::fabs(r.vel.y) < 0.05f, "落地静置后 vy 应归零");
}

// 4. 逐轴分离：撞墙时另一轴仍可动
static void testAxisSeparate() {
    std::printf("[test] 逐轴分离（撞墙仍可滑行）\n");
    world::World w;
    makeGround(w, 16);
    // 在 x=2 处砌一堵墙，y=0..2, z=-4..4
    for (int z = -4; z <= 4; ++z) {
        for (int y = 0; y <= 2; ++y) {
            w.setBlockAt(2, y, z, world::kBlockGrass);
        }
    }

    physics::Body b;
    b.pos = glm::vec3(0.0f, 0.0f, 0.0f);

    // 同时朝 +X 撞墙、朝 +Z 前进
    const physics::Body r = simulate(w, b, glm::vec3(5.0f, 0.0f, 5.0f), false,
                                     1.0f, 1.0f / 120.0f);
    std::printf("  斜撞墙后 pos=(%.3f, %.3f, %.3f)\n", r.pos.x, r.pos.y, r.pos.z);
    check(r.pos.x < 2.0f, "X 方向应被墙挡住（x<2）");
    check(r.pos.z > 2.0f, "Z 方向应能继续前进（不被墙粘住）");
}

// 5. 走出边缘会掉落
static void testWalkOffEdge() {
    std::printf("[test] 走出边缘掉落\n");
    world::World w;
    // 只在 z>=0 一侧造地面，走到 z<0 就会踩空
    for (int x = -4; x < 4; ++x) {
        for (int z = 0; z < 8; ++z) {
            w.setBlockAt(x, -1, z, world::kBlockGrass);
        }
    }

    physics::Body b;
    b.pos = glm::vec3(0.0f, 0.0f, 1.0f);

    // 朝 -Z 走 1.5 秒，会走出地面边界
    const physics::Body r = simulate(w, b, glm::vec3(0.0f, 0.0f, -4.0f), false,
                                     1.5f, 1.0f / 120.0f);
    std::printf("  走出边缘后 y=%.3f onGround=%d\n", r.pos.y, r.onGround ? 1 : 0);
    check(r.pos.y < -0.5f, "应掉落（y 明显小于 0）");
    check(!r.onGround, "掉落中 onGround 应为 false");
}

// 6. 高速下落不穿透 1 格厚地板
static void testNoTunnel() {
    std::printf("[test] 高速下落不穿透\n");
    world::World w;
    makeGround(w, 8);

    // 从极高处落下，达到终端速度
    physics::Body b;
    b.pos = glm::vec3(0.0f, 60.0f, 0.0f);

    // 用较大的 dt（模拟卡顿帧）验证子步拆分
    const physics::Body r = simulate(w, b, glm::vec3(0, 0, 0), false, 8.0f, 1.0f / 30.0f);
    std::printf("  dt=1/30 从 y=60 落地后 y=%.4f onGround=%d\n", r.pos.y, r.onGround ? 1 : 0);
    check(r.pos.y > -1.0f, "不应穿透到地板下方");
    check(std::fabs(r.pos.y) < 0.05f, "应停在地面顶面");
}

// 7. 飞行模式无重力
static void testFly() {
    std::printf("[test] 自由飞行无重力\n");
    world::World w;
    makeGround(w, 8);

    physics::Body b;
    b.pos = glm::vec3(0.0f, 5.0f, 0.0f);

    // 无输入，飞行模式：应悬停不下落
    const physics::Body hover = simulate(w, b, glm::vec3(0, 0, 0), false,
                                         1.0f, 1.0f / 120.0f, false, 0.0f);
    std::printf("  悬停 1 秒后 y=%.3f\n", hover.pos.y);
    check(std::fabs(hover.pos.y - 5.0f) < 0.05f, "飞行模式无输入应悬停");

    // 上升输入
    const physics::Body up = simulate(w, b, glm::vec3(0, 0, 0), false,
                                      1.0f, 1.0f / 120.0f, false, 1.0f);
    std::printf("  上升 1 秒后 y=%.3f\n", up.pos.y);
    check(up.pos.y > 5.5f, "飞行模式按上升应升高");
}

// 8. 脱困：起始就卡在方块里时，移动应能脱离
static void testStuckEscape() {
    std::printf("[test] 被困后能脱困\n");
    world::World w;
    makeGround(w, 8);
    // 把角色脚底所在的方块变成实心（模拟方块被放到脚下）
    w.setBlockAt(0, 0, 0, world::kBlockGrass);

    physics::Body b;
    b.pos = glm::vec3(0.0f, 0.0f, 0.0f);   // 起始就与 (0,0,0) 重叠

    check(physics::collides(w, b.pos), "起始应处于重叠状态");

    // 朝 +X 走 1 秒，应该能挪出去
    const physics::Body r = simulate(w, b, glm::vec3(4.0f, 0.0f, 0.0f), false,
                                     1.0f, 1.0f / 120.0f);
    std::printf("  脱困后 pos.x=%.3f\n", r.pos.x);
    check(r.pos.x > 0.5f, "应能移出被困方块");
}

// 9. 放置前校验：方块不能与角色身体重叠
static void testBlockOverlapsBody() {
    std::printf("[test] 放置重叠校验\n");
    using namespace physics;

    // 角色站在 (0,0,0)：AABB 是 x[-0.3,0.3], y[0,1.8], z[-0.3,0.3]
    const glm::vec3 anchor(0.0f, 0.0f, 0.0f);

    // 脚底那格 (0,0,0) 与身体重叠 -> 应判定重叠
    check(blockOverlapsBody(0, 0, 0, anchor), "脚底格应判为重叠");
    // 头部那格 (0,1,0) 也重叠（身高 1.8）
    check(blockOverlapsBody(0, 1, 0, anchor), "头部格应判为重叠");
    // 脚下一格 (0,-1,0) 不重叠（在脚下的地面）
    check(!blockOverlapsBody(0, -1, 0, anchor), "地面格不应判为重叠");
    // 侧移一格 (1,0,0) 不重叠（身体半宽 0.3）
    check(!blockOverlapsBody(1, 0, 0, anchor), "侧方一格不应判为重叠");
    std::printf("  5 项边界判定完成\n");
}

// 11. 落地必须一步吸附到整数面，不能停在半空再慢慢下沉
//
// 症状来源：旧实现在撞地时把位置退回「移动前」，而那是 vel*dt 的一个
// 子步，所以人停在离地面还有一点空隙的地方（实测 0.04）。之后每帧
// 速度变大、子步变细，空隙逐帧缩小——看起来就是落定后还在缓慢下沉。
static void testLandingSnap() {
    std::printf("[test] 落地一步吸附（不下沉）\n");
    world::World w;
    makeGround(w, 8);

    physics::Body b;
    b.pos = glm::vec3(0.0f, 6.0f, 0.0f);

    // 逐帧记录，找出「第一次 onGround 变 true」时的 y 与之后 30 帧的 y。
    const float dt = 1.0f / 60.0f;
    bool landed = false;
    float landY = 0.0f;
    float minAfter = 1e9f, maxAfter = -1e9f;
    int framesAfter = 0;

    for (int i = 0; i < 600; ++i) {
        physics::step(w, b, glm::vec3(0, 0, 0), false, dt, true, 0.0f);
        if (!landed && b.onGround) {
            landed = true;
            landY = b.pos.y;
        } else if (landed) {
            if (framesAfter < 30) {
                minAfter = std::min(minAfter, b.pos.y);
                maxAfter = std::max(maxAfter, b.pos.y);
                ++framesAfter;
            }
        }
    }

    std::printf("  首次落地 y=%.6f，之后 30 帧 y 范围 [%.6f, %.6f]\n",
                landY, minAfter, maxAfter);

    check(landed, "应该落地");
    // 核心断言：落地那一帧就已经在整数面上
    check(std::fabs(landY) < 1e-5f, "落地瞬间 y 就是 0（不是 0.04 之类的残余）");
    // 之后不能有任何漂移
    check(std::fabs(minAfter - maxAfter) < 1e-6f, "落地后 30 帧 y 完全不动");
    check(std::fabs(b.pos.y) < 1e-5f, "最终 y 精确为 0");
}

// 12. 从任意高度、任意帧率落地都应精确吸附
static void testLandingSnapVarious() {
    std::printf("[test] 不同高度/帧率都精确吸附\n");

    struct Case { float fromY; float dt; const char* label; };
    const Case cases[] = {
        {3.0f,   1.0f / 60.0f,  "y=3  dt=1/60"},
        {17.3f,  1.0f / 60.0f,  "y=17.3 dt=1/60"},
        {64.0f,  1.0f / 144.0f, "y=64 dt=1/144"},
        {50.0f,  1.0f / 30.0f,  "y=50 dt=1/30"},
        {2.5f,   1.0f / 240.0f, "y=2.5 dt=1/240"},
    };

    for (const auto& c : cases) {
        world::World w;
        makeGround(w, 8);
        physics::Body b;
        b.pos = glm::vec3(0.0f, c.fromY, 0.0f);

        const int steps = (int)(c.fromY * 2.0f / c.dt) + 400;
        for (int i = 0; i < steps; ++i) {
            physics::step(w, b, glm::vec3(0, 0, 0), false, c.dt, true, 0.0f);
        }

        char buf[160];
        std::snprintf(buf, sizeof(buf), "%s -> y=%.8f 精确为 0", c.label, b.pos.y);
        check(std::fabs(b.pos.y) < 1e-5f, buf);
        if (std::fabs(b.pos.y) >= 1e-5f) {
            std::printf("      实得 %.8f\n", b.pos.y);
        }
    }
}

// 13. 高处落地不应弹出负零
static void testNoNegativeZero() {
    std::printf("[test] 落地不产生 -0.0\n");

    world::World w;
    makeGround(w, 8);
    physics::Body b;
    b.pos = glm::vec3(0.0f, 12.0f, 0.0f);

    for (int i = 0; i < 600; ++i) {
        physics::step(w, b, glm::vec3(0, 0, 0), false, 1.0f / 60.0f, true, 0.0f);
    }

    // signbit 能区分 +0 和 -0，数值比较区分不了
    const bool negZero = std::signbit(b.pos.y);
    std::printf("  y=%.6f  signbit=%d\n", b.pos.y, negZero ? 1 : 0);
    check(!negZero, "y 不应是负零（HUD 会显示 -0.000）");
}

// 14. 真实游戏参数下的落地（240fps + 终端速度）
//
// 这条是回归测试的重点：前三个测试用 dt=1/60、落速 -9，落地瞬间一定
// 会撞到方块，走的是 moveAxis 里的吸附分支。但真实游戏是 240fps、
// 终端速度 -50，最后一帧只落 0.07~0.2，常常「停在离地面 0.01 的地方
// 而不碰撞」，靠 0.02 探针发现地面。那条路径不吸附就会缓慢下沉。
//
// 实测（修复前）落地位 y=64.0114，之后 5 个不同值：64.01 / 64.0103 /
// 64.0105 / 64.0111 / 64.0114。修复后恒为 64。
static void testLandingRealFps() {
    std::printf("[test] 真实参数落地（240fps + 终端速度）\n");

    struct Case { float dt; float fromY; const char* label; };
    const Case cases[] = {
        {1.0f / 240.0f, 90.0f, "240fps 从 y=90"},
        {1.0f / 240.0f, 64.5f, "240fps 从 y=64.5"},
        {1.0f / 144.0f, 90.0f, "144fps 从 y=90"},
        {1.0f / 60.0f,  90.0f, " 60fps 从 y=90"},
    };

    for (const auto& c : cases) {
        // 地面方块顶面在 y=64（方块占 63..64）
        world::World w;
        for (int x = -4; x < 4; ++x) {
            for (int z = -4; z < 4; ++z) {
                w.setBlockAt(x, 63, z, world::kBlockGrass);
            }
        }

        physics::Body b;
        b.pos = glm::vec3(0.0f, c.fromY, 0.0f);

        // 跑到落地，再多跑 60 帧确认不动
        bool landed = false;
        float landY = 0.0f;
        float minAfter = 1e9f, maxAfter = -1e9f;
        int after = 0;
        for (int i = 0; i < 60000; ++i) {
            physics::step(w, b, glm::vec3(0, 0, 0), false, c.dt, true, 0.0f);
            if (!landed && b.onGround) {
                landed = true;
                landY = b.pos.y;
            } else if (landed && after < 60) {
                minAfter = std::min(minAfter, b.pos.y);
                maxAfter = std::max(maxAfter, b.pos.y);
                ++after;
            }
            if (landed && after >= 60) break;
        }

        std::printf("  %s: 落地位 y=%.6f，之后范围 [%.6f, %.6f]\n",
                    c.label, landY, minAfter, maxAfter);

        char buf[180];
        std::snprintf(buf, sizeof(buf), "%s 落地即精确到 64", c.label);
        check(landed && std::fabs(landY - 64.0f) < 1e-5f, buf);
        std::snprintf(buf, sizeof(buf), "%s 落地后 60 帧不漂移", c.label);
        check(std::fabs(minAfter - maxAfter) < 1e-6f, buf);
    }
}

// 脚底陷进方块顶端一点点（63.9999）时必须抬回 64。
//
// 这不是虚构场景：真实游戏 gctl 读到过 y=63.9999，连 chunk 的 floor
// 换算都跨了边界（63.9999 -> chunk 3，64.0 -> chunk 4），导致每帧
// 重建 26301 条扫描表。
//
// 旧实现在这里只试 floor(pos.y)=63——那是方块自身，必然碰撞，于是
// 吸附被放弃、位置留在 63.9999 不动。现在 lo/hi 两边都试。
static void testLandingFromBelowSurface() {
    std::printf("[test] 脚底陷进地面时抬回整面\n");

    struct Case { float y; const char* label; };
    const Case cases[] = {
        {63.9999f, "63.9999（真实读数）"},
        {63.999f,  "63.999"},
        {63.9f,    "63.9"},
        {63.5f,    "63.5"},
    };

    for (const auto& c : cases) {
        world::World w;
        for (int x = -4; x < 4; ++x) {
            for (int z = -4; z < 4; ++z) {
                w.setBlockAt(x, 63, z, world::kBlockGrass);
            }
        }

        physics::Body b;
        b.pos = glm::vec3(0.0f, c.y, 0.0f);

        // 跑 200 帧，看最终停在哪
        for (int i = 0; i < 200; ++i) {
            physics::step(w, b, glm::vec3(0, 0, 0), false, 1.0f / 240.0f, true, 0.0f);
        }

        std::printf("  从 y=%s -> 停在 y=%.6f\n", c.label, b.pos.y);
        char buf[200];
        std::snprintf(buf, sizeof(buf), "%s 应抬回 64.0", c.label);
        check(std::fabs(b.pos.y - 64.0f) < 1e-5f, buf);
    }
}

int main() {
    std::printf("=== 物理自检 ===\n\n");
    testFall();
    std::printf("\n");
    testJump();
    std::printf("\n");
    testStanding();
    std::printf("\n");
    testLandingVyZero();
    std::printf("\n");
    testAxisSeparate();
    std::printf("\n");
    testWalkOffEdge();
    std::printf("\n");
    testNoTunnel();
    std::printf("\n");
    testFly();
    std::printf("\n");
    testStuckEscape();
    std::printf("\n");
    testBlockOverlapsBody();
    std::printf("\n");
    testLandingSnap();
    std::printf("\n");
    testLandingSnapVarious();
    std::printf("\n");
    testNoNegativeZero();
    std::printf("\n");
    testLandingRealFps();
    std::printf("\n");
    testLandingFromBelowSurface();

    std::printf("\n=== 结果：%s（失败 %d 项）===\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
