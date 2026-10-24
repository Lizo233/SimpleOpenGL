// command_handler.h —— 控制通道命令的分发与实现
//
// 从 main() 里抽出来，原因：
//  1. main() 原本 741 行，其中约 170 行是 if-else 命令链，职责过多
//  2. 每加一个命令都要改 main，链会越来越长
//  3. 命令实现无法单独阅读或测试
//
// 设计：
//  - 构造时注入「游戏上下文」（世界、渲染器、输入、窗口）
//  - handle() 返回响应 JSON；返回空串表示「延迟回包」（如截图，要等渲染线程）
//  - 每个命令一个私有方法，可单独阅读
//  - 需要请求主循环做某事的（如 quit、tap 自动抬起），通过标志位传出
#pragma once

#include <GLFW/glfw3.h>

#include <cstdio>
#include <string>

#include "gctl.h"
#include "input.h"
#include "raycast.h"
#include "renderer.h"
#include "world.h"

namespace game {

// 拾取距离上限（格）。Minecraft 是 5 格（创造模式）到 4.5 格（生存），这里取 5。
inline constexpr float kReachDistance = 5.0f;

// ---------------- JSON 取值工具 ----------------
// 极简实现：只处理本项目用到的顶层标量，不引第三方 JSON 库。
// 注意：按 key 名在整行里找第一个匹配，所以同一 JSON 里不要出现重复 key
// （曾经 setblock 用 "id" 作方块 id，与命令序号 "id" 冲突，解析到错误的值）。
inline bool jsonFindNumber(const std::string& s, const char* key, double& out) {
    const std::string k = std::string("\"") + key + "\"";
    size_t p = s.find(k);
    if (p == std::string::npos) return false;
    p = s.find(':', p + k.size());
    if (p == std::string::npos) return false;
    out = std::atof(s.c_str() + p + 1);
    return true;
}

inline bool jsonFindString(const std::string& s, const char* key, std::string& out) {
    const std::string k = std::string("\"") + key + "\"";
    size_t p = s.find(k);
    if (p == std::string::npos) return false;
    p = s.find(':', p + k.size());
    if (p == std::string::npos) return false;
    p = s.find('"', p);
    if (p == std::string::npos) return false;
    size_t e = s.find('"', p + 1);
    if (e == std::string::npos) return false;
    out = s.substr(p + 1, e - p - 1);
    return true;
}

// 相机状态拼成 JSON 片段
// 从相机状态取射线起点：必须是「眼睛」位置，不是脚底。
// cam.y 是脚底，射线要用 eyeY；否则准星与实际命中会差一个眼高（1.62 格）。
inline glm::vec3 eyePosOf(const render::CameraState& cam) {
    return glm::vec3(cam.x, cam.y + physics::kEyeHeight, cam.z);
}

// 相机状态拼成 JSON 片段
// y 是脚底位置；同时给出 eyeY 便于读数（眼睛 = y + 眼高）
inline std::string cameraJson(const render::CameraState& cam) {
    char buf[640];
    std::snprintf(buf, sizeof(buf),
                  "\"cam\":{\"yaw\":%.4f,\"pitch\":%.4f,\"roll\":%.4f,"
                  "\"x\":%.4f,\"y\":%.4f,\"z\":%.4f,\"eyeY\":%.4f,"
                  "\"vy\":%.3f,\"onGround\":%s,\"fly\":%s}",
                  cam.yaw, cam.pitch, cam.roll, cam.x, cam.y, cam.z,
                  cam.y + physics::kEyeHeight,
                  cam.vy, cam.onGround ? "true" : "false",
                  cam.flyMode ? "true" : "false");
    return buf;
}

// ---------------- 命令处理器 ----------------
class CommandHandler {
public:
    CommandHandler(world::World& w, render::Renderer& r, input::Controller& i,
                   GLFWwindow* win)
        : world_(w), renderer_(r), input_(i), window_(win) {}

