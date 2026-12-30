// renderer.h —— 独立渲染线程封装
//
// 设计要点（均经实验验证，结论见下；验证用的探针已随结论落地删除，
// 当时的验证方法可在 git 历史里查）：
//  1. GL 上下文「迁移」而非复制：主线程创建窗口后立刻 MakeCurrent(nullptr)，
//     渲染线程再 MakeCurrent(window) 接管。全程只有一个上下文，
//     因此不需要 wglShareLists，也没有 VAO 不共享的问题。
//  2. 主线程绝不再碰任何 gl* 函数（含 glReadPixels），只通过本类的接口改状态。
//  3. 截图在渲染线程执行，结果通过队列回传给主线程。
//  4. 退出顺序：先停渲染线程并交还上下文，再销毁窗口。
//
// 实测：主线程完全阻塞 2 秒期间，渲染线程仍保持 240.9 fps，GL 无错误。
#pragma once

#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "chunk.h"
#include "chunkmesh.h"
#include "crack.h"
#include "debugcube.h"
#include "hud.h"
#include "menu_hittest.h"   // MenuHitTest（纯几何，主线程与自检共用）
#include "logger.h"
#include "paths.h"
#include "renderconfig.h"
#include "frustum.h"
#include "sky.h"
#include "textures.h"
#include "tools.h"
#include "viewparams.h"
#include "world.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

// 注意：本头不直接依赖 STB。PNG 编码由外部通过 setPngWriter() 注入回调完成，
// 避免 STB 实现宏在多处展开导致重复定义。


namespace render {

// ---------------- 全局显示参数（单一来源，避免两处投影不一致） ----------------
inline constexpr int   kWindowWidth  = 1920;
inline constexpr int   kWindowHeight = 1080;
inline constexpr float kFovYDegrees  = 60.0f;   // 垂直视场角

// 近平面固定；远平面与雾距都由 RenderConfig 派生（见 renderconfig.h），
// 这里不再各自定义，避免与加载半径脱节。
inline constexpr float kNearPlane = 0.1f;

// 每帧上传预算：时间优先，块数兜底。
//
// 原来是固定 2 块/帧。实测（--prof，加载期）每块约 1.5ms，
// 2 块只花 3ms，离 120fps 的 8.33ms 帧预算还差一大截——
// 白白浪费了预算，导致 2044 块要 1000 帧（8 秒）才传完。
// 改成「累计不超过 5ms 就继续传」，加载速度直接翻倍以上；
// 5ms 留出 3.3ms 给 draw/HUD/swap，实测这些加起来约 0.3ms。
// 硬上限 64 块兜底：防止某帧 glBufferData 异常快时无限循环。
inline constexpr double kUploadBudgetMs = 5.0;
inline constexpr int kUploadMaxChunksPerFrame = 64;

// PNG 编码回调：由外部注入（main.cpp 用 stb_image_write 实现）。
// 参数：路径、宽、高、RGB 像素（行序已是左上原点）、每行字节数。
// 返回 true 表示写盘成功。
using PngWriter = bool (*)(const char* path, int w, int h,
                           const unsigned char* rgbTopLeft, int rowStride);

// ---------------- 着色器源码 ----------------
// 注意：这里有两套着色器。
//   kVertexShader / kFragmentShader        —— 顶点色，用于调试立方体
//   kChunkVertexShader / kChunkFragmentShader —— 纹理数组，用于地形 chunk
// 分开是因为顶点属性布局不同（颜色 vs uv+layer），混用会互相拖累。

inline const char* kVertexShader = R"GLSL(
#version 330 core
layout (location = 0) in vec3 aPos;
layout (location = 1) in vec3 aColor;

out vec3 vColor;
out vec3 vWorldPos;

uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uProjection;

void main()
{
    vColor = aColor;
    vec4 world = uModel * vec4(aPos, 1.0);
    vWorldPos = world.xyz;
    gl_Position = uProjection * uView * world;
}
)GLSL";

inline const char* kFragmentShader = R"GLSL(
#version 330 core
in vec3 vColor;
in vec3 vWorldPos;
out vec4 FragColor;

uniform vec3  uFogColor;
uniform float uFogStart;
uniform float uFogEnd;
uniform vec3  uEyePos;

void main()
{
    float d = length(uEyePos - vWorldPos);
    float fog = clamp((d - uFogStart) / max(uFogEnd - uFogStart, 0.001), 0.0, 1.0);
    FragColor = vec4(mix(vColor, uFogColor, fog), 1.0);
}
)GLSL";

// ---------------- Chunk 着色器（纹理数组） ----------------
inline const char* kChunkVertexShader = R"GLSL(
#version 330 core
layout (location = 0) in vec3 aPos;
layout (location = 1) in vec2 aUV;
layout (location = 2) in float aLayer;
layout (location = 3) in float aLight;

out vec2 vUV;
out float vLayer;
out float vLight;
out vec3 vWorldPos;

uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uProjection;

void main()
{
    vUV = aUV;
    vLayer = aLayer;
    vLight = aLight;
    vec4 world = uModel * vec4(aPos, 1.0);
    vWorldPos = world.xyz;
    gl_Position = uProjection * uView * world;
}
)GLSL";

inline const char* kChunkFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
in float vLayer;
in float vLight;
in vec3 vWorldPos;
out vec4 FragColor;

uniform sampler2DArray uAtlas;   // 纹理数组
uniform vec3  uFogColor;
uniform float uFogStart;
uniform float uFogEnd;
uniform vec3  uEyePos;

void main()
{
    // layer 是 flat 传下来的整数层索引，取该层对应 UV
    vec4 tex = texture(uAtlas, vec3(vUV, vLayer));
    // 逐面明暗 × 顶点 AO（已在 CPU 烘焙进顶点）
    vec3 lit = tex.rgb * vLight;

    // 距离雾：远处淡入天空色
    float d = length(uEyePos - vWorldPos);
    float fog = clamp((d - uFogStart) / max(uFogEnd - uFogStart, 0.001), 0.0, 1.0);
    FragColor = vec4(mix(lit, uFogColor, fog), 1.0);
}
)GLSL";

// ---------------- 体积云（ray-march 全屏 pass） ----------------
// 在天空之后、HUD 之前绘制：用一个全屏三角形，逐像素从相机沿视线穿过
// [kCloudBaseY, kCloudTopY] 的云层，按 3D value noise 累积密度，
// 并与场景深度比较（深度缓冲由 FBO blit 拷到 uDepthTex），保证云被地形遮挡、
// 也能在地形前方正确覆盖。
inline constexpr float kCloudBaseY = 120.0f;
inline constexpr float kCloudTopY  = 168.0f;
inline constexpr float kCloudMaxDist = 900.0f;

inline const char* kCloudVertexShader = R"GLSL(
#version 330 core
out vec2 vUV;
void main()
{
    // 一个覆盖屏幕的大三角形，不需要顶点缓冲
    vec2 p = vec2((gl_VertexID == 1) ? 3.0 : -1.0,
                  (gl_VertexID == 2) ? 3.0 : -1.0);
    vUV = p * 0.5 + 0.5;
    gl_Position = vec4(p, 1.0, 1.0);
}
)GLSL";

inline const char* kCloudFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
out vec4 FragColor;

uniform mat4 uInvViewProj;
uniform vec3 uCamPos;
uniform vec3 uFogColor;
uniform float uTime;
uniform float uCloudBase;
uniform float uCloudTop;
uniform float uCloudMaxDist;
uniform sampler2D uDepthTex;

float hash31(vec3 p)
{
    p = fract(p * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return fract((p.x + p.y) * p.z);
}

float valueNoise(vec3 p)
{
    vec3 i = floor(p);
    vec3 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float n000 = hash31(i + vec3(0.0, 0.0, 0.0));
    float n100 = hash31(i + vec3(1.0, 0.0, 0.0));
    float n010 = hash31(i + vec3(0.0, 1.0, 0.0));
    float n110 = hash31(i + vec3(1.0, 1.0, 0.0));
    float n001 = hash31(i + vec3(0.0, 0.0, 1.0));
    float n101 = hash31(i + vec3(1.0, 0.0, 1.0));
    float n011 = hash31(i + vec3(0.0, 1.0, 1.0));
    float n111 = hash31(i + vec3(1.0, 1.0, 1.0));
    return mix(mix(mix(n000, n100, f.x), mix(n010, n110, f.x), f.y),
               mix(mix(n001, n101, f.x), mix(n011, n111, f.x), f.y), f.z);
}

float fbm2(vec3 p)
{
    return 0.62 * valueNoise(p) + 0.38 * valueNoise(p * 2.07 + 17.3);
}

float cloudDensity(vec3 p)
{
    // 高度剖面：云底/云顶圆滑收束，中间饱满
    float h = clamp((p.y - uCloudBase) / max(uCloudTop - uCloudBase, 0.001), 0.0, 1.0);
    float profile = smoothstep(0.0, 0.18, h) * smoothstep(1.0, 0.62, h);
    vec3 q = p * 0.028 + vec3(uTime * 0.008, 0.0, uTime * 0.004);
    float f = fbm2(q);
    float d = clamp((f - 0.48) / 0.24, 0.0, 1.0);
    return d * profile;
}

void main()
{
    vec2 ndc = vUV * 2.0 - 1.0;
    vec4 p0 = uInvViewProj * vec4(ndc, -1.0, 1.0);
    vec4 p1 = uInvViewProj * vec4(ndc,  1.0, 1.0);
    vec3 dir = normalize(p1.xyz / p1.w - p0.xyz / p0.w);

    // 场景距离：深度纹理里 1.0 表示天空/无限远
    float depth = texture(uDepthTex, vUV).r;
    float sceneDist = uCloudMaxDist;
    if (depth < 0.9999) {
        vec4 wp = uInvViewProj * vec4(ndc, depth * 2.0 - 1.0, 1.0);
        wp /= wp.w;
        sceneDist = length(wp.xyz - uCamPos);
    }

    // 与云层求交
    if (abs(dir.y) < 1e-5) { FragColor = vec4(0.0); return; }
    float ta = (uCloudBase - uCamPos.y) / dir.y;
    float tb = (uCloudTop  - uCamPos.y) / dir.y;
    float tNear = min(ta, tb);
    float tFar  = max(ta, tb);
    if (tFar < 0.0) { FragColor = vec4(0.0); return; }
    tNear = max(tNear, 0.0);
    tFar = min(tFar, min(sceneDist, uCloudMaxDist));
    if (tFar <= tNear) { FragColor = vec4(0.0); return; }

    const int kSteps = 28;
    float stepLen = (tFar - tNear) / float(kSteps);
    // 像素抖动起点，打散条带
    float jitter = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453);
    float t = tNear + stepLen * jitter;

    vec3 sunDir = normalize(vec3(0.35, 0.80, 0.25));
    vec3 litCol = vec3(1.00, 0.98, 0.94);
    vec3 shadowCol = vec3(0.62, 0.68, 0.78);

    float trans = 1.0;
    vec3 col = vec3(0.0);
    for (int i = 0; i < kSteps; ++i) {
        vec3 p = uCamPos + dir * t;
        float d = cloudDensity(p);
        if (d > 0.001) {
            // 朝太阳方向采一次密度估计阴影（只取一层噪声，省算力）
            vec3 ps = p + sunDir * 7.0;
            float ds = clamp((valueNoise(ps * 0.028 + vec3(uTime * 0.008, 0.0, uTime * 0.004)) - 0.48) / 0.24, 0.0, 1.0);
            float lit = exp(-ds * 2.2);
            vec3 c = mix(shadowCol, litCol, lit);
            float a = 1.0 - exp(-d * stepLen * 0.35);
            col += trans * a * c;
            trans *= (1.0 - a);
            if (trans < 0.02) break;
        }
        t += stepLen;
    }
    float alpha = 1.0 - trans;
    if (alpha < 0.001) { FragColor = vec4(0.0); return; }
    vec3 cloud = col / max(alpha, 1e-4);
    // 距离雾：远处云融入地平线
    float fog = clamp((tNear - 350.0) / 900.0, 0.0, 1.0);
    cloud = mix(cloud, uFogColor, fog);
    FragColor = vec4(cloud, alpha);
}
)GLSL";

// ---------------- 着色器编译工具 ----------------
inline GLuint compileShader(GLenum type, const char* src) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &src, nullptr);
    glCompileShader(shader);

    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {};
        glGetShaderInfoLog(shader, sizeof(log) - 1, nullptr, log);
        LOG_ERROR << "着色器编译失败: " << log;
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

inline GLuint createProgram(const char* vsSrc, const char* fsSrc) {
    GLuint vs = compileShader(GL_VERTEX_SHADER, vsSrc);
    if (!vs) return 0;
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, fsSrc);
    if (!fs) { glDeleteShader(vs); return 0; }

    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);

    GLint ok = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024] = {};
        glGetProgramInfoLog(prog, sizeof(log) - 1, nullptr, log);
        LOG_ERROR << "着色器程序链接失败: " << log;
        glDeleteProgram(prog);
        prog = 0;
    }

    glDeleteShader(vs);
    glDeleteShader(fs);
    return prog;
}
// ---------------- 相机状态（Graphics 视角） ----------------
// 渲染器只关心「从哪看、朝哪看」，不关心玩家有没有落地、飞没飞。
// 契约定义在 viewparams.h（Player 与 Renderer 的共同底层），此处不重复定义。
using ViewParams = view::Params;

// ---------------- HUD 数据 ----------------
// 渲染器只负责「把这些数字画出来」，不负责取数。
// 数据由主线程填好（它才认识 Player / World / RenderConfig），
// 渲染线程只读。这样 HUD 不引入 Player -> Renderer 的反向依赖。
//
// 注意：显示开关**不在**这个结构里。
// 它曾经是 HudState::enabled，但那样每帧 setHudState 会整体覆盖，
// 主线程必须「先读 hudEnabled() 再写回」才不会把开关重置——
// 这不是原子的，toggleHud 恰好落在两步之间就会被覆盖丢失，
// 而且任何新增的 setHudState 调用点忘记读回就会让 HUD 关不掉。
// 现在开关独立成 Renderer::hudVisible_，数据与配置分离，没有这个陷阱。
struct HudState {
    // 性能
    float fps = 0.0f;
    long long frame = 0;
    // 本帧 draw 阶段耗时（毫秒，渲染线程侧的平滑值）。
    // 只在 HUD 上显示，不参与任何逻辑判断。
    float drawMs = 0.0f;
    // 主循环单轮耗时（毫秒，主线程侧的平滑值）。
    // 与 drawMs 是两个线程的两个量：drawMs 是渲染线程「提交绘制」那一段，
    // loopMs 是主线程从一轮开头到下一轮开头的整段（含事件、命令、
    // 物理、上传排队、HUD 填充）。两者不能相加也不能互相推断。
    float loopMs = 0.0f;

    // 位置与视角
    float px = 0.0f, py = 0.0f, pz = 0.0f;
    float eyeY = 0.0f;
    float yaw = 0.0f, pitch = 0.0f;
    bool  fly = false;
    bool  onGround = false;
    float vy = 0.0f;
    float speedScale = 1.0f;
    // 生命值（1 HP = 半颗心，20 HP = 10 颗心）
    float health = 20.0f;
    float maxHealth = 20.0f;
    bool  dead = false;

    // 准星指向（pickValid=false 表示没指到方块）
    // 注意：不能再用 pickX=-1 当「没指到」的哨兵——方块坐标可以是负数，
    // 世界在负坐标区时 pickX<0 会被误判成没瞄准（HUD 显示 AIM NONE、裂纹不画）。
    bool  pickValid = false;
    int   pickX = 0, pickY = 0, pickZ = 0;
    int   pickBlock = 0;
    float pickDist = 0.0f;

    // 徒手挖掘进度 0..1（飞行模式恒 0；普通模式按住左键累积）
    float miningProgress = 0.0f;

    // 世界
    int   chunks = 0;
    int   solidBlocks = 0;
    int   emptyChunks = 0;
    int   gpuChunks = 0;
    long long vertices = 0;
    int   uploadPending = 0;

    // 渲染配置
    int   renderDistance = 0;
    float fogStart = 0.0f, fogEnd = 0.0f, farPlane = 0.0f;

