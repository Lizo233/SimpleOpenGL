// player_selftest.cpp —— Player 类的数值自检（不依赖 GL、不依赖输入采集）
//
// 只在纯逻辑层面验证 Player：视角夹紧、移动方向、重力、拾取、挖/放。
// 通过后再接进渲染与命令层，这样接线出问题时能立刻区分是类错还是接线错。
#include <cmath>
#include <cstdio>

#include "player.h"
#include "inventory.h"

static int g_fail = 0;

static void check(bool cond, const char* what) {
    if (!cond) {
        std::printf("  [FAIL] %s\n", what);
        ++g_fail;
    }
}

static bool near(float a, float b, float eps = 0.02f) {
    return std::fabs(a - b) < eps;
}

// 造一块 8x8 的地面，顶面在 y=0（方块占 y=-1..0）
static void makeGround(world::World& w, int size = 8) {
    const int h = size / 2;
    for (int x = -h; x < h; ++x) {
        for (int z = -h; z < h; ++z) {
            w.setBlockAt(x, -1, z, world::kBlockGrass);
        }
    }
}

// 以固定步长推进若干秒
static void run(game::Player& p, world::World& w,
                const game::PlayerInput& in, float seconds, float dt = 1.0f / 120.0f) {
    const int steps = (int)(seconds / dt + 0.5f);
    for (int i = 0; i < steps; ++i) {
        game::PlayerInput copy = in;
        copy.jump = (i == 0) && in.jump;   // 跳跃只在第一帧请求
        p.update(copy, dt, w);
    }
}

// 1. 初始状态与视口快照
static void testSpawnAndView() {
    std::printf("[test] 出生与视口快照\n");
    world::World w;
    makeGround(w);

    game::Player p;
    p.spawn(0.0f, 0.0f, 0.0f);

    std::printf("  pos=(%.2f,%.2f,%.2f) eye=(%.2f,%.2f,%.2f)\n",
                p.pos().x, p.pos().y, p.pos().z,
                p.eyePos().x, p.eyePos().y, p.eyePos().z);

    check(near(p.pos().y, 0.0f), "脚底应在 y=0");
    check(near(p.eyePos().y, 1.62f), "眼点应为脚底 + 1.62");

    const game::ViewParams v = p.view();
    check(near(v.eye.y, 1.62f), "view.eye 应是眼点而非脚底");
    check(near(v.yaw, 0.0f) && near(v.pitch, 0.0f), "初始朝向应为 yaw=0 pitch=0");
}

// 2. 视角：灵敏度、夹紧、yaw 归一
static void testLook() {
    std::printf("[test] 视角更新\n");
    world::World w;
    makeGround(w);

    game::Player p;
    p.spawn(0.0f, 0.0f, 0.0f);

    // 鼠标右移 100px -> yaw +12 度（灵敏度 0.12）
    {
        game::PlayerInput in;
        in.lookDx = 100.0f;
        p.update(in, 0.0f, w);
        std::printf("  右移 100px -> yaw=%.2f\n", p.yaw());
        check(near(p.yaw(), 12.0f), "yaw 应为 12");
    }

    // 鼠标下移 50px -> pitch -6 度
    {
        game::PlayerInput in;
        in.lookDy = 50.0f;
        p.update(in, 0.0f, w);
        std::printf("  下移 50px -> pitch=%.2f\n", p.pitch());
        check(near(p.pitch(), -6.0f), "pitch 应为 -6");
    }

    // 大幅上移应被夹紧在 +89
    {
        game::PlayerInput in;
        in.lookDy = -100000.0f;
        p.update(in, 0.0f, w);
        std::printf("  巨大上移 -> pitch=%.2f（上限 89）\n", p.pitch());
        check(near(p.pitch(), 89.0f), "pitch 应夹紧到 89");
    }

    // yaw 超 180 应归一
    {
        game::PlayerInput in;
        in.lookDx = 100000.0f;
        p.update(in, 0.0f, w);
        std::printf("  巨大右移 -> yaw=%.2f\n", p.yaw());
        check(p.yaw() >= -180.0f && p.yaw() <= 180.0f, "yaw 应归一到 [-180,180]");
    }
}

