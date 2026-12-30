// health_selftest.cpp —— 生命值与坠落伤害自检（不依赖 GL）
#include <cmath>
#include <cstdio>

#include "player.h"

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

// 以固定步长推进直到落地或超时，返回是否落地
static bool fallToGround(game::Player& p, world::World& w, float seconds) {
    const float dt = 1.0f / 120.0f;
    const int steps = (int)(seconds / dt + 0.5f);
    for (int i = 0; i < steps; ++i) {
        game::PlayerInput in;
        p.update(in, dt, w);
        if (p.onGround()) return true;
    }
    return p.onGround();
}

int main() {
    std::printf("=== health selftest ===\n");

    // 1. 初始状态
    {
        std::printf("[1] 初始生命值\n");
        game::Player p;
        check(near(p.health(), 20.0f), "默认 20 HP");
        check(near(p.maxHealth(), 20.0f), "maxHealth=20");
        check(!p.dead(), "初始未死亡");
    }

    // 2. 高处坠落扣血：10 格 -> floor(10-3)=7 伤害 -> 剩 13
    {
        std::printf("[2] 10 格坠落伤害\n");
        world::World w;
        makeGround(w);
        game::Player p;
        p.spawn(0.0f, 10.0f, 0.0f);
        const bool landed = fallToGround(p, w, 5.0f);
        std::printf("  landed=%d y=%.2f hp=%.1f fall=%.2f dmg=%.1f\n",
                    landed ? 1 : 0, p.pos().y, p.health(),
                    p.fallDistance(), p.takeFallDamage());
        check(landed, "5 秒内落地");
        check(near(p.health(), 13.0f, 0.5f), "10 格坠落约扣 7 HP");
        check(near(p.takeFallDamage(), 0.0f), "takeFallDamage 取走后清零");
    }

    // 3. 低处坠落不扣血：2 格
    {
        std::printf("[3] 2 格坠落无伤害\n");
        world::World w;
        makeGround(w);
        game::Player p;
        p.spawn(0.0f, 2.0f, 0.0f);
        fallToGround(p, w, 5.0f);
        std::printf("  y=%.2f hp=%.1f\n", p.pos().y, p.health());
        check(near(p.health(), 20.0f), "2 格坠落不扣血");
    }

    // 4. 飞行模式坠落不扣血
    {
        std::printf("[4] 飞行模式不扣血\n");
        world::World w;
        makeGround(w);
        game::Player p;
        p.spawn(0.0f, 10.0f, 0.0f);
        p.setFlyMode(true);
        fallToGround(p, w, 2.0f);
        check(near(p.health(), 20.0f), "飞行模式无坠落伤害");
    }

    // 5. 伤害、死亡、治疗、重置
    {
        std::printf("[5] 扣血/死亡/治疗/重置\n");
        game::Player p;
        p.damage(5.0f);
        check(near(p.health(), 15.0f), "扣 5 -> 15");
        p.heal(100.0f);
        check(near(p.health(), 20.0f), "治疗不会超过上限");
        p.damage(100.0f);
        check(near(p.health(), 0.0f) && p.dead(), "扣到 0 死亡");
        p.damage(5.0f);
        check(near(p.health(), 0.0f), "死后继续扣血仍为 0");
        p.resetHealth();
        check(near(p.health(), 20.0f) && !p.dead(), "重置回满血");
        p.setHealth(-3.0f);
        check(near(p.health(), 0.0f), "setHealth 负数夹到 0");
        p.setHealth(999.0f);
        check(near(p.health(), 20.0f), "setHealth 超上限夹到 20");
    }

    // 6. teleport 重置坠落距离
    {
        std::printf("[6] teleport 重置坠落距离\n");
        world::World w;
        makeGround(w);
        game::Player p;
        p.spawn(0.0f, 10.0f, 0.0f);
        const float dt = 1.0f / 120.0f;
        for (int i = 0; i < 30; ++i) {
            game::PlayerInput in;
            p.update(in, dt, w);
        }
        check(p.fallDistance() > 0.5f, "下落途中累计了坠落距离");
        p.teleport(0.0f, 10.0f, 0.0f);
        check(near(p.fallDistance(), 0.0f), "teleport 后坠落距离清零");
    }

    // 7. 自然回血：非满血每 5 秒 +1；伤害重置计时；死亡不回血
    {
        std::printf("[7] 自然回血 5s +1\n");
        world::World w;
        makeGround(w);
        game::Player p;
        p.spawn(0.0f, 0.0f, 0.0f);
        const float dt = 1.0f / 60.0f;
        auto advance = [&](float seconds) {
            const int n = (int)(seconds / dt + 0.5f);
            for (int i = 0; i < n; ++i) {
                game::PlayerInput in;
                p.update(in, dt, w);
            }
        };
        p.setHealth(10.0f);
        advance(4.9f);
        check(near(p.health(), 10.0f), "4.9 秒还没回血");
        advance(0.2f);
        check(near(p.health(), 11.0f), "5 秒后 +1");
        advance(5.0f);
        check(near(p.health(), 12.0f), "再过 5 秒再 +1");

        // 受伤重置计时：先攒 4 秒，再受伤，再等 4 秒仍不回血
        p.setHealth(10.0f);
        advance(4.0f);
        p.damage(1.0f);
        check(near(p.health(), 9.0f), "受伤扣 1");
        advance(4.0f);
        check(near(p.health(), 9.0f), "受伤后 4 秒不回血");
        advance(1.1f);
        check(near(p.health(), 10.0f), "受伤后满 5 秒 +1");

        // 满血不再累计
        p.setHealth(20.0f);
        advance(10.0f);
        check(near(p.health(), 20.0f), "满血不超过上限");

        // 死亡不回血
        p.setHealth(0.0f);
        advance(10.0f);
        check(near(p.health(), 0.0f) && p.dead(), "死亡不回血");
    }

    std::printf("\n%s (fail=%d)\n", g_fail == 0 ? "HEALTH_SELFTEST PASS" : "HEALTH_SELFTEST FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