    // 物品栏（快捷栏）。slots 里存方块 ID，selected 是当前选中格索引。
    // 这里刻意存「数据副本」而不是指针：HUD 渲染在渲染线程，
    // 主线程随时可能改 Hotbar，直接传指针会有数据竞争。
    int     hotbarSlots = 0;                       // 实际格数（0 = 不画）
    int     hotbarSelected = 0;
    uint8_t hotbarBlocks[9] = {};                  // 方块 ID，长度与 kHotbarSlots 一致
    uint8_t hotbarCounts[9] = {};                  // 每格数量（0 或 1 时不显示数字）
    uint8_t hotbarDurability[9] = {};              // 工具剩余耐久（方块为 0）

    // 提示
    bool  debugcube = true;
    bool  captured = false;     // 鼠标是否被捕获（false 时提示点击）

    // 音频状态（M 键切换）。只在 HUD 上显示一行，方便确认静音开关生效。
    bool  audioOn = false;      // 设备是否启动成功
    bool  audioMuted = false;
    int   audioVoices = 0;      // 当前正在播的 voice 数，用于确认音效真的在响
    bool  ambientOn = false;    // 环境音乐是否在放
};

// 菜单覆盖层快照。与 HudState 分开持有：
// 菜单是独立一层，fillHud 与菜单各自 set，不会互相覆盖。
struct MenuOverlay {
    int   screen = 0;          // 0=无 1=暂停 2=选存档 3=设置
    int   cursor = 0;
    int   scroll = 0;
    int   itemCount = 0;
    float values[9] = {};

    // ---- 选档界面 ----
    int   worldCount = 0;
    char  worldNames[8][32] = {};
    char  worldInfo[8][48] = {};
    // 当前操作模式（世界管理）
    //   0=列表  1=新建输入名字  2=重命名输入名字
    //   3=复制确认  4=删除确认
    int   worldMode = 0;
    char  worldAction[32] = {};    // 动作标题，如 "NEW WORLD" / "DELETE?"
    char  worldMessage[96] = {};   // 错误提示 / 说明（空=不显示）
    char  textInput[65] = {};      // 输入框当前内容（最多 64 字节）
    bool  textCaret = false;       // 光标闪烁用
};

// 背包覆盖层快照（E 打开）。与 HudState / MenuOverlay 分开持有。
struct InventoryOverlay {
    bool open = false;
    int  selected = 0;
    uint8_t ids[36] = {};
    uint8_t counts[36] = {};
    uint8_t heldId = 0;
    uint8_t heldCount = 0;
    uint8_t durabilities[36] = {};
    uint8_t heldDurability = 0;
    float cursorX = 0.0f;   // 手持物跟随的光标位置（像素）
    float cursorY = 0.0f;
};

// 背包 36 格的屏幕矩形，由 drawInventory 发布（与菜单同思路：
// 布局只在绘制处算一次，主线程做命中测试）。
struct InventoryHitTest {
    bool  valid = false;
    float x[36] = {};
    float y[36] = {};
    float w = 0.0f;
    float h = 0.0f;
    int slotAt(double mx, double my) const {
        if (!valid) return -1;
        for (int i = 0; i < 36; ++i) {
            if (mx >= (double)x[i] && mx < (double)(x[i] + w) &&
                my >= (double)y[i] && my < (double)(y[i] + h)) {
                return i;
            }
        }
        return -1;
    }
};

// 掉落物渲染快照（主线程每帧发布，渲染线程读）。
struct DropView {
    float x = 0.0f, y = 0.0f, z = 0.0f;   // 底部中心
    uint8_t id = 0;
    float age = 0.0f;
    float scale = 1.0f;                   // 拾取动画期间从 1 缩到 0
};

// 菜单每行的屏幕矩形，供主线程做鼠标命中测试。
//
// 定义在 menu_hittest.h（纯几何、不依赖 GL），因为主线程的菜单输入
// 和自检都要用它。这里只说明为什么要由渲染线程发布：
//
// 每行的位置取决于面板宽度、字号缩放、滚动偏移、可见行数——这些全在
// drawMenu 里。主线程若另写一份同样的布局计算，改一处忘另一处，
// 点击位置就会和画面对不上（而且这种错很隐蔽：只有点偏了几像素才察觉）。
// 所以让**唯一算布局的地方**把结果发布出来，主线程只做「点在哪个矩形里」。
//
// 坐标系：像素，左上原点，y 向下，与 HUD/GLFW 光标一致，不需要翻转。

// ---------------- 截图请求 / 结果 ----------------
struct CaptureRequest {
    std::string path;
    long long   id = 0;
};

struct CaptureResult {
    long long   id = 0;
    std::string path;
    bool        ok = false;
    int         width = 0;
    int         height = 0;
    long long   frame = 0;
    // 已翻转为左上原点的 RGB 像素，与 PNG 内容一致。
    // 供 --capture 自校验直接比对，不必再从磁盘读回。
    std::vector<unsigned char> pixels;
};

// ---------------- 渲染器 ----------------
class Renderer {
public:
    Renderer() = default;
    ~Renderer() { shutdown(); }

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // 注入 PNG 编码器（在 start 之前调用）
    static void setPngWriter(PngWriter w) { s_pngWriter = w; }

    // 主线程调用（start 之前）：设垂直同步间隔。0=关闭，用于测真实渲染上限。
    // 必须在 start 之前设，因为 swapInterval 是上下文状态、且要在渲染线程重新应用。
    void setSwapInterval(int n) { swapInterval_ = (n < 0) ? 0 : n; }

    // 主线程调用（随时）：打开/关闭分段性能输出（--prof）。
    void setProfiling(bool on) { profEnabled_.store(on, std::memory_order_relaxed); }

    // 主线程调用（随时）：关掉视锥剔除（--nocull）。
    // 用途只有一个：怀疑「某个 chunk 该显示却没显示」时，一条命令做 A/B，
    // 确认是不是剔除的错误。平时必须开着。
    void setCulling(bool on) { cullEnabled_.store(on, std::memory_order_relaxed); }

