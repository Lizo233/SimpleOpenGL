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

    std::printf("\n=== 结果：%s（失败 %d 项）===\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