// 3. 移动方向随 yaw 变化
static void testMoveDirection() {
    std::printf("[test] 移动方向\n");

    // yaw=0 时 W 应朝 -Z
    {
        world::World w; makeGround(w);
        game::Player p; p.spawn(0.0f, 0.0f, 0.0f);
        game::PlayerInput in; in.forward = 1.0f;
        run(p, w, in, 1.0f);
        std::printf("  yaw=0 前进 -> pos=(%.3f,%.3f,%.3f)\n",
                    p.pos().x, p.pos().y, p.pos().z);
        check(p.pos().z < -2.5f, "应朝 -Z 移动约 3 格");
        check(near(p.pos().x, 0.0f), "x 不应偏移");
    }

    // yaw=90 时 W 应朝 +X
    {
        world::World w; makeGround(w);
        game::Player p; p.spawn(0.0f, 0.0f, 0.0f);
        // 先转 90 度（750px * 0.12 = 90）
        game::PlayerInput look; look.lookDx = 750.0f;
        p.update(look, 0.0f, w);

        game::PlayerInput in; in.forward = 1.0f;
        run(p, w, in, 1.0f);
        std::printf("  yaw=%.0f 前进 -> pos=(%.3f,%.3f,%.3f)\n",
                    p.yaw(), p.pos().x, p.pos().y, p.pos().z);
        check(p.pos().x > 2.5f, "应朝 +X 移动约 3 格");
    }

    // 俯仰不影响水平移动：pitch=-60 时前进仍只走水平
    {
        world::World w; makeGround(w);
        game::Player p; p.spawn(0.0f, 0.0f, 0.0f);
        game::PlayerInput look; look.lookDy = 500.0f;   // pitch -60
        p.update(look, 0.0f, w);

        game::PlayerInput in; in.forward = 1.0f;
        run(p, w, in, 1.0f);
        std::printf("  pitch=%.0f 前进 -> y=%.3f z=%.3f\n", p.pitch(), p.pos().y, p.pos().z);
        check(p.pos().z < -2.5f, "水平位移应正常");
        check(near(p.pos().y, 0.0f), "俯仰不应影响高度");
    }
}

// 4. 重力与落地
static void testGravity() {
    std::printf("[test] 重力与落地\n");
    world::World w; makeGround(w);

    game::Player p;
    p.spawn(0.0f, 10.0f, 0.0f);
    game::PlayerInput in;
    run(p, w, in, 3.0f);

    std::printf("  从 y=10 落地 -> y=%.4f onGround=%d vy=%.3f\n",
                p.pos().y, p.onGround() ? 1 : 0, p.vy());
    check(near(p.pos().y, 0.0f, 0.05f), "应停在地面顶面 y=0");
    check(p.onGround(), "落地后 onGround 应为 true");
    check(near(p.vy(), 0.0f, 0.05f), "落地后 vy 应为 0");
}

// 5. 飞行模式
static void testFly() {
    std::printf("[test] 飞行模式\n");
    world::World w; makeGround(w);

    game::Player p;
    p.spawn(0.0f, 5.0f, 0.0f);
    p.setFlyMode(true);

    game::PlayerInput idle;
    run(p, w, idle, 1.0f);
    std::printf("  飞行悬停 1 秒 -> y=%.3f\n", p.pos().y);
    check(near(p.pos().y, 5.0f, 0.05f), "飞行时无重力，应悬停");

    game::PlayerInput up; up.up = 1.0f;
    run(p, w, up, 1.0f);
    std::printf("  飞行上升 1 秒 -> y=%.3f\n", p.pos().y);
    check(p.pos().y > 5.5f, "飞行按上升应升高");

    // 关掉飞行后应开始下落
    p.setFlyMode(false);
    run(p, w, idle, 0.5f);
    std::printf("  关闭飞行 0.5 秒 -> y=%.3f\n", p.pos().y);
    check(p.pos().y < 12.0f, "关闭飞行后应下落");
}