    // 主线程调用：创建窗口后立刻调用。内部起渲染线程并让其接管上下文。
    // 调用前主线程必须已经 glfwMakeContextCurrent(nullptr)。
    bool start(GLFWwindow* window, int width, int height) {
        window_ = window;
        width_ = width;
        height_ = height;

        // 尺寸同步：GLFW 的线程约束里 glfwGetFramebufferSize 明确标注
        // 「must only be called from the main thread」，渲染线程不能自己查。
        // 改为主线程把尺寸写进原子量，渲染线程只读。
        //
        // 先用传入的 width/height 兜底 —— 但那是窗口尺寸不是 framebuffer 尺寸，
        // HiDPI 下两者不同，所以紧接着用真正查到的值覆盖一次。
        fbW_.store(width, std::memory_order_relaxed);
        fbH_.store(height, std::memory_order_relaxed);
        {
            int fw = 0, fh = 0;
            glfwGetFramebufferSize(window, &fw, &fh);
            if (fw > 0 && fh > 0) {
                fbW_.store(fw, std::memory_order_relaxed);
                fbH_.store(fh, std::memory_order_relaxed);
            }
            // 回调本身只能主线程执行，挂在这里正合适
            glfwSetFramebufferSizeCallback(window, &Renderer::onFramebufferSize);
        }

        running_.store(true);
        thread_ = std::thread(&Renderer::threadMain, this);

        // 等渲染线程真正拿到上下文，避免主线程提前使用未就绪的状态
        for (int i = 0; i < 500; ++i) {
            if (ready_.load()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        LOG_ERROR << "渲染线程启动超时";
        return false;
    }

    // 主线程调用：停线程并交还上下文。必须在 glfwDestroyWindow 之前调用。
    void shutdown() {
        if (!running_.exchange(false)) return;
        if (thread_.joinable()) thread_.join();
        ready_.store(false);
    }

    // ---------------- 主线程侧接口（只改状态，不碰 GL） ----------------
    // 每帧由 Player 送来只读视图：眼睛位置 + 朝向。
    // renderer 不做任何物理推进，也不知道玩家是否落地/飞行。
    void setView(const ViewParams& v) {
        std::lock_guard<std::mutex> lk(stateMutex_);
        view_ = v;
    }

    ViewParams view() const {
        std::lock_guard<std::mutex> lk(stateMutex_);
        return view_;
    }

    // 渲染配置（渲染距离 -> 派生雾距与远平面）。渲染线程每帧取快照。
    void setRenderConfig(const render::RenderConfig& cfg) {
        std::lock_guard<std::mutex> lk(stateMutex_);
        renderCfg_ = cfg;
    }
    render::RenderConfig renderConfig() const {
        std::lock_guard<std::mutex> lk(stateMutex_);
        return renderCfg_;
    }

    // 设自转速度（度/秒）
    void setSpinSpeed(float speed) {
        std::lock_guard<std::mutex> lk(stateMutex_);
        // 先固化此刻角度为新基准，再换速度，避免角度跳变
        const double t = glfwGetTime();
        double ang = (double)spinBaseAngle_ + (double)spinSpeed_ * (t - spinBaseTime_);
        ang = std::fmod(ang, 360.0);
        if (ang < 0.0) ang += 360.0;
        spinBaseAngle_ = (float)ang;
        spinBaseTime_ = t;
        spinSpeed_ = speed;
    }

    void setSpinAngle(float angle) {
        std::lock_guard<std::mutex> lk(stateMutex_);
        spinBaseAngle_ = angle;
        spinBaseTime_ = glfwGetTime();
    }

    // 当前角度（由绝对时间推导）
    float spinAngle() const {
        std::lock_guard<std::mutex> lk(stateMutex_);
        const double t = glfwGetTime();
        double ang = (double)spinBaseAngle_ + (double)spinSpeed_ * (t - spinBaseTime_);
        ang = std::fmod(ang, 360.0);
        if (ang < 0.0) ang += 360.0;
        return (float)ang;
    }

    float spinSpeed() const {
        std::lock_guard<std::mutex> lk(stateMutex_);
        return spinSpeed_;
    }

    // 请求截图：渲染线程会在下一帧画完后执行并回传结果
    void requestCapture(const std::string& path, long long id) {
        std::lock_guard<std::mutex> lk(captureMutex_);
        captureQueue_.push_back({path, id});
    }

    // 取截图结果（非阻塞）
    bool pollCapture(CaptureResult& out) {
        std::lock_guard<std::mutex> lk(captureDoneMutex_);
        if (captureDone_.empty()) return false;
        out = captureDone_.front();
        captureDone_.pop_front();
        return true;
    }

    // ---------------- 统计（供 Agent 自证） ----------------
    float     fps() const           { return fps_.load(std::memory_order_relaxed); }
    long long frame() const         { return frameNo_.load(std::memory_order_relaxed); }
    long long idleFrames() const    { return idleFrames_.load(std::memory_order_relaxed); }
    bool      contextReady() const  { return ready_.load(); }

private:
    void threadMain() {
        // 接管上下文（主线程已 MakeCurrent(nullptr)）
        glfwMakeContextCurrent(window_);

        // 关键：swapInterval 是「上下文绑定」的状态，随上下文一起走。
        // 但线程迁移后必须在新线程重新设置，否则 vsync 失效、帧率失控空转
        // （实测未设置时冲到 5700+ fps，CPU/GPU 白烧）。
        glfwSwapInterval(swapInterval_);

        if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) {
            LOG_ERROR << "gladLoadGLLoader 失败";
            glfwMakeContextCurrent(nullptr);
            return;
        }

        if (!initGl()) {
            LOG_ERROR << "GL 资源初始化失败";
            glfwMakeContextCurrent(nullptr);
            return;
        }

        LOG_INFO << "渲染线程就绪，GL=" << (const char*)glGetString(GL_VERSION);
        ready_.store(true);

        // 提高系统定时器精度到 1ms。
        // Windows 默认时钟中断约 15.6ms，sleep_for(4ms) 实际会睡 15.6ms，
        // 导致限速后帧率掉到 ~64fps（实测）。timeBeginPeriod(1) 后 sleep 才准。
        ::timeBeginPeriod(1);

        // 帧率上限用「累计时间片」控制：
        // 记录理论上的下一帧时刻 nextFrameTime，每帧结束后睡到那个时刻。
        // 这样不会因为 swap 耗时波动而算错（此前用 frameStart 测得偏差，实测只有 171fps）。
        const double frameInterval = 1.0 / fpsCap_;
        double nextFrameTime = glfwGetTime();

        auto lastFpsTime = std::chrono::steady_clock::now();
        long long fpsFrames = 0;

        while (running_.load(std::memory_order_relaxed)) {
            // 帧间隔测量：从一帧开始到下一帧开始，含 sleep + swap 等待。
            // 这比「干活耗时」更接近玩家实际看到的东西。
            // 卡顿判据：间隔明显超过标称周期（漏了一次 vblank），
            // 平均值看不出来，但人眼一眼就能看到。
            const auto tIntervalStart = std::chrono::steady_clock::now();
            if (hasPrevFrame_) {
                const double intervalMs = std::chrono::duration<double, std::milli>(
                    tIntervalStart - prevFrameStart_).count();
                const double nominal = 1000.0 / fpsCap_;
                frameIntervalMs_ += intervalMs;
                if (intervalMs > maxIntervalMs_) maxIntervalMs_ = intervalMs;
                // 1.5 倍周期 = 漏了至少一拍
                if (intervalMs > nominal * 1.5) ++stutterFrames_;
                ++intervalCount_;
            }
            hasPrevFrame_ = true;
            prevFrameStart_ = tIntervalStart;
            // 主线程卡住时（如拖拽窗口的模态循环），这里照常出帧。
            const bool idle = glfwGetWindowAttrib(window_, GLFW_ICONIFIED) != 0;
            if (idle) {
                idleFrames_.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
            }

            renderFrame();
            ++fpsFrames;

            // 限速：睡到理论下一帧时刻
            {
                nextFrameTime += frameInterval;
                const double now = glfwGetTime();
                const double wait = nextFrameTime - now;
                if (wait > 0.0002) {
                    std::this_thread::sleep_for(
                        std::chrono::microseconds((long long)(wait * 1000000.0)));
                } else if (wait < -0.25) {
                    // 落后太多（如窗口被拖拽卡住），重置基准，避免连续补帧空转
                    nextFrameTime = now;
                }
            }

            // FPS 每秒统计一次
            const auto now = std::chrono::steady_clock::now();
            const double elapsed =
                std::chrono::duration<double>(now - lastFpsTime).count();
            if (elapsed >= 1.0) {
                fps_.store((float)(fpsFrames / elapsed), std::memory_order_relaxed);
                std::printf("[FPS] %.1f\n", fps_.load());
                std::fflush(stdout);
                fpsFrames = 0;
                lastFpsTime = now;
            }
        }

        destroyGl();
        ::timeEndPeriod(1);
        // 交还上下文，之后主线程才能安全销毁窗口
        glfwMakeContextCurrent(nullptr);
        LOG_INFO << "渲染线程退出";
    }

    bool initGl() {
        program_ = createProgram(kVertexShader, kFragmentShader);
        if (!program_) return false;

        // chunk 专用着色器（纹理数组 + uv + layer）
        chunkProgram_ = createProgram(kChunkVertexShader, kChunkFragmentShader);
        if (!chunkProgram_) {
            LOG_ERROR << "chunk 着色器编译失败";
            return false;
        }
        chunkUModel_ = glGetUniformLocation(chunkProgram_, "uModel");
        chunkUView_ = glGetUniformLocation(chunkProgram_, "uView");
        chunkUProj_ = glGetUniformLocation(chunkProgram_, "uProjection");
        chunkUAtlas_ = glGetUniformLocation(chunkProgram_, "uAtlas");
        chunkUFogColor_ = glGetUniformLocation(chunkProgram_, "uFogColor");
        chunkUFogStart_ = glGetUniformLocation(chunkProgram_, "uFogStart");
        chunkUFogEnd_ = glGetUniformLocation(chunkProgram_, "uFogEnd");
        chunkUEyePos_ = glGetUniformLocation(chunkProgram_, "uEyePos");

        glGenVertexArrays(1, &vao_);
        glGenBuffers(1, &vbo_);

        glBindVertexArray(vao_);
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        glBufferData(GL_ARRAY_BUFFER, sizeof(debugcube::kCubeVertices),
                     debugcube::kCubeVertices, GL_STATIC_DRAW);

        const GLsizei stride = 6 * sizeof(float);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void*)0);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, (void*)(3 * sizeof(float)));
        glEnableVertexAttribArray(1);

        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindVertexArray(0);

        // 掉落物动态网格：顶点格式与 chunk 相同（pos3 + uv2 + layer1），
        // 每帧用 glBufferData 重填（掉落物数量少，最多几百个）。
        glGenVertexArrays(1, &dropVao_);
        glGenBuffers(1, &dropVbo_);
        glBindVertexArray(dropVao_);
        glBindBuffer(GL_ARRAY_BUFFER, dropVbo_);
        {
            const GLsizei dstride = 7 * sizeof(float);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, dstride, (void*)0);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, dstride,
                                  (void*)(3 * sizeof(float)));
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, dstride,
                                  (void*)(5 * sizeof(float)));
            glEnableVertexAttribArray(2);
            glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, dstride,
                                  (void*)(6 * sizeof(float)));
            glEnableVertexAttribArray(3);
        }
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindVertexArray(0);

        // ---------------- 纹理数组 ----------------
        if (!uploadAtlasLocked()) {
            LOG_ERROR << "纹理数组创建失败";
            return false;
        }
        // Chunk 的 GPU 资源由 submitMesh()/processUploads() 动态创建。

        // ---------------- 天空盒 ----------------
        {
            skyProgram_ = createProgram(sky::kVertexShader, sky::kFragmentShader);
            if (!skyProgram_) {
                LOG_ERROR << "天空盒着色器编译失败";
                return false;
            }

            const std::vector<float> cube = sky::buildSkyCubeVertices();
            glGenVertexArrays(1, &skyVao_);
            glGenBuffers(1, &skyVbo_);
            glBindVertexArray(skyVao_);
            glBindBuffer(GL_ARRAY_BUFFER, skyVbo_);
            glBufferData(GL_ARRAY_BUFFER,
                         (GLsizeiptr)(cube.size() * sizeof(float)),
                         cube.data(), GL_STATIC_DRAW);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
            glEnableVertexAttribArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glBindVertexArray(0);

            skyUView_ = glGetUniformLocation(skyProgram_, "uView");
            skyUProj_ = glGetUniformLocation(skyProgram_, "uProjection");
            skyUZenith_ = glGetUniformLocation(skyProgram_, "uZenith");
            skyUHorizon_ = glGetUniformLocation(skyProgram_, "uHorizon");
        }

        // ---------------- 体积云 ----------------
        {
            cloudProgram_ = createProgram(kCloudVertexShader, kCloudFragmentShader);
            if (!cloudProgram_) {
                LOG_ERROR << "云层着色器编译失败";
                return false;
            }
            cloudUInvVP_ = glGetUniformLocation(cloudProgram_, "uInvViewProj");
            cloudUCamPos_ = glGetUniformLocation(cloudProgram_, "uCamPos");
            cloudUFogColor_ = glGetUniformLocation(cloudProgram_, "uFogColor");
            cloudUTime_ = glGetUniformLocation(cloudProgram_, "uTime");
            cloudUBase_ = glGetUniformLocation(cloudProgram_, "uCloudBase");
            cloudUTop_ = glGetUniformLocation(cloudProgram_, "uCloudTop");
            cloudUMaxDist_ = glGetUniformLocation(cloudProgram_, "uCloudMaxDist");
            cloudUDepth_ = glGetUniformLocation(cloudProgram_, "uDepthTex");
            glGenVertexArrays(1, &cloudVao_);
        }

        glEnable(GL_DEPTH_TEST);
        glEnable(GL_MULTISAMPLE);

        // ---------------- 挖掘裂纹叠加层 ----------------
        // 半透明裂纹立方体，画在目标方块上（略放大避免 z-fighting）。
        {
            crackProgram_ = createProgram(crack::kVertexShader, crack::kFragmentShader);
            if (!crackProgram_) {
                LOG_ERROR << "裂纹着色器编译失败";
                return false;
            }
            crackUModel_ = glGetUniformLocation(crackProgram_, "uModel");
            crackUView_ = glGetUniformLocation(crackProgram_, "uView");
            crackUProj_ = glGetUniformLocation(crackProgram_, "uProjection");
            crackUCrack_ = glGetUniformLocation(crackProgram_, "uCrack");
            crackUStage_ = glGetUniformLocation(crackProgram_, "uStage");

            const std::vector<float> cv = crack::buildCubeVertices();
            glGenVertexArrays(1, &crackVao_);
            glGenBuffers(1, &crackVbo_);
            glBindVertexArray(crackVao_);
            glBindBuffer(GL_ARRAY_BUFFER, crackVbo_);
            glBufferData(GL_ARRAY_BUFFER,
                         (GLsizeiptr)(cv.size() * sizeof(float)),
                         cv.data(), GL_STATIC_DRAW);
            const GLsizei cstride = crack::kFloatsPerVertex * sizeof(float);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, cstride, (void*)0);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, cstride,
                                  (void*)(3 * sizeof(float)));
            glEnableVertexAttribArray(1);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glBindVertexArray(0);

            // 裂纹贴图：Minecraft 经典 destroy_stage_0..9（16x16），做成
            // 纹理数组 10 层；着色器按进度选层。由 main.cpp 用 stb_image
            // 加载后经 setCrackTextures 注入（与方块贴图同一条路）。
            {
                std::vector<TextureData> stages;
                {
                    std::lock_guard<std::mutex> lk(crackTexMutex_);
                    stages = std::move(crackTexPending_);
                }
                if ((int)stages.size() != crack::kStageCount) {
                    LOG_WARN << "裂纹贴图数量不对: " << (int)stages.size()
                             << "（期望 " << crack::kStageCount << "），跳过裂纹";
                } else {
                    glGenTextures(1, &crackTex_);
                    glBindTexture(GL_TEXTURE_2D_ARRAY, crackTex_);
                    glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8,
                                   crack::kSize, crack::kSize, crack::kStageCount);
                    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                    for (int i = 0; i < crack::kStageCount; ++i) {
                        const TextureData& t = stages[i];
                        if (t.width != crack::kSize || t.height != crack::kSize ||
                            t.pixels.size() != (size_t)crack::kSize * crack::kSize * 4) {
                            LOG_ERROR << "裂纹贴图尺寸不符: " << t.name;
                            continue;
                        }
                        glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, i,
                                        crack::kSize, crack::kSize, 1,
                                        GL_RGBA, GL_UNSIGNED_BYTE, t.pixels.data());
                    }
                    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
                }
            }
        }

        // 背面剔除：chunk 顶点已统一为逆时针（自检 6/6 通过），
        // 开启后 chunk 边缘的重复面只画朝外那一个，光栅化量减半。
        // 天空盒是从内侧看的，绘制时会单独 glDisable，之后必须恢复。
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glFrontFace(GL_CCW);

        uModel_ = glGetUniformLocation(program_, "uModel");
        uView_ = glGetUniformLocation(program_, "uView");
        uProjection_ = glGetUniformLocation(program_, "uProjection");
        uFogColor_ = glGetUniformLocation(program_, "uFogColor");
        uFogStart_ = glGetUniformLocation(program_, "uFogStart");
        uFogEnd_ = glGetUniformLocation(program_, "uFogEnd");
        uEyePos_ = glGetUniformLocation(program_, "uEyePos");

        // HUD（屏幕空间覆盖层）。失败不致命：没有 HUD 游戏照常能玩，
        // 只是看不到状态信息，所以这里只记日志、不返回 false。
        if (!hudRenderer_.init()) {
            LOG_WARN << "HUD 初始化失败，将不显示状态信息";
        }
        return true;
    }

    void destroyGl() {
        hudRenderer_.destroy();
        if (dropVao_) { glDeleteVertexArrays(1, &dropVao_); dropVao_ = 0; }
        if (dropVbo_) { glDeleteBuffers(1, &dropVbo_); dropVbo_ = 0; }
        if (crackVao_) { glDeleteVertexArrays(1, &crackVao_); crackVao_ = 0; }
        if (crackVbo_) { glDeleteBuffers(1, &crackVbo_); crackVbo_ = 0; }
        if (crackTex_) { glDeleteTextures(1, &crackTex_); crackTex_ = 0; }
        if (crackProgram_) { glDeleteProgram(crackProgram_); crackProgram_ = 0; }
        if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
        if (vbo_) { glDeleteBuffers(1, &vbo_); vbo_ = 0; }
        destroyChunks();
        if (skyVao_) { glDeleteVertexArrays(1, &skyVao_); skyVao_ = 0; }
        if (skyVbo_) { glDeleteBuffers(1, &skyVbo_); skyVbo_ = 0; }
        if (skyProgram_) { glDeleteProgram(skyProgram_); skyProgram_ = 0; }
        if (cloudVao_) { glDeleteVertexArrays(1, &cloudVao_); cloudVao_ = 0; }
        if (cloudProgram_) { glDeleteProgram(cloudProgram_); cloudProgram_ = 0; }
        if (cloudDepthFbo_) { glDeleteFramebuffers(1, &cloudDepthFbo_); cloudDepthFbo_ = 0; }
        if (cloudDepthTex_) { glDeleteTextures(1, &cloudDepthTex_); cloudDepthTex_ = 0; }
        cloudDepthW_ = cloudDepthH_ = 0;
        if (program_) { glDeleteProgram(program_); program_ = 0; }
    }

    // 渲染一帧（仅在渲染线程调用）
    void renderFrame() {
        const auto tFrameStart = std::chrono::steady_clock::now();
        ViewParams cam;
        float spinAngle;
        double frameTime = 0.0;
        render::RenderConfig cfg;
        {
            std::lock_guard<std::mutex> lk(stateMutex_);
            cam = view_;
            cfg = renderCfg_;
            const double t = glfwGetTime();
            frameTime = t;
            double ang = (double)spinBaseAngle_ + (double)spinSpeed_ * (t - spinBaseTime_);
            ang = std::fmod(ang, 360.0);
            if (ang < 0.0) ang += 360.0;
            spinAngle = (float)ang;
        }

        // 窗口尺寸可能变化。尺寸由主线程维护在原子量里（见 start()），
        // 这里只读，不调 glfwGetFramebufferSize —— 那函数只能主线程调。
        int fbw = fbW_.load(std::memory_order_relaxed);
        int fbh = fbH_.load(std::memory_order_relaxed);
        if (fbw > 0 && fbh > 0) {
            glViewport(0, 0, fbw, fbh);
        } else {
            fbw = width_;
            fbh = height_;
        }

        // 清屏色用地平线色：天空盒没覆盖到的边缘也不会露出深灰
        glClearColor(sky::kHorizonColor.r, sky::kHorizonColor.g, sky::kHorizonColor.b, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        const float aspect = (float)fbw / (float)fbh;

        glm::mat4 model = glm::mat4(1.0f);
        // 顶点是 [0,1]³（一格）。位置由 debugcube 提供，渲染器不知道地形常量。
        // 绕方块自身中心旋转：先平移到中心、转、再移回。
        {
            const glm::vec3 c(0.5f, 0.5f, 0.5f);
            model = glm::translate(model, glm::vec3(debugcube::kSpawnX,
                                                   debugcube::kSpawnY,
                                                   debugcube::kSpawnZ));
            model = glm::translate(model, c);
            model = glm::rotate(model, glm::radians(spinAngle), glm::vec3(0.5f, 1.0f, 0.0f));
            model = glm::translate(model, -c);
        }

        glm::mat4 view = glm::mat4(1.0f);
        {
            const float cy = std::cos(glm::radians(cam.yaw));
            const float sy = std::sin(glm::radians(cam.yaw));
            const float cp = std::cos(glm::radians(cam.pitch));
            const float sp = std::sin(glm::radians(cam.pitch));
            const glm::vec3 fwd(sy * cp, sp, -cy * cp);
            // ViewParams.eye 就是眼睛位置，不再需要额外加眼高
            const glm::vec3 eye = cam.eye;
            view = glm::lookAt(eye, eye + fwd, glm::vec3(0.0f, 1.0f, 0.0f));
            if (cam.roll != 0.0f) {
                view = glm::rotate(view, glm::radians(-cam.roll), glm::vec3(0.0f, 0.0f, 1.0f));
            }
        }

        const glm::mat4 projection =
            glm::perspective(glm::radians(kFovYDegrees), aspect, kNearPlane, cfg.farPlane);

        glUseProgram(program_);
        glUniformMatrix4fv(uModel_, 1, GL_FALSE, glm::value_ptr(model));
        glUniformMatrix4fv(uView_, 1, GL_FALSE, glm::value_ptr(view));
        glUniformMatrix4fv(uProjection_, 1, GL_FALSE, glm::value_ptr(projection));

        // ---------------- 天空盒 ----------------
        // 最先画，且关深度写入：它永远在远平面（gl_Position.xyww），
        // 让后续几何正常覆盖它。必须先画，否则深度测试会把天空挡掉。
        const auto tSkyStart = std::chrono::steady_clock::now();
        if (skyProgram_) {
            glDepthMask(GL_FALSE);
            glDepthFunc(GL_LEQUAL);
            // 天空盒是从内侧看，默认的背面剔除会把它整个剔掉
            glDisable(GL_CULL_FACE);
            glUseProgram(skyProgram_);
            glUniformMatrix4fv(skyUView_, 1, GL_FALSE, glm::value_ptr(view));
            glUniformMatrix4fv(skyUProj_, 1, GL_FALSE, glm::value_ptr(projection));
            glUniform3fv(skyUZenith_, 1, glm::value_ptr(sky::kZenithColor));
            glUniform3fv(skyUHorizon_, 1, glm::value_ptr(sky::kHorizonColor));
            glBindVertexArray(skyVao_);
            glDrawArrays(GL_TRIANGLES, 0, sky::kSkyVertexCount);
            glBindVertexArray(0);
            // 天空盒画完，恢复背面剔除（全局默认开启，见 initGl）
            glEnable(GL_CULL_FACE);
            glDepthFunc(GL_LESS);
            glDepthMask(GL_TRUE);
            glUseProgram(program_);
        }
        const auto tSkyEnd = std::chrono::steady_clock::now();
        // 雾色用地平线色：地面远处淡出后与天空无缝衔接
        const glm::vec3 fogColor = sky::kHorizonColor;
        glUniform3fv(uFogColor_, 1, glm::value_ptr(fogColor));
        glUniform1f(uFogStart_, cfg.fogStart);
        glUniform1f(uFogEnd_, cfg.fogEnd);
        glUniform3f(uEyePos_, cam.eye.x, cam.eye.y, cam.eye.z);

        // 先处理卸载（释放显存），再处理上传，避免同一帧内先建后删
        const auto tUploadStart = std::chrono::steady_clock::now();
        processUnloads();

        // 上传本帧限额内的 chunk 网格（渲染线程独占 GL）
        processUploads(kUploadMaxChunksPerFrame, kUploadBudgetMs);
        const auto tUploadEnd = std::chrono::steady_clock::now();

        // 画所有 chunk（纹理数组着色器；顶点已是世界坐标，用单位矩阵）
        const auto tDrawStart = std::chrono::steady_clock::now();
        drawChunks(view, projection, cam.eye, fogColor, cfg);
        // 掉落物小立方体（复用 chunk 着色器）
        drawDrops(view, projection, cam.eye, fogColor, cfg);
        const auto tDrawEnd = std::chrono::steady_clock::now();

        // 再画调试立方体（顶点色着色器）。可用 gctl debugcube off 关闭。
        if (debugcube::enabled()) {
            glUseProgram(program_);
            glUniform3fv(uFogColor_, 1, glm::value_ptr(fogColor));
            glUniform1f(uFogStart_, cfg.fogStart);
            glUniform1f(uFogEnd_, cfg.fogEnd);
            glUniform3f(uEyePos_, cam.eye.x, cam.eye.y, cam.eye.z);
            glUniformMatrix4fv(uModel_, 1, GL_FALSE, glm::value_ptr(model));
            glBindVertexArray(vao_);
            glDrawArrays(GL_TRIANGLES, 0, debugcube::kVertexCount);   // 不写死 36
            glBindVertexArray(0);
        }

        // 体积云：全屏 ray-march pass，与场景深度比较，放在不透明几何之后、
        // 覆盖层（裂纹/HUD/菜单/背包）之前
        renderClouds(view, projection, cam.eye, fogColor, frameTime, fbw, fbh);

        // 挖掘裂纹叠加层：目标方块上的半透明裂纹，随进度逐渐出现
        drawCrackOverlay(view, projection);

        // HUD 最后画：它是覆盖层，必须盖在所有 3D 内容之上
        const auto tHudStart = std::chrono::steady_clock::now();
        drawHud(fbw, fbh);
        // 菜单再盖在 HUD 之上：暂停/设置界面要把 HUD 也压暗
        drawMenu(fbw, fbh);
        // 背包界面（E）盖在最上层
        drawInventory(fbw, fbh);
        const auto tHudEnd = std::chrono::steady_clock::now();

        // 截图必须在 SwapBuffers 之前回读，否则读到已交换的后备缓冲
        processCaptures(fbw, fbh);
        const auto tCapEnd = std::chrono::steady_clock::now();

        glfwSwapBuffers(window_);
        frameNo_.fetch_add(1, std::memory_order_relaxed);

        // ---- 阶段计时（诊断卡顿用，每 60 帧输出一次） ----
        // 目的：分清「CPU 提交慢」还是「GPU 等待」。若 drawChunks 本身很快
        // 但帧时长很长，说明卡在 driver/GPU；若 drawChunks 就很慢，
        // 说明是 2044 次 glBindVertexArray+glDrawArrays 的 CPU 开销。
        {
            const auto tNow = std::chrono::steady_clock::now();
            auto ms = [](auto a, auto b) {
                return std::chrono::duration<double, std::milli>(b - a).count();
            };
            drawMsAcc_  += ms(tDrawStart, tDrawEnd);
            // 每帧的 draw 耗时另存一份平滑值，供 HUD 显示。
            // 为什么不直接用 drawMsAcc_：它是 60 帧累加、每窗口清零的，
            // 只有在窗口末尾才是一个有意义的均值，中间过程是「窗口内总和」，
            // 直接显示会从 0 一路涨到 60 倍，看起来像剧烈抖动。
            // 用指数滑动平均（α=0.1，约 10 帧收敛），数字稳定又能跟上变化。
            {
                const double oneDraw = ms(tDrawStart, tDrawEnd);
                const float prev = drawMsEma_.load(std::memory_order_relaxed);
                drawMsEma_.store((float)(prev + (oneDraw - prev) * 0.1),
                                 std::memory_order_relaxed);
            }
            skyMsAcc_   += ms(tFrameStart, tSkyEnd);
            uplMsAcc_   += ms(tUploadStart, tUploadEnd);
            hudMsAcc_   += ms(tHudStart, tHudEnd);
            capMsAcc_   += ms(tHudEnd, tCapEnd);
            const double frameMs = ms(tFrameStart, tNow);
            frameMsAcc_ += frameMs;
            // 分布统计：平均值会把偶发长帧抹平，而「一卡一卡」正是少数长帧。
            // 记录本窗口内的最大值与超过 8.33ms(=120fps 一帧) 的帧数。
            if (frameMs > maxFrameMs_) maxFrameMs_ = frameMs;
            if (frameMs > 8.33) ++overFrame_;
            ++profFrames_;
            if (profFrames_ >= 60) {
                // 只在 --prof 时输出：默认不刷屏。保留它是为了下次出现
                // 「卡但看不出哪里卡」时能直接拿到分段耗时，不必重写插桩。
                if (profEnabled_.load(std::memory_order_relaxed)) {
                    const double nominal = 1000.0 / fpsCap_;
                    std::printf("[prof] frame=%.2fms max=%.2fms over%.1f=%d | "
                                "interval avg=%.2fms max=%.2fms stutter=%d/%d | "
                                "sky=%.2f upl=%.2f draw=%.2f hud=%.2f cap=%.2f swap=%.2f | "
                                "drawEma=%.2f | "
                                "chunks=%d/%d verts=%lld hudV=%lld\n",
                                frameMsAcc_ / profFrames_, maxFrameMs_, nominal * 2.0, overFrame_,
                                intervalCount_ ? frameIntervalMs_ / intervalCount_ : 0.0,
                                maxIntervalMs_, stutterFrames_, intervalCount_,
                                skyMsAcc_ / profFrames_, uplMsAcc_ / profFrames_,
                                drawMsAcc_ / profFrames_, hudMsAcc_ / profFrames_,
                                capMsAcc_ / profFrames_,
                                (frameMsAcc_ - skyMsAcc_ - uplMsAcc_ - drawMsAcc_
                                 - hudMsAcc_ - capMsAcc_) / profFrames_,
                                (double)drawMsEma_.load(std::memory_order_relaxed),
                                chunkGpuCount_.load(), drawnChunks_.load(),
                                totalVertices_.load(), hudVertCount_.load());
                    std::fflush(stdout);
                }
                profFrames_ = 0;
                drawMsAcc_ = skyMsAcc_ = uplMsAcc_ = frameMsAcc_ = 0.0;
                hudMsAcc_ = capMsAcc_ = 0.0;
                maxFrameMs_ = 0.0;
                overFrame_ = 0;
                frameIntervalMs_ = 0.0;
                maxIntervalMs_ = 0.0;
                stutterFrames_ = 0;
                intervalCount_ = 0;
            }
        }
    }

    // ---------------- HUD 布局与绘制（渲染线程调用） ----------------
    // 布局是「左上角状态面板 + 中央准星 + 底部提示」。
    // 所有坐标按像素算，再按窗口高度做缩放，保证 1080p 和 720p 观感一致。
    void drawHud(int fbw, int fbh) {
        // 开关是独立成员，先读（无锁，atomic）
        if (!hudVisible_.load(std::memory_order_relaxed)) return;

        // 加锁拷一份数据快照：主线程会持续 setHudState，渲染线程不能直接读成员
        HudState st;
        {
            std::lock_guard<std::mutex> lk(hudMutex_);
            st = hudState_;
        }

        hud::Builder b;

        // 以 1080p 为基准的缩放：小于 900 高时用 1x，否则用 2x 点阵更清楚
        const int scale = (fbh >= 900) ? 2 : 1;
        const int lineH = (hud::kGlyphH + 4) * scale;
        const int pad = 8 * scale;
        const int margin = 10 * scale;

        // ---- 左上：状态面板 ----
        char line[128];
        std::vector<std::string> rows;

        std::snprintf(line, sizeof(line), "FPS %d  FRAME %lld",
                      (int)(st.fps + 0.5f), st.frame);
        rows.push_back(line);

        // draw 阶段耗时。单列一行而不是塞进上一行：FPS 是每秒平均，
        // 看不出单帧的 draw 成本；两个数放一起容易被误读成同一量纲。
        std::snprintf(line, sizeof(line), "DRAW %.2fms", (double)st.drawMs);
        rows.push_back(line);

        // 主循环单轮耗时。与 DRAW 并列但不同源：
        //   DRAW = 渲染线程提交绘制的耗时
        //   LOOP = 主线程一整轮的耗时（事件/命令/物理/排队/HUD 填充）
        // 两个数各自能独立超标，放一起才能判断「谁在拖」。
        std::snprintf(line, sizeof(line), "LOOP %.2fms", (double)st.loopMs);
        rows.push_back(line);

        std::snprintf(line, sizeof(line), "XYZ %.3f %.3f %.3f",
                      st.px, st.py, st.pz);
        rows.push_back(line);

        std::snprintf(line, sizeof(line), "YAW %.0f  PITCH %.0f",
                      st.yaw, st.pitch);
        rows.push_back(line);

        std::snprintf(line, sizeof(line), "MODE %s%s",
                      st.fly ? "FLY" : "WALK",
                      st.fly ? "" : (st.onGround ? " (GROUND)" : " (AIR)"));
        rows.push_back(line);

        std::snprintf(line, sizeof(line), "SPEED x%.2f  VY %.1f",
                      st.speedScale, st.vy);
        rows.push_back(line);

        // 准星指向
        if (st.pickValid) {
            std::snprintf(line, sizeof(line), "AIM %d %d %d  BLK %d  %.2f",
                          st.pickX, st.pickY, st.pickZ,
                          st.pickBlock, st.pickDist);
        } else {
            std::snprintf(line, sizeof(line), "AIM NONE");
        }
        rows.push_back(line);

        // 世界统计
        std::snprintf(line, sizeof(line), "CHUNKS %d  EMPTY %d  GPU %d",
                      st.chunks, st.emptyChunks, st.gpuChunks);
        rows.push_back(line);

        std::snprintf(line, sizeof(line), "SOLID %d  VERTS %lld",
                      st.solidBlocks, st.vertices);
        rows.push_back(line);

        std::snprintf(line, sizeof(line), "R %d  FOG %.0f-%.0f  FAR %.0f",
                      st.renderDistance,
                      (double)st.fogStart, (double)st.fogEnd,
                      (double)st.farPlane);
        rows.push_back(line);

        // 音频状态。voices 数字会随音效播放跳动，是「确实在发声」的
        // 可见证据——不用耳朵也能确认链路通。
        if (st.audioOn) {
            std::snprintf(line, sizeof(line), "AUDIO %s  VOICES %d%s",
                          st.audioMuted ? "MUTED" : "ON", st.audioVoices,
                          st.ambientOn ? "  AMB ON" : "");
        } else {
            std::snprintf(line, sizeof(line), "AUDIO OFF");
        }
        rows.push_back(line);

        // 计算面板尺寸
        int maxW = 0;
        for (auto& r : rows) {
            const int w = hud::textWidth(r.c_str(), scale);
            if (w > maxW) maxW = w;
        }
        const int panelW = maxW + pad * 2;
        const int panelH = (int)rows.size() * lineH + pad * 2 - (4 * scale);

        // 面板底 + 细描边
        b.rect((float)margin, (float)margin,
               (float)panelW, (float)panelH, hud::kPanelBg);
        b.border((float)margin, (float)margin,
                 (float)panelW, (float)panelH, (float)scale, hud::kPanelEdge);

        // 逐行文字（前两行用亮色，其余用暗色，视觉分层）
        int ty = margin + pad;
        for (size_t i = 0; i < rows.size(); ++i) {
            const hud::Color& c = (i == 0) ? hud::kTextGood : hud::kTextDim;
            b.textShadow((float)(margin + pad), (float)ty, rows[i].c_str(), scale, c);
            ty += lineH;
        }

        // ---- 物品栏：屏幕底部居中，9 格 ----
        if (st.hotbarSlots > 0) {
            drawHotbar(b, st, fbw, fbh, scale);
        }

        // ---- 中央准星：十字 + 中心点 ----
        {
            const float cx = fbw * 0.5f;
            const float cy = fbh * 0.5f;
            const float arm = 6.0f * scale;   // 每臂长度
            const float th  = (float)scale;   // 线粗
            b.rect(cx - arm, cy - th * 0.5f, arm * 2, th, hud::kCrosshair);
            b.rect(cx - th * 0.5f, cy - arm, th, arm * 2, hud::kCrosshair);
        }

        // ---- 底部提示 ----
        if (!st.captured) {
            const char* tip = "CLICK TO CAPTURE MOUSE   TAB TO RELEASE   F FLY   G HUD";
            const int tw = hud::textWidth(tip, scale);
            const float tx = (fbw - tw) * 0.5f;
            const float tyy = fbh - (float)(lineH + margin);
            b.rect(tx - pad, tyy - pad * 0.5f,
                   (float)(tw + pad * 2), (float)(lineH + pad), hud::kPanelBg);
            b.textShadow(tx, tyy, tip, scale, hud::kTextMain);
        }

        // 记录顶点数：HUD 慢的根源是顶点量（text() 逐像素画矩形）
        // ---- 死亡覆盖层：压暗 + 提示按 R 重生 ----
        if (st.dead) {
            b.rect(0.0f, 0.0f, (float)fbw, (float)fbh,
                   hud::Color(0.0f, 0.0f, 0.0f, 0.58f));
            const int bigScale = scale * 3;
            const char* t1 = "YOU DIED";
            const int w1 = hud::textWidth(t1, bigScale);
            b.textShadow((fbw - w1) * 0.5f, fbh * 0.5f - (float)(hud::kGlyphH * bigScale),
                         t1, bigScale, hud::Color(0.95f, 0.25f, 0.25f, 1.0f));
            const char* t2 = "PRESS R TO RESPAWN";
            const int w2 = hud::textWidth(t2, scale);
            b.textShadow((fbw - w2) * 0.5f, fbh * 0.5f + 16.0f * scale,
                         t2, scale, hud::kTextMain);
        }
        hudVertCount_.store((long long)(b.vertices().size() / hud::kFloatsPerVertex));
        hudRenderer_.draw(b, fbw, fbh, atlasTex_);
    }

    // ---------------- 菜单绘制（渲染线程调用） ----------------
    // 三种界面共用一套「暗化背景 + 居中面板 + 逐项列表」的骨架。
    // 数据来自 HudState 的 menu* 字段（主线程填的快照），这里不碰 game::MenuState。
    void drawMenu(int fbw, int fbh) {
        MenuOverlay st;
        {
            std::lock_guard<std::mutex> lk(menuMutex_);
            st = menuOverlay_;
        }
        if (st.screen == 0) return;

        hud::Builder b;
        const int scale = (fbh >= 900) ? 2 : 1;
        const int lineH = (hud::kGlyphH + 6) * scale;
        const int pad   = 12 * scale;

        // ---- 全屏暗化 ----
        // 菜单必须把游戏画面压暗，否则文字会跟地形糊在一起。
        b.rect(0.0f, 0.0f, (float)fbw, (float)fbh,
               hud::Color(0.0f, 0.0f, 0.0f, 0.55f));

        // ---- 面板尺寸：按最长一行文字算 ----
        std::vector<std::string> lines;
        std::string title;
        int cursorLine = -1;     // lines 里哪一行是该高亮的（-1 = 无）

        // 每行的可交互信息。下标与 lines 对齐（不是与可见行对齐），
        // 发布命中矩形时再按 first 平移。记的是**字符下标**而不是像素，
        // 因为像素要等面板宽度定下来才能算；字符下标与布局无关，更稳。
        struct RowMeta {
            RowStyle style = RowStyle::None;
            int lessChar  = -1;   // '<' 在字符串里的字符下标
            int moreChar  = -1;   // '>' 的字符下标
            int valueChar = -1;   // 开关值 "[" 的字符下标
        };
        std::vector<RowMeta> meta;

        if (st.screen == 1) {
            // 暂停菜单
            title = "PAUSED";
            static const char* kPause[] = { "Resume", "Settings", "Save and Quit" };
            for (int i = 0; i < 3; ++i) {
                lines.push_back(kPause[i]);
                meta.push_back(RowMeta{});
                if (i == st.cursor) cursorLine = (int)lines.size() - 1;
            }
        } else if (st.screen == 2) {
            // 选存档
            title = st.worldAction[0] ? st.worldAction : "SELECT WORLD";

            // 列表（0=列表模式时显示，其余模式作为背景保留）
            if (st.worldCount <= 0) {
                lines.push_back("(no world yet - press N to create)");
                meta.push_back(RowMeta{});
            } else {
                for (int i = 0; i < st.worldCount && i < 8; ++i) {
                    std::string s = st.worldNames[i];
                    if (st.worldInfo[i][0]) {
                        s += "   ";
                        s += st.worldInfo[i];
                    }
                    lines.push_back(s);
                    meta.push_back(RowMeta{});
                    if (i == st.cursor && st.worldMode == 0) {
                        cursorLine = (int)lines.size() - 1;
                    }
                }
            }

            // 输入 / 确认模式：在列表下面加一块提示区
            if (st.worldMode == 1 || st.worldMode == 2) {
                lines.push_back("");
                meta.push_back(RowMeta{});
                std::string in = "Name: ";
                in += st.textInput;
                if (st.textCaret) in += "_";
                lines.push_back(in);
                meta.push_back(RowMeta{});
                cursorLine = (int)lines.size() - 1;
            } else if (st.worldMode == 3 || st.worldMode == 4) {
                lines.push_back("");
                meta.push_back(RowMeta{});
                const std::string target = (st.cursor >= 0 && st.cursor < st.worldCount)
                                         ? std::string(st.worldNames[st.cursor])
                                         : std::string("");
                const std::string q = std::string("  ") + target + "  ?";
                lines.push_back(q);
                meta.push_back(RowMeta{});
                cursorLine = (int)lines.size() - 1;
            }
        } else {
            // 设置
            title = "SETTINGS";
            // 项数与 game::kSettingCount 一致；这里只按 st.itemCount 走，
            // 避免渲染层反过来依赖 menu.h 的常量。
            for (int i = 0; i < st.itemCount && i < 9; ++i) {
                const char* nm = settingName(i);
                const int kind = settingKind(i);
                char buf[128];
                RowMeta rm;
                if (kind == 3) {                       // Action
                    std::snprintf(buf, sizeof(buf), "%s", nm);
                } else if (kind == 2) {                // Toggle
                    std::snprintf(buf, sizeof(buf), "%s   %s", nm,
                                  st.values[i] >= 0.5f ? "[ ON  ]" : "[ OFF ]");
                    rm.style = RowStyle::Toggle;
                    // 值区从名字后那三个空格之后开始
                    rm.valueChar = (int)std::strlen(nm) + 3;
                } else if (kind == 0) {                // Int
                    std::snprintf(buf, sizeof(buf), "%s   < %d >", nm,
                                  (int)(st.values[i] + 0.5f));
                    rm.style = RowStyle::Arrows;
                } else {                               // Float
                    std::snprintf(buf, sizeof(buf), "%s   < %.2f >", nm,
                                  (double)st.values[i]);
                    rm.style = RowStyle::Arrows;
                }
                // 箭头行的 '<' '>' 下标直接扫字符串：数字位数会变，
                // 硬算下标（比如 name+3）在值为负数或多位时就会错。
                if (rm.style == RowStyle::Arrows) {
                    for (int c = 0; buf[c]; ++c) {
                        if (buf[c] == '<' && rm.lessChar < 0) rm.lessChar = c;
                        else if (buf[c] == '>') rm.moreChar = c;
                    }
                }
                lines.push_back(buf);
                meta.push_back(rm);
                if (i == st.cursor) cursorLine = (int)lines.size() - 1;
            }
        }

        // 滚动窗口：只显示 menuScroll 起的 kMenuVisibleRows 行
        int first = st.scroll;
        if (first < 0) first = 0;
        int last = first + kMenuVisibleRows;
        if (last > (int)lines.size()) last = (int)lines.size();

        // 面板宽按可见行 + 标题里最长的算
        int maxW = hud::textWidth(title.c_str(), scale);
        for (int i = first; i < last; ++i) {
            const int w = hud::textWidth(lines[i].c_str(), scale);
            if (w > maxW) maxW = w;
        }
        const int panelW = maxW + pad * 2;
        const int visibleRows = last - first;
        const int panelH = (visibleRows + 2) * lineH + pad * 2;
        const float px = (fbw - panelW) * 0.5f;
        const float py = (fbh - panelH) * 0.5f;

        b.rect(px, py, (float)panelW, (float)panelH,
               hud::Color(0.05f, 0.07f, 0.10f, 0.92f));
        b.border(px, py, (float)panelW, (float)panelH,
                 (float)(2 * scale), hud::kPanelEdge);

        // 标题
        const int titleW = hud::textWidth(title.c_str(), scale);
        b.textShadow(px + (panelW - titleW) * 0.5f, py + (float)pad,
                     title.c_str(), scale, hud::kTextMain);

        // 逐行
        float ty = py + (float)(pad + lineH * 2);
        for (int i = first; i < last; ++i) {
            const bool sel = (i == cursorLine);
            if (sel) {
                // 选中行：整行底色 + 左侧竖条，比改文字颜色更容易看见
                b.rect(px + (float)(6 * scale), ty - (float)(2 * scale),
                       (float)(panelW - 12 * scale), (float)lineH,
                       hud::Color(1.0f, 1.0f, 1.0f, 0.13f));
                b.rect(px + (float)(6 * scale), ty - (float)(2 * scale),
                       (float)(3 * scale), (float)lineH,
                       hud::kTextGood);
            }
            const hud::Color c = sel ? hud::kTextMain : hud::kTextDim;
            b.textShadow(px + (float)(pad + 4 * scale), ty, lines[i].c_str(), scale, c);
            ty += (float)lineH;
        }

        // ---- 发布命中矩形（供主线程做鼠标点击） ----
        // 用**绘制时算出来的同一组数字**，不另算一份：
        //   X = 面板左边 + 6*scale（与选中行底色的左边界一致）
        //   Y = 第一行文字顶 - 2*scale（与选中行底色的上边界一致）
        //   宽 = 面板宽 - 12*scale，高 = lineH
        // 也就是说：鼠标落在「高亮块」上就等于点中该行，视觉与行为同一口径。
        {
            MenuHitTest ht;
            ht.rowX = px + (float)(6 * scale);
            ht.rowY = py + (float)(pad + lineH * 2) - (float)(2 * scale);
            ht.rowW = (float)(panelW - 12 * scale);
            ht.rowH = (float)lineH;
            ht.firstRowIndex = first;
            ht.rowCount = last - first;
            ht.glyphW = (float)((hud::kGlyphW + 1) * scale);
            ht.valid = true;

            // 逐行发布 '<' '>' 的像素位置。
            // 文字起点与逐行绘制时用的完全一致：
            //   px + pad + 4*scale
            // 字形步进 = (kGlyphW + 1) * scale（含 1 像素字距）。
            // 不用 textWidth 反推，因为它算的是整串宽度，取单字位置还得再减。
            const float textX = px + (float)(pad + 4 * scale);
            const int   vis   = last - first;
            for (int i = 0; i < vis && i < MenuHitTest::kRowsMax; ++i) {
                const int li = first + i;
                if (li < 0 || li >= (int)meta.size()) continue;
                const RowMeta& rm = meta[li];
                ht.style[i] = rm.style;
                const float step = ht.glyphW;
                if (rm.lessChar >= 0) ht.lessX[i] = textX + step * (float)rm.lessChar;
                if (rm.moreChar >= 0) ht.moreX[i] = textX + step * (float)rm.moreChar;
                if (rm.valueChar >= 0) ht.valueX[i] = textX + step * (float)rm.valueChar;
            }

            std::lock_guard<std::mutex> lk(menuMutex_);
            menuHitTest_ = ht;
        }

        // 滚动提示：上下还有内容时在面板边缘标箭头
        if (first > 0) {
            b.textShadow(px + (float)panelW - (float)(14 * scale),
                         py + (float)pad, "^^", scale, hud::kTextWarn);
        }
        if (last < (int)lines.size()) {
            b.textShadow(px + (float)panelW - (float)(14 * scale),
                         py + (float)panelH - (float)(lineH),
                         "vv", scale, hud::kTextWarn);
        }

        // 底部操作提示
        const char* hint = "UP/DOWN select   ENTER confirm   ESC close";
        if (st.screen == 3) {
            hint = "UP/DOWN select   LEFT/RIGHT adjust   ENTER act   ESC back";
        } else if (st.screen == 2) {
            if (st.worldMode == 1 || st.worldMode == 2) {
                hint = "TYPE name   BACKSPACE delete   ENTER ok   ESC cancel";
            } else if (st.worldMode == 3) {
                hint = "ENTER = copy   ESC = cancel";
            } else if (st.worldMode == 4) {
                hint = "ENTER = confirm DELETE (to recycle bin)   ESC = cancel";
            } else {
                hint = "ENTER play   N new   C copy   R rename   D delete   ESC close";
            }
        }
        const int hw = hud::textWidth(hint, scale);
        b.textShadow((fbw - hw) * 0.5f,
                     py + (float)panelH + (float)(8 * scale),
                     hint, scale, hud::kTextDim);

        // 错误 / 说明信息（红色），放在提示行下方
        if (st.worldMessage[0]) {
            const int mw = hud::textWidth(st.worldMessage, scale);
            b.textShadow((fbw - mw) * 0.5f,
                         py + (float)panelH + (float)(8 * scale + 16),
                         st.worldMessage, scale, hud::kTextWarn);
        }

        hudRenderer_.draw(b, fbw, fbh, atlasTex_);
    }

    // ---------------- 背包界面（渲染线程调用） ----------------
    // 布局：3 行背包 + 1 行快捷栏（中间留一条缝），每格 slot 像素见方。
    // 发布 36 格的命中矩形给主线程（与菜单同思路：布局只算一次）。
    // 工具耐久条：画在格子底部（满耐久不画，避免正常状态多一条线）。
    void drawDurabilityBar(hud::Builder& b, float sx, float sy, int slot, int scale,
                           uint8_t itemId, uint8_t dur) {
        if (!game::isTool(itemId)) return;
        const int maxD = game::maxDurabilityFor(itemId);
        if (maxD <= 0 || dur == 0 || dur >= maxD) return;
        const float barH = 2.0f * scale;
        const float barX = sx + scale;
        const float barY = sy + (float)slot - barH - scale;
        const float barW = (float)slot - 2.0f * scale;
        b.rect(barX, barY, barW, barH, hud::Color(0.0f, 0.0f, 0.0f, 0.85f));
        const float frac = (float)dur / (float)maxD;
        const hud::Color c = (frac > 0.5f) ? hud::Color(0.2f, 0.85f, 0.2f, 1.0f)
                            : (frac > 0.25f ? hud::Color(0.95f, 0.75f, 0.15f, 1.0f)
                                            : hud::Color(0.9f, 0.2f, 0.2f, 1.0f));
        b.rect(barX, barY, barW * frac, barH, c);
    }

    // 物品图标：方块画成等轴 3D 小立方体（顶面 / +Z / -X 三面可见，
    // 六面贴图与明暗取自 blocktable，与掉落物/世界里的方块一致）；
    // 工具不是方块，仍用平面图标。cx, cy 是格子中心，size 是格子边长。
    void drawItemIcon(hud::Builder& b, float cx, float cy, float size, uint8_t id) {
        if (id == world::kBlockAir) return;
        if (!game::isBlockItem(id)) {
            const int layer = game::itemIconLayer(id);
            const float ip = size * 0.075f;
            b.texRect(cx - size * 0.5f + ip, cy - size * 0.5f + ip,
                      size - ip * 2.0f, size - ip * 2.0f,
                      0.0f, 0.0f, 1.0f, 1.0f, (float)layer, hud::kWhite);
            return;
        }

        // 等轴投影：绕 Y 45°、绕 X 30°（从上往下看），正交投影到屏幕像素。
        // 屏幕 y 轴向下，所以 y' 取负。
        const float sc = 0.29f * size;
        auto project = [&](float x, float y, float z, float& outX, float& outY) {
            constexpr float kC45 = 0.70710678f;
            const float x1 = (x + z) * kC45;
            const float z1 = (-x + z) * kC45;
            const float y1 = y * 0.8660254f - z1 * 0.5f;
            outX = cx + x1 * sc;
            outY = cy - y1 * sc;
        };
        struct FaceCorner { float x, y, z, u, v; };
        struct IconFace {
            int blockFace;      // 与 chunkmesh faces[] 同序：0 +Y / 3 -X / 4 +Z
            float shade;
            FaceCorner c[4];
        };
        static constexpr IconFace kFaces[3] = {
            // +Y 顶面
            { 0, 1.0f, { { -1, 1, -1, 0, 0 }, { -1, 1,  1, 0, 1 },
                         {  1, 1,  1, 1, 1 }, {  1, 1, -1, 1, 0 } } },
            // +Z
            { 4, 0.8f, { { -1, -1, 1, 0, 1 }, {  1, -1, 1, 1, 1 },
                         {  1,  1, 1, 1, 0 }, { -1,  1, 1, 0, 0 } } },
            // -X
            { 3, 0.6f, { { -1, -1, -1, 1, 1 }, { -1, -1, 1, 0, 1 },
                         { -1,  1,  1, 0, 0 }, { -1,  1, -1, 1, 0 } } },
        };
        for (const IconFace& f : kFaces) {
            const float layer = (float)world::layerForFace(id, f.blockFace);
            const hud::Color col(f.shade, f.shade, f.shade, 1.0f);
            float px[4], py[4];
            for (int i = 0; i < 4; ++i) {
                project(f.c[i].x, f.c[i].y, f.c[i].z, px[i], py[i]);
            }
            b.texQuad(px[0], py[0], f.c[0].u, f.c[0].v,
                      px[1], py[1], f.c[1].u, f.c[1].v,
                      px[2], py[2], f.c[2].u, f.c[2].v,
                      px[3], py[3], f.c[3].u, f.c[3].v,
                      layer, col);
        }
    }

    void drawInventory(int fbw, int fbh) {
        InventoryOverlay st;
        {
            std::lock_guard<std::mutex> lk(inventoryMutex_);
            st = inventoryOverlay_;
        }
        if (!st.open) {
            InventoryHitTest ht;
            ht.valid = false;
            std::lock_guard<std::mutex> lk(inventoryMutex_);
            inventoryHitTest_ = ht;
            return;
        }

        hud::Builder b;
        const int scale = (fbh >= 900) ? 2 : 1;
        const int slot = 40 * scale;
        const int gap = 2 * scale;
        const int pad = 12 * scale;
        const int titleH = (hud::kGlyphH + 8) * scale;
        const int extraGap = 10 * scale;   // 背包与快捷栏之间的分隔
        const int gridW = 9 * slot + 8 * gap;
        const int gridH = 4 * slot + 3 * gap + extraGap;
        const int panelW = gridW + 2 * pad;
        const int panelH = gridH + 2 * pad + titleH;
        const float px = (fbw - panelW) * 0.5f;
        const float py = (fbh - panelH) * 0.5f;

        b.rect(0.0f, 0.0f, (float)fbw, (float)fbh,
               hud::Color(0.0f, 0.0f, 0.0f, 0.55f));
        b.rect(px, py, (float)panelW, (float)panelH,
               hud::Color(0.05f, 0.07f, 0.10f, 0.92f));
        b.border(px, py, (float)panelW, (float)panelH,
                 (float)(2 * scale), hud::kPanelEdge);

        const char* title = "INVENTORY";
        const int tw = hud::textWidth(title, scale);
        b.textShadow(px + (panelW - tw) * 0.5f, py + (float)pad,
                     title, scale, hud::kTextMain);

        const float gx = px + (float)pad;
        const float gy = py + (float)pad + (float)titleH;

        auto slotPos = [&](int idx, float& sx, float& sy) {
            if (idx < 9) {
                // 快捷栏：最下面一行
                sx = gx + idx * (slot + gap);
                sy = gy + 3 * (slot + gap) + extraGap;
            } else {
                const int b = idx - 9;
                const int r = b / 9;
                const int c = b % 9;
                sx = gx + c * (slot + gap);
                sy = gy + r * (slot + gap);
            }
        };

        InventoryHitTest ht;
        ht.valid = true;
        ht.w = (float)slot;
        ht.h = (float)slot;

        for (int i = 0; i < 36; ++i) {
            float sx = 0.0f, sy = 0.0f;
            slotPos(i, sx, sy);
            ht.x[i] = sx;
            ht.y[i] = sy;

            const bool sel = (i == st.selected);
            b.rect(sx, sy, (float)slot, (float)slot,
                   sel ? hud::kSlotBg : hud::kPanelBg);

            const uint8_t blk = st.ids[i];
            if (blk != world::kBlockAir) {
                drawItemIcon(b, sx + (float)slot * 0.5f, sy + (float)slot * 0.5f,
                             (float)slot, blk);
            }
            drawDurabilityBar(b, sx, sy, slot, scale, blk, st.durabilities[i]);
            if (sel) {
                b.border(sx, sy, (float)slot, (float)slot,
                         (float)(2 * scale), hud::kSlotSelect);
            } else {
                b.border(sx, sy, (float)slot, (float)slot,
                         (float)scale, hud::kPanelEdge);
            }
            const int cnt = (int)st.counts[i];
            if (cnt > 1) {
                char cbuf[8];
                std::snprintf(cbuf, sizeof(cbuf), "%d", cnt);
                const int cw = hud::textWidth(cbuf, scale);
                const int chh = hud::kGlyphH * scale;
                const float cx = sx + (float)slot - (float)(cw + 2 * scale);
                const float cy = sy + (float)slot - (float)(chh + 2 * scale);
                b.rect(cx - (float)scale, cy - (float)scale,
                       (float)(cw + 2 * scale), (float)(chh + 2 * scale),
                       hud::kNumPlate);
                b.textShadow(cx, cy, cbuf, scale, hud::kWhite);
            }
            if (i < 9) {
                const int numW = hud::textWidth("1", scale);
                const int numH = hud::kGlyphH * scale;
                b.rect(sx + scale, sy + scale,
                       (float)(numW + 2 * scale), (float)(numH + 2 * scale),
                       hud::kNumPlate);
                char num[2] = { (char)('1' + i), 0 };
                b.textShadow(sx + 2 * scale, sy + 2 * scale, num, scale, hud::kWhite);
            }
        }

        // 手持物跟随光标
        if (st.heldId != 0 && st.heldCount != 0) {
            const float ix = st.cursorX - (float)(slot * 0.5);
            const float iy = st.cursorY - (float)(slot * 0.5);
            drawItemIcon(b, st.cursorX, st.cursorY, (float)slot, st.heldId);
            drawDurabilityBar(b, ix, iy, slot, scale, st.heldId, st.heldDurability);
            char cbuf[8];
            std::snprintf(cbuf, sizeof(cbuf), "%d", (int)st.heldCount);
            b.textShadow(ix + (float)(slot - 16 * scale),
                         iy + (float)(slot - 10 * scale), cbuf, scale, hud::kWhite);
        }

        {
            std::lock_guard<std::mutex> lk(inventoryMutex_);
            inventoryHitTest_ = ht;
        }

        const char* hint = "LEFT click take/place   RIGHT click split   E/ESC close";
        const int hw = hud::textWidth(hint, scale);
        b.textShadow((fbw - hw) * 0.5f,
                     py + (float)panelH + (float)(8 * scale),
                     hint, scale, hud::kTextDim);

        hudRenderer_.draw(b, fbw, fbh, atlasTex_);
    }

    static constexpr int kMenuVisibleRows = 8;

    // 设置项名字/类型。与 game::menu.h 的 kSettingDefs 一一对应，
    // 但这里不复用那张表：渲染层不该依赖逻辑层的头，
    // 而且它只需要「名字 + 类型」两项，值走 HudState 快照。
    static const char* settingName(int i) {
        static const char* kNames[9] = {
            "Render Distance", "FPS Cap", "Mouse Sensitivity", "Volume", "Mute",
            "Show HUD", "VSync", "Back to Menu", "Close Menu",
        };
        return (i >= 0 && i < 9) ? kNames[i] : "";
    }
    // 0=Int 1=Float 2=Toggle 3=Action
    static int settingKind(int i) {
        static const int kKinds[9] = { 0, 0, 1, 1, 2, 2, 2, 3, 3 };
        return (i >= 0 && i < 9) ? kKinds[i] : 3;
    }

    // ---------------- 物品栏绘制（渲染线程调用） ----------------
    // 布局：屏幕底部居中，每格 slot 像素见方，格间距 gap。
    // 选中格用更亮的底 + 白色粗描边，与未选中格拉开对比。
    void drawHotbar(hud::Builder& b, const HudState& st, int fbw, int fbh, int scale) {
        const int n = st.hotbarSlots;
        if (n <= 0 || n > 9) return;

        const int slot = 40 * scale;          // 格子边长
        const int gap  = 2 * scale;           // 格间距
        const int barW = n * slot + (n - 1) * gap;
        const int barH = slot;

        // 底部留出提示行的高度，避免和「CLICK TO CAPTURE」重叠
        const float x0 = (fbw - barW) * 0.5f;
        const float y0 = fbh - (float)(barH + 26 * scale);

        for (int i = 0; i < n; ++i) {
            const float sx = x0 + i * (slot + gap);

            // 格子底
            const bool sel = (i == st.hotbarSelected);
            b.rect(sx, y0, (float)slot, (float)slot,
                   sel ? hud::kSlotBg : hud::kPanelBg);

            // 图标：方块画成 3D 小立方体，工具用平面图标。空格不画。
            const uint8_t blk = st.hotbarBlocks[i];
            if (blk != world::kBlockAir) {
                drawItemIcon(b, sx + (float)slot * 0.5f, y0 + (float)slot * 0.5f,
                             (float)slot, blk);
            }
            drawDurabilityBar(b, sx, y0, slot, scale, blk, st.hotbarDurability[i]);

            // 描边：选中格用白色粗边，其余用暗边
            if (sel) {
                b.border(sx, y0, (float)slot, (float)slot,
                         (float)(2 * scale), hud::kSlotSelect);
            } else {
                b.border(sx, y0, (float)slot, (float)slot,
                         (float)scale, hud::kPanelEdge);
            }

            // 左上角标序号（1-9），让数字键和格子对应关系一目了然。
            // 先铺一小块深色底：有图标的格子（草/土）背景是亮色贴图，
            // 直接叠数字会糊成一团看不清（实测第 1、2 格就是这样）。
            const int numW = hud::textWidth("1", scale);
            const int numH = hud::kGlyphH * scale;
            b.rect(sx + scale, y0 + scale,
                   (float)(numW + 2 * scale), (float)(numH + 2 * scale),
                   hud::kNumPlate);
            char num[2] = { (char)('1' + i), 0 };
            b.textShadow(sx + 2 * scale, y0 + 2 * scale, num, scale, hud::kWhite);

            // 右下角数量（>1 才显示，与 Minecraft 一致）
            const int cnt = (int)st.hotbarCounts[i];
            if (cnt > 1) {
                char cbuf[8];
                std::snprintf(cbuf, sizeof(cbuf), "%d", cnt);
                const int cw = hud::textWidth(cbuf, scale);
                const int chh = hud::kGlyphH * scale;
                const float cx = sx + (float)slot - (float)(cw + 2 * scale);
                const float cy = y0 + (float)slot - (float)(chh + 2 * scale);
                b.rect(cx - (float)scale, cy - (float)scale,
                       (float)(cw + 2 * scale), (float)(chh + 2 * scale),
                       hud::kNumPlate);
                b.textShadow(cx, cy, cbuf, scale, hud::kWhite);
            }
        }

        // ---- 生命值：快捷栏上方一排 10 颗心 ----
        // 每颗心 = 2 HP；半颗心 = 1 HP。7×6 点阵，缩放与 HUD 一致。
        {
            static const char* kHeart[6] = {
                "0110110",
                "1111111",
                "1111111",
                "0111110",
                "0011100",
                "0001000",
            };
            // 原来的 cell = scale 时心只有 7×6 逻辑像素，1080p 下约 14×12 像素，
            // 在 80px 的快捷栏格子旁边几乎看不清；放大到 2 倍（约 28×24 像素），
            // 3 倍又偏大，取 2 倍与快捷栏比例协调。
            const float cell = 2.0f * (float)scale;
            const float hw = 7.0f * cell;
            const float hh = 6.0f * cell;
            const float gapH = 2.0f * cell;
            const float hy = y0 - hh - 6.0f * scale;
            const hud::Color kFull(0.86f, 0.13f, 0.13f, 1.0f);
            const hud::Color kEmpty(0.16f, 0.16f, 0.18f, 0.92f);
            for (int h = 0; h < 10; ++h) {
                const float hx = x0 + h * (hw + gapH);
                const float hp = st.health - h * 2.0f;
                for (int ry = 0; ry < 6; ++ry) {
                    for (int rx = 0; rx < 7; ++rx) {
                        if (kHeart[ry][rx] != '1') continue;
                        const bool leftHalf = (rx < 4);
                        const hud::Color& c = (hp >= 2.0f || (hp >= 1.0f && leftHalf))
                                                  ? kFull
                                                  : kEmpty;
                        b.rect(hx + rx * cell, hy + ry * cell, cell, cell, c);
                    }
                }
            }
        }
    }

public:
    // ---------------- 菜单覆盖层（主线程写，渲染线程读） ----------------
    void setMenuOverlay(const MenuOverlay& m) {
        std::lock_guard<std::mutex> lk(menuMutex_);
        menuOverlay_ = m;
    }
    bool menuVisible() const {
        std::lock_guard<std::mutex> lk(menuMutex_);
        return menuOverlay_.screen != 0;
    }

    // 主线程调用：取最近一帧绘制时发布的菜单行矩形，用于鼠标命中测试。
    // 没有画过菜单时返回 valid=false，调用方据此跳过命中测试。
    MenuHitTest menuHitTest() const {
        std::lock_guard<std::mutex> lk(menuMutex_);
        return menuHitTest_;
    }

    // ---------------- 背包覆盖层（主线程写，渲染线程读） ----------------
    void setInventoryOverlay(const InventoryOverlay& inv) {
        std::lock_guard<std::mutex> lk(inventoryMutex_);
        inventoryOverlay_ = inv;
    }
    InventoryHitTest inventoryHitTest() const {
        std::lock_guard<std::mutex> lk(inventoryMutex_);
        return inventoryHitTest_;
    }

    // ---------------- 掉落物快照（主线程写，渲染线程读） ----------------
    void setDrops(const std::vector<DropView>& d) {
        std::lock_guard<std::mutex> lk(dropMutex_);
        drops_ = d;
    }

    // ---------------- HUD ----------------
    // 主线程调用：把要显示的数据交给渲染线程。渲染器只画，不取数。
    void setHudState(const HudState& s) {
        std::lock_guard<std::mutex> lk(hudMutex_);
        hudState_ = s;
    }

    // 主线程调用：HUD 显示开关（独立于 HudState，setHudState 不会覆盖它）
    bool toggleHud() {
        const bool v = !hudVisible_.load(std::memory_order_relaxed);
        hudVisible_.store(v, std::memory_order_relaxed);
        return v;
    }
    bool hudEnabled() const { return hudVisible_.load(std::memory_order_relaxed); }
    void setHudEnabled(bool v) { hudVisible_.store(v, std::memory_order_relaxed); }

    // 主线程调用：体积云开关（--noclouds / gctl clouds）
    bool toggleClouds() {
        const bool v = !cloudsEnabled_.load(std::memory_order_relaxed);
        cloudsEnabled_.store(v, std::memory_order_relaxed);
        return v;
    }
    bool cloudsEnabled() const { return cloudsEnabled_.load(std::memory_order_relaxed); }
    void setCloudsEnabled(bool v) { cloudsEnabled_.store(v, std::memory_order_relaxed); }

private:

    void processCaptures(int fbw, int fbh) {
        std::deque<CaptureRequest> todo;
        {
            std::lock_guard<std::mutex> lk(captureMutex_);
            if (captureQueue_.empty()) return;
            todo.swap(captureQueue_);
        }

        std::vector<CaptureResult> results;
        for (const auto& req : todo) {
            CaptureResult r;
            r.id = req.id;
            r.path = req.path;
            r.width = fbw;
            r.height = fbh;
            r.frame = frameNo_.load();
            r.ok = savePng(req.path, fbw, fbh, &r.pixels);
            results.push_back(std::move(r));
        }

        std::lock_guard<std::mutex> lk(captureDoneMutex_);
        for (auto& r : results) captureDone_.push_back(std::move(r));
    }

    // 回读并写 PNG（仅在渲染线程调用）
    static bool savePng(const std::string& path, int w, int h,
                        std::vector<unsigned char>* outFlipped = nullptr) {
        if (w <= 0 || h <= 0) return false;
        if (!s_pngWriter) return false;

        std::vector<unsigned char> rgb((size_t)w * h * 3);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());

        // OpenGL 原点在左下，PNG 需要左上，逐行翻转
        std::vector<unsigned char> flipped((size_t)w * h * 3);
        const size_t rowBytes = (size_t)w * 3;
        for (int y = 0; y < h; ++y) {
            std::memcpy(&flipped[(size_t)y * rowBytes],
                        &rgb[(size_t)(h - 1 - y) * rowBytes], rowBytes);
        }

        // 确保目录存在
        ::CreateDirectoryA(paths::kShotsDir, nullptr);
        const size_t slash = path.find_last_of("/\\");
        if (slash != std::string::npos) {
            ::CreateDirectoryA(path.substr(0, slash).c_str(), nullptr);
        }

        const bool ok = s_pngWriter(path.c_str(), w, h, flipped.data(), (int)rowBytes);
        // 自校验需要与 PNG 内容一致的像素，直接回传，免去再从磁盘读一次
        if (ok && outFlipped) *outFlipped = std::move(flipped);
        return ok;
    }
    static PngWriter s_pngWriter;

