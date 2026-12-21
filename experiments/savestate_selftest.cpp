// savestate_selftest.cpp —— 存档格式的自检（纯文本，不碰 SQLite / GL）
//
// 重点验三件事：
//   1. 往返：序列化再解析回来，每个字段都要一样
//   2. 向后兼容：旧版只有 "x,y,z" 的存档要能读
//   3. 抗损坏：字段缺失/写坏时不能整体失败，也不能崩
#include "savestate.h"

#include <cmath>
#include <cstdio>
#include <string>

static int g_fail = 0;
static int g_total = 0;

static void check(bool cond, const char* what) {
    ++g_total;
    if (cond) {
        std::printf("  [PASS] %s\n", what);
    } else {
        std::printf("  [FAIL] %s\n", what);
        ++g_fail;
    }
}

static bool feq(float a, float b, float tol = 1e-3f) {
    return std::fabs(a - b) <= tol;
}

// ---------------- 1. 往返 ----------------
static void testRoundTrip() {
    std::printf("\n[1] 序列化 -> 解析 往返\n");

    game::PlayerSave a;
    a.x = 14.6929f; a.y = 67.0f; a.z = -9.3298f;
    a.yaw = -90.5f; a.pitch = 12.25f;
    a.fly = true;
    a.slot = 4;
    for (int i = 0; i < game::kSaveHotbarSlots; ++i) a.hotbar[i] = (uint8_t)(i + 1);
    for (int i = 0; i < game::kSaveInventorySlots; ++i) {
        a.invId[i] = (uint8_t)((i % 15) + 1);
        a.invCount[i] = (uint8_t)((i % 64) + 1);
    }
    // 工具格：耐久要能往返
    a.invId[9] = game::kItemWoodenPickaxe;
    a.invCount[9] = 1;
    a.invDur[9] = 37;
    a.invId[10] = game::kItemIronPickaxe;
    a.invCount[10] = 1;
    a.invDur[10] = (uint8_t)game::maxDurabilityFor(game::kItemIronPickaxe);
    a.renderDistance = 20;
    a.hp = 13.5f;

    const std::string s = game::serialize(a);
    std::printf("  序列化结果: %s\n", s.c_str());

    game::PlayerSave b;
    const bool ok = game::parse(s, b);

    check(ok, "解析成功");
    check(b.valid, "valid 为真");
    check(feq(b.x, a.x) && feq(b.y, a.y) && feq(b.z, a.z), "位置一致");
    check(feq(b.yaw, a.yaw) && feq(b.pitch, a.pitch), "视角一致");
    check(b.fly == a.fly, "飞行状态一致");
    check(b.slot == a.slot, "选中槽位一致");
    check(b.renderDistance == a.renderDistance, "渲染距离一致");
    check(feq(b.hp, a.hp), "生命值一致");

    bool hotbarSame = true;
    for (int i = 0; i < game::kSaveHotbarSlots; ++i) {
        if (b.hotbar[i] != a.hotbar[i]) hotbarSame = false;
    }
    check(hotbarSame, "快捷栏九格全部一致");

    bool invSame = true;
    for (int i = 0; i < game::kSaveInventorySlots; ++i) {
        if (b.invId[i] != a.invId[i] || b.invCount[i] != a.invCount[i] ||
            b.invDur[i] != a.invDur[i]) invSame = false;
    }
    check(invSame, "完整物品栏 36 格 id/count/durability 全部一致");
    check(b.invDur[9] == 37 && b.invDur[10] == game::maxDurabilityFor(game::kItemIronPickaxe),
          "工具耐久往返一致（木镐 37 / 铁镐满耐久）");
    check(s.find("v=5") != std::string::npos, "序列化版本为 v=5");
    check(s.find(" inv=") != std::string::npos, "序列化含 inv= 字段");
    check(s.find(" hp=") != std::string::npos, "序列化含 hp= 字段");

    // 旧版存档没有 hp 字段：按满血 20 处理
    {
        game::PlayerSave old;
        check(game::parse("v=3 x=1 y=2 z=3 hp_missing=1", old), "v3 存档可解析");
        check(feq(old.hp, 20.0f), "缺 hp 字段默认满血 20");
    }
    // v4 存档：inv 只有 id:count，没有耐久；工具缺耐久补满耐久
    {
        game::PlayerSave old;
        check(game::parse("v=4 x=1 y=2 z=3 inv=0:0,17:1,18:1:5", old), "v4 物品栏可解析");
        check(old.invId[1] == game::kItemWoodenPickaxe &&
              old.invDur[1] == game::maxDurabilityFor(game::kItemWoodenPickaxe),
              "缺耐久字段的工具补满耐久");
        check(old.invId[2] == game::kItemStonePickaxe && old.invDur[2] == 5,
              "带耐久字段的工具按原值读回");
    }
}