// 5b. 飞行模式无碰撞：应能穿过方块
static void testFlyNoCollision() {
    std::printf("[test] 飞行模式无碰撞\n");
    world::World w;
    makeGround(w);

    // 在角色正前方堆一堵实心墙
    for (int y = 0; y <= 3; ++y) {
        for (int z = -4; z <= -2; ++z) {
            w.setBlockAt(0, y, z, world::kBlockGrass);
        }
    }

    // 重力模式：撞墙应被挡住
    {
        game::Player p;
        p.spawn(0.0f, 0.0f, 0.0f);
        game::PlayerInput in; in.forward = 1.0f;
        run(p, w, in, 2.0f);
        std::printf("  重力模式前进 2 秒 -> z=%.3f（应被墙挡住）\n", p.pos().z);
        check(p.pos().z > -2.0f, "重力模式不应穿过墙");
    }

    // 飞行模式：应穿过去
    {
        game::Player p;
        p.spawn(0.0f, 0.0f, 0.0f);
        p.setFlyMode(true);
        game::PlayerInput in; in.forward = 1.0f;
        run(p, w, in, 2.0f);
        std::printf("  飞行模式前进 2 秒 -> z=%.3f（应穿墙）\n", p.pos().z);
        check(p.pos().z < -4.0f, "飞行模式应穿过墙（无碰撞箱）");
        check(!p.onGround(), "飞行时 onGround 应为 false");
        check(near(p.vy(), 0.0f), "飞行时不应有竖直速度残留");
    }

    // 飞行模式可以竖直穿方块（按 up 从地面里升起来）
    {
        world::World w2;
        // 把角色整个埋进实心方块
        for (int x = -1; x <= 1; ++x)
            for (int y = 0; y <= 2; ++y)
                for (int z = -1; z <= 1; ++z)
                    w2.setBlockAt(x, y, z, world::kBlockGrass);

        game::Player p;
        p.spawn(0.0f, 0.0f, 0.0f);
        p.setFlyMode(true);
        game::PlayerInput in; in.up = 1.0f;
        run(p, w2, in, 1.0f);
        std::printf("  埋在方块里按上升 1 秒 -> y=%.3f（应能升出来）\n", p.pos().y);
        check(p.pos().y > 1.5f, "飞行模式应能从方块里升起（无碰撞）");
    }

    // 飞行模式下 WASD 只走水平：抬头 45° 按 W，高度不应变化
    {
        world::World w2; makeGround(w2, 64);
        game::Player p;
        p.spawn(0.0f, 10.0f, 0.0f);
        p.setFlyMode(true);

        // 抬头 45 度（lookDy 负值 = 抬头）
        game::PlayerInput look; look.lookDy = -375.0f;   // pitch +45
        p.update(look, 0.0f, w2);
        std::printf("  抬头到 pitch=%.0f 度\n", p.pitch());

        const float y0 = p.pos().y;
        game::PlayerInput in; in.forward = 1.0f;
        run(p, w2, in, 1.0f);
        std::printf("  抬头时按 W 1 秒 -> y=%.3f（应保持 %.3f 不变）, z=%.3f\n",
                    p.pos().y, y0, p.pos().z);
        check(near(p.pos().y, y0, 0.01f), "抬头时按 W 不应改变高度（WASD 只走水平）");
        check(p.pos().z < -2.5f, "水平位移应正常");
    }

    // 飞行模式下 Space/Shift 只走竖直：不应产生水平位移
    {
        world::World w2; makeGround(w2, 64);
        game::Player p;
        p.spawn(0.0f, 10.0f, 0.0f);
        p.setFlyMode(true);

        game::PlayerInput in; in.up = 1.0f;
        run(p, w2, in, 1.0f);
        std::printf("  只按 Space 1 秒 -> y=%.3f, x=%.3f z=%.3f（水平应不动）\n",
                    p.pos().y, p.pos().x, p.pos().z);
        check(p.pos().y > 12.0f, "Space 应上升");
        check(near(p.pos().x, 0.0f, 0.01f) && near(p.pos().z, 0.0f, 0.01f),
              "Space 不应产生水平位移");
    }
}