public:
    // 帧率上限（默认 120，与显示器刷新率无关，行为确定）
    void setFpsCap(double cap) { if (cap > 1.0) fpsCap_ = cap; }

private:
    // 主线程：窗口 framebuffer 尺寸变化回调。
    // GLFW 规定它只能在主线程执行，所以在这里更新原子量是安全的；
    // 渲染线程下一帧就能读到新值。
    static void onFramebufferSize(GLFWwindow* w, int width, int height) {
        auto* self = static_cast<Renderer*>(glfwGetWindowUserPointer(w));
        if (!self) return;
        if (width > 0 && height > 0) {
            self->fbW_.store(width, std::memory_order_relaxed);
            self->fbH_.store(height, std::memory_order_relaxed);
        }
    }

    GLFWwindow* window_ = nullptr;
    // 60 fps 约 16.7ms/帧，120 fps 约 8.33ms/帧。原先定 240 fps（4.17ms），
    // 对这台机器意味着一整帧的预算只有 4ms——主循环任何一次 5ms 的抖动
    // 都会直接掉一帧。而 240 与 120 在视觉上几乎无法分辨，把预算翻倍
    // 换来的裕度远比多出来的 120 帧有用。需要时可 --fps 覆盖。
    double fpsCap_ = 120.0;
    int width_ = 0;
    int height_ = 0;

    // 主线程写入、渲染线程读取的 framebuffer 尺寸。
    // 分离出来是因为 glfwGetFramebufferSize 只能主线程调（GLFW 3.4 文档）。
    std::atomic<int> fbW_{0};
    std::atomic<int> fbH_{0};

    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> ready_{false};
    std::atomic<float> fps_{0.0f};
    std::atomic<long long> frameNo_{0};
    std::atomic<long long> idleFrames_{0};

    mutable std::mutex stateMutex_;
    ViewParams view_;
    render::RenderConfig renderCfg_;   // 渲染距离 + 派生雾距/远平面
    float  spinBaseAngle_ = 0.0f;
    double spinBaseTime_ = 0.0;
    float  spinSpeed_ = 45.0f;

    std::mutex captureMutex_;
    std::deque<CaptureRequest> captureQueue_;

    std::mutex captureDoneMutex_;
    std::deque<CaptureResult> captureDone_;

    GLuint program_ = 0;
    GLuint vao_ = 0;
    GLuint vbo_ = 0;
    GLuint groundVao_ = 0;   // 已废弃：地面改由 chunk 系统提供
    GLuint groundVbo_ = 0;
    GLsizei groundVertexCount_ = 0;

    // ---------------- 纹理数组 ----------------
    GLuint atlasTex_ = 0;
    std::mutex atlasMutex_;
    std::vector<TextureData> atlasPending_;
    bool atlasDirty_ = false;

    // chunk 着色器
    GLuint chunkProgram_ = 0;
    GLint chunkUModel_ = -1;
    GLint chunkUView_ = -1;
    GLint chunkUProj_ = -1;
    GLint chunkUAtlas_ = -1;
    GLint chunkUFogColor_ = -1;
    GLint chunkUFogStart_ = -1;
    GLint chunkUFogEnd_ = -1;
    GLint chunkUEyePos_ = -1;

    // ---------------- Chunk GPU 资源 ----------------
    struct ChunkGpu {
        GLuint vao = 0;
        GLuint vbo = 0;
        GLsizei vertexCount = 0;
        uint32_t version = 0;
        // 世界坐标包围盒（视锥剔除用）。上传时算一次并缓存，
        // 不能在每帧遍历 2044 个 chunk 顶点去重算——那是 O(顶点数)。
        glm::vec3 bbMin{ 0.0f };
        glm::vec3 bbMax{ 0.0f };
    };