    // 处理一条命令，返回响应 JSON。
    // 返回空字符串表示「不立即回包」——调用方不应调用 complete()。
    std::string handle(const gctl::Command& cmd) {
        const std::string& raw = cmd.raw;
        const long long id = cmd.id;

        if (cmd.verb == "set")         return cmdSet(raw, id);
        if (cmd.verb == "state")       return cmdState(id);
        if (cmd.verb == "capture")     return cmdCapture(raw, id);
        if (cmd.verb == "spin")        return cmdSpin(raw, id);
        if (cmd.verb == "input")       return cmdInput(raw, id);
        if (cmd.verb == "clearinput")  return cmdClearInput(id);
        if (cmd.verb == "movespeed")   return cmdMoveSpeed(raw, id);
        if (cmd.verb == "setblock")    return cmdSetBlock(raw, id);
        if (cmd.verb == "getblock")    return cmdGetBlock(raw, id);
        if (cmd.verb == "pick")        return cmdPick(id);
        if (cmd.verb == "dig")         return cmdDig(id);
        if (cmd.verb == "place")       return cmdPlace(raw, id);
        if (cmd.verb == "fly")         return cmdFly(raw, id);
        if (cmd.verb == "jump")        return cmdJump(id);
        if (cmd.verb == "chunks")      return cmdChunks(id);
        if (cmd.verb == "quit")        return cmdQuit(id);

        return "{\"ok\":false,\"id\":" + std::to_string(id) +
               ",\"error\":\"unknown_cmd\",\"verb\":\"" + cmd.verb + "\"}";
    }

    // ---------------- 供主循环驱动：鼠标点击 ----------------
    // 返回给调用方的响应 JSON 仅用于日志，不参与控制通道回包
    std::string doDig() { return cmdDig(0); }
    std::string doPlace() { return cmdPlace("", 0); }

    // ---------------- 供主循环查询的状态 ----------------
    // 主循环每帧调用，处理完命令后取走标志
    bool takeQuitRequested() { const bool v = quitRequested_; quitRequested_ = false; return v; }
    bool takeTapReleasePending() { const bool v = tapReleasePending_; tapReleasePending_ = false; return v; }
    void setMainLoopCount(long long n) { mainLoopCount_ = n; }

private:
    // ---------------- set：设相机位姿 ----------------
    // 注意 y 的语义是「脚底」，不是眼睛高度。眼睛 = y + physics::kEyeHeight。
    std::string cmdSet(const std::string& raw, long long id) {
        render::CameraState cam = renderer_.camera();
        double v = 0.0;
        if (jsonFindNumber(raw, "yaw", v))   cam.yaw = (float)v;
        if (jsonFindNumber(raw, "pitch", v)) cam.pitch = (float)v;
        if (jsonFindNumber(raw, "roll", v))  cam.roll = (float)v;
        if (jsonFindNumber(raw, "x", v))     cam.x = (float)v;
        if (jsonFindNumber(raw, "y", v))     cam.y = (float)v;
        if (jsonFindNumber(raw, "z", v))     cam.z = (float)v;
        // 传送到新位置后清掉竖直速度，避免带着下落速度继续掉
        cam.vy = 0.0f;
        cam.onGround = false;
        renderer_.setCamera(cam);

        return "{\"ok\":true,\"id\":" + std::to_string(id) +
               ",\"frame\":" + std::to_string(renderer_.frame()) +
               "," + cameraJson(cam) + "}";
    }

    // ---------------- state：查询运行状态 ----------------
    std::string cmdState(long long id) {
        const input::State ist = input_.state();
        char perf[512];
        std::snprintf(perf, sizeof(perf),
                      "\"fps\":%.2f,\"frame\":%lld,\"angle\":%.2f,\"speed\":%.2f,"
                      "\"mainLoops\":%lld,\"moveSpeed\":%.2f,"
                      "\"input\":{\"fwd\":%d,\"back\":%d,\"left\":%d,\"right\":%d,"
                      "\"up\":%d,\"down\":%d,\"fast\":%d,\"captured\":%d}",
                      (double)renderer_.fps(), renderer_.frame(),
                      (double)renderer_.spinAngle(), (double)renderer_.spinSpeed(),
                      mainLoopCount_, (double)renderer_.moveSpeed(),
                      ist.forward ? 1 : 0, ist.back ? 1 : 0,
                      ist.left ? 1 : 0, ist.right ? 1 : 0,
                      ist.up ? 1 : 0, ist.down ? 1 : 0, ist.fast ? 1 : 0,
                      input_.captured() ? 1 : 0);

        return "{\"ok\":true,\"id\":" + std::to_string(id) + "," +
               std::string(perf) + "," + cameraJson(renderer_.camera()) + "}";
    }

    // ---------------- capture：请求截图（延迟回包） ----------------
    std::string cmdCapture(const std::string& raw, long long id) {
        std::string path;
        if (!jsonFindString(raw, "path", path) || path.empty()) {
            char def[128];
            std::snprintf(def, sizeof(def), "shots/f%06lld.png", renderer_.frame());
            path = def;
        }
        // 交给渲染线程执行，主线程在 pollCapture 里取结果后再回包
        renderer_.requestCapture(path, id);
        return {};   // 空串 = 不立即回包
    }

