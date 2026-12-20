// crack_selftest.cpp —— 挖掘裂纹的数据自检（不依赖 GL / stb）
//
// 验证：
//  1. 立方体顶点数 = 36，每顶点 5 float，坐标都在 [0,1] 内；
//  2. 贴图规格：kStageCount=10、kSize=16，且
//     assets/textures/crack/destroy_stage_0..9.png 全部存在、PNG 头里
//     的宽高都是 16x16（只读文件头，不解码像素）。
#include <cstdio>
#include <cstdint>
#include <vector>

#include "crack.h"

static int g_fail = 0;
static void check(bool cond, const char* what) {
    if (!cond) { std::printf("  [FAIL] %s\n", what); ++g_fail; }
}

// 从 PNG 的 IHDR 块读宽高（字节 16..23，大端）
static bool readPngSize(const char* path, int* w, int* h) {
    FILE* fp = std::fopen(path, "rb");
    if (!fp) return false;
    unsigned char hdr[24];
    const size_t n = std::fread(hdr, 1, sizeof(hdr), fp);
    std::fclose(fp);
    if (n != sizeof(hdr)) return false;
    static const unsigned char sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    for (int i = 0; i < 8; ++i) if (hdr[i] != sig[i]) return false;
    *w = (hdr[16] << 24) | (hdr[17] << 16) | (hdr[18] << 8) | hdr[19];
    *h = (hdr[20] << 24) | (hdr[21] << 16) | (hdr[22] << 8) | hdr[23];
    return true;
}

int main() {
    std::printf("=== 裂纹数据自检 ===\n");

    check(crack::kStageCount == 10, "阶段数 = 10（destroy_stage_0..9）");
    check(crack::kSize == 16, "贴图边长 = 16");

    // 立方体几何
    const std::vector<float> v = crack::buildCubeVertices();
    check((int)(v.size() / crack::kFloatsPerVertex) == crack::kVertexCount,
          "顶点数 = 36");
    bool inRange = true;
    for (size_t i = 0; i < v.size(); i += 5) {
        for (int k = 0; k < 3; ++k) {
            if (v[i + k] < 0.0f || v[i + k] > 1.0f) inRange = false;
        }
    }
    check(inRange, "顶点坐标都在 [0,1] 内");

    // 贴图文件
    for (int i = 0; i < crack::kStageCount; ++i) {
        char path[256];
        std::snprintf(path, sizeof(path),
                      "../assets/textures/crack/destroy_stage_%d.png", i);
        int w = 0, h = 0;
        const bool ok = readPngSize(path, &w, &h) &&
                        w == crack::kSize && h == crack::kSize;
        if (!ok) std::printf("  [FAIL] %s 缺失或尺寸不是 16x16 (%dx%d)\n", path, w, h);
        check(ok, "destroy_stage PNG 存在且为 16x16");
    }

    std::printf("\n=== 结果：%s（失败 %d 项）===\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