public:
    // 主线程调用（start 之前）：提供裂纹贴图（destroy_stage_0..9）
    void setCrackTextures(std::vector<TextureData> texs) {
        std::lock_guard<std::mutex> lk(crackTexMutex_);
        crackTexPending_ = std::move(texs);
    }

    // 主线程调用（start 之前）：提供贴图数据，渲染线程创建上下文后上传
    void setAtlas(std::vector<TextureData> texs) {
        std::lock_guard<std::mutex> lk(atlasMutex_);
        atlasPending_ = std::move(texs);
        atlasDirty_ = true;
    }

private:
    // 渲染线程调用：把待上传的贴图做成 GL_TEXTURE_2D_ARRAY
    bool uploadAtlasLocked() {
        std::vector<TextureData> texs;
        {
            std::lock_guard<std::mutex> lk(atlasMutex_);
            if (!atlasDirty_ || atlasPending_.empty()) {
                LOG_WARN << "没有待上传的贴图";
                return true;
            }
            texs = atlasPending_;
            atlasDirty_ = false;
        }

        LOG_INFO << "开始创建纹理数组，层数=" << (int)texs.size();

        const int layers = (int)texs.size();
        const int w = texs[0].width;
        const int h = texs[0].height;

        // 所有层必须同尺寸，否则 glTexSubImage3D 会写错
        for (const auto& t : texs) {
            if (t.width != w || t.height != h) {
                LOG_ERROR << "贴图尺寸不一致: " << t.name << " " << t.width << "x"
                          << t.height << " vs " << w << "x" << h;
                return false;
            }
            if (t.pixels.size() != (size_t)w * h * 4) {
                LOG_ERROR << "贴图像素数据大小不符: " << t.name << " 期望 "
                          << (size_t)w * h * 4 << " 实际 " << t.pixels.size();
                return false;
            }
        }

        if (atlasTex_) glDeleteTextures(1, &atlasTex_);
        glGenTextures(1, &atlasTex_);
        glBindTexture(GL_TEXTURE_2D_ARRAY, atlasTex_);

        // 16x16 贴图，4 级 mipmap 足够（16->8->4->2->1 需要 5 级，取 5）
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, 5, GL_RGBA8, w, h, layers);

        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (int i = 0; i < layers; ++i) {
            glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, i, w, h, 1,
                            GL_RGBA, GL_UNSIGNED_BYTE, texs[i].pixels.data());
        }

        // 像素风必须用最近邻，否则会被插值糊掉
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);

        LOG_INFO << "纹理数组: " << layers << " 层 " << w << "x" << h;
        return true;
    }