// 5c. 速度倍率（- / = / 0）
static void testSpeedScale() {
    std::printf("[test] 速度倍率\n");
    world::World w;
    makeGround(w);

    game::Player p;
    p.spawn(0.0f, 0.0f, 0.0f);

    check(near(p.speedScale(), 1.0f), "初始倍率应为 1");
    std::printf("  初始: 倍率 %.3f, 实际速度 %.2f 格/秒\n",
                p.speedScale(), p.effectiveSpeed());

    // 按两次 =
    p.speedScaleUp();
    p.speedScaleUp();
    std::printf("  按 2 次 = -> 倍率 %.3f（期望 4）\n", p.speedScale());
    check(near(p.speedScale(), 4.0f), "两次加倍应为 4");
    check(near(p.effectiveSpeed(), p.moveSpeed() * 4.0f), "实际速度应为 4 倍");

    // 按一次 -
    p.speedScaleDown();
    std::printf("  按 1 次 - -> 倍率 %.3f（期望 2）\n", p.speedScale());
    check(near(p.speedScale(), 2.0f), "减半后应为 2");

    // 按 0 恢复
    p.speedScaleReset();
    std::printf("  按 0 -> 倍率 %.3f（期望 1）\n", p.speedScale());
    check(near(p.speedScale(), 1.0f), "复位后应为 1");

    // 上限钳制：连续加倍很多次
    for (int i = 0; i < 20; ++i) p.speedScaleUp();
    std::printf("  连续 20 次 = -> 倍率 %.3f（上限 %.1f）\n",
                p.speedScale(), game::Player::kMaxSpeedScale);
    check(p.speedScale() <= game::Player::kMaxSpeedScale, "应钳制在倍率上限");

    // 下限钳制
    for (int i = 0; i < 20; ++i) p.speedScaleDown();
    std::printf("  连续 20 次 - -> 倍率 %.4f（下限 %.3f）\n",
                p.speedScale(), game::Player::kMinSpeedScale);
    check(p.speedScale() >= game::Player::kMinSpeedScale, "应钳制在倍率下限");

    // 倍率真的影响位移
    {
        world::World w2; makeGround(w2, 32);
        game::Player a; a.spawn(0.0f, 0.0f, 0.0f);
        game::PlayerInput in; in.forward = 1.0f;
        run(a, w2, in, 1.0f);
        const float d1 = std::fabs(a.pos().z);

        world::World w3; makeGround(w3, 64);
        game::Player b; b.spawn(0.0f, 0.0f, 0.0f);
        b.speedScaleUp();          // ×2
        run(b, w3, in, 1.0f);
        const float d2 = std::fabs(b.pos().z);

        std::printf("  1 秒位移: 倍率1 -> %.2f 格, 倍率2 -> %.2f 格（比值 %.2f）\n",
                    d1, d2, d2 / d1);
        check(near(d2 / d1, 2.0f, 0.15f), "倍率 2 的位移应约为 2 倍");
    }
}

// 6. 拾取：射线从眼睛出发
static void testPick() {    std::printf("[test] 拾取\n");
    world::World w; makeGround(w);

    game::Player p;
    p.spawn(0.0f, 0.0f, 0.0f);

    // 低头 60 度，应打到地面
    {
        game::PlayerInput look; look.lookDy = 500.0f;   // pitch -60
        p.update(look, 0.0f, w);
        const world::RayHit h = p.pick(w);
        std::printf("  低头 %.0f 度 pick -> hit=%d block=(%d,%d,%d) dist=%.3f\n",
                    p.pitch(), h.hit, h.bx, h.by, h.bz, h.distance);
        check(h.hit, "应命中地面");
        check(h.by == -1, "应命中 y=-1 的地面方块");
        // 眼睛 y=1.62，pitch=-60 -> 斜距 1.62/sin(60)=1.870
        check(near(h.distance, 1.870f, 0.02f), "斜距应约 1.870（从眼睛算）");
    }

    // 平视看不到地面
    {
        world::World w2; makeGround(w2);
        game::Player p2; p2.spawn(0.0f, 0.0f, 0.0f);
        const world::RayHit h = p2.pick(w2);
        std::printf("  平视 pick -> hit=%d\n", h.hit);
        check(!h.hit, "平视应打不到东西");
    }
}

