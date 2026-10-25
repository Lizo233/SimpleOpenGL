// debugcube_winding_selftest.cpp —— 检查调试立方体的顶点绕序
//
// 开启 GL_CULL_FACE 后，绕序反的面会被剔除（立方体缺面）。
// 这里用叉积法线逐个校验 6 个面。
#include <cmath>
#include <cstdio>

#include "debugcube.h"

static int g_fail = 0;
static void check(bool cond, const char* what) {
    if (!cond) { std::printf("  [FAIL] %s\n", what); ++g_fail; }
}

struct V3 { float x, y, z; };
static V3 sub(const V3& a, const V3& b) { return { a.x-b.x, a.y-b.y, a.z-b.z }; }
static V3 cross(const V3& a, const V3& b) {
    return { a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x };
}

// 立方体六个面的外法线，顺序与 debugcube.h 的注释一致
static const V3 kExpected[6] = {
    {  0,  0,  1 },   // 0 前面 +Z
    {  0,  0, -1 },   // 1 后面 -Z
    { -1,  0,  0 },   // 2 左面 -X
    {  1,  0,  0 },   // 3 右面 +X
    {  0, -1,  0 },   // 4 底面 -Y
    {  0,  1,  0 },   // 5 顶面 +Y
};
static const char* kNames[6] = { "+Z前", "-Z后", "-X左", "+X右", "-Y底", "+Y顶" };

int main() {
    std::printf("=== 调试立方体绕序自检 ===\n\n");

    const int floatsPerVert = 6;
    const int total = (int)(sizeof(debugcube::kCubeVertices) / sizeof(float));
    const int vertCount = total / floatsPerVert;
    std::printf("  顶点数 = %d（期望 %d）\n", vertCount, debugcube::kVertexCount);
    check(vertCount == debugcube::kVertexCount, "顶点数应与 kVertexCount 一致");

    int ccw = 0;
    for (int f = 0; f < 6; ++f) {
        const int base = f * 6 * floatsPerVert;
        auto pos = [&](int i) -> V3 {
            const int o = base + i * floatsPerVert;
            return { debugcube::kCubeVertices[o],
                     debugcube::kCubeVertices[o + 1],
                     debugcube::kCubeVertices[o + 2] };
        };
        const V3 a = pos(0), b = pos(1), c = pos(2);
        const V3 n = cross(sub(b, a), sub(c, a));
        const float len = std::sqrt(n.x*n.x + n.y*n.y + n.z*n.z);
        const V3 nn = { n.x/len, n.y/len, n.z/len };
        const V3& e = kExpected[f];
        const float dot = nn.x*e.x + nn.y*e.y + nn.z*e.z;
        const bool ok = dot > 0.9f;
        if (ok) ++ccw;
        std::printf("  面 %d %-6s 法线=(%+.0f,%+.0f,%+.0f) 期望=(%+.0f,%+.0f,%+.0f) dot=%+.2f %s\n",
                    f, kNames[f], nn.x, nn.y, nn.z, e.x, e.y, e.z, dot,
                    ok ? "CCW" : "CW(会被剔除!)");
    }

    std::printf("\n  CCW 面数 = %d / 6\n", ccw);
    check(ccw == 6, "调试立方体所有面都应是逆时针");

    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