private:

public:
    // 工作线程调用：投递一块已算好的网格，由渲染线程上传。
    //
    // 按 chunk 位置**去重**：同一个 chunk 在队列里只保留最新版本。
    //
    // 为什么必须去重：跨 chunk 边缘面剔除引入邻居标脏后，一个 chunk 会被
    // 反复重建（首次铺满 R=12 实测平均 5.42 次/chunk，共 11025 次结果）。
    // 若全部追加进队列，而渲染侧每帧只消费 kUploadBudgetPerFrame=2 个，
    // 队列会积压到 9000+ 项，要十几秒才排空——画面长时间残缺，
    // 而且排在前面的都是过期的中间版本，上传了也会被后来的覆盖。
    //
    // 去重后队列长度上限就是 chunk 数，且每个 chunk 只上传最终版本。
    void submitMesh(world::MeshResult&& result) {
        std::lock_guard<std::mutex> lk(uploadMutex_);
        auto it = uploadMap_.find(result.pos);
        if (it != uploadMap_.end()) {
            // 已排队：替换成新版本，队列长度不变
            it->second = std::move(result);
            replacedUploads_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        uploadMap_.emplace(result.pos, std::move(result));
        uploadPending_.fetch_add(1, std::memory_order_relaxed);
    }

    // 统计：当前 chunk 数 / 待上传数 / 总顶点数
    int chunkGpuCount() const { return chunkGpuCount_.load(); }
    // 本帧实际提交的 chunk 数（视锥剔除之后）。与 chunkGpuCount 对比可看出剔除率。
    int drawnChunks() const { return drawnChunks_.load(); }
    int uploadPending() const { return uploadPending_.load(); }
    long long totalVertices() const { return totalVertices_.load(); }
    // draw 阶段耗时（毫秒）的逐帧平滑值。供 HUD 显示，主线程读。
    float drawMs() const { return drawMsEma_.load(std::memory_order_relaxed); }
    long long uploadedChunks() const { return uploaded_.load(); }
    long long skippedUploads() const { return skipped_.load(); }
    long long replacedUploads() const { return replacedUploads_.load(); }
    long long emptyDropped() const { return emptyDropped_.load(); }

public:
    // 主线程调用：请求卸载某 chunk 的 GPU 资源。
    // 不直接在此删除（可能不在渲染线程），而是入队由渲染线程处理。
    // 同时登记到 deadPositions_，让已经在队列里的过期 MeshResult 被丢弃，
    // 避免「卸载后又收到旧网格」导致显存泄漏。
    void requestUnload(const world::ChunkPos& pos) {
        std::lock_guard<std::mutex> lk(unloadMutex_);
        unloadQueue_.push_back(pos);
        unloadPending_.fetch_add(1, std::memory_order_relaxed);
    }

    // 主线程调用：某 chunk 被重新加载了。
    // 必须在这里立刻清掉「已卸载」标记，不能等到上传时才清——
    // 因为 processUploads 是先查 isDead 再 revive，若标记还在，
    // 该 chunk 重新加载后的第一次（也是唯一一次）上传会被直接丢弃，
    // 之后 dirty 已清、不再产生上传，网格永远建不起来，地面就消失了。
    void requestLoad(const world::ChunkPos& pos) {
        std::lock_guard<std::mutex> lk(deadMutex_);
        deadPositions_.erase(pos);
    }

    int unloadPending() const { return unloadPending_.load(); }
    long long unloadedChunkCount() const { return unloadedChunks_.load(); }

private:
    // 渲染线程调用：处理卸载队列
    void processUnloads() {
        std::deque<world::ChunkPos> todo;
        {
            std::lock_guard<std::mutex> lk(unloadMutex_);
            if (unloadQueue_.empty()) return;
            todo.swap(unloadQueue_);
            unloadPending_.store(0, std::memory_order_relaxed);
        }

        for (const auto& pos : todo) {
            auto it = chunkGpu_.find(pos);
            if (it != chunkGpu_.end()) {
                if (it->second.vao) glDeleteVertexArrays(1, &it->second.vao);
                if (it->second.vbo) glDeleteBuffers(1, &it->second.vbo);
                chunkGpu_.erase(it);
                unloadedChunks_.fetch_add(1, std::memory_order_relaxed);
            }
            // 登记已卸载：后续若还有该 pos 的过期待上传网格，直接丢弃
            {
                std::lock_guard<std::mutex> lk(deadMutex_);
                deadPositions_.insert(pos);
            }
        }

        // 刷新统计
        long long total = 0;
        for (auto& kv : chunkGpu_) total += kv.second.vertexCount;
        totalVertices_.store(total);
        chunkGpuCount_.store((int)chunkGpu_.size());
    }

    // 渲染线程上传前检查：该 chunk 是否已被卸载
    bool isDead(const world::ChunkPos& pos) {
        std::lock_guard<std::mutex> lk(deadMutex_);
        return deadPositions_.count(pos) > 0;
    }

    // chunk 被重新加载时清除「已卸载」标记
    void revive(const world::ChunkPos& pos) {
        std::lock_guard<std::mutex> lk(deadMutex_);
        deadPositions_.erase(pos);
    }

private:    // 渲染线程调用：从队列取出若干块并上传（每帧限量，避免卡顿）
    void processUploads(int maxChunks, double budgetMs) {
        // 注意：空网格（一个方块都没有的 chunk）不消耗预算。
        // 它们占加载范围的绝大多数——R=16 时 26301 个 chunk 里 22582 个是空的。
        // 空网格不需要 VAO/VBO，直接丢弃即可，不占时间也不占块数。
        //
        // 时间预算用 steady_clock 实测：每传一块后检查累计耗时，
        // 超过 budgetMs 就停，把剩余时间留给 draw/HUD/swap。
        const auto tBudgetStart = std::chrono::steady_clock::now();
        int uploadedThisFrame = 0;
        while (uploadedThisFrame < maxChunks) {
            world::MeshResult job;
            {
                std::lock_guard<std::mutex> lk(uploadMutex_);
                // 队列空了要用 break 而不是 return：后面还有统计重算，
                // return 会让 totalVertices_/chunkGpuCount_ 停在旧值上
                // （改方块后最后一次上传刚好把队列清空，统计就永远不更新）。
                if (uploadMap_.empty()) break;
                // 玩家编辑过的 chunk 插队到最前：每帧只有 2 个上传预算，
                // 新加载的几千个 chunk 不能把「刚放下的方块」挤到队尾
                // （实测要等 Vertices 稳定方块才出现）。
                auto it = std::min_element(uploadMap_.begin(), uploadMap_.end(),
                    [](const auto& a, const auto& b) {
                        if (a.second.playerEdited != b.second.playerEdited)
                            return a.second.playerEdited;   // true 排在前面
                        return false;                        // 同级保持插入顺序
                    });
                job = std::move(it->second);
                uploadMap_.erase(it);
                uploadPending_.fetch_sub(1, std::memory_order_relaxed);
            }

            // 该 chunk 已被卸载：丢弃这次上传，避免为不存在的 chunk 建 GPU 资源。
            // 注意：重新加载时由 requestLoad() 清标记，不能在这里补清。
            if (isDead(job.pos)) {
                skipped_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            // 空网格：不建 GPU 资源、不占预算。
            // 若之前有网格（比如方块被挖空），要把旧的 GPU 资源释放掉。
            if (job.vertices.empty()) {
                auto old = chunkGpu_.find(job.pos);
                if (old != chunkGpu_.end()) {
                    if (old->second.vao) glDeleteVertexArrays(1, &old->second.vao);
                    if (old->second.vbo) glDeleteBuffers(1, &old->second.vbo);
                    chunkGpu_.erase(old);
                    chunkGpuCount_.store((int)chunkGpu_.size());
                }
                emptyDropped_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            auto& gpu = chunkGpu_[job.pos];
            if (gpu.version > job.version) {
                // 已有更新的版本，丢弃这次过期的结果
                skipped_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            ++uploadedThisFrame;

            const GLsizeiptr bytes = (GLsizeiptr)(job.vertices.size() * sizeof(float));
            if (gpu.vao == 0) {
                glGenVertexArrays(1, &gpu.vao);
                glGenBuffers(1, &gpu.vbo);
                glBindVertexArray(gpu.vao);
                glBindBuffer(GL_ARRAY_BUFFER, gpu.vbo);
                // 顶点格式：pos(3) + uv(2) + layer(1) + light(1) = 7 float
                constexpr GLsizei stride = 7 * sizeof(float);
                glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void*)0);
                glEnableVertexAttribArray(0);
                glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride,
                                      (void*)(3 * sizeof(float)));
                glEnableVertexAttribArray(1);
                glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, stride,
                                      (void*)(5 * sizeof(float)));
                glEnableVertexAttribArray(2);
                glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, stride,
                                      (void*)(6 * sizeof(float)));
                glEnableVertexAttribArray(3);
            } else {
                glBindVertexArray(gpu.vao);
                glBindBuffer(GL_ARRAY_BUFFER, gpu.vbo);
            }

            glBufferData(GL_ARRAY_BUFFER, bytes, job.vertices.data(), GL_DYNAMIC_DRAW);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glBindVertexArray(0);

            gpu.vertexCount = (GLsizei)(job.vertices.size() / 7);
            gpu.version = job.version;

            // 顺便算世界坐标包围盒（顶点已是世界坐标，pos 在前 3 个 float）。
            // 在这里算而不是每帧算：每次上传只算一次 O(顶点数)，
            // 而剔除每帧要读 2044 个盒子，缓存下来才划算。
            if (!job.vertices.empty()) {
                glm::vec3 mn(job.vertices[0], job.vertices[1], job.vertices[2]);
                glm::vec3 mx = mn;
                for (size_t v = 0; v + 6 < job.vertices.size(); v += 7) {
                    mn.x = std::min(mn.x, job.vertices[v + 0]);
                    mn.y = std::min(mn.y, job.vertices[v + 1]);
                    mn.z = std::min(mn.z, job.vertices[v + 2]);
                    mx.x = std::max(mx.x, job.vertices[v + 0]);
                    mx.y = std::max(mx.y, job.vertices[v + 1]);
                    mx.z = std::max(mx.z, job.vertices[v + 2]);
                }
                // 外扩一点点：顶点正好落在平面上时，浮点误差可能让
                // positive-vertex 判定把它误剔掉，边缘会闪一行像素。
                const float eps = 0.01f;
                gpu.bbMin = mn - glm::vec3(eps);
                gpu.bbMax = mx + glm::vec3(eps);
            }
            uploaded_.fetch_add(1, std::memory_order_relaxed);

            // 时间预算检查：每传完一块就测一次，超 5ms 立刻停。
            // 用「传完后」检查而非「传之前」：至少保证每帧有进展，
            // 且下一块哪怕超一点也只是多几毫秒，不会卡死。
            const double spent = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - tBudgetStart).count();
            if (spent >= budgetMs) break;
        }

        // 重算总量统计（chunk 数量少，直接遍历即可）
        long long total = 0;
        for (auto& kv : chunkGpu_) total += kv.second.vertexCount;
        totalVertices_.store(total);
        chunkGpuCount_.store((int)chunkGpu_.size());
    }

    // 渲染线程调用：画所有 chunk（使用纹理数组着色器）
    void drawChunks(const glm::mat4& view, const glm::mat4& projection,
                    const glm::vec3& eye, const glm::vec3& fogColor,
                    const render::RenderConfig& cfg) {
        if (!chunkProgram_ || !atlasTex_) return;

        glUseProgram(chunkProgram_);
        const glm::mat4 identity(1.0f);
        glUniformMatrix4fv(chunkUModel_, 1, GL_FALSE, glm::value_ptr(identity));
        glUniformMatrix4fv(chunkUView_, 1, GL_FALSE, glm::value_ptr(view));
        glUniformMatrix4fv(chunkUProj_, 1, GL_FALSE, glm::value_ptr(projection));
        glUniform3fv(chunkUFogColor_, 1, glm::value_ptr(fogColor));
        glUniform1f(chunkUFogStart_, cfg.fogStart);
        glUniform1f(chunkUFogEnd_, cfg.fogEnd);
        glUniform3f(chunkUEyePos_, eye.x, eye.y, eye.z);

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D_ARRAY, atlasTex_);
        glUniform1i(chunkUAtlas_, 0);

        // 视锥剔除：只提交可能可见的 chunk。
        // 实测（R=16，2044 个非空 chunk）：不做剔除时每帧 2044 次 draw call，
        // 帧时 4.7ms；剔除后大幅下降，因为背对相机的那一半根本不用提交。
        const cull::Frustum frustum = cull::fromViewProj(projection * view);
        const bool doCull = cullEnabled_.load(std::memory_order_relaxed);
        int drawn = 0;
        for (auto& kv : chunkGpu_) {
            const ChunkGpu& g = kv.second;
            if (g.vao == 0 || g.vertexCount == 0) continue;
            if (doCull && !cull::aabbVisible(frustum, g.bbMin, g.bbMax)) continue;
            glBindVertexArray(g.vao);
            glDrawArrays(GL_TRIANGLES, 0, g.vertexCount);
            ++drawn;
        }
        glBindVertexArray(0);
        drawnChunks_.store(drawn, std::memory_order_relaxed);
    }

    // 渲染线程调用：画掉落物小立方体（复用 chunk 纹理数组着色器）。
    // 顶点每帧在 CPU 生成（数量少），动态 VBO 上传。
    void drawDrops(const glm::mat4& view, const glm::mat4& projection,
                   const glm::vec3& eye, const glm::vec3& fogColor,
                   const render::RenderConfig& cfg) {
        if (!chunkProgram_ || !atlasTex_ || !dropVao_ || !dropVbo_) return;
        std::vector<DropView> ds;
        {
            std::lock_guard<std::mutex> lk(dropMutex_);
            ds = drops_;
        }
        if (ds.empty()) return;

        std::vector<float> verts;
        verts.reserve(ds.size() * 36 * 7);

        for (const DropView& d : ds) {
            if (d.id == 0 || d.scale <= 0.02f) continue;
            const float h = 0.125f * d.scale;   // 边长 0.25 的一半 × 拾取缩放
            const float bob = std::sin(d.age * 2.2f) * 0.04f;
            const float cy = d.y + 0.125f + bob;
            const float ang = d.age * 1.8f;
            const float cs = std::cos(ang);
            const float sn = std::sin(ang);
            auto push = [&](float x, float y, float z, float u, float v, float layer) {
                const float rx = x * cs - z * sn;
                const float rz = x * sn + z * cs;
                verts.push_back(d.x + rx);
                verts.push_back(cy + y);
                verts.push_back(d.z + rz);
                verts.push_back(u);
                verts.push_back(v);
                verts.push_back(layer);
                verts.push_back(1.0f);   // 掉落物不做 AO，保持全亮
            };
            const float x0 = -h, x1 = h, y0 = -h, y1 = h, z0 = -h, z1 = h;
            for (int f = 0; f < 6; ++f) {
                // 方块掉落物按方块自身的六面贴图渲染（草方块：顶草、底土、侧面草边）；
                // 工具不是方块，六个面仍用图标层。
                const float layer = (float)(game::isTool(d.id)
                                                ? game::itemIconLayer(d.id)
                                                : world::layerForFace(d.id, f));
                switch (f) {
                    case 0:
                        push(x0, y1, z0, 0.0f, 0.0f, layer);
                        push(x0, y1, z1, 0.0f, 1.0f, layer);
                        push(x1, y1, z1, 1.0f, 1.0f, layer);
                        push(x1, y1, z1, 1.0f, 1.0f, layer);
                        push(x1, y1, z0, 1.0f, 0.0f, layer);
                        push(x0, y1, z0, 0.0f, 0.0f, layer);
                        break;
                    case 1:
                        push(x0, y0, z0, 0.0f, 1.0f, layer);
                        push(x1, y0, z0, 1.0f, 1.0f, layer);
                        push(x1, y0, z1, 1.0f, 0.0f, layer);
                        push(x1, y0, z1, 1.0f, 0.0f, layer);
                        push(x0, y0, z1, 0.0f, 0.0f, layer);
                        push(x0, y0, z0, 0.0f, 1.0f, layer);
                        break;
                    case 2:
                        push(x1, y0, z1, 1.0f, 1.0f, layer);
                        push(x1, y0, z0, 0.0f, 1.0f, layer);
                        push(x1, y1, z0, 0.0f, 0.0f, layer);
                        push(x1, y1, z0, 0.0f, 0.0f, layer);
                        push(x1, y1, z1, 1.0f, 0.0f, layer);
                        push(x1, y0, z1, 1.0f, 1.0f, layer);
                        break;
                    case 3:
                        push(x0, y0, z0, 1.0f, 1.0f, layer);
                        push(x0, y0, z1, 0.0f, 1.0f, layer);
                        push(x0, y1, z1, 0.0f, 0.0f, layer);
                        push(x0, y1, z1, 0.0f, 0.0f, layer);
                        push(x0, y1, z0, 1.0f, 0.0f, layer);
                        push(x0, y0, z0, 1.0f, 1.0f, layer);
                        break;
                    case 4:
                        push(x0, y0, z1, 0.0f, 1.0f, layer);
                        push(x1, y0, z1, 1.0f, 1.0f, layer);
                        push(x1, y1, z1, 1.0f, 0.0f, layer);
                        push(x1, y1, z1, 1.0f, 0.0f, layer);
                        push(x0, y1, z1, 0.0f, 0.0f, layer);
                        push(x0, y0, z1, 0.0f, 1.0f, layer);
                        break;
                    default:
                        push(x1, y0, z0, 0.0f, 1.0f, layer);
                        push(x0, y0, z0, 1.0f, 1.0f, layer);
                        push(x0, y1, z0, 1.0f, 0.0f, layer);
                        push(x0, y1, z0, 1.0f, 0.0f, layer);
                        push(x1, y1, z0, 0.0f, 0.0f, layer);
                        push(x1, y0, z0, 0.0f, 1.0f, layer);
                        break;
                }
            }
        }
        if (verts.empty()) return;

        glUseProgram(chunkProgram_);
        const glm::mat4 identity(1.0f);
        glUniformMatrix4fv(chunkUModel_, 1, GL_FALSE, glm::value_ptr(identity));
        glUniformMatrix4fv(chunkUView_, 1, GL_FALSE, glm::value_ptr(view));
        glUniformMatrix4fv(chunkUProj_, 1, GL_FALSE, glm::value_ptr(projection));
        glUniform3fv(chunkUFogColor_, 1, glm::value_ptr(fogColor));
        glUniform1f(chunkUFogStart_, cfg.fogStart);
        glUniform1f(chunkUFogEnd_, cfg.fogEnd);
        glUniform3f(chunkUEyePos_, eye.x, eye.y, eye.z);

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D_ARRAY, atlasTex_);
        glUniform1i(chunkUAtlas_, 0);

        glBindVertexArray(dropVao_);
        glBindBuffer(GL_ARRAY_BUFFER, dropVbo_);
        glBufferData(GL_ARRAY_BUFFER,
                     (GLsizeiptr)(verts.size() * sizeof(float)),
                     verts.data(), GL_DYNAMIC_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(verts.size() / 7));
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindVertexArray(0);
    }

    // 云层深度纹理/FBO：尺寸随窗口变化重建
    void ensureCloudDepth(int w, int h) {
        if (w <= 0 || h <= 0) return;
        if (cloudDepthFbo_ && cloudDepthW_ == w && cloudDepthH_ == h) return;
        if (cloudDepthFbo_) { glDeleteFramebuffers(1, &cloudDepthFbo_); cloudDepthFbo_ = 0; }
        if (cloudDepthTex_) { glDeleteTextures(1, &cloudDepthTex_); cloudDepthTex_ = 0; }
        glGenTextures(1, &cloudDepthTex_);
        glBindTexture(GL_TEXTURE_2D, cloudDepthTex_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, w, h, 0,
                     GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);

        glGenFramebuffers(1, &cloudDepthFbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, cloudDepthFbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D,
                               cloudDepthTex_, 0);
        glDrawBuffer(GL_NONE);
        glReadBuffer(GL_NONE);
        const GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (st != GL_FRAMEBUFFER_COMPLETE) {
            LOG_WARN << "云层深度 FBO 不完整: 0x" << std::hex << (int)st << std::dec;
            glDeleteFramebuffers(1, &cloudDepthFbo_); cloudDepthFbo_ = 0;
            glDeleteTextures(1, &cloudDepthTex_); cloudDepthTex_ = 0;
            return;
        }
        cloudDepthW_ = w;
        cloudDepthH_ = h;
    }

    // 渲染线程调用：体积云全屏 pass（ray-march）。
    void renderClouds(const glm::mat4& view, const glm::mat4& projection,
                      const glm::vec3& eye, const glm::vec3& fogColor,
                      double time, int fbw, int fbh) {
        if (!cloudProgram_ || !cloudsEnabled_.load(std::memory_order_relaxed)) return;
        ensureCloudDepth(fbw, fbh);
        if (!cloudDepthFbo_) return;

        // 把当前场景深度拷到纹理：云层据此判断被地形遮挡还是在地形前方
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, cloudDepthFbo_);
        glBlitFramebuffer(0, 0, fbw, fbh, 0, 0, fbw, fbh,
                          GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);

        glUseProgram(cloudProgram_);
        const glm::mat4 invVP = glm::inverse(projection * view);
        glUniformMatrix4fv(cloudUInvVP_, 1, GL_FALSE, glm::value_ptr(invVP));
        glUniform3f(cloudUCamPos_, eye.x, eye.y, eye.z);
        glUniform3fv(cloudUFogColor_, 1, glm::value_ptr(fogColor));
        glUniform1f(cloudUTime_, (float)std::fmod(time, 3600.0));
        glUniform1f(cloudUBase_, kCloudBaseY);
        glUniform1f(cloudUTop_, kCloudTopY);
        glUniform1f(cloudUMaxDist_, kCloudMaxDist);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, cloudDepthTex_);
        glUniform1i(cloudUDepth_, 0);

        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glBindVertexArray(cloudVao_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
        glDisable(GL_BLEND);
        glEnable(GL_CULL_FACE);
        glEnable(GL_DEPTH_TEST);
    }

    // 渲染线程调用：在目标方块上叠加挖掘裂纹。
    // 进度 0 不画；进度 >0 时把裂纹立方体略放大 0.002 并平移 -0.001，
    // 覆盖目标方块六面，避免与方块表面 z-fighting。
    void drawCrackOverlay(const glm::mat4& view, const glm::mat4& projection) {
        if (!crackProgram_ || !crackTex_) return;
        HudState st;
        {
            std::lock_guard<std::mutex> lk(hudMutex_);
            st = hudState_;
        }
        if (st.miningProgress <= 0.001f || !st.pickValid) return;

        glUseProgram(crackProgram_);
        glm::mat4 m(1.0f);
        m = glm::translate(m, glm::vec3((float)st.pickX - 0.001f,
                                        (float)st.pickY - 0.001f,
                                        (float)st.pickZ - 0.001f));
        m = glm::scale(m, glm::vec3(1.002f));
        glUniformMatrix4fv(crackUModel_, 1, GL_FALSE, glm::value_ptr(m));
        glUniformMatrix4fv(crackUView_, 1, GL_FALSE, glm::value_ptr(view));
        glUniformMatrix4fv(crackUProj_, 1, GL_FALSE, glm::value_ptr(projection));
        glUniform1f(crackUStage_, st.miningProgress * (float)crack::kStageCount);

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D_ARRAY, crackTex_);
        glUniform1i(crackUCrack_, 0);

        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDepthFunc(GL_LEQUAL);
        glDisable(GL_CULL_FACE);
        glBindVertexArray(crackVao_);
        glDrawArrays(GL_TRIANGLES, 0, crack::kVertexCount);
        glBindVertexArray(0);
        glEnable(GL_CULL_FACE);
        glDepthFunc(GL_LESS);
        glDisable(GL_BLEND);
    }

    void destroyChunks() {
        for (auto& kv : chunkGpu_) {
            if (kv.second.vao) glDeleteVertexArrays(1, &kv.second.vao);
            if (kv.second.vbo) glDeleteBuffers(1, &kv.second.vbo);
        }
        chunkGpu_.clear();
        chunkGpuCount_.store(0);
        totalVertices_.store(0);
    }