// 7. 挖方块
static void testDig() {
    std::printf("[test] 挖方块\n");
    world::World w; makeGround(w);

    game::Player p;
    p.spawn(0.0f, 0.0f, 0.0f);
    game::PlayerInput look; look.lookDy = 500.0f;
    p.update(look, 0.0f, w);

    const world::RayHit before = p.pick(w);
    check(before.hit, "挖掘前应有目标");

    const game::ActOutcome out = p.dig(w);
    std::printf("  dig -> result=%s block=(%d,%d,%d) old=%d new=%d\n",
                game::actResultName(out.result), out.bx, out.by, out.bz,
                (int)out.oldBlock, (int)out.newBlock);
    check(out.result == game::ActResult::Ok, "挖掘应成功");
    check(out.oldBlock == world::kBlockGrass, "原方块应是草");
    check(out.newBlock == world::kBlockAir, "新值应是空气");

    // 该格应真的变空
    const int got = (int)w.blockAt(out.bx, out.by, out.bz);
    std::printf("  挖后该格 = %d\n", got);
    check(got == world::kBlockAir, "该格应变为空气");

    // 挖完后射线应穿透到同一层的更远处
    const world::RayHit after = p.pick(w);
    std::printf("  挖后 pick -> hit=%d block=(%d,%d,%d)\n",
                after.hit, after.bx, after.by, after.bz);
    // 注意：穿透后命中的是同一层(y=-1)更远的方块，所以要比 z 而不是 y。
    // 早先写成 after.by < out.by 会误判——同层时 by 相等。
    check(!after.hit || after.bz < out.bz, "射线应穿透到更远处（比较 z）");
}

// 8. 放方块：含防自困
static void testPlace() {
    std::printf("[test] 放方块\n");
    world::World w; makeGround(w);

    game::Player p;
    p.spawn(0.0f, 0.0f, 0.0f);

    // 低头约 20 度打远处地面，放置应在命中面外侧（y=0）
    // 注意地面必须造得够大：pitch=19.92° 时落点水平距离 = 1.62/tan(19.92°) ≈ 4.47，
    // 8×8 的地面（z 到 -4）会差一格够不到，导致 no_target 假失败。
    {
        world::World w3; makeGround(w3, 32);
        game::Player p3; p3.spawn(0.0f, 0.0f, 0.0f);
        game::PlayerInput look; look.lookDy = 166.0f;   // 约 -20 度
        p3.update(look, 0.0f, w3);
        const game::ActOutcome out = p3.place(w3, world::kBlockGrass);
        std::printf("  平缓低头 place -> result=%s target=(%d,%d,%d) created=%d\n",
                    game::actResultName(out.result), out.bx, out.by, out.bz,
                    out.createdChunk ? 1 : 0);
        check(out.result == game::ActResult::Ok, "远处放置应成功");
        check(out.by == 0, "应放在 y=0（地面之上）");
    }

    // 垂直向下放置：目标格会与身体重叠，应拒绝
    {
        world::World w2; makeGround(w2);
        game::Player p2; p2.spawn(0.0f, 0.0f, 0.0f);
        game::PlayerInput look; look.lookDy = 10000.0f;  // 夹紧到 -89，几乎垂直向下
        p2.update(look, 0.0f, w2);

        const world::RayHit hit = p2.pick(w2);
        std::printf("  垂直向下 pick -> hit=%d dist=%.3f\n", hit.hit, hit.distance);
        const game::ActOutcome out = p2.place(w2, world::kBlockGrass);
        std::printf("  垂直向下 place -> result=%s target=(%d,%d,%d)\n",
                    game::actResultName(out.result), out.bx, out.by, out.bz);
        // 目标格在脚底，与身体重叠 -> 应被拒绝
        check(out.result == game::ActResult::WouldTrapPlayer,
              "垂直向下放置应因会自困而被拒绝");
    }

    // 同样的垂直向下放置，但**飞行模式**下必须成功。
    //
    // 为什么这是正确行为：飞行没有碰撞、不受重力，玩家可以穿过方块，
    // 「卡住」在飞行时不存在。反过来「在脚下垫方块」正是飞行搭建筑
    // 最常见的用法，挡掉它等于飞行模式下不能盖东西。
    //
    // 这条断言同时守住反向：若哪天有人把 !flyMode_ 条件去掉，
    // 非飞行那条（上面）会立刻失败，两条一起构成「只在飞行时放宽」的证据。
    {
        world::World w2; makeGround(w2);
        game::Player p2; p2.spawn(0.0f, 0.0f, 0.0f);
        p2.setFlyMode(true);
        game::PlayerInput look; look.lookDy = 10000.0f;  // 夹紧到 -89，几乎垂直向下
        p2.update(look, 0.0f, w2);

        const game::ActOutcome out = p2.place(w2, world::kBlockGrass);
        std::printf("  飞行中垂直向下 place -> result=%s target=(%d,%d,%d)\n",
                    game::actResultName(out.result), out.bx, out.by, out.bz);
        check(out.result == game::ActResult::Ok,
              "飞行模式下垂直向下放置应成功");
        // 还要确认方块真的写进了世界，而不是只返回 Ok
        check(w2.blockAt(out.bx, out.by, out.bz) == world::kBlockGrass,
              "飞行中放置的方块真的写入了世界");
    }
}