// ---------------- 1b. v2 存档迁移 ----------------
static void testV2Migration() {
    std::printf("\n[1b] v2 存档（hotbar 列表）迁移\n");
    game::PlayerSave s;
    // 模拟旧存档：只有 hotbar，没有 inv
    const bool ok = game::parse("v=2 x=1 y=2 z=3 slot=2 hotbar=1,2,3,4,5,8,7,14,15 rd=16", s);
    check(ok, "v2 解析成功");
    check(s.slot == 2, "slot 读到");
    check(s.invId[0] == 1 && s.invCount[0] == 64, "第 1 格迁移成方块 1 满堆叠");
    check(s.invId[5] == 8 && s.invCount[5] == 64, "第 6 格迁移成方块 8 满堆叠");
    check(s.invId[9] == 0 && s.invCount[9] == 0, "背包格保持空");
}

// ---------------- 2. 旧格式兼容 ----------------
static void testLegacyFormat() {
    std::printf("\n[2] 旧版存档（只有位置）向后兼容\n");

    game::PlayerSave s;
    s.yaw = 45.0f;          // 预设一个非零值，用来确认"没被覆盖"
    s.slot = 3;
    const bool ok = game::parse("1.5,64,-2.5", s);

    check(ok, "旧格式解析成功");
    check(s.valid, "valid 为真");
    check(feq(s.x, 1.5f) && feq(s.y, 64.0f) && feq(s.z, -2.5f), "位置读到了");
    check(feq(s.yaw, 45.0f), "旧格式没有的字段保留默认值（不被清零）");
    check(s.slot == 3, "同上：槽位保留调用方默认值");
    check(!s.fly, "飞行默认关");
}

// ---------------- 3. 抗损坏 ----------------
static void testRobustness() {
    std::printf("\n[3] 损坏输入的健壮性\n");

    {
        game::PlayerSave s;
        check(!game::parse("", s), "空字符串返回 false");
        check(!s.valid, "空字符串不置 valid");
    }
    {
        game::PlayerSave s;
        check(!game::parse("garbage", s), "无等号且不是 x,y,z 的串返回 false");
    }
    {
        // 缺 y/z：能读到 x 就算部分成功，其余保留默认
        game::PlayerSave s;
        s.y = 70.0f;
        const bool ok = game::parse("v=2 x=5", s);
        check(ok, "缺字段仍返回 true");
        check(feq(s.x, 5.0f), "有的字段读到了");
        check(feq(s.y, 70.0f), "缺的字段保留默认值");
    }
    {
        // 值不是数字
        game::PlayerSave s;
        s.x = 9.0f;
        const bool ok = game::parse("v=2 x=abc y=1", s);
        check(ok, "值非法时仍能读到其它字段");
        check(feq(s.x, 9.0f), "非法值保留默认");
        check(feq(s.y, 1.0f), "后面的合法值照常读");
    }
    {
        // 槽位越界：夹紧而不是拒绝
        game::PlayerSave s;
        game::parse("v=2 slot=99", s);
        check(s.slot == game::kSaveHotbarSlots - 1, "越界槽位被夹到最后一格");
    }
    {
        game::PlayerSave s;
        game::parse("v=2 slot=-5", s);
        check(s.slot == 0, "负槽位被夹到 0");
    }
    {
        // 快捷栏少于 9 项：前面的读到，后面的保留默认
        game::PlayerSave s;
        for (int i = 0; i < game::kSaveHotbarSlots; ++i) s.hotbar[i] = 99;
        game::parse("v=2 hotbar=1,2,3", s);
        check(s.hotbar[0] == 1 && s.hotbar[2] == 3, "前三个读到了");
        check(s.hotbar[5] == 99, "缺的格子保留默认");
    }
    {
        // 键前缀陷阱：slot 不该匹配到 hotbar_slot
        game::PlayerSave s;
        s.slot = 7;
        game::parse("v=2 hotbar_slot=1", s);
        check(s.slot == 7, "slot 不会被 hotbar_slot 前缀误匹配");
    }
}

// ---------------- 4. 确定性 ----------------
static void testDeterminism() {
    std::printf("\n[4] 同一输入产生同一输出\n");

    game::PlayerSave a;
    a.x = 1.0f; a.y = 2.0f; a.z = 3.0f; a.yaw = 10.0f; a.pitch = -5.0f;
    const std::string s1 = game::serialize(a);
    const std::string s2 = game::serialize(a);
    check(s1 == s2, "两次序列化逐字节一致");
}

int main() {
    std::printf("=== 存档格式自检 ===\n");

    testRoundTrip();
    testV2Migration();
    testLegacyFormat();
    testRobustness();
    testDeterminism();

    std::printf("\n=== 结果：%s（%d 项，失败 %d）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_total, g_fail);
    return g_fail == 0 ? 0 : 1;
}
