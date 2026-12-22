// main.cpp —— 主线程：窗口消息 + 控制通道；渲染交给 render::Renderer 的独立线程
//
// 架构（重构后）：
//   主线程  ── glfwPollEvents / 窗口消息 / 控制通道命令分发
//   渲染线程 ── 独占 GL 上下文，全速渲染
//
// 关键点：GL 上下文「迁移」而非复制，全程只有一个上下文，不需要 wglShareLists。
// 实测主线程完全阻塞 2 秒期间，渲染线程仍保持 240.9 fps。
//
// 命令行：
//   simplegl.exe --control              开启控制通道（默认关闭）
//   simplegl.exe --seconds N            N 秒后自退
//   simplegl.exe --frames N             N 帧后自退
//   simplegl.exe --capture              离屏渲染 + 自校验 + 存 output.png
#define _CRT_SECURE_NO_WARNINGS
// STBI 的实现必须在包含头文件之前定义，且全项目只在一处定义。
// 放在所有 include 之前，保证 main.cpp 与 renderer.h 里引入的 stb 头都走同一份实现。
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
// winsock2.h 必须在 windows.h 之前，否则 winsock.h 会先被引入导致大量重定义
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <locale>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <stb_image.h>
#include <stb_image_write.h>

#include "command_handler.h"
#include "gctl.h"
#include "input.h"
#include "logger.h"
#include "paths.h"
#include "player.h"
#include "renderer.h"
#include "sky.h"
#include "terrain.h"
#include "world.h"
#include "inventory.h"
#include "drops.h"
#include "savestate.h"
#include "menu.h"         // 菜单状态机（纯逻辑，不碰 GL）
#include "worlds.h"       // 存档目录扫描
#include "storage.h"
#include "worldloader.h"
#include "audio.h"        // 只有声明；miniaudio 实现在 audio_device.cpp

// renderer.h 的静态成员定义（本处唯一）
render::PngWriter render::Renderer::s_pngWriter = nullptr;

// 注入给渲染线程的 PNG 编码器（用 stb_image_write）
static bool pngWriterImpl(const char* path, int w, int h,
                          const unsigned char* rgbTopLeft, int rowStride) {
    return stbi_write_png(path, w, h, 3, rgbTopLeft, rowStride) != 0;
}

// JSON 取值工具与 cameraJson 已移到 command_handler.h（命名空间 game）

// 场景自校验：验证「真实地形画面」而不是「GL 能画三角形」。
//
// 判据全部可由几何与常量推导，不写死阈值：
//  1. 草地（草绿）像素占比要占多数  —— 相机俯视 25°，视锥大部分打在地面上
//  2. 天空（地平线色）像素出现在画面上方 —— 地平线应位于图像上半部
//  3. 画面不能是纯色 —— 草地与天空两种颜色都要有，否则说明没画出地形
//  4. 草地颜色要有纹理变化（grass_top 不是纯色贴图）
static bool selfCheckScene(const std::vector<unsigned char>& rgb, int width, int height) {
    if (width <= 0 || height <= 0) return false;
    const size_t total = (size_t)width * height;

    // 天空基准色 = 清屏色（地平线色），与渲染路径同源
    const int skyR = (int)(sky::kHorizonColor.r * 255.0f + 0.5f);
    const int skyG = (int)(sky::kHorizonColor.g * 255.0f + 0.5f);
    const int skyB = (int)(sky::kHorizonColor.b * 255.0f + 0.5f);

    long grassPixels = 0;    // 偏绿的像素（草地）
    long skyPixels = 0;      // 接近地平线色的像素（天空）
    long skyTopHalf = 0;     // 天空色出现在上半部的数量
    long skyBottomHalf = 0;

    // 「偏绿」的判据：G 明显高于 R 和 B。grass_top 平均色约 (109,147,34)
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const size_t i = ((size_t)y * width + x) * 3;
            const int r = rgb[i + 0], g = rgb[i + 1], b = rgb[i + 2];

            if (g > 60 && g > r + 12 && g > b + 30) ++grassPixels;

            // 天空：三通道都接近地平线色（容差 24，覆盖渐变与雾）
            const int dr = std::abs(r - skyR);
            const int dg = std::abs(g - skyG);
            const int db = std::abs(b - skyB);
            if (dr < 24 && dg < 24 && db < 24) {
                ++skyPixels;
                if (y < height / 2) ++skyTopHalf; else ++skyBottomHalf;
            }
        }
    }

    const double grassPct = 100.0 * grassPixels / (double)total;
    const double skyPct = 100.0 * skyPixels / (double)total;
    const double skyTopPct = (skyPixels > 0)
                                 ? 100.0 * skyTopHalf / (double)skyPixels : 0.0;

    std::printf("[scene] 背景基准 (地平线色) = (%d,%d,%d)\\n", skyR, skyG, skyB);
    std::printf("[scene] 草地像素 %.2f%%  天空像素 %.2f%%  其中上半部 %.1f%%\\n",
                grassPct, skyPct, skyTopPct);

    // 判据 1：俯视 25°，地面应占据画面主要部分。下限取 35%（保守），上限 99%
    const bool enoughGrass = (grassPct >= 35.0 && grassPct <= 99.0);
    // 判据 2：天空必须存在，且主要在上半部（地平线在中间偏上）
    const bool skyOnTop = (skyPct >= 1.0 && skyTopPct >= 60.0);
    // 判据 3：不能只有一种颜色（否则地形没画出来）
    const bool bothPresent = (grassPct > 1.0) && (skyPct > 0.5);

    std::printf("[scene] 判据: 草地>=35%% = %s, 天空在上半部 = %s, 两色共存 = %s\\n",
                enoughGrass ? "是" : "否", skyOnTop ? "是" : "否",
                bothPresent ? "是" : "否");

    const bool pass = enoughGrass && skyOnTop && bothPresent;
    std::printf("[scene] 结论 = %s\\n", pass ? "PASS" : "FAIL");
    return pass;
}

// 地下实心性自校验：直接查方块数据，验证「地表以下填到基岩」。
//
// 为什么不用截图判据：试过「侧面剖面像素占比」，但薄壳地形从远处看，
// 起伏的侧壁会叠出大量泥土色（实测薄壳也有 16.47% 剖面、23.76% 下半部泥土），
// 与实心的 26.14%/43.10% 区分度不足，判据会误判通过——那是自证，不是验证。
//
// 为什么不能拿 columnRange 的 lo 当判据：
//   第一版用「检查到 lo 为止都实心」，但 lo 正是实现自己算出来的
//   （薄壳时 lo=hi-4），等于用实现验证实现，循环论证——
//   对照实验证实薄壳地形也能 100% 通过。
//
// 所以判据只用**独立于实现的绝对高度**：
//   在若干个固定 y 上检查「该 y 到底该不该有方块」，
//   期望值由地形高度独立算出（y < 地表高度 且 y >= 0 就该是实心），
//   完全不引用 cfg.bedrockY 之外的实现细节。
static bool selfCheckUnderground(world::World& w, const terrain::Config& cfg,
                                 int sampleRadius) {
    int columnsChecked = 0;
    int grassOk = 0, solidOk = 0, bedrockOk = 0, airAboveOk = 0;
    int layeredOk = 0;   // 分层完全正确（草/泥/石/基岩各就各位）的列数
    int caveCols = 0;    // 该列地下至少有一格是洞穴的列数

    // 采样范围必须与加载器**用同一个判定**，否则会把「没加载的 chunk」
    // 误判成「地形有洞」。
    //
    // 加载器的判定是 chunk 坐标上的圆柱：dx²+dz² ≤ R²（dx,dz 为 chunk 差）。
    // 所以这里也按 chunk 坐标采样，只取圆内的 chunk，再换算成方块坐标。
    const int R = sampleRadius;

    // 独立于实现的期望：基岩层以下无方块，以上到地表全是实心。
    // 这个值来自需求（「填充到 y=0」），不是从生成逻辑里读出来的。
    const int expectBedrock = cfg.bedrockY;

    // 洞穴保护层的厚度：从需求读，不写死。
    // 2026-12-07 加洞穴后，判据从「地下全实心」改成「保护层实心」——
    // 洞穴本来就要挖空地下，再断言「全实心」等于自相矛盾。
    const int guard = cfg.cave.enabled ? cfg.cave.surfaceGuard : 0;

    for (int cx = -R; cx <= R; ++cx) {
        for (int cz = -R; cz <= R; ++cz) {
            // 与 WorldLoader::inLoadRange 完全一致的判定
            if (cx * cx + cz * cz > R * R) continue;

            // 跳过内容不是「本次现生成的原样地形」的 chunk。
            //
            // 为什么必须跳：这条断言验的是**地形生成规则**（草/泥/石/基岩
            // 各就各位）。玩家挖过的 chunk、以及从存档读回来的 chunk 里，
            // 那些格子本来就不该还在原位，拿生成规则去断言它们是自相矛盾的
            // ——它必然失败，而失败说明不了任何代码问题。
            //
            // 实测过一次：主存档 40 个改动过的 chunk 让分层正确率掉到
            // 91.4%，看着像回归，其实是判据用错了对象。
            // 全新存档是 100%，那才是这条断言该看的样本。
            //
            // 注意不能只看 isModified：从库里读回来的块 modified=false
            // （内容已与库一致，不需要回写），但它确实不是原样地形。
            // 这也是为什么加了 fromStorage 这个独立标记。
            {
                // 注意：ChunkPos 是 {x,y,z} 三元组，采样列属于哪个 chunk
                // 要看它的 y 落在哪一层。写成 ChunkPos{cx, cz} 会把 cz
                // 塞进 y、z 变 0，查的是脚下基岩那一层——永远查不到改动，
                // 等于这段跳过逻辑从来没生效过（实测踩过这个坑）。
                const int hProbe = terrain::heightAt(cx * world::kChunkSize + 8,
                                                     cz * world::kChunkSize + 8, cfg);
                const world::ChunkPos cp{ cx, hProbe / world::kChunkSize, cz };
                if (!w.isTerrainOriginal(cp)) continue;
            }

            // 每个 chunk 内取一个代表列（中心附近），避免逐格全扫
            const int x = cx * world::kChunkSize + 8;
            const int z = cz * world::kChunkSize + 8;

            // 地表高度：只用 heightAt（需求定义的函数），不看列区间
            const int h = terrain::heightAt(x, z, cfg);
            ++columnsChecked;

            // 1. 地表最顶层必须是草（洞穴永远不挖草，这条必须 100%）
            if (w.blockAt(x, h - 1, z) == world::kBlockGrass) ++grassOk;

            // 2. 地表保护层必须全是实心：深度 1..guard 逐格检查。
            //    这是洞穴功能的**核心不变量**——洞穴可以挖空地下，
            //    但绝不能把地表挖成麻子脸，否则玩家会掉进露天竖井。
            //    原来这里抽查 1/5/10/20/40 格并断言全实心，
            //    加了洞穴之后那些深度本来就该是空的，判据必须跟着改。
            bool guardSolid = true;
            for (int d = 1; d <= guard; ++d) {
                const int y = h - 1 - d;
                if (y < expectBedrock) break;
                if (w.blockAt(x, y, z) == world::kBlockAir) {
                    guardSolid = false;
                    break;
                }
            }
            // 保护层以下到基岩之间，允许有洞穴，但不能整列全空
            // （整列全空说明保护层算错了或者洞穴把山体掏穿）。
            if (guardSolid) {
                bool anySolidBelow = false;
                for (int y = expectBedrock + 1; y < h - guard; ++y) {
                    if (w.blockAt(x, y, z) != world::kBlockAir) { anySolidBelow = true; break; }
                }
                if (anySolidBelow) ++solidOk;
            }

            // 3. 期望的基岩层本身必须是实心（这是「填到 y=0」的直接体现）
            //    洞穴有 bedrockGuard，基岩及其上方两格不会被挖，所以这条不变。
            if (w.blockAt(x, expectBedrock, z) != world::kBlockAir) ++bedrockOk;

            // 4. 基岩层下面必须是空气（不能无限往下填）
            if (w.blockAt(x, expectBedrock - 1, z) == world::kBlockAir) ++airAboveOk;

            // 5. 分层校验（2026-12-04 加）。
            //    光验「实心」证明不了石头真的出现过——全填泥土也满足前四条。
            //    这里按 chunkgen.h 的分层规则逐层核对：
            //      地表        草
            //      地表下 1~d  泥土
            //      基岩层      基岩
            //      其余        石头
            //    d 取 cfg.dirtDepth，不是写死的 3，改配置时断言跟着走。
            //
            //    注意：泥土层以下那格**可能是洞穴**（保护层只有 4 格，
            //    而 dirtDepth=3，石头顶面正好贴着保护层下沿），
            //    所以这里接受「石头 或 空气」，但必须是二者之一。
            const int d = cfg.dirtDepth;
            bool layerOk = true;
            if (w.blockAt(x, h - 1, z) != world::kBlockGrass) layerOk = false;
            for (int k = 1; k <= d && layerOk; ++k) {
                if (w.blockAt(x, h - 1 - k, z) != cfg.surfaceBlock) layerOk = false;
            }
            if (layerOk && w.blockAt(x, expectBedrock, z) != cfg.baseBlock) layerOk = false;
            const int stoneTop = h - 1 - d - 1;
            if (layerOk && stoneTop > expectBedrock) {
                const uint8_t sb = w.blockAt(x, stoneTop, z);
                // 石头层顶面那格可能是三种东西，都算分层正确：
                //   石头本身、被洞穴挖空（空气）、或恰好长了一簇矿。
                // 矿石这条是 2026-12-10 加矿石后补的——之前只认石头/空气，
                // 加了矿石后这个断言会随机失败（取决于那格有没有矿），
                // 属于「实现变了判据没跟上」的典型。
                bool okStone = (sb == cfg.undergroundBlock) ||
                               (cfg.cave.enabled && sb == world::kBlockAir);
                if (!okStone) {
                    for (int oi = 0; oi < cfg.oreCount; ++oi) {
                        if (cfg.ore[oi].enabled && sb == cfg.ore[oi].block) { okStone = true; break; }
                    }
                }
                if (!okStone) layerOk = false;
            }
            if (layerOk) ++layeredOk;

            // 6. 洞穴覆盖率：该列地下任意一格是空气就记一次。
            //    只用来打印观测值，不做判据——洞穴是噪声生成的，
            //    某一片区域恰好没洞是正常的，断言它必须有洞会变成假失败。
            if (cfg.cave.enabled) {
                for (int y = expectBedrock + cfg.cave.bedrockGuard; y < h - guard; ++y) {
                    if (w.blockAt(x, y, z) == world::kBlockAir) { ++caveCols; break; }
                }
            }
        }
    }

    // 跳过了所有被改动的 chunk 之后可能一列都不剩（小半径存档被挖遍），
    // 这时没有样本可判——报「无样本」而不是拿 0/0 得到 NaN 再当成失败。
    if (columnsChecked == 0) {
        std::printf("[under] 采样范围内没有被改动过的 chunk，无样本可判（跳过）\n");
        return true;
    }
    // 诊断：把不满足的列打出来（前 12 个）。
    // 只报汇总数字的话，"分层正确 90.5%" 无法判断是玩家改动漏判、
    // 还是 chunk 根本没加载（没加载时 blockAt 返回空气，也会算失败）。
    if (layeredOk < columnsChecked) {
        int shown = 0;
        for (int cx = -R; cx <= R && shown < 12; ++cx) {
            for (int cz = -R; cz <= R && shown < 12; ++cz) {
                if (cx * cx + cz * cz > R * R) continue;
                const int x = cx * world::kChunkSize + 8;
                const int z = cz * world::kChunkSize + 8;
                const int h = terrain::heightAt(x, z, cfg);
                const world::ChunkPos cp{ cx, h / world::kChunkSize, cz };
                if (!w.isTerrainOriginal(cp)) continue;
                const uint8_t top = w.blockAt(x, h - 1, z);
                if (top != world::kBlockGrass) {
                    std::printf("[under]   不符列 chunk(%d,%d) x=%d z=%d h=%d 顶层=%u"
                                "（期望草=%u，空气=%u） 存在=%d mod=%d storage=%d\n",
                                cx, cz, x, z, h, (unsigned)top,
                                (unsigned)world::kBlockGrass, (unsigned)world::kBlockAir,
                                w.contains(cp) ? 1 : 0,
                                w.isModified(cp) ? 1 : 0,
                                w.isFromStorage(cp) ? 1 : 0);
                    ++shown;
                }
            }
        }
    }

    const double grassPct = 100.0 * grassOk / columnsChecked;
    const double solidPct = 100.0 * solidOk / columnsChecked;
    const double bedrockPct = 100.0 * bedrockOk / columnsChecked;
    const double airPct = 100.0 * airAboveOk / columnsChecked;
    const double layeredPct = 100.0 * layeredOk / columnsChecked;
    const double cavePct = cfg.cave.enabled ? 100.0 * caveCols / columnsChecked : 0.0;

    std::printf("[under] 抽查 %d 列：顶层草 %.1f%%  保护层实心 %.1f%%  "
                "基岩实心 %.1f%%  基岩下空气 %.1f%%  分层正确 %.1f%%  有洞穴的列 %.1f%%\n",
                columnsChecked, grassPct, solidPct, bedrockPct, airPct, layeredPct, cavePct);

    // 全都要 100%：任何一列不满足都说明地形生成有洞或边界错误
    const bool pass = (grassPct >= 99.9) && (solidPct >= 99.9) &&
                      (bedrockPct >= 99.9) && (airPct >= 99.9) &&
                      (layeredPct >= 99.9);
    std::printf("[under] 判据: 全部 100%% = %s\n", pass ? "是" : "否");
    std::printf("[under] 结论 = %s\n", pass ? "PASS" : "FAIL");
    return pass;
}