    // ---------------- spin：立方体自转 ----------------
    std::string cmdSpin(const std::string& raw, long long id) {
        double v = 0.0;
        const bool hasAngle = jsonFindNumber(raw, "angle", v);
        if (hasAngle) renderer_.setSpinAngle((float)v);
        const bool hasSpeed = jsonFindNumber(raw, "speed", v);
        if (hasSpeed) renderer_.setSpinSpeed((float)v);

        char res[256];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"angle\":%.2f,\"speed\":%.2f}",
                      id, (double)renderer_.spinAngle(), (double)renderer_.spinSpeed());
        return res;
    }

    // ---------------- input：虚拟按键与鼠标 ----------------
    std::string cmdInput(const std::string& raw, long long id) {
        std::string key, action;
        jsonFindString(raw, "key", key);
        if (!jsonFindString(raw, "action", action)) action = "tap";

        bool ok = true;
        std::string detail;
        if (!key.empty()) {
            if (action == "press") {
                ok = input_.setVirtualKey(key, true);
            } else if (action == "release") {
                ok = input_.setVirtualKey(key, false);
            } else {
                // tap：按下，由主循环下一帧自动抬起
                ok = input_.setVirtualKey(key, true);
                tapReleasePending_ = true;
            }
            detail = "\"key\":\"" + key + "\",\"action\":\"" + action + "\"";
        }

        double mdx = 0.0, mdy = 0.0;
        const bool hasMdx = jsonFindNumber(raw, "mdx", mdx);
        const bool hasMdy = jsonFindNumber(raw, "mdy", mdy);
        if (hasMdx || hasMdy) {
            input_.addVirtualMouse((float)mdx, (float)mdy);
            if (!detail.empty()) detail += ",";
            char mb[96];
            std::snprintf(mb, sizeof(mb), "\"mdx\":%.1f,\"mdy\":%.1f", mdx, mdy);
            detail += mb;
        }

        return "{\"ok\":" + std::string(ok ? "true" : "false") +
               ",\"id\":" + std::to_string(id) + "," + detail + "}";
    }

    // ---------------- clearinput ----------------
    std::string cmdClearInput(long long id) {
        input_.clearVirtualKeys();
        return "{\"ok\":true,\"id\":" + std::to_string(id) + "}";
    }

