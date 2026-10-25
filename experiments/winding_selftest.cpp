// winding_selftest.cpp —— 检查 chunk 顶点绕序是否与面法线一致
//
// 目的：判断能否开启 GL_CULL_FACE。
// 原理：三角形 (a,b,c) 的法线 = (b-a) × (c-a)。
//   右手定则下，逆时针（CCW）绕序的法线指向观察者。
//   OpenGL 默认 GL_CCW 为正面。
//   所以：若某面算出的法线方向 == 该面应有的外法线，
//        则该面在「从外面看」时是逆时针（正面），可以安全开启剔除。
#include <cmath>
#include <cstdio>
#include <vector>

#include "chunk.h"
#include "chunkmesh.h"

static int g_fail = 0;

static void check(bool cond, const char* what) {
    if (!cond) {
        std::printf("  [FAIL] %s\n", what);
        ++g_fail;
    }
}

struct V3 { float x, y, z; };

static V3 sub(const V3& a, const V3& b) { return { a.x-b.x, a.y-b.y, a.z-b.z }; }
static V3 cross(const V3& a, const V3& b) {
    return { a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x };
}

// 六个面应有的外法线（与 chunkmesh.h 的 faces[] 顺序一致）
static const V3 kExpected[6] = {
    {  0,  1,  0 },   // 0 +Y
    {  0, -1,  0 },   // 1 -Y
    {  1,  0,  0 },   // 2 +X
    { -1,  0,  0 },   // 3 -X
    {  0,  0,  1 },   // 4 +Z
    {  0,  0, -1 },   // 5 -Z
};
static const char* kNames[6] = { "+Y", "-Y", "+X", "-X", "+Z", "-Z" };

int main() {
    std::printf("=== 顶点绕序自检（能否开启 GL_CULL_FACE）===\n\n");

    // 造一个孤立方块：六面都会生成
    world::Chunk chunk;
    chunk.pos = { 0, 0, 0 };
    chunk.set(0, 0, 0, world::kBlockGrass);

    std::vector<float> verts;
    world::buildChunkVertices(chunk, verts);

    const int floatsPerVert = 6;
    const int vertCount = (int)(verts.size() / floatsPerVert);
    std::printf("  单方块顶点数 = %d（期望 36）\n", vertCount);
    check(vertCount == 36, "单方块应为 36 顶点");

    // 每 6 个顶点 = 一个面（2 三角 × 3 顶点）
    const int faceCount = vertCount / 6;
    std::printf("  面数 = %d（期望 6）\n\n", faceCount);
    check(faceCount == 6, "应有 6 个面");

    int ccwCount = 0;   // 绕序正确的面数
    for (int f = 0; f < faceCount; ++f) {
        const int base = f * 6 * floatsPerVert;
        auto pos = [&](int i) -> V3 {
            const int o = base + i * floatsPerVert;
            return { verts[o], verts[o + 1], verts[o + 2] };
        };

        // 第一个三角形 (0,1,2)
        const V3 a = pos(0), b = pos(1), c = pos(2);
        const V3 n = cross(sub(b, a), sub(c, a));

        // 归一化
        const float len = std::sqrt(n.x*n.x + n.y*n.y + n.z*n.z);
        const V3 nn = { n.x/len, n.y/len, n.z/len };

        // 与预期法线比较（点积应接近 +1）
        const V3& e = kExpected[f];
        const float dot = nn.x*e.x + nn.y*e.y + nn.z*e.z;

        const bool ccw = dot > 0.9f;
        if (ccw) ++ccwCount;

        std::printf("  面 %d %-3s 算得法线=(%+.0f,%+.0f,%+.0f) 期望=(%+.0f,%+.0f,%+.0f) dot=%+.2f %s\n",
                    f, kNames[f], nn.x, nn.y, nn.z, e.x, e.y, e.z, dot,
                    ccw ? "CCW(正面)" : "CW(背面!)");
    }

    std::printf("\n  绕序正确的面 = %d / 6\n", ccwCount);
    if (ccwCount == 6) {
        std::printf("  结论：全部为 CCW，可以安全开启 GL_CULL_FACE\n");
    } else {
        std::printf("  结论：存在 CW 面，开启剔除会把这些面剔掉（出现破洞）\n");
        std::printf("        要么修正绕序，要么保持剔除关闭\n");
    }
    check(ccwCount == 6, "所有面都应是逆时针（正面）");

    std::printf("\n=== 结果：%s（失败 %d 项）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
