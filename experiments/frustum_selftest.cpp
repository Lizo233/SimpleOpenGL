// frustum_selftest.cpp —— 视锥剔除的数学自检
//
// 为什么必须自检：
//   剔除是「宁可多画，不能漏画」的保守判定。写错方向（比如把 positive
//   vertex 取成 negative vertex）不会崩、不会报错，只会让正对着你的
//   chunk 凭空消失——这是最难在代码评审里看出来的 bug。
//
// 判据全部从几何事实推导，不写死魔数：
//   1. 相机正前方 5 格的点必须可见
//   2. 相机正后方 5 格的点必须被剔除
//   3. 脚下方块在俯视时可见（pitch=-90）
//   4. 头顶方块在仰视时可见
//   5. 跨越视锥边界的 AABB 不能被误剔（这条最关键：漏画就死在这里）
//   6. 覆满整个视野的 AABB 必然可见
//   7. 远处超出 far plane 的必须被剔除
//   8. 绕 yaw 旋转 180° 后，前后判定必须恰好互换
#include <cstdio>
#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "frustum.h"

static int g_fail = 0;
static int g_total = 0;

static void check(bool cond, const char* what) {
    ++g_total;
    if (cond) {
        std::printf("  [ok]   %s\n", what);
    } else {
        std::printf("  [FAIL] %s\n", what);
        ++g_fail;
    }
}

// 构造一个与游戏一致的相机：yaw/pitch 转 look 方向，透视 70°，16:9
static glm::mat4 makeViewProj(const glm::vec3& eye, float yawDeg, float pitchDeg,
                              float aspect = 1920.0f / 1080.0f,
                              float fovDeg = 70.0f,
                              float nearP = 0.1f, float farP = 384.0f) {
    const float yr = glm::radians(yawDeg);
    const float pr = glm::radians(pitchDeg);
    // 与 world::forwardFromAngles 同口径：yaw=0 朝 -Z，正 pitch 抬头
    const glm::vec3 dir(std::sin(yr) * std::cos(pr),
                        std::sin(pr),
                        -std::cos(yr) * std::cos(pr));
    const glm::mat4 view = glm::lookAt(eye, eye + dir, glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(fovDeg), aspect, nearP, farP);
    return proj * view;
}

// 用「点」构造一个退化的 AABB，方便测单点
static bool pointVisible(const cull::Frustum& f, const glm::vec3& p) {
    return cull::aabbVisible(f, p, p);
}

