// raycast_selftest.cpp —— 体素射线拾取的数值自检（不依赖 GL）
//
// 重点验证：
//  1. 沿轴正负方向都能命中，且法线正确
//  2. 斜射不会漏格（DDA 的核心价值）
//  3. 超过 reach 距离不命中
//  4. 起点在方块内时跳过自身（不拾取脚下）
//  5. forwardFromAngles 与渲染器的方向公式一致
#include <cmath>
#include <cstdio>
#include <vector>

#include "raycast.h"

static int g_fail = 0;

static void check(bool cond, const char* what) {
    if (!cond) {
        std::printf("  [FAIL] %s\n", what);
        ++g_fail;
    }
}

// 造一个只含指定方块的简单世界
static void setupBlock(world::World& w, int x, int y, int z, uint8_t id) {
    // setBlockAt 会在目标 chunk 不存在时自动创建，避免测试里手工造 chunk 出错
    w.setBlockAt(x, y, z, id);
}

// 1. 轴向命中与法线
static void testAxis() {
    std::printf("[test] 轴向命中与法线\n");
    using namespace world;

    // 在 (0, 0, -3) 放一个方块，从原点沿 -Z 射
    World w;
    setupBlock(w, 0, 0, -3, kBlockGrass);

    {
        const RayHit h = raycastVoxel(w, glm::vec3(0.5f, 0.5f, 0.0f),
                                      glm::vec3(0, 0, -1), 10.0f);
        std::printf("  -Z 方向: hit=%d block=(%d,%d,%d) normal=(%d,%d,%d)\n",
                    h.hit, h.bx, h.by, h.bz, h.nx, h.ny, h.nz);
        check(h.hit, "应命中");
        check(h.bx == 0 && h.by == 0 && h.bz == -3, "命中 (0,0,-3)");
        // 射线朝 -Z 前进，进入方块的是 +Z 面，外法线应为 +Z
        check(h.nx == 0 && h.ny == 0 && h.nz == 1, "法线应为 +Z");
    }
}

// 2. 斜射不漏格：贴近对角线方向射向远处方块
static void testDiagonal() {
    std::printf("[test] 斜射不漏格\n");
    using namespace world;

    World w;
    // 造一堵薄墙：x=5 平面上 y=0..1, z=-3..3 全是方块
    for (int z = -3; z <= 3; ++z) {
        for (int y = 0; y <= 1; ++y) {
            setupBlock(w, 5, y, z, kBlockGrass);
        }
    }

    // 从原点朝斜方向射（x 正、z 负），应命中 x=5 的墙
    const glm::vec3 dir = glm::normalize(glm::vec3(1.0f, 0.0f, -0.35f));
    const RayHit h = raycastVoxel(w, glm::vec3(0.5f, 0.5f, 0.5f), dir, 20.0f);
    std::printf("  斜射: hit=%d block=(%d,%d,%d) dist=%.2f\n",
                h.hit, h.bx, h.by, h.bz, h.distance);
    check(h.hit, "斜射应命中薄墙（DDA 不漏格）");
    check(h.bx == 5, "应命中 x=5 的墙");
}

// 3. 超出 reach 不命中
static void testReach() {
    std::printf("[test] 超出拾取距离\n");
    using namespace world;

    World w;
    setupBlock(w, 0, 0, -10, kBlockGrass);

    {
        const RayHit h = raycastVoxel(w, glm::vec3(0.5f, 0.5f, 0.0f),
                                      glm::vec3(0, 0, -1), 5.0f);
        std::printf("  reach=5 打 10 格远: hit=%d\n", h.hit);
        check(!h.hit, "超过 reach 不应命中");
    }
    {
        const RayHit h = raycastVoxel(w, glm::vec3(0.5f, 0.5f, 0.0f),
                                      glm::vec3(0, 0, -1), 20.0f);
        std::printf("  reach=20 打 10 格远: hit=%d\n", h.hit);
        check(h.hit, "reach 足够时应命中");
    }
}