    // ---------------- movespeed ----------------
    std::string cmdMoveSpeed(const std::string& raw, long long id) {
        double v = 0.0;
        if (jsonFindNumber(raw, "speed", v)) renderer_.setMoveSpeed((float)v);
        char res[128];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"moveSpeed\":%.2f}",
                      id, (double)renderer_.moveSpeed());
        return res;
    }

    // ---------------- setblock：改一个方块 ----------------
    // 注意方块 id 的键名是 "block" 而不是 "id"：
    // 命令 JSON 里已有 "id"（命令序号），同名会被解析成序号，导致设错方块类型。
    std::string cmdSetBlock(const std::string& raw, long long id) {
        double wx = 0, wy = 0, wz = 0, bid = 0;
        const bool hasX = jsonFindNumber(raw, "x", wx);
        const bool hasY = jsonFindNumber(raw, "y", wy);
        const bool hasZ = jsonFindNumber(raw, "z", wz);
        const bool hasId = jsonFindNumber(raw, "block", bid);

        if (!hasX || !hasY || !hasZ) {
            return "{\"ok\":false,\"id\":" + std::to_string(id) +
                   ",\"error\":\"need x,y,z\"}";
        }

        // 与 place 同理：目标 chunk 可能不存在（比如往空中搭），
        // setBlockAt 会自动创建。不这样做的话 setblock 只能在已加载区域用。
        const world::ChunkPos cp = world::chunkOf((int)wx, (int)wy, (int)wz);
        const bool created = (world_.find(cp) == nullptr);

        int lx, ly, lz;
        world::localOf((int)wx, (int)wy, (int)wz, lx, ly, lz);
        const uint8_t newId = (uint8_t)(hasId ? (int)bid : 0);
        // 先读旧值：必须在写入前读，否则读到的就是新值
        const uint8_t oldId = world::getBlockAt(world_, (int)wx, (int)wy, (int)wz);

        world_.setBlockAt((int)wx, (int)wy, (int)wz, newId);
        auto chunk = world_.find(cp);
        const uint32_t ver = chunk ? chunk->version.load() : 0;
        const bool dirty = chunk ? chunk->dirty.load() : false;

        char res[448];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"chunk\":[%d,%d,%d],"
                      "\"local\":[%d,%d,%d],\"old\":%d,\"new\":%d,"
                      "\"newChunk\":%s,\"version\":%u,\"dirty\":%s}",
                      id, cp.x, cp.y, cp.z, lx, ly, lz,
                      (int)oldId, (int)newId,
                      created ? "true" : "false", ver,
                      dirty ? "true" : "false");
        return res;
    }

    // ---------------- getblock：读一个方块 ----------------
    std::string cmdGetBlock(const std::string& raw, long long id) {
        double wx = 0, wy = 0, wz = 0;
        if (!jsonFindNumber(raw, "x", wx) || !jsonFindNumber(raw, "y", wy) ||
            !jsonFindNumber(raw, "z", wz)) {
            return "{\"ok\":false,\"id\":" + std::to_string(id) +
                   ",\"error\":\"need x,y,z\"}";
        }

        const world::ChunkPos cp = world::chunkOf((int)wx, (int)wy, (int)wz);
        auto chunk = world_.find(cp);
        int lx, ly, lz;
        world::localOf((int)wx, (int)wy, (int)wz, lx, ly, lz);
        // chunk 不存在视为空气
        const int block = chunk ? (int)chunk->get(lx, ly, lz) : 0;

        char res[256];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"chunk\":[%d,%d,%d],"
                      "\"local\":[%d,%d,%d],\"block\":%d}",
                      id, cp.x, cp.y, cp.z, lx, ly, lz, block);
        return res;
    }

    // ---------------- pick：准星指向的方块 ----------------
    // 从相机位置沿视线方向做射线拾取，返回命中的方块与命中面法线。
    std::string cmdPick(long long id) {
        const render::CameraState cam = renderer_.camera();
        const glm::vec3 eye = eyePosOf(cam);
        // 与渲染器用的是同一个公式，保证拾取方向 == 画面中心方向
        const glm::vec3 dir = world::forwardFromAngles(cam.yaw, cam.pitch);

        const world::RayHit hit =
            world::raycastVoxel(world_, eye, dir, kReachDistance);

        char res[512];
        if (!hit.hit) {
            std::snprintf(res, sizeof(res),
                          "{\"ok\":true,\"id\":%lld,\"hit\":false,"
                          "\"eye\":[%.3f,%.3f,%.3f],\"dir\":[%.4f,%.4f,%.4f],\"reach\":%.1f}",
                          id, eye.x, eye.y, eye.z, dir.x, dir.y, dir.z,
                          (double)kReachDistance);
            return res;
        }

        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"hit\":true,"
                      "\"block\":[%d,%d,%d],\"normal\":[%d,%d,%d],"
                      "\"type\":%d,\"dist\":%.3f}",
                      id, hit.bx, hit.by, hit.bz, hit.nx, hit.ny, hit.nz,
                      (int)hit.block, (double)hit.distance);
        return res;
    }

    // ---------------- dig：挖掉准星指向的方块 ----------------
    std::string cmdDig(long long id) {
        const render::CameraState cam = renderer_.camera();
        const glm::vec3 eye = eyePosOf(cam);
        const glm::vec3 dir = world::forwardFromAngles(cam.yaw, cam.pitch);

        const world::RayHit hit =
            world::raycastVoxel(world_, eye, dir, kReachDistance);

        if (!hit.hit) {
            return "{\"ok\":false,\"id\":" + std::to_string(id) +
                   ",\"error\":\"no_target\"}";
        }

        auto chunk = world_.find(world::chunkOf(hit.bx, hit.by, hit.bz));
        if (!chunk) {
            return "{\"ok\":false,\"id\":" + std::to_string(id) +
                   ",\"error\":\"chunk_not_found\"}";
        }

        int lx, ly, lz;
        world::localOf(hit.bx, hit.by, hit.bz, lx, ly, lz);
        const uint8_t oldId = chunk->get(lx, ly, lz);
        chunk->set(lx, ly, lz, world::kBlockAir);

        char res[512];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"block\":[%d,%d,%d],"
                      "\"old\":%d,\"new\":0,\"dist\":%.3f,\"version\":%u}",
                      id, hit.bx, hit.by, hit.bz, (int)oldId,
                      (double)hit.distance, chunk->version.load());
        return res;
    }

    // ---------------- place：在准星命中面的外侧放方块 ----------------
    // 默认放草方块；可用 block= 指定类型。
    // 若目标位置已被实体方块占据，则拒绝（避免覆盖已有方块）。
    std::string cmdPlace(const std::string& raw, long long id) {
        double wantBlock = (double)world::kBlockGrass;
        jsonFindNumber(raw, "block", wantBlock);
        const uint8_t newId = (uint8_t)(int)wantBlock;

        const render::CameraState cam = renderer_.camera();
        const glm::vec3 eye = eyePosOf(cam);
        const glm::vec3 dir = world::forwardFromAngles(cam.yaw, cam.pitch);

        const world::RayHit hit =
            world::raycastVoxel(world_, eye, dir, kReachDistance);

        if (!hit.hit) {
            return "{\"ok\":false,\"id\":" + std::to_string(id) +
                   ",\"error\":\"no_target\"}";
        }

        // 放置位置 = 命中方块 + 命中面法线
        const int px = hit.bx + hit.nx;
        const int py = hit.by + hit.ny;
        const int pz = hit.bz + hit.nz;

        // 先检查该位置是否已被占据
        if (world::getBlockAt(world_, px, py, pz) != world::kBlockAir) {
            char res[256];
            std::snprintf(res, sizeof(res),
                          "{\"ok\":false,\"id\":%lld,\"error\":\"occupied\","
                          "\"target\":[%d,%d,%d]}",
                          id, px, py, pz);
            return res;
        }

        // 不能把方块放到自己身上：会把自己卡进方块里，之后所有移动都被判定重叠、
        // 全部回退，人就锁死了出不来。这里直接拒绝并说明原因。
        if (physics::blockOverlapsBody((float)px, (float)py, (float)pz,
                                       glm::vec3(cam.x, cam.y, cam.z))) {
            char res[256];
            std::snprintf(res, sizeof(res),
                          "{\"ok\":false,\"id\":%lld,\"error\":\"would_trap_player\","
                          "\"target\":[%d,%d,%d]}",
                          id, px, py, pz);
            return res;
        }

        // 用 setBlockAt 而不是「先 find 再拒绝」：
        // 地面只生成了 cy=-1 那一层 chunk，往地面上方放方块需要 cy=0 的 chunk，
        // 它一开始不存在。若这里拒绝，玩家永远没法在地面上搭东西。
        // setBlockAt 会自动创建缺失的 chunk。
        const world::ChunkPos cp = world::chunkOf(px, py, pz);
        const bool created = (world_.find(cp) == nullptr);
        world_.setBlockAt(px, py, pz, newId);

        auto chunk = world_.find(cp);
        const uint32_t ver = chunk ? chunk->version.load() : 0;

        char res[384];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"block\":[%d,%d,%d],"
                      "\"placed\":%d,\"newChunk\":%s,\"version\":%u}",
                      id, px, py, pz, (int)newId,
                      created ? "true" : "false", ver);
        return res;
    }

    // ---------------- fly：切换自由飞行 ----------------
    // on=1 开，on=0 关，不传则切换
    std::string cmdFly(const std::string& raw, long long id) {
        double v = 0.0;
        bool on;
        if (jsonFindNumber(raw, "on", v)) {
            on = (v != 0.0);
        } else {
            on = !renderer_.flyMode();
        }
        renderer_.setFlyMode(on);
        return "{\"ok\":true,\"id\":" + std::to_string(id) +
               ",\"fly\":" + (on ? "true" : "false") + "}";
    }

    // ---------------- jump：请求一次跳跃 ----------------
    std::string cmdJump(long long id) {
        input_.requestJump();
        return "{\"ok\":true,\"id\":" + std::to_string(id) + "}";
    }

    // ---------------- chunks：统计 ----------------
    std::string cmdChunks(long long id) {
        char res[512];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"chunks\":%zu,\"solid\":%d,"
                      "\"gpuChunks\":%d,\"uploadPending\":%d,\"totalVertices\":%lld,"
                      "\"built\":%lld,\"dropped\":%lld,\"uploaded\":%lld,"
                      "\"skipped\":%lld}",
                      id, world_.chunkCount(), world_.solidCount(),
                      renderer_.chunkGpuCount(), renderer_.uploadPending(),
                      renderer_.totalVertices(),
                      world_.builtChunks(), world_.droppedChunks(),
                      renderer_.uploadedChunks(), renderer_.skippedUploads());
        return res;
    }

    // ---------------- quit ----------------
    std::string cmdQuit(long long id) {
        quitRequested_ = true;
        return "{\"ok\":true,\"id\":" + std::to_string(id) + "}";
    }

private:
    world::World& world_;
    render::Renderer& renderer_;
    input::Controller& input_;
    GLFWwindow* window_ = nullptr;

    long long mainLoopCount_ = 0;
    bool quitRequested_ = false;
    bool tapReleasePending_ = false;
};

} // namespace game