int main() {
    std::printf("=== 视锥剔除自检 ===\n");

    const glm::vec3 eye(0.0f, 70.0f, 0.0f);

    // ---- 1/2: 正前方可见、正后方剔除 ----
    {
        std::printf("[test] 朝向判定（yaw=0 朝 -Z）\n");
        const cull::Frustum f = cull::fromViewProj(makeViewProj(eye, 0.0f, 0.0f));
        const glm::vec3 front(0.0f, 70.0f, -5.0f);
        const glm::vec3 back(0.0f, 70.0f, 5.0f);
        std::printf("  前方点 (0,70,-5) 可见 = %s\n", pointVisible(f, front) ? "是" : "否");
        check(pointVisible(f, front), "相机正前方 5 格必须可见");
        std::printf("  后方点 (0,70,+5) 可见 = %s\n", pointVisible(f, back) ? "是" : "否");
        check(!pointVisible(f, back), "相机正后方 5 格必须被剔除");
    }

    // ---- 3/4: 俯仰方向 ----
    {
        std::printf("[test] 俯仰（pitch=-90 朝下 / +90 朝上）\n");
        const glm::vec3 below(0.0f, 65.0f, 0.0f);
        const glm::vec3 above(0.0f, 75.0f, 0.0f);

        const cull::Frustum down = cull::fromViewProj(makeViewProj(eye, 0.0f, -90.0f));
        check(pointVisible(down, below), "俯视时脚下方块可见");
        check(!pointVisible(down, above), "俯视时头顶方块被剔除");

        const cull::Frustum up = cull::fromViewProj(makeViewProj(eye, 0.0f, 90.0f));
        check(pointVisible(up, above), "仰视时头顶方块可见");
        check(!pointVisible(up, below), "仰视时脚下方块被剔除");
    }

    // ---- 5: 跨界 AABB 不能被误剔（最关键） ----
    {
        std::printf("[test] 跨视锥边界的大 AABB 不能误剔\n");
        const cull::Frustum f = cull::fromViewProj(makeViewProj(eye, 0.0f, 0.0f));
        // 这个盒子的中心在相机左后方，但它的右下角伸进了视野。
        // 只看中心点的实现会误剔它——那正是「边缘 chunk 闪一下没了」的来源。
        const glm::vec3 mn(-40.0f, 60.0f, -8.0f);
        const glm::vec3 mx(-2.0f, 80.0f, 40.0f);
        const glm::vec3 center = (mn + mx) * 0.5f;
        std::printf("  盒中心 (%.1f,%.1f,%.1f) 在视野外，但盒体跨越视锥\n",
                    center.x, center.y, center.z);
        check(cull::aabbVisible(f, mn, mx), "跨界 AABB 必须判定为可见（不能误剔）");
    }

    // ---- 6: 包住相机的巨大 AABB 必然可见 ----
    {
        std::printf("[test] 包住相机的 AABB\n");
        const cull::Frustum f = cull::fromViewProj(makeViewProj(eye, 0.0f, 0.0f));
        check(cull::aabbVisible(f, eye - glm::vec3(50.0f), eye + glm::vec3(50.0f)),
              "包住相机的 AABB 必然可见");
    }

    // ---- 7: 超出远平面必须剔除 ----
    {
        std::printf("[test] 远平面\n");
        const float farP = 384.0f;
        const cull::Frustum f = cull::fromViewProj(makeViewProj(eye, 0.0f, 0.0f,
                                                               1.7778f, 70.0f, 0.1f, farP));
        const glm::vec3 near1(0.0f, 70.0f, -10.0f);
        const glm::vec3 beyond(0.0f, 70.0f, -(farP + 50.0f));
        check(pointVisible(f, near1), "距相机 10 格可见");
        check(!pointVisible(f, beyond), "超出 far plane 必须剔除");
    }

    // ---- 8: 转 180° 后前后互换 ----
    {
        std::printf("[test] yaw 旋转 180° 前后互换\n");
        const glm::vec3 front(0.0f, 70.0f, -5.0f);
        const glm::vec3 back(0.0f, 70.0f, 5.0f);
        const cull::Frustum a = cull::fromViewProj(makeViewProj(eye, 0.0f, 0.0f));
        const cull::Frustum b = cull::fromViewProj(makeViewProj(eye, 180.0f, 0.0f));
        const bool aF = pointVisible(a, front), aB = pointVisible(a, back);
        const bool bF = pointVisible(b, front), bB = pointVisible(b, back);
        std::printf("  yaw=0  : 前=%d 后=%d\n", (int)aF, (int)aB);
        std::printf("  yaw=180: 前=%d 后=%d\n", (int)bF, (int)bB);
        check(aF && !aB, "yaw=0 时前方可见、后方剔除");
        check(!bF && bB, "yaw=180 时判定必须恰好互换");
    }

    // ---- 9: 视野外的侧向点 ----
    {
        std::printf("[test] 侧向（视野角 70°，半角约 35°，横向更宽）\n");
        const cull::Frustum f = cull::fromViewProj(makeViewProj(eye, 0.0f, 0.0f));
        // 正侧方 100 格：远超出水平半视角（宽高比 16:9 时水平半角约 55°）
        const glm::vec3 side(100.0f, 70.0f, 0.0f);
        check(!pointVisible(f, side), "正侧方 100 格必须被剔除");
    }

    // ---- 10: 归一化检查（法线必须单位长） ----
    {
        std::printf("[test] 平面法线归一化\n");
        const cull::Frustum f = cull::fromViewProj(makeViewProj(eye, 37.0f, -21.0f));
        bool allUnit = true;
        for (int i = 0; i < 6; ++i) {
            const float len = glm::length(f.p[i].n);
            std::printf("  平面%d |n| = %.6f\n", i, len);
            if (std::fabs(len - 1.0f) > 1e-4f) allUnit = false;
        }
        check(allUnit, "六个平面法线都必须是单位向量");
    }

    std::printf("\n=== 结果：%s（失败 %d / 共 %d 项）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_fail, g_total);
    return g_fail == 0 ? 0 : 1;
}