// 8b. 放置用的方块 ID 是否真的生效
//
// 这条是物品栏的核心：选了泥土就必须放泥土，而不是永远放草。
// 光有 UI 不算数——UI 只改 selected，真正写进世界的是 place() 的 blockId 参数。
// 这里从 Hotbar 取 ID 一路走到 World 的方块值，验证整条链路一致。
static void testPlaceHonorsBlockId() {
    std::printf("[test] 放置方块 ID（物品栏 -> World）\n");

    // 两格地面：草在上、泥土在下，用来确认我们读到的是「新放的」而不是原有的
    for (uint8_t want : { (uint8_t)world::kBlockDirt, (uint8_t)world::kBlockGrass }) {
        world::World w; makeGround(w, 32);
        game::Player p; p.spawn(0.0f, 0.0f, 0.0f);

        game::PlayerInput look; look.lookDy = 166.0f;   // 约 -20 度，看远处地面
        p.update(look, 0.0f, w);

        const game::ActOutcome out = p.place(w, want);
        std::printf("  place(blockId=%d) -> result=%s target=(%d,%d,%d)\n",
                    (int)want, game::actResultName(out.result), out.bx, out.by, out.bz);
        check(out.result == game::ActResult::Ok, "放置应成功");
        check(out.newBlock == want, "返回的 newBlock 等于传入的 blockId");

        // 关键断言：世界里的实际值必须是我们要的那种方块
        const uint8_t got = w.blockAt(out.bx, out.by, out.bz);
        std::printf("  世界实际值 = %d（期望 %d）\n", (int)got, (int)want);
        check(got == want, "World 里写入的方块 ID 与请求一致");
    }

    // 端到端：Hotbar 选第 2 格（泥土）-> 取 current() -> place -> World 是泥土
    {
        world::World w; makeGround(w, 32);
        game::Player p; p.spawn(0.0f, 0.0f, 0.0f);
        game::PlayerInput look; look.lookDy = 166.0f;
        p.update(look, 0.0f, w);

        game::Inventory h;
        h.select(1);                       // 按数字键 2
        check(h.current() == world::kBlockDirt, "Inventory 第 2 格是泥土");

        const game::ActOutcome out = p.place(w, h.current());
        check(out.result == game::ActResult::Ok, "端到端放置成功");
        const uint8_t got = w.blockAt(out.bx, out.by, out.bz);
        std::printf("  端到端：选中格=%d -> 世界值=%d（期望泥土=2）\n",
                    (int)h.current(), (int)got);
        check(got == world::kBlockDirt, "端到端：右键放出的确实是选中的泥土");
    }

    // 空格子：currentEmpty 为真，调用方应跳过。这里验证「跳过」是有意义的——
    // 若真拿 kBlockAir 去 place，世界不会产生任何实心方块。
    {
        world::World w; makeGround(w, 32);
        game::Player p; p.spawn(0.0f, 0.0f, 0.0f);
        game::PlayerInput look; look.lookDy = 166.0f;
        p.update(look, 0.0f, w);

        // 自己造一个空槽，不依赖 Hotbar 的默认内容。
        // 原来这里写死 h.select(4) 并假设「第 5 格为空」——默认内容一变
        // （2026-12-04 物品栏从 2 格改成 9 格全满）这个测试就假失败了。
        // 测的是「空槽的行为」，就该自己把槽设空，而不是借用默认值。
        game::Inventory h;
        h.slots[4].clear();
        h.select(4);
        check(h.currentEmpty(), "第 5 格为空，调用方应跳过放置");

        const world::World::Counts before = w.counts();
        const game::ActOutcome out = p.place(w, h.current());   // 故意传空气
        const world::World::Counts after = w.counts();
        std::printf("  传空气放置 -> result=%s，实心方块 %d -> %d\n",
                    game::actResultName(out.result),
                    (int)before.solidBlocks, (int)after.solidBlocks);
        // 写空气不会增加实心方块数（这就是为什么空格必须跳过，而不是「放个空气」）
        check(after.solidBlocks == before.solidBlocks, "传空气不增加实心方块");
    }
}