private:
    std::unordered_map<world::ChunkPos, ChunkGpu, world::ChunkPosHash> chunkGpu_;

    std::mutex uploadMutex_;
    // 按 chunk 位置去重的待上传表：同一 chunk 只保留最新版本。
    // 用 map 而不是 deque，是因为邻居标脏会让同一 chunk 反复重建，
    // 追加式队列会积压大量过期中间版本（实测积压 9000+，排空要十几秒）。
    std::unordered_map<world::ChunkPos, world::MeshResult, world::ChunkPosHash> uploadMap_;

    // 卸载队列与「已卸载」登记（防显存泄漏）
    std::mutex unloadMutex_;
    std::deque<world::ChunkPos> unloadQueue_;
    std::atomic<int> unloadPending_{0};
    std::atomic<long long> unloadedChunks_{0};

    std::mutex deadMutex_;
    std::unordered_set<world::ChunkPos, world::ChunkPosHash> deadPositions_;
    std::atomic<int> uploadPending_{0};
    std::atomic<int> chunkGpuCount_{0};
    std::atomic<int> drawnChunks_{0};   // 本帧实际提交的 chunk 数（剔除后）
    std::atomic<long long> emptyDropped_{0};   // 空网格直接丢弃的数量
    std::atomic<long long> replacedUploads_{0}; // 去重时被新版本替换的次数

    // ---------------- HUD ----------------
    hud::Renderer hudRenderer_;
    mutable std::mutex hudMutex_;
    HudState hudState_;

    // 菜单快照单独一把锁：菜单与 HUD 由不同代码路径写，
    // 共用一把锁会让「菜单开着的每帧」也多一次 HUD 拷贝。
    mutable std::mutex menuMutex_;
    MenuOverlay menuOverlay_;
    // 最近一帧 drawMenu 发布的行矩形（渲染线程写，主线程读，共用 menuMutex_）
    MenuHitTest menuHitTest_;

    // 背包覆盖层
    mutable std::mutex inventoryMutex_;
    InventoryOverlay inventoryOverlay_;
    InventoryHitTest inventoryHitTest_;

    // 掉落物渲染
    mutable std::mutex dropMutex_;
    std::vector<DropView> drops_;
    GLuint dropVao_ = 0;
    GLuint dropVbo_ = 0;
    // 显示开关：独立于 hudState_，setHudState 不会覆盖它。
    // 用 atomic 而不是放进 mutex，是因为它只需要单次读/写，没有复合操作。
    std::atomic<bool> hudVisible_{true};
    // 垂直同步间隔：0=关（诊断用）。默认 1，与旧行为一致。
    int swapInterval_ = 1;
    // 分段性能输出开关（--prof）。默认关，避免刷屏。
    std::atomic<bool> profEnabled_{false};
    // 视锥剔除开关（--nocull）。默认开。
    std::atomic<bool> cullEnabled_{true};
    std::atomic<long long> totalVertices_{0};
    std::atomic<long long> uploaded_{0};
    std::atomic<long long> skipped_{0};
    std::atomic<long long> hudVertCount_{0};   // HUD 每帧顶点数

    // 阶段计时的累加器（只在渲染线程读写，无需原子）
    double drawMsAcc_ = 0.0;
    // draw 耗时的逐帧指数滑动平均，供 HUD 显示（渲染线程写，主线程读）
    std::atomic<float> drawMsEma_{0.0f};
    double frameMsAcc_ = 0.0;
    double skyMsAcc_ = 0.0;
    double uplMsAcc_ = 0.0;
    double hudMsAcc_ = 0.0;
    double capMsAcc_ = 0.0;
    double maxFrameMs_ = 0.0;
    int    overFrame_ = 0;
    int    profFrames_ = 0;

    // 帧间隔统计：interval = 上一帧开始到这一帧开始（含 sleep 与 swap 等待）。
    // 这是「人眼看到的流畅度」的直接度量——平均 FPS 正常但 interval 偶发翻倍，
    // 就是玩家说的「卡一下」。
    std::chrono::steady_clock::time_point prevFrameStart_;
    bool   hasPrevFrame_ = false;
    double frameIntervalMs_ = 0.0;
    double maxIntervalMs_ = 0.0;
    int    stutterFrames_ = 0;
    int    intervalCount_ = 0;

    GLuint skyProgram_ = 0;
    GLuint skyVao_ = 0;
    GLuint skyVbo_ = 0;
    GLint skyUView_ = -1;
    GLint skyUProj_ = -1;
    GLint skyUZenith_ = -1;
    GLint skyUHorizon_ = -1;

    // 体积云
    GLuint cloudProgram_ = 0;
    GLuint cloudVao_ = 0;
    GLint cloudUInvVP_ = -1;
    GLint cloudUCamPos_ = -1;
    GLint cloudUFogColor_ = -1;
    GLint cloudUTime_ = -1;
    GLint cloudUBase_ = -1;
    GLint cloudUTop_ = -1;
    GLint cloudUMaxDist_ = -1;
    GLint cloudUDepth_ = -1;
    GLuint cloudDepthFbo_ = 0;
    GLuint cloudDepthTex_ = 0;
    int cloudDepthW_ = 0;
    int cloudDepthH_ = 0;
    std::atomic<bool> cloudsEnabled_{true};
    GLint uModel_ = -1;
    GLuint uView_ = 0;
    GLuint uProjection_ = 0;
    GLint uFogColor_ = -1;
    GLint uFogStart_ = -1;
    GLint uFogEnd_ = -1;
    GLint uEyePos_ = -1;

    // 挖掘裂纹叠加层（目标方块上的半透明裂纹）
    GLuint crackProgram_ = 0;
    GLuint crackVao_ = 0;
    GLuint crackVbo_ = 0;
    GLuint crackTex_ = 0;
    std::mutex crackTexMutex_;
    std::vector<TextureData> crackTexPending_;
    GLint crackUModel_ = -1;
    GLint crackUView_ = -1;
    GLint crackUProj_ = -1;
    GLint crackUCrack_ = -1;
    GLint crackUStage_ = -1;
};

} // namespace render