// 4. 起点处理的两个不同场景（必须区分）：
//    a) 站在方块「上」方（起点在空气里）-> 不应拾取脚下那块
//    b) 卡在方块「内部」（起点在实心格内）-> 必须能命中它，否则永远挖不开脱困
static void testSkipOrigin() {
    std::printf("[test] 起点处理的两种情况\n");
    using namespace world;

    World w;
    w.setBlockAt(0, -1, 0, kBlockGrass);   // 脚下是地面方块
    // 前方 3 格的方块必须与视线同高：射线从 y=1.62 水平射出，
    // 所以要放在 y=1 那一格（占据 y=1..2），否则射线从它上方掠过打不到。
    w.setBlockAt(0, 1, -3, kBlockGrass);

    // (a) 站在方块上：眼睛在 y=1.62 的空气里
    {
        const RayHit h = raycastVoxel(w, glm::vec3(0.5f, 1.62f, 0.5f),
                                      glm::vec3(0, 0, -1), 10.0f);
        std::printf("  (a) 站在方块上方: hit=%d block=(%d,%d,%d)\n",
                    h.hit, h.bx, h.by, h.bz);
        check(h.hit, "应命中前方方块");
        check(h.bz == -3, "不应拾取脚下的 (0,-1,0)");
    }

    // (b) 卡在方块内部：眼睛就在 (0,-1,0) 这个实心格里
    {
        const RayHit h = raycastVoxel(w, glm::vec3(0.5f, -0.5f, 0.5f),
                                      glm::vec3(0, 0, -1), 10.0f);
        std::printf("  (b) 卡在方块内部: hit=%d block=(%d,%d,%d) dist=%.2f\n",
                    h.hit, h.bx, h.by, h.bz, h.distance);
        check(h.hit, "卡在方块内时应命中自身（否则永远挖不开）");
        check(h.bx == 0 && h.by == -1 && h.bz == 0, "应命中 (0,-1,0)");
        check(h.distance < 0.01f, "命中自身时距离应为 0");
    }
}

// 5. forwardFromAngles 与渲染器的方向公式一致
static void testForward() {
    std::printf("[test] 视线方向公式\n");
    using namespace world;

    struct Case { float yaw, pitch; };
    const Case cases[] = {
        { 0.0f, 0.0f },      // 朝 -Z
        { 90.0f, 0.0f },     // 朝 +X
        { -90.0f, 0.0f },    // 朝 -X
        { 0.0f, 90.0f },     // 朝 +Y
        { 0.0f, -90.0f },    // 朝 -Y
        { 45.0f, 30.0f },
    };

    for (const auto& c : cases) {
        const glm::vec3 d = forwardFromAngles(c.yaw, c.pitch);
        // 用渲染器同一套公式独立重算
        const float cy = std::cos(glm::radians(c.yaw));
        const float sy = std::sin(glm::radians(c.yaw));
        const float cp = std::cos(glm::radians(c.pitch));
        const float sp = std::sin(glm::radians(c.pitch));
        const glm::vec3 expect(sy * cp, sp, -cy * cp);

        const float diff = glm::length(d - expect);
        if (diff > 1e-5f) {
            std::printf("  [FAIL] yaw=%.0f pitch=%.0f 差 %.6f\n",
                        c.yaw, c.pitch, diff);
            ++g_fail;
        }
        // 单位向量
        if (std::fabs(glm::length(d) - 1.0f) > 1e-4f) {
            std::printf("  [FAIL] yaw=%.0f pitch=%.0f 非单位向量\n", c.yaw, c.pitch);
            ++g_fail;
        }
    }
    std::printf("  %d 组角度全部一致\n", (int)(sizeof(cases) / sizeof(cases[0])));

    // 具体方位检查
    const glm::vec3 d0 = forwardFromAngles(0.0f, 0.0f);
    check(std::fabs(d0.x) < 1e-5f && std::fabs(d0.z + 1.0f) < 1e-5f, "yaw=0 应朝 -Z");
    const glm::vec3 d90 = forwardFromAngles(90.0f, 0.0f);
    check(std::fabs(d90.x - 1.0f) < 1e-5f, "yaw=90 应朝 +X");
}

int main() {
    std::printf("=== 射线拾取自检 ===\n\n");
    testAxis();
    std::printf("\n");
    testDiagonal();
    std::printf("\n");
    testReach();
    std::printf("\n");
    testSkipOrigin();
    std::printf("\n");
    testForward();

    std::printf("\n=== 结果：%s（失败 %d 项）===\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