// 矿石可见性自校验：两层证据，缺一不可。
//
// 为什么不能只数方块：数方块只能证明「矿石进了 World」，
// 证明不了「画出来了」——贴图层号写错、面剔除写错、被邻居挡住，
// 数据都对但屏幕上什么都没有。
//
// 为什么不能只数像素：画面里出现暗色斑点也可能是阴影、也可能是石头纹理，
// 无法区分「这是矿石」还是「这是别的东西恰好长得像」。
//
// 所以两层各管一段：
//   数据层：相机周围一定范围内，World 里的煤/铁矿块数量（证明存在且位置对）
//   像素层：画面里「煤那种极暗像素」与「铁那种暖色像素」的占比
//          （证明真的渲染出来了）
//
// 像素判据的数值来自贴图实测（assets/textures/*.png，16×16）：
//   石头   均值 (126,126,126)，无暗像素（sum<150 的占 0%）
//   煤矿   均值 (106,106,105)，暗像素占 9%
//   铁矿   均值 (136,129,123)，R 比 B 高 13，暖色
// 所以「暗像素显著多于 0」和「暖色像素存在」都能把矿和石头分开。
static bool selfCheckOre(world::World& w, const terrain::Config& cfg,
                         int camX, int camY, int camZ,
                         const std::vector<unsigned char>& rgb,
                         int width, int height, const char* outPath) {
    // ---------------- 1. 数据层 ----------------
    // 相机前方 16×8×16 的盒子里数矿块。
    // 范围与 ore_view 搜索时用的视野一致（8 格深、±2 格横向）。
    int coal = 0, iron = 0, stone = 0, air = 0, other = 0;
    const int reach = 16;
    for (int dx = -4; dx <= 4; ++dx) {
        for (int dy = -4; dy <= 4; ++dy) {
            for (int dz = -reach; dz <= 0; ++dz) {
                const uint8_t b = w.blockAt(camX + dx, camY + dy, camZ + dz);
                if (b == world::kBlockCoalOre)      ++coal;
                else if (b == world::kBlockIronOre) ++iron;
                else if (b == world::kBlockStone)   ++stone;
                else if (b == world::kBlockAir)     ++air;
                else                                ++other;
            }
        }
    }
    std::printf("[ore] 相机 (%d,%d,%d) 前方 16 格内：煤 %d  铁 %d  石头 %d  空气 %d  其他 %d\n",
                camX, camY, camZ, coal, iron, stone, air, other);

    // 判据 1：视野里必须有矿。ore_view 搜索时报告 53 个矿块，
    // 这里给一个宽松下限 10——搜索用的是更宽的锥形范围，
    // 而这里是严格盒子，数量必然更少，但绝不能是 0。
    const bool hasOreInWorld = (coal + iron) >= 10;

    // 判据 2：矿块密度合理。矿占石头约 1.35%（煤 1.075% + 铁 0.275%），
    // 但这里统计的是**相机附近**的方块，而相机特意选在矿脉旁边，
    // 所以比例必然远高于全局密度。反过来说，若比例高得离谱
    // （比如超过 50%），说明矿石生成失控，整片都是矿。
    const int solidSeen = coal + iron + stone + other;
    const double oreOfSolid = solidSeen > 0
                                  ? 100.0 * (coal + iron) / (double)solidSeen : 0.0;
    std::printf("[ore] 实心块 %d 中矿占 %.1f%%（全局密度应约 1.35%%）\n",
                solidSeen, oreOfSolid);
    const bool densitySane = (oreOfSolid > 0.0) && (oreOfSolid < 50.0);

    // ---------------- 2. 像素层 ----------------
    long darkPixels = 0;     // 煤的暗斑点
    long warmPixels = 0;     // 铁的暖色
    long totalPixels = 0;
    if (width > 0 && height > 0) {
        totalPixels = (long)width * height;
        for (long i = 0; i < totalPixels; ++i) {
            const int r = rgb[i * 3 + 0], g = rgb[i * 3 + 1], b = rgb[i * 3 + 2];
            // 煤：三通道都很暗。石头的暗部在雾+光照下不会低到这个程度
            // （实测石头贴图最暗像素 sum 也在 250 以上）。
            if (r + g + b < 120) ++darkPixels;
            // 铁：暖色（R 明显高于 B）。石头是中性灰，R≈B；
            // 铁的 R-B 差 13，经过光照缩放后仍保持正比。
            else if (r > b + 14 && r > 60 && g > b) ++warmPixels;
        }
    }
    const double darkPct = totalPixels ? 100.0 * darkPixels / (double)totalPixels : 0.0;
    const double warmPct = totalPixels ? 100.0 * warmPixels / (double)totalPixels : 0.0;
    std::printf("[ore] 画面：极暗像素 %.3f%%（煤斑点）  暖色像素 %.3f%%（铁）\n",
                darkPct, warmPct);

    // 判据 3：画面里必须出现煤那种极暗像素。
    // 下限 0.02% = 1920×1080 里的 414 个像素，约等于 1~2 个矿块可见面积
    // （一格矿在 8 格距离约占屏幕 1/20000 到 1/5000）。
    // 上限 20% 防「整个画面都黑」（那说明相机埋在方块里）。
    const bool coalVisible = (darkPct >= 0.02) && (darkPct <= 20.0);

    // 判据 4：暖色像素不能是 0（铁贴图必然带暖色），
    // 但铁比煤稀有，视野里可能没有，所以这条只作观测不硬判。
    std::printf("[ore] 判据: 视野有矿 = %s, 密度合理 = %s, 煤可见 = %s\n",
                hasOreInWorld ? "是" : "否",
                densitySane ? "是" : "否",
                coalVisible ? "是" : "否");

    std::printf("[ore] 请打开 %s 目视确认矿脉形状与贴图\n", outPath);

    const bool pass = hasOreInWorld && densitySane && coalVisible;
    std::printf("[ore] 结论 = %s\n", pass ? "PASS" : "FAIL");
    return pass;
}

// 侧面剖面自校验：从加载范围外平视地形，验证「地下是实心的」。
//
// 为什么需要单独的判据：俯视判据看的是「草地占比」，而侧面看的是山体剖面，
// 草地只占顶部薄薄一条，用它判会必然失败。
//
// 判据（全部可由几何推导，不写死魔数）：
//  1. 剖面（泥土色）必须占据画面相当比例 —— 实心山体的侧壁面积很大；
//     若地下是薄壳/空洞，这个比例会塌到很低。
//  2. 剖面必须在画面竖直方向**连续成片**，而不是零散几条 ——
//     薄壳地形从侧面看是几条细线。
//  3. 天空必须存在（否则相机埋在方块里，测的不是剖面）。
static bool selfCheckSideProfile(const std::vector<unsigned char>& rgb,
                                 int width, int height) {
    if (width <= 0 || height <= 0) return false;
    const size_t total = (size_t)width * height;

    const int skyR = (int)(sky::kHorizonColor.r * 255.0f + 0.5f);
    const int skyG = (int)(sky::kHorizonColor.g * 255.0f + 0.5f);
    const int skyB = (int)(sky::kHorizonColor.b * 255.0f + 0.5f);

    long dirtPixels = 0;    // 泥土/褐色剖面
    long grassPixels = 0;   // 顶部草皮
    long skyPixels = 0;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const size_t i = ((size_t)y * width + x) * 3;
            const int r = rgb[i + 0], g = rgb[i + 1], b = rgb[i + 2];

            // 泥土：R > G > B，且 R 明显高于 B（grass_bottom 约 (134,96,67)）
            if (r > 60 && r > g + 15 && g > b + 10) ++dirtPixels;
            // 草：G 明显最高
            if (g > 60 && g > r + 12 && g > b + 30) ++grassPixels;

            const int dr = std::abs(r - skyR);
            const int dg = std::abs(g - skyG);
            const int db = std::abs(b - skyB);
            if (dr < 24 && dg < 24 && db < 24) ++skyPixels;
        }
    }

    const double dirtPct = 100.0 * dirtPixels / (double)total;
    const double grassPct = 100.0 * grassPixels / (double)total;
    const double skyPct = 100.0 * skyPixels / (double)total;

    // 竖直方向连续性：统计画面**下半部**的泥土占比。
    //
    // 为什么不用「逐列最长连续段」：地形有起伏，同一列里草皮会把泥土分成多段，
    // 而且近处是草地、远处才是剖面，逐列连续段会被地形起伏切断，
    // 实测只有 97 行（画面 1080 行），但这不代表地下是空的——
    // 真正能区分「实心」与「薄壳」的是：实心山体在画面下方有大片连续泥土，
    // 薄壳则只有贴着地表的一窄条。
    long lowerDirt = 0;
    long lowerTotal = 0;
    for (int y = height / 2; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const size_t i = ((size_t)y * width + x) * 3;
            const int r = rgb[i + 0], g = rgb[i + 1], b = rgb[i + 2];
            const bool isDirt = (r > 60 && r > g + 15 && g > b + 10);
            if (isDirt) ++lowerDirt;
            ++lowerTotal;
        }
    }
    const double lowerDirtPct = lowerTotal > 0
                                    ? 100.0 * lowerDirt / (double)lowerTotal : 0.0;

    std::printf("[side] 剖面(泥土) %.2f%%  草皮 %.2f%%  天空 %.2f%%\\n",
                dirtPct, grassPct, skyPct);
    std::printf("[side] 画面下半部泥土占比 %.2f%%\\n", lowerDirtPct);

    // 判据 1：实心山体侧壁面积大。薄壳地形会远低于此值。
    const bool enoughProfile = (dirtPct >= 8.0);
    // 判据 2：画面下半部有大片泥土 —— 实心山体的剖面从地表延伸到底部，
    // 薄壳只有贴着地表的一窄条，下半部会是空的或全是草地。
    const bool solidBelow = (lowerDirtPct >= 10.0);
    // 判据 3：天空存在，证明相机没埋在地里
    const bool skyVisible = (skyPct >= 5.0);

    std::printf("[side] 判据: 剖面>=8%% = %s, 下半部泥土>=10%% = %s, 天空可见 = %s\\n",
                enoughProfile ? "是" : "否", solidBelow ? "是" : "否",
                skyVisible ? "是" : "否");

    const bool pass = enoughProfile && solidBelow && skyVisible;
    std::printf("[side] 结论 = %s\\n", pass ? "PASS" : "FAIL");
    return pass;
}

// 用 STBI 把 PNG 读回来与内存像素逐字节比对
static bool verifyPngRoundTrip(const char* path, const std::vector<unsigned char>& original,
                               int width, int height) {
    int w = 0, h = 0, channels = 0;
    unsigned char* loaded = stbi_load(path, &w, &h, &channels, 3);
    if (!loaded) {
        std::printf("[verify] STBI 无法读取 %s: %s\n", path, stbi_failure_reason());
        return false;
    }
    std::printf("[verify] STBI 读回: %dx%d channels=%d\n", w, h, channels);

    bool ok = (w == width && h == height);
    if (!ok) {
        std::printf("[verify] 尺寸不符: 期望 %dx%d, 实际 %dx%d\n", width, height, w, h);
    } else {
        const size_t total = (size_t)width * height * 3;
        size_t diff = 0;
        int maxDelta = 0;
        for (size_t i = 0; i < total; ++i) {
            const int d = std::abs((int)loaded[i] - (int)original[i]);
            if (d != 0) ++diff;
            if (d > maxDelta) maxDelta = d;
        }
        std::printf("[verify] 逐像素比对: 不同 %zu / %zu (%.4f%%), 最大差值 %d\n",
                    diff, total, 100.0 * diff / (double)total, maxDelta);
        ok = (diff == 0);
    }
    stbi_image_free(loaded);
    std::printf("[verify] PNG 往返校验 = %s\n", ok ? "PASS" : "FAIL");
    return ok;
}

// cameraJson 已移到 command_handler.h

// 加载一张贴图为 RGBA8（供纹理数组使用）
static bool loadTextureRgba(const char* path, render::TextureData& out) {
    int w = 0, h = 0, ch = 0;
    stbi_set_flip_vertically_on_load(0);   // 纹理数组按行自上而下，不翻转
    unsigned char* data = stbi_load(path, &w, &h, &ch, 4);   // 强制 RGBA
    if (!data) {
        std::fprintf(stderr, "[texture] 加载失败 %s: %s\n", path, stbi_failure_reason());
        return false;
    }
    out.name = path;
    out.width = w;
    out.height = h;
    out.pixels.assign(data, data + (size_t)w * h * 4);
    stbi_image_free(data);
    return true;
}

// 按 blocktable.h 的层序加载纹理数组。
//
// 顺序必须与 blocktable.h 的 kLayer* 一一对应——那里是声明、这里是实体，
// 错位的症状是「石头长着沙子纹理」这种完全对不上的画面。
//
// 为什么在这里预乘染色而不是在着色器里做：
//   MC 的 grass_block_top.png 是灰度图（实测 256 像素全 R==G==B），
//   靠 colormap 染色。只有草顶需要染，且没有两个方块共用同一层却要
//   不同颜色，所以可以直接乘进像素，顶点数据维持 pos+uv+layer 六个 float。
//   将来做生物群系（同一张图按位置换色）时这个前提失效，
//   届时要把 tint 挪进顶点属性——那条路口的说明写在 blocktable.h 顶部。
static bool loadBlockAtlas(std::vector<render::TextureData>& out) {
    struct Entry { const char* path; int layer; bool tintGrass; };
    const Entry entries[] = {
        { "assets/textures/grass_block_top.png",      world::kLayerGrassTop,        true  },
        { "assets/textures/grass_block_side.png",     world::kLayerGrassSide,       false },
        { "assets/textures/dirt.png",                 world::kLayerDirt,            false },
        { "assets/textures/stone.png",                world::kLayerStone,           false },
        { "assets/textures/cobblestone.png",          world::kLayerCobblestone,     false },
        { "assets/textures/sand.png",                 world::kLayerSand,            false },
        { "assets/textures/gravel.png",               world::kLayerGravel,          false },
        { "assets/textures/oak_log.png",              world::kLayerOakLog,          false },
        { "assets/textures/oak_log_top.png",          world::kLayerOakLogTop,       false },
        { "assets/textures/oak_planks.png",           world::kLayerOakPlanks,       false },
        { "assets/textures/bedrock.png",              world::kLayerBedrock,         false },
        { "assets/textures/sandstone.png",            world::kLayerSandstone,       false },
        { "assets/textures/sandstone_top.png",        world::kLayerSandstoneTop,    false },
        { "assets/textures/sandstone_bottom.png",     world::kLayerSandstoneBottom, false },
        { "assets/textures/coal_ore.png",             world::kLayerCoalOre,         false },
        { "assets/textures/iron_ore.png",             world::kLayerIronOre,         false },
        { "assets/textures/snow.png",                 world::kLayerSnow,            false },
        { "assets/textures/bricks.png",               world::kLayerBricks,          false },
        { "assets/textures/stone_bricks.png",         world::kLayerStoneBricks,     false },
        { "assets/textures/bed.png",                  world::kLayerBed,             false },
        { "assets/textures/tools/wooden_pickaxe.png", world::kLayerWoodenPickaxe,   false },
        { "assets/textures/tools/stone_pickaxe.png",  world::kLayerStonePickaxe,    false },
        { "assets/textures/tools/iron_pickaxe.png",   world::kLayerIronPickaxe,     false },
    };

    out.resize(world::kLayerCount);
    for (const auto& e : entries) {
        render::TextureData tex;
        if (!loadTextureRgba(e.path, tex)) return false;

        if (e.tintGrass) {
            // 逐像素乘染色。alpha 不动：草顶是不透明图，动 alpha 会挖出洞。
            for (size_t i = 0; i + 3 < tex.pixels.size(); i += 4) {
                tex.pixels[i + 0] = (unsigned char)(tex.pixels[i + 0] * world::kGrassTint[0]);
                tex.pixels[i + 1] = (unsigned char)(tex.pixels[i + 1] * world::kGrassTint[1]);
                tex.pixels[i + 2] = (unsigned char)(tex.pixels[i + 2] * world::kGrassTint[2]);
            }
        }

        out[e.layer] = std::move(tex);
    }
    return true;
}

// 加载 Minecraft 经典挖掘裂纹贴图 destroy_stage_0..9（16x16，10 层）。
// 文件名按 stage 序号递增，层号 = 进度刻度。
static bool loadCrackTextures(std::vector<render::TextureData>& out) {
    out.resize(crack::kStageCount);
    for (int i = 0; i < crack::kStageCount; ++i) {
        char path[160];
        std::snprintf(path, sizeof(path),
                      "assets/textures/crack/destroy_stage_%d.png", i);
        render::TextureData tex;
        if (!loadTextureRgba(path, tex)) return false;
        if (tex.width != crack::kSize || tex.height != crack::kSize) {
            std::fprintf(stderr, "[crack] 贴图尺寸不符 %s: %dx%d\n",
                         path, tex.width, tex.height);
            return false;
        }
        out[i] = std::move(tex);
    }
    return true;
}