// 9. 依赖边界：Player 的视口快照不含物理细节
static void testViewContract() {
    std::printf("[test] 视口快照契约\n");
    world::World w; makeGround(w);

    game::Player p;
    p.spawn(3.0f, 2.0f, -4.0f);
    p.setFlyMode(true);
    game::PlayerInput look; look.lookDx = 250.0f; look.lookDy = 100.0f;
    p.update(look, 0.0f, w);

    const game::ViewParams v = p.view();
    std::printf("  view: eye=(%.2f,%.2f,%.2f) yaw=%.1f pitch=%.1f roll=%.1f\n",
                v.eye.x, v.eye.y, v.eye.z, v.yaw, v.pitch, v.roll);
    check(near(v.eye.x, 3.0f) && near(v.eye.z, -4.0f), "eye 应跟随玩家位置");
    check(near(v.yaw, p.yaw()) && near(v.pitch, p.pitch()), "朝向应与玩家一致");
    // ViewParams 里不应有 vy/onGround 之类物理字段（编译期约束，此处仅记录）
    std::printf("  （ViewParams 只含 eye/yaw/pitch/roll，无物理字段）\n");
}

// 8b. 方块硬度与挖掘进度：普通模式按硬度累积，飞行模式瞬间挖
static void testMining() {
    std::printf("[test] 方块硬度与挖掘进度\n");

    // 普通模式：草方块 hardness=0.6s，按住 0.3s 还没挖掉，0.6s 挖掉
    {
        world::World w; makeGround(w);
        game::Player p; p.spawn(0.0f, 0.0f, 0.0f);
        game::PlayerInput look; look.lookDy = 500.0f;
        p.update(look, 0.0f, w);

        game::ActOutcome out;
        bool dug = false;
        // 先按 0.3 秒
        for (int i = 0; i < 18; ++i) {
            dug = p.updateMining(w, true, i == 0, 1.0f / 60.0f, out);
            if (dug) break;
        }
        check(!dug, "普通模式按住 0.3s 不应挖掉草方块");
        const float prog = p.miningProgress01(w);
        std::printf("  0.3s 进度 = %.2f\n", prog);
        check(prog > 0.4f && prog < 0.6f, "0.3s 进度应约 0.5");

        // 继续按到 0.7 秒
        for (int i = 0; i < 24; ++i) {
            dug = p.updateMining(w, true, false, 1.0f / 60.0f, out);
            if (dug) break;
        }
        check(dug && out.result == game::ActResult::Ok, "按住 0.6s 后应挖掉草方块");
        check(w.blockAt(out.bx, out.by, out.bz) == world::kBlockAir, "挖后该格应为空气");
    }

    // 松开左键：进度清零
    {
        world::World w; makeGround(w);
        game::Player p; p.spawn(0.0f, 0.0f, 0.0f);
        game::PlayerInput look; look.lookDy = 500.0f;
        p.update(look, 0.0f, w);
        game::ActOutcome out;
        for (int i = 0; i < 10; ++i)
            p.updateMining(w, true, i == 0, 1.0f / 60.0f, out);
        check(p.miningProgress01(w) > 0.1f, "按住中应有进度");
        p.updateMining(w, false, false, 1.0f / 60.0f, out);
        check(p.miningProgress01(w) == 0.0f, "松开后进度应清零");
    }

    // 飞行模式：按下沿瞬间挖掉，不看硬度
    {
        world::World w; makeGround(w);
        game::Player p; p.spawn(0.0f, 0.0f, 0.0f);
        p.setFlyMode(true);
        game::PlayerInput look; look.lookDy = 500.0f;
        p.update(look, 0.0f, w);
        game::ActOutcome out;
        const bool dug = p.updateMining(w, true, true, 1.0f / 60.0f, out);
        check(dug && out.result == game::ActResult::Ok, "飞行模式按下沿应瞬间挖掉草方块");
        check(w.blockAt(out.bx, out.by, out.bz) == world::kBlockAir, "飞行模式挖后该格应为空气");
    }

    // 基岩：普通模式挖不动；飞行模式无视硬度可瞬间挖掉
    // 注意落点：pitch=-60 时射线命中 (0,-1,-1)，不是脚下正下方。
    {
        world::World w;
        w.setBlockAt(0, -1, -1, world::kBlockBedrock);
        game::Player p; p.spawn(0.0f, 0.0f, 0.0f);
        game::PlayerInput look; look.lookDy = 500.0f;
        p.update(look, 0.0f, w);
        const world::RayHit hit = p.pick(w);
        check(hit.hit && hit.block == world::kBlockBedrock, "自检前提：射线应命中基岩");
        game::ActOutcome out;
        bool dug = false;
        for (int i = 0; i < 600; ++i) {
            dug = p.updateMining(w, true, i == 0, 1.0f / 60.0f, out);
            if (dug) break;
        }
        check(!dug, "普通模式按住 10s 也挖不掉基岩");
        check(w.blockAt(0, -1, -1) == world::kBlockBedrock, "基岩应还在原地");
        // 飞行模式：无视硬度，瞬间挖掉
        p.setFlyMode(true);
        const bool dugFly = p.updateMining(w, true, true, 1.0f / 60.0f, out);
        check(dugFly && out.result == game::ActResult::Ok, "飞行模式应能瞬间挖掉基岩");
        check(w.blockAt(0, -1, -1) == world::kBlockAir, "飞行模式挖后基岩应变成空气");
    }
}

int main() {
    std::printf("=== Player 自检 ===\n\n");
    testSpawnAndView(); std::printf("\n");
    testLook();         std::printf("\n");
    testMoveDirection();std::printf("\n");
    testGravity();      std::printf("\n");
    testFly();          std::printf("\n");
    testFlyNoCollision();std::printf("\n");
    testSpeedScale();   std::printf("\n");
    testPick();         std::printf("\n");
    testDig();          std::printf("\n");
    testMining();       std::printf("\n");
    testPlace();        std::printf("\n");
    testPlaceHonorsBlockId(); std::printf("\n");
    testViewContract();

    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