// ---------------- 主程序 ----------------
int main(int argc, char** argv) {
    // 设置控制台编码集为 UTF-8
    std::locale::global(std::locale("en_US.UTF-8"));

    // 启动日志系统：先建好整个运行期目录布局，再打开带时间戳的日志文件。
    // 目录布局集中在 paths.h，不在各处各写一个字符串。
    const bool layoutOk = paths::ensureLayout();
    logger::Logger::instance().set_level(logger::Level::Debug);
    logger::Logger::instance().open_file(std::string(paths::kLogDir) + "/"
                                       + get_current_time_str() + ".log");
    LOG_INFO << "日志系统已启动（数据目录 " << paths::kLocalDir << "，"
             << (layoutOk ? "布局正常" : "部分目录创建失败") << "）";

    bool controlEnabled = false;
    bool captureMode = false;
    bool captureSide = false;    // 侧面视角：看地形剖面，验证地下是实心的
    bool showcaseMode = false;   // 方块展示：相机前摆一排全部方块，验贴图
    bool caveShotMode = false;   // 洞穴视角：相机放进地下空腔，验洞穴形状
    bool oreShotMode  = false;   // 矿石视角：相机对准洞壁上暴露的矿，验矿石生成
bool crackShotMode = false;  // --crack：普通模式按住左键到半程，截图验证裂纹叠加层
    int  menuTestScreen = 0;     // --menu：截图时显示哪个菜单界面（0=不显示）
    bool hudOnStartup = true;    // HUD 默认开启
    bool hudExplicit = false;    // 命令行是否显式指定了 --hud
    double autoExitSeconds = 0.0;
    long long autoExitFrames = 0;
    bool useStorage = true;      // --nostore：禁用存档，用于对照测试
    std::string worldDbPath;     // --world <path>：指定存档文件
    bool useAudio = true;        // --noaudio：不启音频设备，用于对照测试
    bool audioMuted = false;     // --mute：启动时静音
    double audioGain = 0.8;      // --volume <0..1>：总音量
    bool ambientOn = false;      // --ambient：启动时打开环境音乐（默认关）
    double ambientGain = audio::kDefaultAmbientGain;   // --ambient-gain <0..1>
    bool audioSelfTest = false;  // --audiotest：3 秒后报告设备帧数与环境音进度
    bool audioSelfTestDone = false;
    bool audioSelfTestPass = false;
    bool menuMouseTest = false;  // --menumouse：在主循环里验鼠标点箭头能改值
    bool menuMousePass = true;   // 上述自验的结论

    // 主循环分段计时累加器（--prof 时才更新，避免无谓的 steady_clock 调用）
    double mainLoopMs_ = 0.0, mainPollMs_ = 0.0;
    double mainMaxMs_ = 0.0;
    int    mainLongFrames_ = 0;
    int    mainProfCount_ = 0;
    long long frameAtLoopStart_ = 0;   // 本轮开始时的渲染帧号（算「卡住期间跳了几帧」）
    double lastLoaderMs_[4] = {0, 0, 0, 0};   // loader 内部分段：卸载/扫描/预算/统计
    bool vsyncOff = false;       // --novsync：关垂直同步，测真实渲染上限
    int  vsyncInterval = 1;      // 也可用 --swap N 指定
    int  renderDistOverride = 0; // --dist N：临时覆盖渲染距离（诊断用）
    bool profEnabled = false;    // --prof：输出分段帧耗时
    bool cullOff = false;        // --nocull：关视锥剔除（A/B 对照用）
    bool cloudsOff = false;      // --noclouds：关体积云（A/B 对照 / 低配用）
    float autoTurnDegPerSec = 0.0f;  // --autoturn N：相机自动转，N 度/秒
    bool autoWalk = false;           // --autowalk：一直按住前进
    std::string recordPath;          // --record <path>：逐帧落 CSV，供离线归因
    bool rawMouse = false;           // --rawmouse：用 GLFW_RAW_MOUSE_MOTION
    double fpsCap = 120.0;           // --fps N：渲染帧率上限

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--control") == 0) {
            controlEnabled = true;
        } else if (std::strcmp(argv[i], "--nostore") == 0) {
            useStorage = false;
        } else if (std::strcmp(argv[i], "--autoturn") == 0 && i + 1 < argc) {
            autoTurnDegPerSec = (float)std::atof(argv[++i]);
        } else if (std::strcmp(argv[i], "--autowalk") == 0) {
            autoWalk = true;
        } else if (std::strcmp(argv[i], "--record") == 0 && i + 1 < argc) {
            recordPath = argv[++i];
        } else if (std::strcmp(argv[i], "--rawmouse") == 0) {
            rawMouse = true;
        } else if (std::strcmp(argv[i], "--nocull") == 0) {
            cullOff = true;
        } else if (std::strcmp(argv[i], "--noclouds") == 0) {
            cloudsOff = true;
        } else if (std::strcmp(argv[i], "--prof") == 0) {
            profEnabled = true;
        } else if (std::strcmp(argv[i], "--dist") == 0 && i + 1 < argc) {
            renderDistOverride = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--fps") == 0 && i + 1 < argc) {
            fpsCap = std::atof(argv[++i]);
        } else if (std::strcmp(argv[i], "--novsync") == 0) {
            vsyncOff = true;
            vsyncInterval = 0;
        } else if (std::strcmp(argv[i], "--swap") == 0 && i + 1 < argc) {
            vsyncInterval = std::atoi(argv[++i]);
            vsyncOff = (vsyncInterval == 0);
        } else if (std::strcmp(argv[i], "--noaudio") == 0) {
            useAudio = false;
        } else if (std::strcmp(argv[i], "--mute") == 0) {
            audioMuted = true;
        } else if (std::strcmp(argv[i], "--ambient") == 0) {
            ambientOn = true;
        } else if (std::strcmp(argv[i], "--audiotest") == 0) {
            audioSelfTest = true;
            ambientOn = true;   // 自检必须真的开着环境音，否则测不到播放
            autoExitSeconds = 4.5;
        } else if (std::strcmp(argv[i], "--ambient-gain") == 0 && i + 1 < argc) {
            const double v = std::atof(argv[++i]);
            ambientGain = (v < 0.0) ? 0.0 : (v > 1.0 ? 1.0 : v);
        } else if (std::strcmp(argv[i], "--volume") == 0 && i + 1 < argc) {
            const double v = std::atof(argv[++i]);
            audioGain = (v < 0.0) ? 0.0 : (v > 1.0 ? 1.0 : v);
        } else if (std::strcmp(argv[i], "--world") == 0 && i + 1 < argc) {
            worldDbPath = argv[++i];
        } else if (std::strcmp(argv[i], "--capture") == 0) {
            captureMode = true;
        } else if (std::strcmp(argv[i], "--side") == 0) {
            captureMode = true;
            captureSide = true;
        } else if (std::strcmp(argv[i], "--showcase") == 0) {
            // --showcase：相机前摆一排全部方块类型，一次看清所有贴图。
            // 用于加完新方块后肉眼核对「名字/ID/贴图」三者对得上，
            // 而不是靠逐个 gctl setblock 再跑过去看。
            captureMode = true;
            showcaseMode = true;
        } else if (std::strcmp(argv[i], "--cave") == 0) {
            // --cave：把相机放进地下洞穴内部拍一张，用于肉眼确认洞穴形状。
            // 数字自检只能证明「某处是空气」，证明不了「看起来像隧道」。
            captureMode = true;
            caveShotMode = true;
        } else if (std::strcmp(argv[i], "--ore") == 0) {
            // --ore：把相机放进洞穴、对准洞壁上暴露的矿石拍一张。
            // 数字自检能证明「矿生成了、密度对」，但证明不了
            // 「贴图接得对、矿脉看起来是一簇而不是散点」——这只能看。
            captureMode = true;
            oreShotMode = true;
        } else if (std::strcmp(argv[i], "--crack") == 0) {
            // --crack：普通模式按住左键挖到半程，截图验证裂纹叠加层。
            captureMode = true;
            crackShotMode = true;
        } else if (std::strcmp(argv[i], "--menu") == 0 && i + 1 < argc) {
            // --menu pause|settings|worlds：截图时直接显示某个菜单界面。
            // 菜单是交互界面，不这样做就没法自动出图核对排版；
            // 参数值为空或不认识时按 pause 处理。
            captureMode = true;
            const char* a = argv[++i];
            if (std::strcmp(a, "settings") == 0)     menuTestScreen = 3;
            else if (std::strcmp(a, "worlds") == 0) menuTestScreen = 2;
            else                                    menuTestScreen = 1;
        } else if (std::strcmp(argv[i], "--menumouse") == 0) {
            // --menumouse：在主循环里验「鼠标点 '<' '>' 能改值」。
            // 纯几何自检证明不了接线，这条走真实输入分发。
            menuMouseTest = true;
        } else if (std::strcmp(argv[i], "--cube") == 0 && i + 1 < argc) {            // --cube on|off：调试立方体显示开关（等价 gctl debugcube on|off）
            const char* a = argv[++i];
            debugcube::setEnabled(std::strcmp(a, "off") != 0 && std::strcmp(a, "0") != 0);
        } else if (std::strcmp(argv[i], "--hud") == 0 && i + 1 < argc) {
            // --hud on|off：HUD 显示开关（等价 gctl hud on|off 或按 G）
            const char* a = argv[++i];
            hudOnStartup = std::strcmp(a, "off") != 0 && std::strcmp(a, "0") != 0;
            hudExplicit = true;
        } else if (std::strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            autoExitSeconds = std::atof(argv[++i]);
        } else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            autoExitFrames = std::atoll(argv[++i]);
        }
    }

    // 截图模式是自检路径，不该污染真实存档：
    // 它会把相机瞬移到远处、可能触发卸载写盘。
    // 想验证存档相关行为时用 --world 指定临时库并显式去掉此限制。
    if (captureMode && worldDbPath.empty()) {
        useStorage = false;
    }
    // 截图/自检模式也不开音频设备：一是没必要出声，二是无头环境
    // 没有声卡时会多花几百毫秒在设备枚举失败上。
    if (captureMode) {
        useAudio = false;
    }

    if (!glfwInit()) {
        std::fprintf(stderr, "glfwInit failed\n");
        return 1;
    }

    // 请求 4.6 Core：纹理数组本身 3.3 就有，但 glTexStorage3D 是 4.2 的函数。
    // 用 3.3 上下文时 GLAD 不会加载 4.2 的入口点，调用会直接访问空指针崩溃（实际踩过）。
    // 4.6 是 GLAD 与这块显卡（RTX 5070 Ti）共同支持的上限。
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_SAMPLES, 4);
    // 启动时不抢焦点：否则程序一开就把用户正在用的窗口顶掉，鼠标也会被拽走。
    // 用户点一下窗口即可正常操作（见 input::Controller 的点击捕获）。
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    if (captureMode) glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);

    const int kWidth = render::kWindowWidth;
    const int kHeight = render::kWindowHeight;
    GLFWwindow* window =
        glfwCreateWindow(kWidth, kHeight, "Simple OpenGL - Rotating Cube", nullptr, nullptr);
    if (!window) {
        std::fprintf(stderr, "glfwCreateWindow failed\n");
        glfwTerminate();
        return 1;
    }

    glfwMakeContextCurrent(window);


    // ---------------- 正常模式：迁移上下文给渲染线程 ----------------
    // 必须先释放，否则「同一上下文在两个线程 current」是未定义行为
    glfwMakeContextCurrent(nullptr);

    render::Renderer renderer;
    render::Renderer::setPngWriter(&pngWriterImpl);

    // 加载方块贴图（纹理数组），必须在 start 之前注入
    {
        std::vector<render::TextureData> atlas;
        if (!loadBlockAtlas(atlas)) {
            std::fprintf(stderr, "贴图加载失败，无法继续\n");
            glfwDestroyWindow(window);
            glfwTerminate();
            return 1;
        }
        renderer.setAtlas(std::move(atlas));
    }

    // 加载挖掘裂纹贴图（destroy_stage_0..9），同样必须在 start 之前注入
    {
        std::vector<render::TextureData> crackTexs;
        if (!loadCrackTextures(crackTexs)) {
            std::fprintf(stderr, "裂纹贴图加载失败，无法继续\n");
            glfwDestroyWindow(window);
            glfwTerminate();
            return 1;
        }
        renderer.setCrackTextures(std::move(crackTexs));
    }

    renderer.setSwapInterval(vsyncInterval);
    renderer.setFpsCap(fpsCap);
    renderer.setProfiling(profEnabled);
    renderer.setCulling(!cullOff);
    renderer.setCloudsEnabled(!cloudsOff);
    if (!renderer.start(window, kWidth, kHeight)) {
        std::fprintf(stderr, "渲染线程启动失败\n");
        glfwDestroyWindow(window);
        glfwTerminate();
        return 1;
    }

    // ---------------- 输入控制器 ----------------
    // 提到渲染线程启动之后、选存档之前：选存档界面本身就要用键盘选，
    // 而它发生在打开存档（gameWorld / storage 初始化）之前。
    input::Controller inputCtl;
    inputCtl.attach(window);
    if (rawMouse) {
        if (inputCtl.enableRawMouseMotion()) {
            LOG_INFO << "原始鼠标输入已启用（GLFW_RAW_MOTION）";
        } else {
            LOG_WARN << "本机不支持原始鼠标输入，继续用普通模式";
        }
    }

    // ---------------- 世界（Chunk 系统） ----------------
    world::World gameWorld;

    // 地形配置：噪声起伏，基线 kSeaLevel，上下各 amplitude 格。
    // 所有地形形状都由这一个结构决定（见 terrain.h）。
    terrain::Config terrainCfg;
    terrainCfg.baseHeight = terrain::kSeaLevel;   // 64
    terrainCfg.amplitude  = 16;                   // 地表 [48, 80]
    terrainCfg.scale      = 128.0f;               // 密度
    terrainCfg.seed       = 1337u;
    terrainCfg.bedrockY   = 0;                    // 地表以下一直填到 y=0
    // 分层由 terrain::Config 的四个字段决定（chunkgen.h 按它们填）：
    //   顶层草方块 → 3 层泥土 → 石头 → 底层基岩。
    // 这里全部用默认值，显式写出来只是为了让「改分层要改哪里」一眼可见。
    terrainCfg.surfaceBlock     = world::kBlockDirt;      // 草脚下那一层
    terrainCfg.dirtDepth        = 3;                      // 泥土层厚度
    terrainCfg.undergroundBlock = world::kBlockStone;     // 泥土层以下全石头
    terrainCfg.baseBlock        = world::kBlockBedrock;   // y=0 基岩

    // 矿石：煤浅、铁深，两种矿用不同种子避免矿脉重合。
    // 密度按 ore_probe 实测调过——煤占石头约 1.07%、铁约 0.27%（铁是煤的 1/4），
    // 矿脉大小 p50=6 格、p90=15 格，与 MC 的煤脉 1~17 / 铁脉 1~9 量级吻合。
    // 数值改动后必须重跑 experiments/ore_selftest 验证密度仍在区间内。
    terrainCfg.oreCount = 2;
    {
        terrain::OreConfig& coal = terrainCfg.ore[0];
        coal.enabled  = true;
        coal.block    = world::kBlockCoalOre;
        coal.cellSize = 11;
        coal.seed     = 7001u;
        coal.minDepth = 5;
        coal.maxDepth = 55;
        coal.radius   = 1.56f;
        coal.density  = 0.95f;
    }
    {
        terrain::OreConfig& iron = terrainCfg.ore[1];
        iron.enabled  = true;
        iron.block    = world::kBlockIronOre;
        iron.cellSize = 9;
        iron.seed     = 7002u;
        iron.minDepth = 14;
        iron.maxDepth = 70;
        iron.radius   = 1.15f;
        iron.density  = 0.40f;
    }

    // 世界出生点：默认 (0, 地表, 0)。死亡重生也回到这里。
    const glm::vec3 worldSpawn(0.0f,
                               (float)terrain::heightAt(0, 0, terrainCfg),
                               0.0f);
    // 重生点：默认世界出生点；放下床后改为床边（存档 meta "respawn_point"）。
    glm::vec3 respawnPoint = worldSpawn;

    // 渲染配置：renderDistance 是唯一可调源，雾距/远平面由它派生
    render::RenderConfig renderCfg;
    // 必须走 setRenderDistance —— 直接给 renderDistance 赋值不会触发 recompute()，
    // 雾起点/雾终点/远平面会停留在旧值。实测 --dist 32 时雾还在 244~252 格，
    // 而几何已经铺到 512 格，远平面 384 把 384 之外的 chunk 全裁掉了。
    if (renderDistOverride > 0) renderCfg.setRenderDistance(renderDistOverride);

    // 告诉渲染配置「地形实际占几层 chunk」：
    // 最高实心块 = 最高地表 - 1，最低实心块 = 基岩层。
    // 用它算期望网格数上界（capture 用它做参考，实际以计数稳定为准）。
    renderCfg.setTerrainExtent(terrainCfg.bedrockY,
                               terrainCfg.baseHeight + terrainCfg.amplitude - 1);

    // 区块流式加载：圆柱形，半径由 renderCfg 决定，迟滞带 1 格
    game::WorldLoader loader;
    loader.setConfig(renderCfg);
    renderer.setRenderConfig(renderCfg);

    // ---------------- 控制通道 ----------------
    // 必须在这里启动，不能等到主循环前：选档界面也是可交互界面，
    // 验收脚本要用 gctl 驱动它（N/C/R/D、输入名字、二次确认）。
    // 放晚了的实测后果：选档阶段 gctl 端口根本没监听，PORT_TIMEOUT。
    gctl::Server ctl;
    // 选档状态指针：state 命令要把「世界列表 + 光标 + 命中矩形」一并报出来，
    // 但 picker / worlds 定义在下面的块里。用两个指针桥接：
    // 非选档阶段为 nullptr，state 只回最小字段。
    const game::MenuState* pickerPtr = nullptr;
    const std::vector<game::WorldEntry>* worldsPtr = nullptr;
    // 选档阶段专用：CommandHandler 还没建（它依赖 world/player），
    // 所以这里直接解析 menu 命令，注入到 input 层，复用与真机按键相同的路径。
    // state 命令只回一个「在选档」的最小 JSON，让脚本知道当前阶段。
    auto dispatchControl = [&]() {
        if (!controlEnabled) return;
        gctl::FrameBatch batch = ctl.beginFrame();
        for (const auto& cmd : batch.commands) {
            std::string result;
            if (cmd.verb == "menu") {
                std::string key;
                bool ok = game::jsonFindString(cmd.raw, "key", key);
                double cntV = 1.0;
                const int count = game::jsonFindNumber(cmd.raw, "count", cntV)
                                ? (int)(cntV + 0.5) : 1;
                if (!ok) {
                    result = "{\"ok\":false,\"error\":\"missing_key\"}";
                } else {
                    for (int k = 0; k < count; ++k) {
                        if (key == "esc")        inputCtl.requestMenuToggle();
                        else if (key == "up")    inputCtl.requestMenuUp();
                        else if (key == "down")  inputCtl.requestMenuDown();
                        else if (key == "enter") inputCtl.requestMenuConfirm();
                        else if (key.size() == 1 &&
                                 (key[0] == 'n' || key[0] == 'N' ||
                                  key[0] == 'c' || key[0] == 'C' ||
                                  key[0] == 'r' || key[0] == 'R' ||
                                  key[0] == 'd' || key[0] == 'D')) {
                            inputCtl.requestMenuChar((char)std::toupper((unsigned char)key[0]));
                            break;   // count 已在这里处理
                        } else if (key == "click") {
                            // 与主循环同一套：移到 (x,y) 再点一下。
                            // 选档界面也要能鼠标点，否则验收脚本只能走键盘。
                            double xv = 0.0, yv = 0.0;
                            if (!game::jsonFindNumber(cmd.raw, "x", xv) ||
                                !game::jsonFindNumber(cmd.raw, "y", yv)) {
                                result = "{\"ok\":false,\"error\":\"missing_xy\"}";
                            } else {
                                inputCtl.injectMenuClickAt(xv, yv);
                            }
                            break;
                        } else if (key == "text") {
                            std::string value;
                            game::jsonFindString(cmd.raw, "value", value);
                            inputCtl.setText(value);
                            break;
                        } else if (key == "backspace") {
                            inputCtl.backspaceText();
                        } else {
                            ok = false;
                            break;
                        }
                    }
                    result = ok
                        ? "{\"ok\":true,\"phase\":\"world_select\"}"
                        : "{\"ok\":false,\"error\":\"unknown_key\",\"key\":\"" + key + "\"}";
                }
            } else if (cmd.verb == "state") {
                // 选档阶段也报出鼠标命中矩形、世界名与当前光标，
                // 验收脚本才能不猜坐标地「按发布的几何点中某一行」。
                // 非选档阶段（pickerPtr 为空）只回最小字段。
                if (!pickerPtr || !worldsPtr) {
                    result = "{\"ok\":true,\"phase\":\"world_select\","
                             "\"menu\":{\"screen\":\"worlds\"}}";
                } else {
                    const render::MenuHitTest ht = renderer.menuHitTest();
                    std::string s;
                    {
                        char sb[512];
                        std::snprintf(sb, sizeof(sb),
                                      "{\"ok\":true,\"phase\":\"world_select\","
                                      "\"menu\":{\"screen\":\"worlds\",\"cursor\":%d},\"hit\":{"
                                      "\"valid\":%s,\"x\":%.1f,\"y\":%.1f,\"w\":%.1f,\"h\":%.1f,"
                                      "\"rows\":%d,\"first\":%d},\"worlds\":[",
                                      pickerPtr->cursor(),
                                      ht.valid ? "true" : "false",
                                      (double)ht.rowX, (double)ht.rowY,
                                      (double)ht.rowW, (double)ht.rowH,
                                      ht.rowCount, ht.firstRowIndex);
                        s = sb;
                    }
                    for (size_t i = 0; i < worldsPtr->size(); ++i) {
                        if (i) s += ',';
                        s += '"';
                        s += (*worldsPtr)[i].name;   // 世界名来自用户目录，仅用于回显
                        s += '"';
                    }
                    s += "]}";
                    result = s;
                }
            } else {
                result = "{\"ok\":false,\"error\":\"not_ready\",\"verb\":\"" + cmd.verb + "\"}";
            }
            ctl.complete(cmd.id, result);
        }
    };
    if (controlEnabled) {
        if (!ctl.start(true)) {
            std::fprintf(stderr, "[gctl] 启动失败，继续无控制通道运行\n");
        }
    }

    // ---------------- 存档管理（Minecraft 风格：一个世界一个文件夹） ----------------
    //
    // 布局：saves/<世界名>/world.db。旧版本散落在当前目录的 *.db
    // 先迁移进来（MoveFile，同盘原子，不丢数据）。
    //
    // 选档界面常驻（哪怕 0 或 1 个世界），因为它是唯一的新建/删除入口：
    //   ENTER 进入   N 新建   C 复制   R 重命名   D 删除（回收站 + 二次确认）
    //   --world <path> 或 --capture 时跳过，保证自检脚本与老用法不受影响。
    {
        const bool wantPicker = useStorage && worldDbPath.empty() && !captureMode;
        if (wantPicker) {
            const int migrated = game::migrateLegacy(".");
            if (migrated > 0) {
                LOG_INFO << "迁移了 " << migrated << " 个旧存档到 saves/";
            }

            game::MenuState picker;
            picker.open(game::MenuScreen::WorldSelect);

            // 世界管理状态机（这里不用 menu.h，因为它只管「设置项」；
            // 世界管理牵涉文件系统，放在主循环里更清楚）
            enum class WMode { List, NewName, RenameName, CopyConfirm, DeleteConfirm };
            WMode wmode = WMode::List;
            std::string actionTitle;
            std::string message;
            int messageFrames = 0;
            bool textActive = false;

            auto refresh = [&]() {
                const auto worlds = game::scanWorlds();
                std::vector<std::string> names;
                for (const auto& w : worlds) names.push_back(w.name);
                picker.setWorlds(names);
                return worlds;
            };
            auto worlds = refresh();
            // 供 gctl state 查询（dispatchControl 在此块之前定义，用指针桥接）
            pickerPtr = &picker;
            worldsPtr = &worlds;

            LOG_INFO << "世界选择：找到 " << worlds.size() << " 个世界";

            // 阻塞式选档循环：此时 gameWorld / storage 都还没建，
            // 不能跑正常主循环，只能自己转一个「只画菜单」的小循环。
            bool chosen = false;
            // 5 秒无操作自动进入默认世界（光标默认停在第 0 行 = 最近修改的世界）。
            // 任何键鼠输入都会重置倒计时，避免用户正在选时被抢走。
            double lastPickerInput = glfwGetTime();
            // 选档界面是菜单态：光标可见、左键点击算菜单点击。
            // 不设的话 inputCtl 认为菜单没开，点击会被当成「点窗口进入游戏」，
            // 直接调 setCapture(true) 把光标锁走——选档界面就点不动了。
            inputCtl.setMenuOpen(true);
            if (inputCtl.captured()) inputCtl.setCapture(false);
            while (!glfwWindowShouldClose(window) && !chosen) {
                glfwPollEvents();
                // 选档阶段也要分发 gctl 命令，否则自动化工具进不来
                dispatchControl();
                auto mi = inputCtl.takeMenuInput();
                inputCtl.takeInventoryToggle();   // 选档阶段不响应背包键
                const bool anyInput = mi.toggle || mi.up || mi.down || mi.confirm ||
                                      mi.left || mi.right;
                if (anyInput) lastPickerInput = glfwGetTime();

                // 文本输入态：只有字符 + 退格 + ESC/ENTER 有效，
                // 方向键不能移动列表光标
                if (textActive) {
                    if (mi.toggle) {
                        // 取消输入
                        textActive = false;
                        inputCtl.setTextInput(false);
                        wmode = WMode::List;
                        actionTitle.clear();
                        message.clear();
                        LOG_INFO << "取消世界名输入";
                    } else if (mi.confirm) {
                        const std::string typed = inputCtl.text();
                        std::string why;
                        const bool valid = game::validWorldName(typed, &why);
                        if (!valid) {
                            message = why;
                            messageFrames = 180;
                        } else if (wmode == WMode::NewName) {
                            const auto r = game::createWorld(typed);
                            if (!r.ok) {
                                message = r.error;
                                messageFrames = 180;
                            } else {
                                // 新世界：建好目录就进去，db 由 storage.open 创建
                                worldDbPath = game::worldDbPath(typed);
                                LOG_INFO << "新建世界: " << typed;
                                chosen = true;
                            }
                        } else if (wmode == WMode::RenameName) {
                            const int c = picker.cursor();
                            if (c >= 0 && c < (int)worlds.size()) {
                                const auto r = game::renameWorld(worlds[c].name, typed);
                                if (!r.ok) {
                                    message = r.error;
                                    messageFrames = 180;
                                } else {
                                    message.clear();
                                    LOG_INFO << "重命名世界: " << worlds[c].name << " -> " << typed;
                                    worlds = refresh();
                                    wmode = WMode::List;
                                    textActive = false;
                                    inputCtl.setTextInput(false);
                                }
                            }
                        }
                    }
                    // 字符由 GLFW char 回调写进 inputCtl 的缓冲，
                    // 这里不需要处理；退格也在回调里处理了。
                } else {
                    // ---- 非文本态 ----
                    if (wmode == WMode::List) {
                        // ---- 鼠标：悬停选中 + 点击进入世界 ----
                        // 命中矩形由渲染线程在 drawMenu 里发布（见 MenuHitTest），
                        // 这里只做"点在不在里面"的判断，不另算布局。
                        //
                        // 与暂停/设置界面的处理顺序一致：先鼠标后键盘，
                        // 这样同一帧里鼠标选中之后键盘再挪是在新位置基础上。
                        {
                            const render::MenuHitTest ht = renderer.menuHitTest();
                            if (ht.valid && ht.rowCount > 0) {
                                double mx = 0.0, my = 0.0;
                                inputCtl.cursorPos(mx, my);
                                const int hoverRow = ht.rowAt(mx, my);
                                const int beforeHover = picker.cursor();
                                if (hoverRow >= 0) {
                                    picker.moveTo(ht.firstRowIndex + hoverRow);
                                }
                                if (picker.cursor() != beforeHover) lastPickerInput = glfwGetTime();
                                const int clicks = inputCtl.takeMenuClicks();
                                if (clicks > 0) {
                                    lastPickerInput = glfwGetTime();
                                    if (hoverRow >= 0) {
                                        // 点中哪一行就选中并进入哪一行
                                        picker.moveTo(ht.firstRowIndex + hoverRow);
                                        const int c = picker.cursor();
                                        if (c >= 0 && c < (int)worlds.size()) {
                                            worldDbPath = worlds[c].dbPath;
                                            LOG_INFO << "进入世界: " << worlds[c].name;
                                            chosen = true;
                                        }
                                    }
                                }
                            } else if (inputCtl.takeMenuClicks() > 0) {
                                // 渲染线程还没发布矩形（菜单刚开、还没画过一帧）：
                                // 把点击吃掉，别让它漏到下面的键盘/游戏逻辑里。
                            }
                        }
                        if (chosen) break;

                        if (mi.toggle) {
                            // 选档界面 ESC：若没有世界则新建默认的，否则退出程序
                            if (worlds.empty()) {
                                const auto r = game::createWorld("MyWorld");
                                if (r.ok) {
                                    worldDbPath = game::worldDbPath("MyWorld");
                                    LOG_INFO << "没有世界，已新建 MyWorld";
                                    chosen = true;
                                } else {
                                    message = r.error;
                                    messageFrames = 180;
                                }
                            } else {
                                LOG_INFO << "在选档界面退出";
                                glfwSetWindowShouldClose(window, GLFW_TRUE);
                            }
                        } else if (mi.up) {
                            picker.moveUp();
                        } else if (mi.down) {
                            picker.moveDown();
                        } else if (mi.confirm) {
                            const int c = picker.cursor();
                            if (c >= 0 && c < (int)worlds.size()) {
                                worldDbPath = worlds[c].dbPath;
                                LOG_INFO << "进入世界: " << worlds[c].name;
                                chosen = true;
                            }
                        }
                        // 快捷操作键：N 新建 / C 复制 / R 重命名 / D 删除
                        // 走 gctl 的 menu key=char 注入（见 command_handler.h）
                        // 或真机键盘——GLFW 的 onKey 里已经把这些字母记成 menu 字符。
                        const char op = inputCtl.takeMenuChar();
                        if (op) lastPickerInput = glfwGetTime();
                        if (op == 'n' || op == 'N') {
                            wmode = WMode::NewName;
                            actionTitle = "NEW WORLD";
                            textActive = true;
                            inputCtl.setTextInput(true);
                            message.clear();
                        } else if (op == 'c' || op == 'C') {
                            const int c = picker.cursor();
                            if (c >= 0 && c < (int)worlds.size()) {
                                wmode = WMode::CopyConfirm;
                                actionTitle = "COPY WORLD";
                                message.clear();
                            }
                        } else if (op == 'r' || op == 'R') {
                            const int c = picker.cursor();
                            if (c >= 0 && c < (int)worlds.size()) {
                                wmode = WMode::RenameName;
                                actionTitle = "RENAME WORLD";
                                textActive = true;
                                inputCtl.setTextInput(true);
                                message.clear();
                            }
                        } else if (op == 'd' || op == 'D') {
                            const int c = picker.cursor();
                            if (c >= 0 && c < (int)worlds.size()) {
                                wmode = WMode::DeleteConfirm;
                                actionTitle = "DELETE WORLD?";
                                message.clear();
                            }
                        }
                    } else if (wmode == WMode::CopyConfirm || wmode == WMode::DeleteConfirm) {
                        // 二次确认：ENTER 执行，ESC 取消
                        // 用 confirm 计数的奇偶处理：这里每帧会被调用一次，
                        // 所以只要检测到 confirm>0 就执行一次并归零。
                        if (mi.confirm) {
                            const int c = picker.cursor();
                            if (c >= 0 && c < (int)worlds.size()) {
                                if (wmode == WMode::DeleteConfirm) {
                                    const auto r = game::recycleWorld(worlds[c].name);
                                    if (!r.ok) {
                                        message = r.error;
                                        messageFrames = 180;
                                    } else {
                                        LOG_INFO << "已移入回收站: " << worlds[c].name;
                                        message.clear();
                                        worlds = refresh();
                                    }
                                } else {
                                    // 复制：生成一个不重名的默认名字（原名 + "_copy"）
                                    std::string base = worlds[c].name + "_copy";
                                    std::string candidate = base;
                                    for (int k = 2; k < 100 && game::dirExists(game::worldDir(candidate)); ++k) {
                                        candidate = base + "_" + std::to_string(k);
                                    }
                                    const auto r = game::copyWorld(worlds[c].name, candidate);
                                    if (!r.ok) {
                                        message = r.error;
                                        messageFrames = 180;
                                    } else {
                                        LOG_INFO << "复制世界: " << worlds[c].name << " -> " << candidate;
                                        message.clear();
                                        worlds = refresh();
                                    }
                                }
                            }
                            wmode = WMode::List;
                            actionTitle.clear();
                        } else if (mi.toggle) {
                            wmode = WMode::List;
                            actionTitle.clear();
                            message.clear();
                        }
                    }
                }

                if (messageFrames > 0 && --messageFrames == 0) message.clear();

                // 5 秒无操作自动进入默认世界（光标默认停在第 0 行 = 最近修改的世界）。
                // 只在列表态、非文本输入态生效；任何键鼠操作都会重置 lastPickerInput。
                if (!chosen && !textActive && wmode == WMode::List && !worlds.empty()) {
                    const double idle = glfwGetTime() - lastPickerInput;
                    if (idle >= 5.0) {
                        const int c = picker.cursor();
                        if (c >= 0 && c < (int)worlds.size()) {
                            worldDbPath = worlds[c].dbPath;
                            LOG_INFO << "5 秒无操作，自动进入默认世界: " << worlds[c].name;
                            chosen = true;
                        }
                    }
                }
                if (chosen) break;

                // 把菜单数据交给渲染线程
                render::MenuOverlay mo;
                mo.screen = 2;
                mo.cursor = picker.cursor();
                mo.scroll = picker.scroll();
                const int n = (int)worlds.size();
                mo.worldCount = (n > 8) ? 8 : n;
                for (int i = 0; i < mo.worldCount; ++i) {
                    std::snprintf(mo.worldNames[i], sizeof(mo.worldNames[i]), "%s",
                                  worlds[i].name.c_str());
                    std::snprintf(mo.worldInfo[i], sizeof(mo.worldInfo[i]), "%s  %s",
                                  game::formatBytes(worlds[i].bytes).c_str(),
                                  game::formatUnixTime(worlds[i].modifiedUnix).c_str());
                }
                mo.worldMode = (int)wmode;
                std::snprintf(mo.worldAction, sizeof(mo.worldAction), "%s",
                              actionTitle.c_str());
                std::snprintf(mo.worldMessage, sizeof(mo.worldMessage), "%s",
                              message.c_str());
                // 列表态空闲时提示倒计时
                if (message.empty() && !textActive && wmode == WMode::List &&
                    !worlds.empty() && !chosen) {
                    const int left = (int)std::ceil(
                        5.0 - (glfwGetTime() - lastPickerInput));
                    if (left >= 0 && left <= 5) {
                        std::snprintf(mo.worldMessage, sizeof(mo.worldMessage),
                                      "%d 秒后自动进入默认世界", left);
                    }
                }
                std::snprintf(mo.textInput, sizeof(mo.textInput), "%s",
                              inputCtl.text().c_str());
                mo.textCaret = (textActive && ((int)(glfwGetTime() * 2) % 2 == 0));
                renderer.setMenuOverlay(mo);
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
            }
            // 选完后把菜单关掉，避免残影
            render::MenuOverlay moOff;
            renderer.setMenuOverlay(moOff);
            inputCtl.setTextInput(false);
            // 选完世界后进入正常游戏：菜单态要撤掉。
            // 若留着 menuOpen_=true，点击永远算"菜单点击"而不会挖方块。
            inputCtl.setMenuOpen(false);
        }
    }

    // ---------------- 存档（独立 I/O 线程） ----------------
    // 存储线程负责「取数据 / 存数据」，主线程只负责算范围。
    // 打开失败不致命：request* 变空操作，游戏照跑，只是不落盘。
    world::ChunkStorage storage;
    bool storageOk = false;
    if (useStorage) {
        world::StorageConfig scfg;
        scfg.dbPath = worldDbPath.empty()
                ? (std::string(paths::kSavesDir) + "/" + game::kDbName)
                : worldDbPath;
        scfg.terrain = terrainCfg;
        storageOk = storage.open(scfg);
        if (storageOk) {
            LOG_INFO << "存档已打开: " << scfg.dbPath;
        } else {
            LOG_WARN << "存档打开失败（" << scfg.dbPath << "），本次运行不落盘";
        }
    } else {
        LOG_INFO << "--nostore：本次运行不读写存档";
    }

    // ---------------- 音频（独立设备回调线程） ----------------
    // 打开失败不致命：play() 变空操作，游戏照跑，只是没声。
    // 声卡被独占、蓝牙耳机重连、虚拟机没音频设备都会走到这条路径，
    // 因此绝不能让它影响主流程。
    bool audioOk = false;
    if (useAudio) {
        audioOk = audio::start();
        if (audioOk) {
            audio::setMuted(audioMuted);
            LOG_INFO << "音频已启动: " << audio::backendName()
                     << " " << audio::deviceSampleRate() << " Hz"
                     << (audioMuted ? "（静音）" : "");

            // 环境音乐：素材在 audio::start() 里已合成好（48 秒无缝循环）。
            // 这里只决定开不开、多大声。默认关，避免玩家没要求就听见音乐。
            audio::setAmbientGain(static_cast<float>(ambientGain));
            const bool amb = audio::setAmbientEnabled(ambientOn);
            LOG_INFO << "环境音乐: " << (amb ? "开" : "关")
                     << " 音量 " << audio::ambientGain();
        } else {
            LOG_WARN << "音频启动失败，本次运行无声音";
        }
    } else {
        LOG_INFO << "--noaudio：本次运行不启音频";
    }

    // 统一的播放出口：把总音量乘进去，调用点不必各自记着乘。
    // 静音由 audio_device 内部拦，这里只负责音量。
    const auto sfx = [audioGain](audio::Sfx id, float gain = 1.0f, float pitch = 1.0f) {
        audio::play(id, static_cast<float>(audioGain) * gain, pitch);
    };

    // HUD 初始开关（--hud off 可关掉，便于截图时不受遮挡）
    renderer.setHudEnabled(hudOnStartup);
    if (hudExplicit) {
        LOG_INFO << "HUD 启动状态: " << (hudOnStartup ? "显示" : "隐藏");
    }

    // 启动网格工作线程：算好的顶点投递给渲染线程上传
    gameWorld.startWorkers(1, [&renderer](world::MeshResult&& r) {
        // MeshResult 自带 playerEdited 标记，submitMesh 存进队列后
        // processUploads 用它把玩家编辑插到队首（每帧只有 2 个预算）。
        renderer.submitMesh(std::move(r));
    });

    // ---------------- 玩家 ----------------
    // 位置稍后从存档恢复；这里只建对象，真正定位在存储初始化之后。
    game::Player player;

    // ---------------- 物品栏 ----------------
    // 36 格（0..8 快捷栏 + 9..35 背包），每格 ItemStack{id,count}，最大堆叠 64。
    // 放置消耗数量、拾取合并堆叠、E 背包界面共用这一个模型。
    game::Inventory inventory;
    // 掉落物实体（重力/碰撞/拾取）。
    game::DropSystem drops;

    // 背包界面（E 开关）状态。held 是鼠标「拿着」的那一组（关闭时退回物品栏/掉落）。
    bool invOpen = false;
    game::ItemStack invHeld;

    // ---------------- 菜单 ----------------
    // MenuState 是纯逻辑层（menu.h），不碰 GL / World / Renderer。
    // 它只记「现在哪个界面、光标在哪、各项值多少」，
    // 真正的效果由主循环取走 SettingChange 后应用。
    game::MenuState menu;
    // 当前生效的设置值，供 menu 初始化与「取改动」时对照
    float settings[game::kSettingCount] = {
        (float)renderCfg.renderDistance,
        (float)fpsCap,
        game::kLookSensitivity,
        (float)audioGain,
        audioMuted ? 1.0f : 0.0f,
        hudOnStartup ? 1.0f : 0.0f,
        (vsyncInterval > 0) ? 1.0f : 0.0f,
        0.0f, 0.0f,
    };
    menu.setValues(settings, game::kSettingCount);

    // 菜单打开时释放鼠标；关掉时重新捕获。
    // 死亡循环风险：setCapture(false) 会触发 firstMouse_ 重置，
    // 只在状态真的变了的时候才调用。
    auto syncMenuCapture = [&]() {
        const bool open = menu.isOpen();
        inputCtl.setMenuOpen(open);
        if (open) {
            if (inputCtl.captured()) inputCtl.setCapture(false);
        } else {
            if (!inputCtl.captured()) inputCtl.setCapture(true);
        }
    };

    // 关闭背包：把手上拿着的那组退回物品栏；放不下就掉在脚边（不让物品凭空消失）。
    auto closeInventory = [&]() {
        if (!invOpen) return;
        invOpen = false;
        if (!invHeld.empty()) {
            const int left = inventory.add(invHeld.id, invHeld.count, invHeld.durability);
            if (left > 0) {
                const auto pp = player.pos();
                drops.spawn((int)std::floor(pp.x), (int)std::floor(pp.y + 1.0f),
                            (int)std::floor(pp.z), invHeld.id, (uint8_t)left);
            }
            invHeld.clear();
        }
        inputCtl.setMenuOpen(false);
        if (!inputCtl.captured()) inputCtl.setCapture(true);
    };

    // 把背包界面快照发布给渲染线程（每帧调用，开/关都发布）。
    auto publishInventory = [&]() {
        render::InventoryOverlay io;
        io.open = invOpen;
        io.selected = inventory.selected;
        for (int i = 0; i < 36; ++i) {
            io.ids[i] = inventory.slots[i].id;
            io.counts[i] = inventory.slots[i].count;
            io.durabilities[i] = inventory.slots[i].durability;
        }
        io.heldId = invHeld.id;
        io.heldCount = invHeld.count;
        io.heldDurability = invHeld.durability;
        double mx = 0.0, my = 0.0;
        inputCtl.cursorPos(mx, my);
        io.cursorX = (float)mx;
        io.cursorY = (float)my;
        renderer.setInventoryOverlay(io);
    };

    // 把菜单状态写成交给渲染线程的快照。
    // 走 renderer.setMenuOverlay 而不是挤进 HudState：菜单是独立的一层，
    // 和 HUD 数据分开存，fillHud 与菜单互不覆盖。
    auto publishMenu = [&]() {
        render::MenuOverlay mo;
        switch (menu.screen()) {
        case game::MenuScreen::Pause:       mo.screen = 1; break;
        case game::MenuScreen::WorldSelect: mo.screen = 2; break;
        case game::MenuScreen::Settings:    mo.screen = 3; break;
        default:                            mo.screen = 0; break;
        }
        mo.cursor = menu.cursor();
        mo.scroll = menu.scroll();
        mo.itemCount = game::kSettingCount;
        for (int i = 0; i < game::kSettingCount && i < 9; ++i) {
            mo.values[i] = menu.value(i);
        }
        renderer.setMenuOverlay(mo);
    };

    // ---------------- 存储桥 ----------------
    // 把存储线程算好的数据搬进 World。
    // 这是唯一一处「存储线程 → World」的入口：存储线程自己绝不碰 World，
    // World 也绝不碰 SQLite，两边只通过 ChunkStorage 的队列交换字节。
    //
    // 必须做版本校验吗？不需要。installChunk 是幂等的：同一块重复安装
    // 只会覆盖成相同内容（内容来自同一个存储线程的同一份数据）。
    auto pumpStorage = [&]() {
        world::ChunkStorage::LoadResult r;
        while (storage.takeResult(r)) {
            // 数据回来时玩家可能已经走远、这块已被卸载
            // （WorldLoader 在卸载时会 pending_.erase，所以这里可能
            //  收到一个「当前范围外」的结果）。丢弃即可，
            //  下次进入范围会重新请求。
            if (!loader.isPending(r.pos)) continue;
            // fromStorage = 来自数据库：这块内容不是本次现生成的地形，
            // 地形校验不该拿生成规则去断言它（见 World::isTerrainOriginal）。
            loader.install(r.pos, r.blocks, gameWorld, false, r.fromDb);
            renderer.requestLoad(r.pos);   // 清除「已卸载」标记
        }
    };

    // ---------------- 玩家状态：从存档恢复 ----------------
    //
    // 存的是完整状态（位置/视角/飞行/快捷栏/视距），不只是位置。
    // 只存位置的后果很具体：在飞行途中退出，重进会从半空自由落体；
    // 挖了一堆方块重进，物品栏跳回默认的第一个槽。
    //
    // 兼容：老存档里只有一个 "x,y,z" 字符串，savestate::parse 认识
    // 两种格式，所以升级不会丢老位置。
    {
        bool restored = false;
        if (storageOk) {
            std::string v;
            if (storage.getMeta("player_state", v)) {
                game::PlayerSave sv;
                // 先把当前值作为默认值填进去：解析时读不到的字段会保留它们
                sv.slot = inventory.selected;
                for (int i = 0; i < game::kSaveHotbarSlots; ++i) sv.hotbar[i] = inventory.slots[i].id;
                for (int i = 0; i < game::kSaveInventorySlots; ++i) {
                    sv.invId[i] = inventory.slots[i].id;
                    sv.invCount[i] = inventory.slots[i].count;
                }

                if (game::parse(v, sv)) {
                    player.spawn(sv.x, sv.y, sv.z);
                    player.setLook(true, sv.yaw, true, sv.pitch, false, 0.0f);
                    player.setFlyMode(sv.fly);
                    if (sv.hp <= 0.0f) player.resetHealth();
                    else player.setHealth(sv.hp);
                    inventory.selected = sv.slot;
                    for (int i = 0; i < game::kSaveInventorySlots; ++i) {
                        inventory.slots[i].id = sv.invId[i];
                        inventory.slots[i].count = sv.invCount[i];
                        inventory.slots[i].durability = sv.invDur[i];
                    }
                    // 老存档（< v5，没有工具与耐久字段）补一套初始镐，避免老玩家没有工具
                    if (sv.version > 0 && sv.version < 5) {
                        bool hasTool = false;
                        for (int i = 0; i < game::kInventorySlots; ++i) {
                            if (game::isTool(inventory.slots[i].id)) { hasTool = true; break; }
                        }
                        if (!hasTool) {
                            inventory.add(game::kItemWoodenPickaxe, 1);
                            inventory.add(game::kItemStonePickaxe, 1);
                            inventory.add(game::kItemIronPickaxe, 1);
                            LOG_INFO << "老存档迁移: 补发一套初始镐（木/石/铁）";
                        }
                    }
                    if (sv.renderDistance > 0) {
                        renderCfg.renderDistance = sv.renderDistance;
                    }
                    restored = true;
                    LOG_INFO << "从存档恢复玩家状态: (" << sv.x << ", " << sv.y << ", " << sv.z
                             << ") yaw=" << sv.yaw << " pitch=" << sv.pitch
                             << " fly=" << (sv.fly ? 1 : 0) << " slot=" << (sv.slot + 1)
                             << " rd=" << sv.renderDistance;
                }
            }
            // 兼容：老存档只有 player_pos
            if (!restored && storage.getMeta("player_pos", v)) {
                float px = 0.0f, py = 0.0f, pz = 0.0f;
                if (std::sscanf(v.c_str(), "%f,%f,%f", &px, &py, &pz) == 3) {
                    player.spawn(px, py, pz);
                    restored = true;
                    LOG_INFO << "从旧存档恢复位置: (" << px << ", " << py << ", " << pz << ")";
                }
            }
        }
        if (!restored) {
            player.spawn(worldSpawn.x, worldSpawn.y, worldSpawn.z);
            LOG_INFO << "使用默认出生点: (" << worldSpawn.x << ", "
                     << worldSpawn.y << ", " << worldSpawn.z << ")";
        }
    }

    // 重生点（床）：存在存档 meta 里，缺省用世界出生点
    if (storageOk) {
        std::string rp;
        if (storage.getMeta("respawn_point", rp)) {
            float rx = 0.0f, ry = 0.0f, rz = 0.0f;
            if (std::sscanf(rp.c_str(), "%f,%f,%f", &rx, &ry, &rz) == 3) {
                respawnPoint = glm::vec3(rx, ry, rz);
                LOG_INFO << "从存档恢复重生点: (" << rx << ", " << ry << ", " << rz << ")";
            }
        }
    }

    // 出生点周围加载。加载受每帧预算限制，这里循环到加载完成为止
    // （启动时一次性铺满，避免第一帧画面空白）。
    //
    // 有存储线程时走异步路径：update 只发请求，数据由存储线程
    // 查库或现生成后回填，所以这里必须同时泵结果队列。
    // guard 上限从 10000 提到 200000：异步路径下每一轮只能推进
    // 一批请求，R=16 有 26301 块，10000 轮不够（实测会截断）。
    {
        const world::ChunkPos pc =
            game::WorldLoader::chunkAt(player.pos().x, player.pos().y, player.pos().z);
        const auto reqLoad = [&storage](const world::ChunkPos& p) {
            storage.requestLoad(p);
        };
        for (int guard = 0; guard < 200000; ++guard) {
            loader.update(pc, gameWorld, terrainCfg,
                          [&renderer](const world::ChunkPos& p) {
                              renderer.requestUnload(p);
                          },
                          [&renderer](const world::ChunkPos& p) {
                              renderer.requestLoad(p);
                          },
                          storageOk ? reqLoad
                                    : std::function<void(const world::ChunkPos&)>{});
            pumpStorage();
            if (loader.stats().pendingLoad == 0) break;
            // 诊断：每 2000 轮报一次进度，卡住时能看出卡在哪一环
            if (guard % 2000 == 0) {
                const auto s = storage.stats();
                std::printf("[init] 轮 %d  已装 %zu  pendingLoad %d  "
                            "loadReq %lld  dbHit %lld  gen %lld  queue %d\n",
                            guard, gameWorld.chunkCount(),
                            loader.stats().pendingLoad,
                            s.loadRequests, s.dbHits, s.generated, s.queueDepth);
                // 把卡住的坐标打出来：它们在 pending 里但 World 里没有，
                // 说明结果被 pumpStorage 丢掉了（isPending 判定为 false）
                const auto stuck = loader.pendingPositions();
                std::printf("[init] pending 坐标 %zu 个:", stuck.size());
                for (size_t k = 0; k < stuck.size() && k < 20; ++k) {
                    std::printf(" (%d,%d,%d)%s", stuck[k].x, stuck[k].y, stuck[k].z,
                                gameWorld.contains(stuck[k]) ? "[已存在]" : "");
                }
                std::printf("\n");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (storageOk) storage.flush(30000);
        pumpStorage();
    }
    std::printf("[world] 初始加载 %zu 个 chunk，%d 个实心方块（空 chunk %d 个）\n",
                gameWorld.chunkCount(), gameWorld.solidCount(),
                gameWorld.emptyChunkCount());
    LOG_INFO << "世界初始加载: " << gameWorld.chunkCount() << " 个 chunk, "
             << gameWorld.solidCount() << " 个实心方块, 空 chunk "
             << gameWorld.emptyChunkCount() << " 个（圆柱 R="
             << renderCfg.renderDistance << "，加载半径 "
             << renderCfg.loadRadiusBlocks << " 格，地表基线 "
             << terrainCfg.baseHeight << " ± " << terrainCfg.amplitude
             << " 格，密度 " << (int)terrainCfg.scale << "，种子 "
             << terrainCfg.seed << "，填到基岩 y="
             << terrainCfg.bedrockY << "）";

    // ---------------- 命令处理器 ----------------
    // 把命令分发与实现从 main 里抽出来，main 只负责编排
    game::CommandHandler handler(gameWorld, renderer, player, inputCtl, window,
                                 renderCfg, loader);

    // 让 gctl state 能报出菜单状态。菜单归主循环管，CommandHandler 不该
    // 反向依赖它，所以这里注入一个只读回调。
    // 有了这个字段，"ESC 是否真的打开了菜单"就能被脚本客观判定，
    // 而不是靠看截图猜。
    handler.setMenuQuery([&menu]() {
        const char* name = "none";
        switch (menu.screen()) {
        case game::MenuScreen::Pause:       name = "pause"; break;
        case game::MenuScreen::WorldSelect: name = "worlds"; break;
        case game::MenuScreen::Settings:    name = "settings"; break;
        default: break;
        }
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "\"menu\":{\"open\":%s,\"screen\":\"%s\",\"cursor\":%d,"
                      "\"scroll\":%d,\"blocksGameplay\":%s",
                      menu.isOpen() ? "true" : "false", name,
                      menu.cursor(), menu.scroll(),
                      menu.blocksGameplay() ? "true" : "false");
        std::string s(buf);

        // 设置界面把每一项的当前值也报出来。
        // 为什么必须报：鼠标点 '<' '>' 到底有没有改到值，不能靠看截图
        // 猜——那既不可靠也没法自动化。把值做成可读数字，注入一次点击
        // 再读一次，就是可复现的前后对照。
        if (menu.isOpen() && menu.screen() == game::MenuScreen::Settings) {
            s += ",\"values\":[";
            for (int i = 0; i < game::kSettingCount; ++i) {
                if (i) s += ',';
                char vb[32];
                std::snprintf(vb, sizeof(vb), "%.3f", (double)menu.value(i));
                s += vb;
            }
            s += "]";
        }
        s += "}";
        return s;
    });

    // 掉落物：任何来源的「成功挖掉」（真机 updateMining 或 gctl dig）都走这里。
    // 真机路径在挖掘成功后自己也 spawn 了一次，这里只给 gctl dig 用。
    handler.setBlockBrokenCallback([&drops, &inventory, &player](const game::ActOutcome& o) {
        if (o.oldBlock != world::kBlockAir) {
            drops.spawn(o.bx, o.by, o.bz, o.oldBlock, 1);
        }
        // gctl dig 也走耐久规则：非飞行 + 选中工具时扣 1
        if (!player.flyMode() && game::isTool(inventory.current())) {
            const uint8_t toolId = inventory.current();
            if (inventory.damageSelectedTool()) {
                LOG_INFO << "工具损坏: " << game::itemName(toolId);
            }
        }
    });

    // 放下床 → 把重生点设到床顶；同时写进存档 meta。
    handler.setBlockPlacedCallback([&respawnPoint, &storage, storageOk](const game::ActOutcome& o) {
        if (o.result != game::ActResult::Ok || o.newBlock != world::kBlockBed) return;
        respawnPoint = glm::vec3((float)o.bx + 0.5f, (float)(o.by + 1), (float)o.bz + 0.5f);
        if (storageOk) {
            char rb[96];
            std::snprintf(rb, sizeof(rb), "%.3f,%.3f,%.3f",
                          (double)respawnPoint.x, (double)respawnPoint.y,
                          (double)respawnPoint.z);
            storage.setMeta("respawn_point", rb);
        }
        LOG_INFO << "重生点已设置: (" << respawnPoint.x << ", " << respawnPoint.y
                 << ", " << respawnPoint.z << ")";
    });

    // gctl give：把物品（方块或工具）加进物品栏
    handler.setItemGiver([&inventory](uint8_t item, int count, int durability) {
        return inventory.add(item, count, durability);
    });

    // gctl inv：报出物品栏与掉落物（验收用，不靠截图猜）
    handler.setInventoryQuery([&inventory, &drops, &invOpen, &renderer]() {
        std::string s;
        s.reserve(1024);
        char buf[96];
        std::snprintf(buf, sizeof(buf), "\"open\":%s,\"selected\":%d,\"slots\":[",
                      invOpen ? "true" : "false", inventory.selected);
        s += buf;
        for (int i = 0; i < game::kInventorySlots; ++i) {
            if (i) s += ',';
            std::snprintf(buf, sizeof(buf), "[%u,%u,%u]",
                          (unsigned)inventory.slots[i].id,
                          (unsigned)inventory.slots[i].count,
                          (unsigned)inventory.slots[i].durability);
            s += buf;
        }
        s += "],\"drops\":[";
        for (size_t i = 0; i < drops.drops.size(); ++i) {
            if (i) s += ',';
            const game::Drop& d = drops.drops[i];
            std::snprintf(buf, sizeof(buf), "[%u,%u,%.3f,%.3f,%.3f,%.2f,%.2f]",
                          (unsigned)d.id, (unsigned)d.count,
                          (double)d.pos.x, (double)d.pos.y, (double)d.pos.z,
                          (double)d.age, (double)d.pickupT);
            s += buf;
        }
        s += "]";
        // 背包 36 格的命中矩形（渲染线程发布，供 gctl 测试点击坐标）
        const render::InventoryHitTest hit = renderer.inventoryHitTest();
        std::snprintf(buf, sizeof(buf), ",\"hit\":{\"valid\":%s,\"w\":%.1f,\"h\":%.1f",
                      hit.valid ? "true" : "false", (double)hit.w, (double)hit.h);
        s += buf;
        s += ",\"x\":[";
        for (int i = 0; i < 36; ++i) {
            if (i) s += ',';
            std::snprintf(buf, sizeof(buf), "%.1f", (double)hit.x[i]);
            s += buf;
        }
        s += "],\"y\":[";
        for (int i = 0; i < 36; ++i) {
            if (i) s += ',';
            std::snprintf(buf, sizeof(buf), "%.1f", (double)hit.y[i]);
            s += buf;
        }
        s += "]}";
        return s;
    });

    // ---------------- HUD 状态填充 ----------------
    // 取数在这里做——只有主线程认识 Player / World / RenderConfig，
    // 渲染器只负责把这些数字画出来（不反向依赖）。
    // 主循环单轮耗时的平滑值。
    //
    // 口径：从「上次填 HUD」到「这次填 HUD」的间隔，也就是一整轮的周期
    // （含末尾的 sleep_for(1ms)）。为什么在这里测而不是在循环末尾测：
    // 填 HUD 是每轮必做的一步，两处调用点（菜单分支和正常分支）都覆盖，
    // 且测出来的值当场就能用，不必等下一轮（否则 HUD 会滞后一帧）。
    //
    // 为什么用 EMA 而不是窗口均值：窗口累加器在中途读到的只是窗口内总和，
    // 会从 0 一路涨上去，看起来像剧烈抖动（DRAW 那次已经踩过这个坑）。
    // α=0.1 约 10 轮收敛，与渲染线程的 drawMsEma_ 取同一个口径，
    // 两个数放一起才有可比性。
    double lastHudFillTime = 0.0;
    double loopMsEma = 0.0;

    // 抽成 lambda 是因为 capture 路径和主循环都需要填同一份数据，
    // 两处各写一遍会漂移（改了一处忘另一处）。
    auto fillHud = [&]() {
        render::HudState hs;
        hs.fps = (float)renderer.fps();
        hs.frame = renderer.frame();
        // draw 阶段耗时由渲染线程测、这里只是取一份原子快照。
        // 不做平滑：渲染线程那边已经做过指数滑动平均了。
        hs.drawMs = renderer.drawMs();

        // 主循环单轮耗时（主线程侧，本函数自己平滑）
        {
            const double t = glfwGetTime();
            if (lastHudFillTime > 0.0) {
                const double one = (t - lastHudFillTime) * 1000.0;
                // 夹紧：首次调用、断点调试、窗口被拖动后会出现巨大的间隔，
                // 直接喂给 EMA 会让 HUD 上显示一个几十秒的假值，
                // 之后要几十轮才收敛回来。超过 1 秒的一律按 1000ms 计。
                const double clamped = (one > 0.0 && one < 1000.0) ? one : 1000.0;
                loopMsEma += (clamped - loopMsEma) * 0.1;
            }
            lastHudFillTime = t;
        }
        hs.loopMs = (float)loopMsEma;

        hs.px = player.pos().x;
        hs.py = player.pos().y;
        hs.pz = player.pos().z;
        hs.eyeY = player.eyePos().y;
        hs.yaw = player.yaw();
        hs.pitch = player.pitch();
        hs.fly = player.flyMode();
        hs.onGround = player.onGround();
        hs.vy = player.vy();
        hs.speedScale = player.speedScale();
        hs.health = player.health();
        hs.maxHealth = player.maxHealth();
        hs.dead = player.dead();

        // 准星指向：用和 dig / place 完全相同的那条射线
        const world::RayHit pick = player.pick(gameWorld);
        if (pick.hit) {
            hs.pickValid = true;
            hs.pickX = pick.bx;
            hs.pickY = pick.by;
            hs.pickZ = pick.bz;
            hs.pickBlock = (int)pick.block;
            hs.pickDist = pick.distance;
        }
        hs.miningProgress = player.miningProgress01(gameWorld);

        // 世界统计：一次遍历取三个数（分别调用要遍历三遍）。
        // 再降频——这些量只在加载/卸载/挖放时变化，没必要每帧重算。
        // 每 8 帧（240fps 下约 33ms）刷新一次，肉眼看不出延迟。
        // 实测：R=16 时一次 counts() 约 0.23 ms，降频后摊到每帧约 0.03 ms。
        static int statTick = 0;
        static world::World::Counts cached;
        if ((statTick++ % 8) == 0) {
            cached = gameWorld.counts();
        }
        hs.chunks = cached.chunks;
        hs.solidBlocks = (int)cached.solidBlocks;
        hs.emptyChunks = cached.emptyChunks;

        // 这几个是原子读，成本可忽略，不必降频
        hs.gpuChunks = renderer.chunkGpuCount();
        hs.vertices = renderer.totalVertices();
        hs.uploadPending = renderer.uploadPending();

        hs.renderDistance = renderCfg.renderDistance;
        hs.fogStart = renderCfg.fogStart;
        hs.fogEnd = renderCfg.fogEnd;
        hs.farPlane = renderCfg.farPlane;

        hs.debugcube = debugcube::enabled();
        hs.captured = inputCtl.captured();

        // 音频状态。activeVoices 每次都要现取，它是「正在发声」的活证据。
        hs.audioOn = audio::isStarted();
        hs.audioMuted = audio::muted();
        hs.audioVoices = audio::mixer().activeVoices();
        hs.ambientOn = audio::ambientEnabled();

        // 物品栏：拷贝一份快照给渲染线程（不传指针，避免数据竞争）
        hs.hotbarSlots = game::kHotbarSlots;
        hs.hotbarSelected = inventory.selected;
        for (int i = 0; i < game::kHotbarSlots && i < 9; ++i) {
            hs.hotbarBlocks[i] = inventory.slots[i].id;
            hs.hotbarCounts[i] = inventory.slots[i].count;
            hs.hotbarDurability[i] = inventory.slots[i].durability;
        }

        // 显示开关不在 HudState 里（独立成员），这里不必再读回写回。
        renderer.setHudState(hs);
    };

    // ---------------- --capture：用真实地形做离屏自校验 ----------------
    // 走完整的渲染路径（World + Renderer 线程 + chunk 网格 + 纹理数组），
    // 而不是另起一套只画调试立方体的平行代码——那样验证的是「GL 能用」，
    // 不是「游戏画面对不对」。
    if (captureMode) {
        // 固定到俯视地面的视角：看得见草地方块、天空、地平线。
        // 相机高度必须相对「地形实际高度」定位，不能写死：
        // 地形基线从 0 提到 64 后，旧的固定 y=6 会埋在地底，只能拍到天空。
        game::PlayerInput idle;
        const int capH = terrain::heightAt(0, 0, terrainCfg);

        // 洞穴截图的相机坐标要在两处用到（设位姿、打印判据），
        // 提到这个作用域外层，避免两处各写一份常数漂移。
        // 位置由 experiments/cave_deep.cpp 离线搜出来。
        int caveCamX = 0, caveCamY = 0, caveCamZ = 0;
        if (caveShotMode) {
            caveCamX = -124; caveCamY = 15; caveCamZ = 164;
        }
        // 矿石截图相机：由 experiments/ore_view.cpp 离线搜出来。
        // 它在加载范围内找「相机在洞里 + 周围够空 + 视线方向矿块最多」的格子。
        // 实测 (128,51,92) 深度 15，朝 -Z 视线内 53 个矿块。
        int oreCamX = 0, oreCamY = 0, oreCamZ = 0;
        if (oreShotMode) {
            oreCamX = 128; oreCamY = 51; oreCamZ = 92;
        }

        if (showcaseMode) {
            // 方块展示：在相机前方摆一排全部方块，每种一格，间隔一格空隙。
            //
            // 为什么要摆成台阶而不是一排平放：只放一格高的方块，侧壁只有
            // 一格高，贴图细节看不出来，而且不同方块之间容易混。
            // 摆成 2 格高 + 阶梯，既能看到侧面也能看到顶面。
            //
            // 位置：相机在 (0, capH+6, 10) 朝 -Z 看，所以方块摆在 z=0 附近、
            // 沿 X 轴排开，每格间隔 2（留一格空隙免得粘成一堵墙）。
            const int n = world::kBlockTypeCount - 1;    // 不含空气
            const int baseY = capH;                       // 摆在地表高度
            const int span = n * 2;
            const int startX = -(span / 2);
            for (int i = 0; i < n; ++i) {
                const uint8_t id = (uint8_t)(i + 1);
                const int x = startX + i * 2;
                // 2 格高，z 方向 2 格深（做成 1x2x2 的小柱子，看得出侧面和顶面）
                for (int dy = 0; dy < 2; ++dy) {
                    for (int dz = 0; dz < 2; ++dz) {
                        gameWorld.setBlockAt(x, baseY + dy, -2 + dz, id);
                    }
                }
            }
            std::printf("[showcase] 摆放 %d 种方块，范围 x=[%d,%d] y=[%d,%d]\n",
                        n, startX, startX + span, baseY, baseY + 1);

            // 相机退后一点，保证整排都在视野内
            const float camZ = (float)span * 0.62f + 10.0f;
            player.setPose(true, 0.0f, true, (float)(baseY + 4), true, camZ);
            player.setLook(true, 0.0f, true, -12.0f, false, 0.0f);
        } else if (captureSide) {
            // 侧面视角：站在加载范围之外往地形看，验证「地下是实心的」。
            // 距离要超出加载半径（R*16 格），否则相机埋在方块里；
            // 高度取地表基线，平视能同时看到地表和山体剖面。
            const float dist = renderCfg.loadRadiusBlocks + 24.0f;
            player.setPose(true, dist, true, (float)(terrainCfg.baseHeight + 10),
                            true, 0.0f);
            // 朝 -X 方向看（即看向原点）：yaw = -90°
            player.setLook(true, -90.0f, true, -8.0f, false, 0.0f);
        } else if (caveShotMode) {
            // 洞穴视角：把相机放进地下空腔内部，近距离看隧道形状。
            //
            // 位置由 experiments/cave_deep.cpp 离线搜出来，不写死魔数：
            // 它在加载范围内找一个 5×3×5 空间够空、且 7×5×7 外圈足够封闭
            // （看不到地表天空）的格子。实测 (-124,15,164) 深 49 格。
            player.setPose(true, (float)caveCamX, true, (float)caveCamY,
                            true, (float)caveCamZ);
            // 平视前方（-Z），略微下俯看清洞底
            player.setLook(true, 0.0f, true, -5.0f, false, 0.0f);
        } else if (oreShotMode) {
            // 矿石视角：同样在洞里，但朝 -Z 正对着一片暴露的矿脉。
            // 位置由 experiments/ore_view.cpp 搜出（它同时要求「周围够空」
            // 和「视线方向矿块最多」，所以既不会糊在石头里也不会拍到空地）。
            player.setPose(true, (float)oreCamX, true, (float)oreCamY,
                            true, (float)oreCamZ);
            // 俯角压到 -25°：洞穴空腔可能通到地表，平视会拍到一片天空。
            // 压低视线让画面主要是地面和近处墙面，矿脉才看得清。
            player.setLook(true, 0.0f, true, -25.0f, false, 0.0f);
        } else if (crackShotMode) {
            // 裂纹截图：站在地表上方两格、垂直向下看，射线稳定命中脚下方块。
            player.setPose(true, 0.0f, true, (float)(capH + 2), true, 0.0f);
            player.setLook(true, 0.0f, true, -89.0f, false, 0.0f);
        } else {
            // 固定到俯视地面的视角：看得见草地方块、天空、地平线。
            // 相机高度必须相对「地形实际高度」定位，不能写死：
            // 地形基线从 0 提到 64 后，旧的固定 y=6 会埋在地底，只能拍到天空。
            player.setPose(true, 0.0f, true, (float)(capH + 6), true, 10.0f);
            player.setLook(true, 0.0f, true, -25.0f, false, 0.0f);
        }
        player.setFlyMode(true);   // 悬空不动，避免重力把相机拉走

        // 等渲染线程建好 GPU 资源、网格上传完成。
        //
        // 不能用「uploadPending()==0」当完成条件：工作线程是分批产出网格的，
        // 一批上传完到下一批产出之间 uploadPending 会瞬时归零，
        // 此时 GPU 上可能只上传了很少一部分 chunk，截图就会拍到大片空白。
        //
        // 也不能等「达到期望数」：expectedMeshedChunks() 是上界（按每层所有
        // 水平列都有方块算），实际地形有高低，R=12 实测 660 而上界是 882，
        // 等上界会一直等到超时。
        //
        // 可靠判据：上传队列已清空 **且** 世界侧没有脏 chunk **且**
        // GPU chunk 数连续若干次不再增长。
        //
        // 必须加「世界侧没有脏 chunk」：跨 chunk 剔除引入邻居标脏后，
        // 一个 chunk 会被反复重建，工作线程在「刚处理完一批」与「又产出新一批」
        // 之间存在短暂的队列空窗期。只看 uploadPending()==0 会在空窗期误判完成，
        // 实测导致 2034 个有网格的 chunk 只上传了 1166 个就截图。
        const int expectUpper = renderCfg.expectedMeshedChunks();
        std::printf("[capture] 期望网格 chunk 数上界 = %d（时间预算 %.1fms/帧，硬上限 %d 块）\n",
                    expectUpper, render::kUploadBudgetMs, render::kUploadMaxChunksPerFrame);

        int stable = 0;
        int lastGpu = -1;
        int waited = 0;
        for (int i = 0; i < 6000; ++i) {
            glfwPollEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            renderer.setView(player.view());   // 同一个类型，无需转换
            pumpStorage();                     // 初始加载后可能还有零星结果
            fillHud();
            waited = i;

            const int gpu = renderer.chunkGpuCount();
            const int dirty = gameWorld.dirtyChunkCount();
            if (renderer.uploadPending() == 0 && dirty == 0 &&
                gpu == lastGpu && gpu > 0) {
                if (++stable >= 30) break;     // 稳定 300ms 视为完成
            } else {
                stable = 0;
            }
            lastGpu = gpu;

            if (i % 50 == 0) {
                std::printf("[capture] %5d ms  gpu=%d  pending=%d  dirty=%d\n",
                            i * 10, gpu, renderer.uploadPending(), dirty);
            }
        }
        std::printf("[capture] 等待结束: %d ms, 最终 gpu=%d（上界 %d）"
                    " 上传 %lld 次 替换 %lld 次 空丢弃 %lld 次\n",
                    waited * 10, renderer.chunkGpuCount(), expectUpper,
                    renderer.uploadedChunks(), renderer.replacedUploads(),
                    renderer.emptyDropped());
        // 再多等几帧让画面稳定
        for (int i = 0; i < 20; ++i) {
            glfwPollEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        // --crack：普通模式按住左键挖到约半程，让裂纹叠加层出现在目标方块上。
        // 捕获模式前面统一开了飞行（悬空不动），这里改回普通模式，
        // 只推进挖掘进度，不推进物理，避免玩家掉下去改变视角。
        float crackProgress = 0.0f;
        if (crackShotMode) {
            player.setFlyMode(false);
            game::ActOutcome mout;
            for (int i = 0; i < 120; ++i) {
                const bool dug = player.updateMining(gameWorld, true, i == 0,
                                                      1.0f / 60.0f, mout);
                crackProgress = player.miningProgress01(gameWorld);
                if (dug || crackProgress >= 0.5f) break;
            }
            fillHud();
            const world::RayHit chit = player.pick(gameWorld);
            std::printf("[crack] 目标方块 (%d,%d,%d) 类型 %d，挖掘进度 %.2f\n",
                        chit.bx, chit.by, chit.bz, (int)chit.block, crackProgress);
            for (int i = 0; i < 6; ++i) {
                glfwPollEvents();
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }

        // --menu：把菜单铺上去再截图，用于核对排版。
        // 必须在「世界已加载完」之后做（上面那个循环结束），
        // 否则菜单底下是空的，看不出暗化效果对不对。
        if (menuTestScreen > 0) {
            render::MenuOverlay mo;
            mo.screen = menuTestScreen;
            mo.cursor = (menuTestScreen == 3) ? 2 : 1;   // 设置停在「鼠标灵敏度」，看得出高亮
            mo.itemCount = game::kSettingCount;
            for (int i = 0; i < game::kSettingCount; ++i) mo.values[i] = settings[i];
            if (menuTestScreen == 2) {
                // 造几条假数据，验「名字 + 大小 + 时间」的排版
                const auto real = game::scanWorlds();
                mo.worldCount = (int)real.size();
                if (mo.worldCount > 8) mo.worldCount = 8;
                if (mo.worldCount == 0) mo.worldCount = 1;
                for (int i = 0; i < mo.worldCount; ++i) {
                    if (i < (int)real.size()) {
                        std::snprintf(mo.worldNames[i], sizeof(mo.worldNames[i]),
                                      "%s", real[i].name.c_str());
                        std::snprintf(mo.worldInfo[i], sizeof(mo.worldInfo[i]),
                                      "%s  %s",
                                      game::formatBytes(real[i].bytes).c_str(),
                                      game::formatUnixTime(real[i].modifiedUnix).c_str());
                    } else {
                        std::snprintf(mo.worldNames[i], sizeof(mo.worldNames[i]),
                                      "MyWorld");
                        std::snprintf(mo.worldInfo[i], sizeof(mo.worldInfo[i]),
                                      "16.0 KB  2026-12-05 16:30");
                    }
                }
                // 也展示一下"输入名字"态，验证输入框排版
                mo.worldMode = 1;
                std::snprintf(mo.worldAction, sizeof(mo.worldAction), "NEW WORLD");
                std::snprintf(mo.textInput, sizeof(mo.textInput), "MyNewWorld");
                mo.textCaret = true;
            }
            renderer.setMenuOverlay(mo);
            for (int i = 0; i < 15; ++i) {
                glfwPollEvents();
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            std::printf("[menu] 截图界面 = %d（1=暂停 2=选存档 3=设置）\n",
                        menuTestScreen);

            // 打印渲染线程发布的命中矩形。
            // 这组数字必须和截图里「高亮块」的实际像素位置一致——
            // 鼠标点击靠它定位，偏了就会点错行。这里只打印，由
            // experiments/menu_hit_probe 扫 PNG 找高亮块再比对。
            {
                const render::MenuHitTest ht = renderer.menuHitTest();
                if (ht.valid) {
                    std::printf("[menu] hitbox x=%.1f y=%.1f w=%.1f h=%.1f rows=%d first=%d\n",
                                ht.rowX, ht.rowY, ht.rowW, ht.rowH,
                                ht.rowCount, ht.firstRowIndex);

                    // 命中测试自验：把「点击每行中心」换算回行号，
                    // 必须等于该行本身。这验证的是 rowAt 与发布的矩形
                    // 自洽（坐标换算的端到端），不依赖窗口或真实鼠标。
                    if (menuTestScreen == 1) {
                        bool allOk = true;
                        for (int i = 0; i < ht.rowCount; ++i) {
                            const double cx = (double)ht.rowX + (double)ht.rowW * 0.5;
                            const double cy = (double)ht.rowTop(i) + (double)ht.rowH * 0.5;
                            const int got = ht.rowAt(cx, cy);
                            if (got != i) {
                                std::printf("[menu] 命中自验失败：第 %d 行中心 -> 行 %d\n",
                                            i, got);
                                allOk = false;
                            }
                        }
                        std::printf("[menu] 命中自验：%d 行中心点全部命中自身 = %s\n",
                                    ht.rowCount, allOk ? "是" : "否");
                    }

                    // 设置界面：验「鼠标点箭头」的几何真的落在 '<' '>' 上。
                    //
                    // 判据不是「adjustAt 返回非 0」——那是拿被测函数验自己。
                    // 真正的判据是：发布的 lessX/moreX 必须等于
                    // 「该行字符串里 '<' '>' 的字符下标 × 字形步进 + 文字起点」。
                    // 这里用 rowAt 反推不出字符位置，所以换一种独立口径：
                    //   把 lessX 换算回字符下标（(lessX - 文字起点)/glyphW），
                    //   再与"该行文本里 '<' 是第几个字符"比对。
                    // 文字起点 = rowX + (pad + 4*scale) - 6*scale，但 pad/scale
                    // 在这里不可见，所以改用相对口径：
                    //   同一行里 moreX - lessX 必须 = ('>' 下标 - '<' 下标) * glyphW
                    // 这个式子消掉了文字起点，只要发布的两个位置来自同一次
                    // 绘制就恒成立；若主线程与渲染线程各算一份，会立刻露馅。
                    if (menuTestScreen == 3) {
                        int arrowsRows = 0, toggles = 0, bad = 0;
                        for (int i = 0; i < ht.rowCount; ++i) {
                            if (ht.style[i] == render::RowStyle::Arrows) {
                                ++arrowsRows;
                                // 可见行下标 -> 设置项下标（渲染层按
                                // firstRowIndex 平移发布，见 drawMenu）
                                const int si = ht.firstRowIndex + i;

                                // 用与渲染线程同一套格式重建该行文本，
                                // 数出 '<' '>' 的字符下标。
                                char line[128];
                                const int kind = (si == 0 || si == 1) ? 0
                                               : (si == 2 || si == 3) ? 1
                                               : (si >= 4 && si <= 6) ? 2 : 3;
                                static const char* kNames[9] = {
                                    "Render Distance", "FPS Cap", "Mouse Sensitivity",
                                    "Volume", "Mute", "Show HUD", "VSync",
                                    "Back to Menu", "Close Menu",
                                };
                                const char* name = (si >= 0 && si < 9) ? kNames[si] : "";
                                if (kind == 0) {
                                    std::snprintf(line, sizeof(line), "%s   < %d >", name,
                                                  (int)(mo.values[si] + 0.5f));
                                } else {
                                    std::snprintf(line, sizeof(line), "%s   < %.2f >", name,
                                                  (double)mo.values[si]);
                                }
                                int lessChar = -1, moreChar = -1;
                                for (int c = 0; line[c]; ++c) {
                                    if (line[c] == '<' && lessChar < 0) lessChar = c;
                                    else if (line[c] == '>') moreChar = c;
                                }
                                if (lessChar < 0 || moreChar < 0) continue;
                                const float expectGap =
                                    (float)(moreChar - lessChar) * ht.glyphW;
                                const float gotGap = ht.moreX[i] - ht.lessX[i];
                                if (std::fabs(gotGap - expectGap) > 0.5f) {
                                    std::printf("[menu] 箭头几何不符：行 %d 期望间距 %.1f 实得 %.1f\n",
                                                i, (double)expectGap, (double)gotGap);
                                    ++bad;
                                }
                            } else if (ht.style[i] == render::RowStyle::Toggle) {
                                ++toggles;
                            }
                        }
                        std::printf("[menu] 设置界面：箭头行 %d、开关行 %d，几何不符 %d 行 = %s\n",
                                    arrowsRows, toggles, bad,
                                    bad == 0 ? "自洽" : "错位");
                    }
                } else {
                    std::printf("[menu] hitbox 未发布（渲染线程还没画过菜单）\n");
                }
            }
        }

        const std::string outPath = std::string(paths::kOutDir) + "/"
                                  + (captureSide ? "output_side.png"
                                     : (oreShotMode ? "output_ore.png"
                                        : (crackShotMode ? "output_crack.png" : "output.png")));
        renderer.requestCapture(outPath.c_str(), 1);
        render::CaptureResult capRes;
        bool got = false;
        for (int i = 0; i < 300 && !got; ++i) {
            glfwPollEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            got = renderer.pollCapture(capRes);
        }

        bool pass = false;
        if (!got || !capRes.ok) {
            std::printf("[verify] 截图失败\\n");
            LOG_ERROR << "截图模式: 截图失败";
        } else {
            std::printf("[verify] 截图: %dx%d frame=%lld\\n",
                        capRes.width, capRes.height, capRes.frame);
            // 读回 PNG 与内存像素逐字节比对，证明编码无损
            pass = verifyPngRoundTrip(outPath.c_str(), capRes.pixels, capRes.width, capRes.height);
            if (pass) {
                if (menuTestScreen > 0) {
                    // --menu 截图：菜单把整幅画面压暗了 45%，草地占比必然低于
                    // 35%，场景判据在这种图上没有意义。只保留 PNG 往返校验
                    // （证明编码无损），画面是否正常由人眼看图判定。
                    std::printf("[menu] 界面 %d 已截图；场景判据在菜单遮罩下不适用，跳过\n",
                                menuTestScreen);
                } else if (captureSide) {
                    // 侧视模式的目的就是验证地下实心：
                    // 截图只作人工观察，判定用直接查方块数据（决定性）。
                    selfCheckSideProfile(capRes.pixels, capRes.width, capRes.height);
                    pass = selfCheckUnderground(gameWorld, terrainCfg,
                                                renderCfg.renderDistance);
                } else if (caveShotMode) {
                    // 洞穴截图：只做 PNG 往返校验（证明编码无损）。
                    // 画面是否「像洞穴」必须人眼看——自动判据只能证明
                    // 「画面里没有大片天空」，证明不了形状对不对。
                    const int h0 = terrain::heightAt(caveCamX, caveCamZ, terrainCfg);
                    std::printf("[cave] 相机在 (%d,%d,%d)，地表高度 %d，深度 %d 格\n",
                                caveCamX, caveCamY, caveCamZ, h0, h0 - 1 - caveCamY);
                    std::printf("[cave] 请打开 %s 目视确认洞穴形状\n", outPath.c_str());
                    pass = true;
                } else if (oreShotMode) {
                    // 矿石截图：两层证据，缺一不可。
                    //  1. 数据层：直接在**已加载的世界**里数相机附近的矿石块。
                    //     这证明「矿石真的进了 World，不是只存在于生成函数里」。
                    //  2. 像素层：统计画面里矿石贴图的颜色占比。
                    //     这证明「矿石真的被画出来了，不是被剔除/被遮挡」。
                    // 只有两层都对，才能说「矿石在游戏里可见」。
                    pass = selfCheckOre(gameWorld, terrainCfg, oreCamX, oreCamY, oreCamZ,
                                        capRes.pixels, capRes.width, capRes.height, outPath.c_str());
                } else if (crackShotMode) {
                    // 裂纹截图：画面中必须出现裂纹像素。
                    // Minecraft 经典 destroy_stage 贴图是灰色裂纹（RGB 61 或 155，
                    // 三通道相等），背景像素 alpha 几乎为 0；方块贴图是彩色
                    // （草/土/石），所以统计「灰色且亮度 40..175」的像素数。
                    long long gray = 0;
                    for (int y = 0; y < capRes.height; ++y) {
                        for (int x = 0; x < capRes.width; ++x) {
                            const unsigned char* p =
                                &capRes.pixels[((size_t)y * capRes.width + x) * 3];
                            const int r = p[0], g = p[1], b = p[2];
                            const int d = std::abs(r - g) + std::abs(g - b) + std::abs(r - b);
                            if (d <= 12 && r >= 40 && r <= 175) ++gray;
                        }
                    }
                    std::printf("[crack] 灰色裂纹像素 %lld / %d（%.4f%%）\n",
                                gray, capRes.width * capRes.height,
                                100.0 * (double)gray /
                                    ((double)capRes.width * capRes.height));
                    pass = (crackProgress > 0.3f && gray > 100);
                    std::printf("[crack] 进度 %.2f、灰色像素 > 100 = %s\n",
                                crackProgress, pass ? "是" : "否");
                } else {
                    pass = selfCheckScene(capRes.pixels, capRes.width, capRes.height);
                }
            }
        }

        ctl.stop();
        gameWorld.shutdown();
        storage.shutdown();
        audio::stop();
        renderer.shutdown();
        glfwDestroyWindow(window);
        glfwTerminate();
        std::printf("[exit] 截图模式 %s\\n", pass ? "PASS" : "FAIL");
        LOG_INFO << "截图模式结束: " << (pass ? "PASS" : "FAIL");
        logger::Logger::instance().close_file();
        return pass ? 0 : 5;
    }

    // ---------------- 退出前落盘 ----------------
    // 还在内存里的 chunk 不会走「卸载」路径，所以它们从来没被存过。
    // 不在这里补存的话，玩家退出前最后挖/放的方块会丢——
    // 下次进来这块按噪声重新生成，改动就没了。
    //
    // 只存 modified 的块。未改动的块重新生成结果完全一致。
    auto saveAllModified = [&]() {
        if (!storageOk) return;
        const std::vector<world::ChunkPos> loaded = gameWorld.loadedPositions();
        uint8_t buf[world::kChunkVolume];
        int n = 0;
        for (const auto& p : loaded) {
            if (!gameWorld.isModified(p)) continue;
            if (!gameWorld.snapshotChunk(p, buf)) continue;
            storage.requestSave(p, buf);
            ++n;
        }
        // 玩家状态也存一份，下次直接从原地、原朝向、原物品栏恢复
        {
            game::PlayerSave sv;
            const auto pp = player.pos();
            sv.x = pp.x; sv.y = pp.y; sv.z = pp.z;
            sv.yaw = player.yaw();
            sv.pitch = player.pitch();
            sv.fly = player.flyMode();
            sv.slot = inventory.selected;
            for (int i = 0; i < game::kSaveHotbarSlots; ++i) sv.hotbar[i] = inventory.slots[i].id;
            for (int i = 0; i < game::kSaveInventorySlots; ++i) {
                sv.invId[i] = inventory.slots[i].id;
                sv.invCount[i] = inventory.slots[i].count;
                sv.invDur[i] = inventory.slots[i].durability;
            }
            sv.renderDistance = renderCfg.renderDistance;
            sv.hp = player.health();
            storage.setMeta("player_state", game::serialize(sv));
            {
                char rb[96];
                std::snprintf(rb, sizeof(rb), "%.3f,%.3f,%.3f",
                              (double)respawnPoint.x, (double)respawnPoint.y,
                              (double)respawnPoint.z);
                storage.setMeta("respawn_point", rb);
            }
        }

        const bool ok = storage.flush(30000);
        LOG_INFO << "退出落盘: 提交 " << n << " 个改动过的 chunk，"
                 << (ok ? "全部完成" : "超时未完成");
    };

    // ---------------- 主循环：只泵消息 + 分发命令 ----------------
    const double startTime = glfwGetTime();
    long long mainLoopCount = 0;
    double lastInputTime = startTime;

    // --record：逐帧落 CSV。表头写一次，收尾 flush + close。
    std::FILE* recordFile = nullptr;
    if (!recordPath.empty()) {
        recordFile = std::fopen(recordPath.c_str(), "wb");
        if (recordFile) {
            std::fprintf(recordFile,
                         "frame,loopMs,pollMs,physMs,chunkMs,"
                         "mouseEvents,mousePixels,mouseMaxDx,mouseCbMs,"
                         "x,y,z,yaw,pitch,drawnChunks,gpuChunks\n");
            std::printf("[record] 逐帧记录到 %s\n", recordPath.c_str());
        } else {
            LOG_WARN << "无法写入 " << recordPath << "，记录功能关闭";
        }
    }

    // 脚步节拍：累计走过的水平距离，每满 1.9 格触发一次。
    // 放在循环外，跨帧累积才有效（放里面会被清零，永远走不到一步）。
    float stepPhase = 0.0f;
    bool  stepAlt   = false;
    // 挖/放的音高交替：同一样本连播会像复读机，一高一低就有节奏感了。
    bool  digPitchAlt   = false;
    bool  placePitchAlt = false;
    bool  pickupPitchAlt = false;

    // 回收渲染线程产生的截图结果。
    // 抽成 lambda 是因为菜单/背包打开时会提前 continue，若不在这里也调一次，
    // 菜单里发出的 capture 永远等不到回包（实测超时 2s）。
    auto pumpCaptures = [&]() {
        render::CaptureResult capRes;
        while (renderer.pollCapture(capRes)) {
            char res[512];
            std::snprintf(res, sizeof(res),
                          "{\"ok\":%s,\"id\":%lld,\"path\":\"%s\",\"w\":%d,\"h\":%d,\"frame\":%lld}",
                          capRes.ok ? "true" : "false", capRes.id,
                          capRes.path.c_str(), capRes.width, capRes.height, capRes.frame);
            ctl.complete(capRes.id, res);
        }
    };

    while (!glfwWindowShouldClose(window)) {
        // 主循环分段计时（--prof）：FPS 是每秒平均，看不出个别长帧，
        // 而「转视角时 FRAME 跳一大截」正是主线程偶发卡住的特征。
        //
        // 分段口径（单位 ms，相对本轮起点）：
        //   markPoll    glfwPollEvents 返回时刻
        //   markPhysics player.update + 音效
        //   markChunk   loader.update + pumpStorage
        //   markHud     fillHud
        // 卡顿时把这五个数字一起打出来，就能直接看出是哪一段吃掉了时间。
        const auto tLoopStart = std::chrono::steady_clock::now();
        frameAtLoopStart_ = renderer.frame();
        auto msSince = [&tLoopStart]() {
            return std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - tLoopStart).count();
        };
        double markPoll = 0.0, markPhysics = 0.0, markChunk = 0.0, markHud = 0.0;

        glfwPollEvents();
        markPoll = msSince();
        ++mainLoopCount;

        // ---------------- 鼠标调值端到端自验（--menumouse） ----------------
        //
        // 为什么要在真实主循环里验：menu_hittest 的自检只证明了"给定坐标
        // 能算出方向"，但那条链路是否真的接到了「打开设置 -> 点箭头 ->
        // 值改变」上，只有跑真实主循环才知道。截图看不出值变没变。
        //
        // 脚本（每步只跑一次，靠 mainLoopCount 定位）：
        //   f=10  打开设置界面
        //   f=16  读值 v0，点第 0 行 '<'（渲染线程发布的 lessX）
        //   f=22  读值 v1 —— 必须比 v0 小一个步进
        //   f=28  点第 0 行 '>'，恢复到 v0
        //   f=34  读值 v2 —— 必须回到 v0
        //   f=40  点第 1 行（FPS Cap）的 '>'，验证不是只有第一行能用
        //   f=46  读值 v3 —— 第 1 行必须变了，且第 0 行没被带歪
        //   f=52  退出
        if (menuMouseTest) {
            static int checked = 0;
            static float v0 = 0.0f, v1 = 0.0f, v2 = 0.0f;
            static float w0 = 0.0f, w1 = 0.0f;
            const long long f = mainLoopCount;
            const render::MenuHitTest htc = renderer.menuHitTest();

            auto clickAt = [&](float gx, int row) {
                const double cy = (double)htc.rowTop(row) + (double)htc.rowH * 0.5;
                // 点字形的中心，不点边缘：边缘恰好是开/闭区间的分界，
                // 用中心才能证明"落在箭头里"这件事本身，而不是在测边界。
                const double cx = (double)gx + (double)htc.glyphW * 0.5;
                inputCtl.injectMenuClickAt(cx, cy);
                std::printf("[menumouse] 注入点击 row=%d x=%.1f y=%.1f\n", row, cx, cy);
            };

            if (f == 10) {
                menu.open(game::MenuScreen::Settings);
                std::printf("[menumouse] 打开设置界面\n");
            } else if (f == 16) {
                if (!htc.valid || htc.rowCount < 2) {
                    std::printf("[menumouse] 失败：hitbox 未发布或行数不足（%d）\n", htc.rowCount);
                    menuMousePass = false;
                    glfwSetWindowShouldClose(window, GLFW_TRUE);
                } else {
                    checked = 1;
                    v0 = menu.value(0);
                    w0 = menu.value(1);
                    std::printf("[menumouse] 初始 行0=%.1f 行1=%.1f style0=%d\n",
                                (double)v0, (double)w0, (int)htc.style[0]);
                    clickAt(htc.lessX[0], 0);
                }
            } else if (f == 22 && checked == 1) {
                checked = 2;
                v1 = menu.value(0);
                std::printf("[menumouse] 点 '<' 后 行0=%.1f（期望 %.1f）\n",
                            (double)v1, (double)(v0 - 1.0f));
                clickAt(htc.moreX[0], 0);
            } else if (f == 28 && checked == 2) {
                checked = 3;
                v2 = menu.value(0);
                std::printf("[menumouse] 点 '>' 后 行0=%.1f（期望 %.1f）\n",
                            (double)v2, (double)v0);
                clickAt(htc.moreX[1], 1);
            } else if (f == 34 && checked == 3) {
                checked = 4;
                w1 = menu.value(1);
                const bool decOk = (v1 == v0 - 1.0f);
                const bool incOk = (v2 == v0);
                const bool row1Ok = (w1 == w0 + 30.0f);
                const bool row0Stable = (menu.value(0) == v2);
                menuMousePass = decOk && incOk && row1Ok && row0Stable;
                std::printf("[menumouse] 结果：\n");
                std::printf("[menumouse]   点 '<' 减小一格 : %.0f -> %.0f  %s\n",
                            (double)v0, (double)v1, decOk ? "PASS" : "FAIL");
                std::printf("[menumouse]   点 '>' 恢复原值 : %.0f -> %.0f  %s\n",
                            (double)v1, (double)v2, incOk ? "PASS" : "FAIL");
                std::printf("[menumouse]   行1 独立生效   : %.0f -> %.0f  %s\n",
                            (double)w0, (double)w1, row1Ok ? "PASS" : "FAIL");
                std::printf("[menumouse]   行0 未被带歪   : %.0f  %s\n",
                            (double)menu.value(0), row0Stable ? "PASS" : "FAIL");
                std::printf("[menumouse] === %s ===\n",
                            menuMousePass ? "PASS" : "FAIL");
                glfwSetWindowShouldClose(window, GLFW_TRUE);
            }
        }

        // 自退出
        const double now = glfwGetTime();
        if (autoExitSeconds > 0.0 && (now - startTime) >= autoExitSeconds) {
            std::printf("[autoexit] 已运行 %.2f 秒，主动退出\n", now - startTime);
            glfwSetWindowShouldClose(window, GLFW_TRUE);
        }
        if (autoExitFrames > 0 && renderer.frame() >= autoExitFrames) {
            std::printf("[autoexit] 已渲染 %lld 帧，主动退出\n", renderer.frame());
            glfwSetWindowShouldClose(window, GLFW_TRUE);
        }

        // 音频设备自检：报告设备真正拉走了多少帧、环境音播到哪儿。
        // 「设置成功」不等于「真的出声」——设备可能接受启动但不给回调，
        // 也可能回调在跑而混音输出是静音。这两个数字合起来才排除了这两种情况。
        if (audioSelfTest && (now - startTime) >= 3.0 && !audioSelfTestDone) {
            audioSelfTestDone = true;
            const uint64_t fr = audio::framesRendered();
            const float prog = audio::mixer().ambientProgress();
            std::printf("[audiotest] 3.0 秒内设备拉走 %llu 帧"
                        "（期望约 %.0f = 3 秒 × %d Hz）\n",
                        (unsigned long long)fr,
                        3.0 * audio::deviceSampleRate(), audio::deviceSampleRate());
            std::printf("[audiotest] 环境音进度 %.4f（0 表示没在播）\n", prog);
            std::printf("[audiotest] 环境音开关 %s，音量 %.2f\n",
                        audio::ambientEnabled() ? "开" : "关", audio::ambientGain());
            const bool framesOk = fr > (uint64_t)(2.0 * audio::deviceSampleRate());
            const bool progOk = prog > 0.0f;
            std::printf("[audiotest] 判定: 设备回调%s，环境音%s\n",
                        framesOk ? "在跑" : "没跑", progOk ? "在播" : "没播");
            audioSelfTestPass = framesOk && progOk;
            std::fflush(stdout);
        }

        // 处理控制通道命令
        //
        // 必须放在菜单处理**之前**：菜单打开时下面会 continue 跳过游戏逻辑，
        // 若把分发放在那之后，菜单一开控制通道就整体失联
        // （实测：ESC 之后所有 gctl 命令返回 timeout）。
        // 控制通道是调试/验收接口，任何时候都得能用。
        if (controlEnabled) {
            handler.setMainLoopCount(mainLoopCount);
            gctl::FrameBatch batch = ctl.beginFrame();
            for (const auto& cmd : batch.commands) {
                std::string result = handler.handle(cmd);
                // 空串表示延迟回包（如 capture 要等渲染线程）
                if (!result.empty()) ctl.complete(cmd.id, result);
            }

            // 命令可能请求退出或 tap 自动抬起
            if (handler.takeQuitRequested()) {
                glfwSetWindowShouldClose(window, GLFW_TRUE);
            }
            if (handler.takeTapReleasePending()) {
                inputCtl.clearVirtualKeys();
            }
        }

        // ---------------- 背包开关（E） ----------------
        // 菜单打开时不响应；背包打开时锁鼠标（走菜单那套光标逻辑），
        // 关闭时把手上的物品退回物品栏或掉在脚边。
        if (inputCtl.takeInventoryToggle()) {
            if (!menu.isOpen()) {
                if (invOpen) {
                    closeInventory();
                } else {
                    invOpen = true;
                    inputCtl.setMenuOpen(true);
                    if (inputCtl.captured()) inputCtl.setCapture(false);
                }
            }
        }

        // ---------------- 菜单输入 ----------------
        // 菜单按键与游戏输入分开取：菜单开着时只处理菜单，
        // 游戏输入（移动/跳跃/挖放）本轮整段跳过，角色不会边看菜单边走。
        {
            auto mi = inputCtl.takeMenuInput();

            // ESC：开/关暂停菜单。在设置界面按 ESC 是回上一级（暂停菜单），
            // 不是直接关菜单——否则改完设置想退出会连菜单一起关掉。
            // 用循环消费次数：一次注入 N 次要真的处理 N 次（测试用）。
            while (mi.toggle-- > 0) {
                if (invOpen) {
                    closeInventory();
                    continue;
                }
                if (!menu.isOpen()) {
                    menu.open(game::MenuScreen::Pause);
                } else if (menu.screen() == game::MenuScreen::Settings) {
                    menu.open(game::MenuScreen::Pause);
                } else {
                    menu.close();
                }
                syncMenuCapture();
            }

            if (menu.isOpen()) {
                // ---------------- 鼠标：悬停高亮 + 点击选中 ----------------
                // 命中矩形由渲染线程在 drawMenu 里发布（见 render::MenuHitTest），
                // 主线程不另算一份布局——两份几何必然漂移，点了会偏。
                //
                // 处理顺序：先鼠标后键盘。这样同一帧里鼠标点中某行之后，
                // 键盘的上下移动是在「已经选中」的基础上再挪，符合直觉；
                // 反过来会让鼠标选中被上一帧的键盘状态覆盖。
                {
                    const render::MenuHitTest ht = renderer.menuHitTest();
                    if (ht.valid && ht.rowCount > 0) {
                        double mx = 0.0, my = 0.0;
                        inputCtl.cursorPos(mx, my);

                        // 光标落在第几行（换算逻辑在 MenuHitTest::rowAt，
                        // 主循环与自检共用同一份，不各写一遍）
                        const int hoverRow = ht.rowAt(mx, my);

                        // 悬停即移动光标。用 menu.moveTo 而不是循环 moveDown：
                        // 循环会把中间经过的行都「过一遍」，若将来 moveDown
                        // 带上音效/副作用就会连响好几声。
                        if (hoverRow >= 0) {
                            menu.moveTo(ht.firstRowIndex + hoverRow);
                        }

                        // 点击：落在哪一行就激活哪一行
                        const int clicks = inputCtl.takeMenuClicks();
                        if (menuMouseTest && clicks > 0) {
                            std::printf("[menumouse]   分发: mx=%.1f my=%.1f hoverRow=%d "
                                        "lessX0=%.1f moreX0=%.1f glyphW=%.1f\n",
                                        mx, my, hoverRow,
                                        (double)ht.lessX[0], (double)ht.moreX[0],
                                        (double)ht.glyphW);
                        }
                        if (clicks > 0 && hoverRow >= 0) {
                            // 先确保光标在点击的那一行（避免悬停与点击
                            // 不同帧时点到旧位置）
                            menu.moveTo(ht.firstRowIndex + hoverRow);

                            // 设置界面的数字/开关行：点在 '<' '>' 或开关上
                            // 是「改值」，点在该行其它地方才是「选中该行」。
                            // 否则鼠标改不了值，还是得回到方向键——那正是
                            // 这次要解决的问题。
                            int clickAct = -1;
                            bool handledAdjust = false;
                            if (menu.screen() == game::MenuScreen::Settings) {
                                const int adj = ht.adjustAt(hoverRow, mx);
                                if (adj != 0) {
                                    // 一次点击改一格。方向由点在 '<' 还是 '>'
                                    // 决定，与左右键同一套 menu.adjust。
                                    if (menu.adjust(adj)) menu.pushCurrentAsChange();
                                    handledAdjust = true;
                                } else if (ht.toggledAt(hoverRow, mx)) {
                                    if (menu.adjust(+1)) menu.pushCurrentAsChange();
                                    handledAdjust = true;
                                }
                            }

                            if (!handledAdjust) {
                                clickAct = (menu.screen() == game::MenuScreen::Pause)
                                         ? menu.activatePause()
                                         : menu.activate();
                            }
                            const int act = clickAct;
                            if (menu.screen() == game::MenuScreen::Settings && act >= 0) {
                                if (act == 0)      menu.open(game::MenuScreen::Pause);
                                else if (act == 1) menu.close();
                            } else if (menu.screen() == game::MenuScreen::Pause && act >= 0) {
                                if (act == 1)      menu.open(game::MenuScreen::Settings);
                                else if (act == 2) {
                                    LOG_INFO << "菜单：保存并退出";
                                    glfwSetWindowShouldClose(window, GLFW_TRUE);
                                } else if (act == 0) {
                                    menu.close();
                                }
                            }
                            syncMenuCapture();
                        } else {
                            // 点在面板外：把点击丢掉，不要漏到游戏输入里
                            inputCtl.takeMenuClicks();
                        }
                    } else {
                        // 渲染线程还没发布矩形（菜单刚开、还没画过一帧）：
                        // 点击先攒着不清，下一帧就能用上。
                    }
                }

                for (int i = 0; i < mi.up; ++i)   menu.moveUp();
                for (int i = 0; i < mi.down; ++i) menu.moveDown();

                if (menu.screen() == game::MenuScreen::Settings) {
                    // 左右改值，回车执行动作项
                    const int dir = (mi.right > 0) ? +1 : ((mi.left > 0) ? -1 : 0);
                    const int times = (mi.right > 0) ? mi.right : mi.left;
                    for (int i = 0; i < times; ++i) {
                        if (menu.adjust(dir)) menu.pushCurrentAsChange();
                    }
                    for (int i = 0; i < mi.confirm; ++i) {
                        const int act = menu.activate();
                        if (act == 0) {
                            // 回到主菜单（暂停菜单）
                            menu.open(game::MenuScreen::Pause);
                        } else if (act == 1) {
                            menu.close();
                        }
                        syncMenuCapture();
                    }
                } else if (menu.screen() == game::MenuScreen::Pause) {
                    for (int i = 0; i < mi.confirm; ++i) {
                        const int act = menu.activatePause();
                        if (act == 1) {
                            menu.open(game::MenuScreen::Settings);
                        } else if (act == 2) {
                            LOG_INFO << "菜单：保存并退出";
                            glfwSetWindowShouldClose(window, GLFW_TRUE);
                        } else if (act == 0) {
                            menu.close();
                        }
                        syncMenuCapture();
                    }
                }
            }

            // 应用设置改动。菜单只记「改了什么」，真正生效在这里，
            // 这样 menu.h 不必认识 Renderer / WorldLoader / audio。
            game::SettingChange ch;
            while (menu.takeChange(ch)) {
                const int i = ch.index;
                const float v = ch.value;
                if (i == 0) {
                    // 渲染距离：必须走 setRenderDistance 才会重算雾距与远平面
                    renderCfg.setRenderDistance((int)(v + 0.5f));
                    renderer.setRenderConfig(renderCfg);
                    loader.setConfig(renderCfg);
                    LOG_INFO << "设置：渲染距离 -> " << renderCfg.renderDistance;
                } else if (i == 1) {
                    fpsCap = (double)v;
                    renderer.setFpsCap(fpsCap);
                    LOG_INFO << "设置：帧率上限 -> " << (int)fpsCap;
                } else if (i == 2) {
                    player.setLookSensitivity(v);
                    LOG_INFO << "设置：鼠标灵敏度 -> " << player.lookSensitivity();
                } else if (i == 3) {
                    audioGain = v;
                    LOG_INFO << "设置：总音量 -> " << v;
                } else if (i == 4) {
                    audioMuted = (v >= 0.5f);
                    audio::setMuted(audioMuted);
                    LOG_INFO << "设置：" << (audioMuted ? "已静音" : "取消静音");
                } else if (i == 5) {
                    renderer.setHudEnabled(v >= 0.5f);
                    LOG_INFO << "设置：HUD -> " << ((v >= 0.5f) ? "显示" : "隐藏");
                } else if (i == 6) {
                    vsyncInterval = (v >= 0.5f) ? 1 : 0;
                    renderer.setSwapInterval(vsyncInterval);
                    LOG_INFO << "设置：垂直同步 -> " << (vsyncInterval ? "开" : "关");
                }
                // 动作项（7/8）在 activate() 里处理，不会走到这里
            }

            publishMenu();
        }

        // ---------------- 背包界面（E 打开） ----------------
        // 与菜单同样：光标可见、点击只作用于格子；游戏输入整段跳过。
        if (invOpen) {
            const render::InventoryHitTest ht = renderer.inventoryHitTest();
            if (ht.valid) {
                double mx = 0.0, my = 0.0;
                inputCtl.cursorPos(mx, my);
                const int slot = ht.slotAt(mx, my);
                const int lclicks = inputCtl.takeMenuClicks();
                const int rclicks = inputCtl.takeMenuRightClicks();
                for (int i = 0; i < lclicks; ++i) {
                    if (slot >= 0) game::clickInventorySlot(invHeld, inventory.slots[slot], false);
                }
                for (int i = 0; i < rclicks; ++i) {
                    if (slot >= 0) game::clickInventorySlot(invHeld, inventory.slots[slot], true);
                }
            } else {
                // 渲染线程还没发布命中矩形（背包刚开）：点击先丢掉
                inputCtl.takeMenuClicks();
                inputCtl.takeMenuRightClicks();
            }
        }
        publishInventory();

        // 菜单打开时整段跳过游戏输入：不推进物理、不挖、不放、不捕获鼠标。
        // 注意仍要 pump 一次把累计的鼠标增量清掉，否则关菜单瞬间视角会弹。
        if (menu.blocksGameplay() || invOpen) {
            inputCtl.consumeMouse();
            inputCtl.takeDigClicks();
            inputCtl.takePlaceClicks();
            inputCtl.takeJumpRequest();
            inputCtl.takeFlyToggle();
            inputCtl.takeSpeedDelta();
            inputCtl.takeSpeedReset();
            inputCtl.takeHotbarInput();
            inputCtl.takeMenuRightClicks();
            inputCtl.takeRespawnRequest();

            fillHud();
            pumpCaptures();
            markPhysics = msSince();
            markChunk = markPhysics;
            markHud = markChunk;
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
            continue;
        }

        // ---------------- 死亡态：不接受移动/挖放，按 R 重生 ----------------
        if (player.dead()) {
            const bool wantRespawn = inputCtl.takeRespawnRequest();
            inputCtl.consumeMouse();
            inputCtl.takeDigClicks();
            inputCtl.takePlaceClicks();
            inputCtl.takeJumpRequest();
            inputCtl.takeFlyToggle();
            inputCtl.takeSpeedDelta();
            inputCtl.takeSpeedReset();
            inputCtl.takeHotbarInput();
            inputCtl.takeMenuRightClicks();
            if (wantRespawn) {
                player.spawn(respawnPoint.x, respawnPoint.y, respawnPoint.z);
                player.resetHealth();
                player.setFlyMode(false);
                LOG_INFO << "重生: (" << respawnPoint.x << ", " << respawnPoint.y
                         << ", " << respawnPoint.z << ") 生命值 " << player.health();
            }
            renderer.setView(player.view());
            fillHud();
            pumpCaptures();
            markPhysics = msSince();
            markChunk = markPhysics;
            markHud = markChunk;
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
            continue;
        }

        // ---------------- 键鼠输入 -> 玩家 ----------------
        {
            const double dt = now - lastInputTime;
            lastInputTime = now;
            // dt 夹紧：窗口被拖拽或系统卡顿后不应产生一次巨大的位移
            const float fdt = (float)((dt > 0.0 && dt < 0.1) ? dt : 0.0);

            inputCtl.pump();
            const input::State st = inputCtl.state();
            inputCtl.takeRespawnRequest();   // 存活时按 R 不积压，丢弃

            // F 键切换飞行模式（按下沿触发）
            if (inputCtl.takeFlyToggle()) {
                player.toggleFly();
                LOG_INFO << "飞行模式: " << (player.flyMode() ? "开" : "关")
                         << "（当前速度倍率 " << player.speedScale() << "）";
            }

            // - / = / 0 调速度（都是按下沿，按住不放只生效一次）
            {
                const int d = inputCtl.takeSpeedDelta();
                if (d < 0) {
                    player.speedScaleDown();
                    LOG_INFO << "速度 ×0.5 -> 倍率 " << player.speedScale()
                             << "（" << player.effectiveSpeed() << " 格/秒）";
                } else if (d > 0) {
                    player.speedScaleUp();
                    LOG_INFO << "速度 ×2 -> 倍率 " << player.speedScale()
                             << "（" << player.effectiveSpeed() << " 格/秒）";
                }
                if (inputCtl.takeSpeedReset()) {
                    player.speedScaleReset();
                    LOG_INFO << "速度已恢复默认（" << player.effectiveSpeed() << " 格/秒）";
                }
            }

            // 组装玩家输入：物理与视角全部在 Player 里推进
            game::PlayerInput pin;
            pin.forward = (st.forward ? 1.0f : 0.0f) - (st.back  ? 1.0f : 0.0f);
            pin.right   = (st.right   ? 1.0f : 0.0f) - (st.left  ? 1.0f : 0.0f);
            pin.up      = (st.up      ? 1.0f : 0.0f) - (st.down  ? 1.0f : 0.0f);
            pin.lookDx  = st.mouseDx;
            pin.lookDy  = st.mouseDy;
            pin.jump    = inputCtl.takeJumpRequest();
            pin.fast    = st.fast;

            // --autoturn：相机自动匀速转视角，用来复现「只转视角就卡」。
            // 不能靠手动甩鼠标测：那样每次速度、节奏都不同，没法 A/B 对照。
            // 像素/秒 -> 本帧像素：lookDx 单位是鼠标像素，
            // 算 1200 像素/秒 × dt，正好是「正常甩鼠标」的量级。
            if (autoTurnDegPerSec != 0.0f) {
                // 度 -> 像素：灵敏度 0.12 度/像素，所以 1 度 = 1/0.12 像素
                pin.lookDx += (float)((autoTurnDegPerSec / game::kLookSensitivity) * fdt);
            }

            // --autowalk：一直按住前进，用来复现「边走边转」。
            // 光转不走的测试证明不了问题——跨 chunk 的重建只有走位才触发。
            if (autoWalk) pin.forward = 1.0f;

            // 音效触发点必须在 update 之前记下「上一帧是否在地面」，
            // 因为落地判定发生在 update 内部，事后拿到的已经是新状态。
            const bool wasOnGround = player.onGround();
            const float prevVy = player.vy();
            const glm::vec3 prevPos = player.pos();

            // 起跳音效：跳跃请求被接受（在地面且按了跳）时响
            if (pin.jump && wasOnGround && !player.flyMode()) {
                sfx(audio::Sfx::Jump, 0.55f);
            }

            // 每帧都推进：即使无输入也要走重力与落地判定
            player.update(pin, fdt, gameWorld);
            inputCtl.consumeMouse();
            markPhysics = msSince();

            // 坠落伤害（Player 在 update 里扣血，这里取出来写日志/放音效）
            if (const float fallDmg = player.takeFallDamage(); fallDmg > 0.0f) {
                LOG_INFO << "坠落伤害 " << fallDmg << "，生命值 " << player.health();
                sfx(audio::Sfx::Land, 0.8f, 0.9f);
            }
            if (player.dead()) {
                LOG_INFO << "玩家死亡（生命值 0）";
                inputCtl.setCapture(false);
            }

            // 落地音效：上一帧在空中、这一帧在地面，且下落速度够大。
            // 阈值 3.0 格/秒：从半格高的台阶走下来不该响，
            // 否则连续下坡会像打字机一样咔咔响。
            if (!wasOnGround && player.onGround() && prevVy < -3.0f) {
                // 下落越快越响，但夹在 0.3~0.9 之间，避免高处摔落震耳朵
                const float strength = (std::min)(0.9f, 0.30f + (-prevVy) * 0.012f);
                sfx(audio::Sfx::Land, strength, 0.92f + (-prevVy) * 0.004f);
            }

            // 脚步：在地面且有水平位移时按固定间隔触发。
            // 不用「每帧都响」——240fps 下会变成嗡嗡的噪声。
            if (player.onGround() && !player.flyMode()) {
                const float dx = player.pos().x - prevPos.x;
                const float dz = player.pos().z - prevPos.z;
                const float moved = std::sqrt(dx * dx + dz * dz);
                if (moved > 1e-4f) {
                    stepPhase += moved;
                    // 每走 1.9 格一步（约等于人走两步的节奏）
                    if (stepPhase >= 1.9f) {
                        stepPhase = 0.0f;
                        // 每步微调音高，否则同一个样本反复播会像机器
                        stepAlt = !stepAlt;
                        sfx(audio::Sfx::Step,
                            st.fast ? 0.5f : 0.32f,
                            stepAlt ? 1.04f : 0.96f);
                    }
                }
            } else {
                stepPhase = 0.0f;   // 离地就重置，避免落地瞬间补响一步
            }

            // 区块流式加载：玩家跨 chunk 时才真正计算 diff。
            //
            // 卸载回调里要「先取快照写存档，再让 World 删掉」——
            // WorldLoader 保证了这个顺序（它先调 onUnload 再 removeChunk）。
            // 只写被玩家改过的块：没动过的块重新生成结果完全一致，
            // 存了纯属浪费空间（R=16 全存要 103 MB）。
            //
            // 加载时通知渲染线程清除「已卸载」标记，
            // 否则重新加载的 chunk 其唯一一次上传会被丢弃，地面会消失。
            const auto onChunkUnload = [&](const world::ChunkPos& p) {
                if (storageOk && gameWorld.isModified(p)) {
                    uint8_t buf[world::kChunkVolume];
                    if (gameWorld.snapshotChunk(p, buf)) {
                        storage.requestSave(p, buf);
                    }
                }
                renderer.requestUnload(p);
            };
            const auto onChunkLoad = [&renderer](const world::ChunkPos& p) {
                renderer.requestLoad(p);
            };
            const auto onChunkRequest = [&storage](const world::ChunkPos& p) {
                storage.requestLoad(p);
            };

            loader.update(game::WorldLoader::chunkAt(player.pos().x, player.pos().y,
                                                     player.pos().z),
                          gameWorld, terrainCfg,
                          onChunkUnload, onChunkLoad,
                          storageOk ? onChunkRequest
                                    : std::function<void(const world::ChunkPos&)>{});

            // 把存储线程算好的数据装进 World（必须在 loader.update 之后：
            // update 里刚发出去的新请求，结果至少要下一轮才会到）
            pumpStorage();
            markChunk = msSince();
            // loader 内部分段：卸载 / 扫描表重建+排序 / 消费预算 / 统计
            {
                const auto& ls = loader.stats();
                lastLoaderMs_[0] = ls.msUnload;
                lastLoaderMs_[1] = ls.msScan;
                lastLoaderMs_[2] = ls.msBudget;
                lastLoaderMs_[3] = ls.msStats;
            }

            // 把玩家视角同步给渲染器（renderer 只读，不做物理）。
            // ViewParams 定义在 viewparams.h，两边共用同一份契约，无需字段转换。
            renderer.setView(player.view());

            // HUD 显示开关（G 键）
            if (inputCtl.takeHudToggle()) {
                const bool on = renderer.toggleHud();
                LOG_INFO << "HUD " << (on ? "显示" : "隐藏");
            }

            // 静音开关（M 键）
            if (inputCtl.takeMuteToggle()) {
                const bool m = audio::toggleMuted();
                LOG_INFO << "音频 " << (m ? "已静音" : "已取消静音");
            }

            // 环境音乐开关（N 键）
            if (inputCtl.takeAmbientToggle()) {
                const bool a = audio::toggleAmbient();
                LOG_INFO << "环境音乐 " << (a ? "开" : "关");
            }

            // 填充 HUD 数据（与 capture 路径共用同一个 lambda，避免两处漂移）
            fillHud();
            markHud = msSince();

            // 鼠标左键按住 -> 挖掘进度（飞行模式瞬间挖；普通模式按方块硬度累积）
            if (!player.dead()) {
            {
                const int clicks = inputCtl.takeDigClicks();
                const bool held = inputCtl.digHeld() || clicks > 0;
                const bool press = clicks > 0;
                game::ActOutcome out;
                if (player.updateMining(gameWorld, held, press, fdt, out, inventory.current())) {
                    // 挖掉后 1:1 掉落原方块（进掉落物实体，走近自动拾取）
                    if (out.oldBlock != world::kBlockAir) {
                        drops.spawn(out.bx, out.by, out.bz, out.oldBlock, 1);
                    }
                    // 工具耐久：每挖掉一个方块扣 1（飞行模式不扣）；归零损坏消失。
                    if (!player.flyMode() && game::isTool(inventory.current())) {
                        const uint8_t toolId = inventory.current();
                        if (inventory.damageSelectedTool()) {
                            LOG_INFO << "工具损坏: " << game::itemName(toolId);
                        }
                    }
                    sfx(audio::Sfx::Dig, 0.62f,
                        digPitchAlt ? 1.05f : 0.95f);
                    digPitchAlt = !digPitchAlt;
                }
            }
            for (int n = inputCtl.takePlaceClicks(); n > 0; --n) {
                // 放的是物品栏当前选中的方块；空槽直接跳过（不放东西）
                if (inventory.currentEmpty()) {
                    LOG_DEBUG << "物品栏第 " << (inventory.selected + 1) << " 格为空，不放置";
                    continue;
                }
                if (game::isTool(inventory.current())) {
                    LOG_DEBUG << "工具不能作为方块放置";
                    continue;
                }
                const std::string r = handler.doPlace(inventory.current());
                if (r.find("\"ok\":false") != std::string::npos) {
                    LOG_DEBUG << "放置失败: " << r;
                } else {
                    inventory.consumeSelected(1);
                    sfx(audio::Sfx::Place, 0.55f,
                        placePitchAlt ? 1.04f : 0.97f);
                    placePitchAlt = !placePitchAlt;
                }
            }

            // 物品栏选择：数字键（绝对定位）优先于滚轮（相对滚动）
            if (const input::Controller::HotbarInput hb = inputCtl.takeHotbarInput(); hb.any()) {
                if (hb.select >= 0) {
                    inventory.select(hb.select);
                } else {
                    inventory.scroll(hb.scroll);
                }
                LOG_DEBUG << "物品栏选中第 " << (inventory.selected + 1)
                          << " 格，方块 ID " << (int)inventory.current();
            }

            // 掉落物：物理 + 自动拾取 + 过期清理，然后发布渲染快照
            {
                const int picked = drops.update(gameWorld, player.pos(), fdt, inventory);
                if (picked > 0) {
                    // 拾取音效：一高一低交替，避免连续拾取像复读机
                    sfx(audio::Sfx::Pickup, 0.55f,
                        pickupPitchAlt ? 1.06f : 0.96f);
                    pickupPitchAlt = !pickupPitchAlt;
                }
                std::vector<render::DropView> dv;
                dv.reserve(drops.drops.size());
                for (const game::Drop& d : drops.drops) {
                    render::DropView v;
                    v.x = d.pos.x; v.y = d.pos.y; v.z = d.pos.z;
                    v.id = d.id; v.age = d.age;
                    v.scale = (d.pickupT >= 0.0f) ? (1.0f - d.pickupT) : 1.0f;
                    dv.push_back(v);
                }
                renderer.setDrops(dv);
            }
            } // !player.dead()

            if (inputCtl.quitRequested()) {
                glfwSetWindowShouldClose(window, GLFW_TRUE);
                inputCtl.clearQuit();
            }
        }

        // 回收渲染线程产生的截图结果
        pumpCaptures();

        // 处理控制通道命令
        // （已上移到菜单处理之前，见那里的说明）

        // ---- 逐帧记录（--record）：给你自己跑的时候用 ----
        //
        // 为什么要这个：我这边测不出你说的「慢转不卡、快转卡」。
        // 我用 --autoturn 是直接把数字加进 pin.lookDx，绕过了 GLFW 的
        // 鼠标回调链；而你甩鼠标时走的是另一条完全不同的路径
        // （每次光标移动一次 onCursor 回调，高轮询率鼠标一秒上千次）。
        //
        // 所以这里把两条路径的量都记下来，跑完把 CSV 发我，我按数据定因：
        //   mouseEvents  本帧收到多少次 onCursor 回调
        //   mousePixels  本帧原始像素位移总和（未经灵敏度换算）
        //   mouseMaxDx   本帧单次回调的最大 dx（看有没有被当成异常丢掉）
        if (recordFile) {
            const input::Controller::MouseStats ms = inputCtl.takeMouseStats();
            const double loopMs = msSince();
            const auto pp2 = player.pos();
            std::fprintf(recordFile,
                         "%lld,%.3f,%.3f,%.3f,%.3f,%lld,%.1f,%.1f,%.4f,"
                         "%.4f,%.4f,%.4f,%.4f,%.4f,%d,%d\n",
                         renderer.frame(),        // 渲染帧号
                         loopMs,                  // 本轮总耗时 ms
                         markPoll,                // glfwPollEvents 耗时
                         markPhysics - markPoll,  // 物理
                         markChunk - markPhysics, // chunk
                         ms.events, ms.pixels, ms.maxDx, ms.cbMs,
                         pp2.x, pp2.y, pp2.z,
                         player.yaw(), player.pitch(),
                         renderer.drawnChunks(), renderer.chunkGpuCount());
        }

        // 主线程不再渲染，让出 CPU；渲染线程在独立核心上跑满帧
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        // 主循环分段统计（--prof）：每 120 轮报一次，并单独统计长帧。
        // 判据用「最长帧」而不是平均：转视角时 FRAME 跳一大截，
        // 说明的是偶发长帧，平均值会把它们摊平。
        if (profEnabled) {
            const double totalMs = msSince();
            const double pollMs = markPoll;
            mainLoopMs_ += totalMs;
            mainPollMs_ += pollMs;
            if (totalMs > mainMaxMs_) mainMaxMs_ = totalMs;
            if (totalMs > 16.7) ++mainLongFrames_;

            // 长帧立即打印（不等平均值）：主线程一卡，HUD 就不刷新，
            // 恢复时玩家看到的就是「FRAME 跳过一大截」。平均 FPS 看不出来。
            // 五段合计 = 整轮，哪段最大一眼可见。
            if (totalMs > 10.0) {
                const long long fNow = renderer.frame();
                std::printf("[mainstall] loop=%.2fms | poll=%.2f phys=%.2f chunk=%.2f "
                            "hud=%.2f other=%.2f | frame %lld -> %lld (+%lld) loops=%lld\n",
                            totalMs, pollMs, markPhysics - markPoll,
                            markChunk - markPhysics, markHud - markChunk,
                            totalMs - markHud,
                            frameAtLoopStart_, fNow, fNow - frameAtLoopStart_,
                            mainLoopCount);
                // chunk 段超过一半时，把 loader 内部四段也打出来
                if (markChunk - markPhysics > 4.0) {
                    const auto& ls = loader.stats();
                    std::printf("            └─ loader: unload=%.2f scan=%.2f "
                                "budget=%.2f stats=%.2f (pending=%d scans=%lld center=%d)\n",
                                lastLoaderMs_[0], lastLoaderMs_[1],
                                lastLoaderMs_[2], lastLoaderMs_[3],
                                ls.pendingLoad, ls.scanBuilds,
                                (int)ls.lastWasCenterChange);
                }
                std::fflush(stdout);
            }

            if (++mainProfCount_ >= 120) {
                const auto& ls = loader.stats();
                std::printf("[mainprof] loop=%.2fms poll=%.2f "
                            "max=%.2fms long16.7=%d | loopEma=%.2f | "
                            "frame=%lld loops=%lld | "
                            "scans=%lld center=%lld(%lld,%lld,%lld) bY=%d "
                            "pending=%d up=%lld/%lld\n",
                            mainLoopMs_ / mainProfCount_, mainPollMs_ / mainProfCount_,
                            mainMaxMs_, mainLongFrames_, loopMsEma,
                            renderer.frame(), mainLoopCount,
                            ls.scanBuilds, ls.centerChanges,
                            ls.centerChangesX, ls.centerChangesY, ls.centerChangesZ,
                            ls.lastBoundaryY,
                            ls.pendingLoad, ls.updateCalls, ls.updateEarlyReturns);
                std::fflush(stdout);
                mainProfCount_ = 0;
                mainLoopMs_ = mainPollMs_ = 0.0;
                mainMaxMs_ = 0.0;
                mainLongFrames_ = 0;
            }
        }
    }

    // ---------------- 收尾：先落盘，再停工作线程，最后停渲染器 ----------------
    // 顺序不能反：
    //   1. saveAllModified 要读 World，必须在 gameWorld.shutdown 之前
    //   2. 工作线程可能正往渲染器的上传队列投递数据，
    //      若先销毁渲染器，工作线程会访问已析构对象
    saveAllModified();
    ctl.stop();
    gameWorld.shutdown();
    storage.shutdown();
    audio::stop();
    renderer.shutdown();
    if (recordFile) {
        std::fflush(recordFile);
        std::fclose(recordFile);
        recordFile = nullptr;
        std::printf("[record] 已保存 %s\n", recordPath.c_str());
    }
    glfwDestroyWindow(window);
    glfwTerminate();

    std::printf("[exit] 正常退出\n");
    LOG_INFO << "正常退出";    // 显式关闭日志文件：Logger 是函数内静态单例，析构顺序不确定，
    // 不显式 close_file() 时缓冲区里的内容可能不会落盘（实测日志文件 0 字节）。
    logger::Logger::instance().close_file();
    return (audioSelfTest && !audioSelfTestPass) ? 1
         : (menuMouseTest && !menuMousePass) ? 1
         : 0;
}
