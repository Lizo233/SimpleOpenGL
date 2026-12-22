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
#include <functional>
#include <string>

#include "gctl.h"
#include "audio.h"
#include "paths.h"
#include "input.h"
#include "player.h"
#include "raycast.h"
#include "renderconfig.h"
#include "renderer.h"
#include "tools.h"
#include "world.h"
#include "worldloader.h"

namespace game {

// kReachDistance 已在 player.h 里定义（它属于玩家的拾取范围），此处不再重复。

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
    ++p;
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
    // 值必须是字符串：紧跟的字符不是引号就返回 false。
    // 否则 "key":3,"action":"press" 会跳过 3 抓到下一个引号里的 "action"。
    if (p >= s.size() || s[p] != '"') return false;
    const size_t e = s.find('"', p + 1);
    if (e == std::string::npos) return false;
    out = s.substr(p + 1, e - p - 1);
    return true;
}

// 相机状态拼成 JSON 片段
// 玩家状态拼成 JSON 片段。
// x/y/z 是脚底位置，同时给出 eyeY 便于读数。
// 注意：这里只做协议转换，所有状态都从 Player 读，不自己算物理量。
inline std::string playerJson(const game::Player& p) {
    const glm::vec3 pos = p.pos();
    char buf[640];
    std::snprintf(buf, sizeof(buf),
                  "\"cam\":{\"yaw\":%.4f,\"pitch\":%.4f,\"roll\":%.4f,"
                  "\"x\":%.4f,\"y\":%.4f,\"z\":%.4f,\"eyeY\":%.4f,"
                  "\"vy\":%.3f,\"onGround\":%s,\"fly\":%s,"
                  "\"hp\":%.1f,\"maxHp\":%.1f,\"dead\":%s}",
                  p.yaw(), p.pitch(), p.roll(), pos.x, pos.y, pos.z,
                  p.eyePos().y,
                  p.vy(), p.onGround() ? "true" : "false",
                  p.flyMode() ? "true" : "false",
                  (double)p.health(), (double)p.maxHealth(),
                  p.dead() ? "true" : "false");
    return buf;
}

// ---------------- 命令处理器 ----------------
class CommandHandler {
public:
    CommandHandler(world::World& w, render::Renderer& r, game::Player& p,
                   input::Controller& i, GLFWwindow* win,
                   render::RenderConfig& cfg, game::WorldLoader& ld)
        : world_(w), renderer_(r), player_(p), input_(i), window_(win),
          renderCfg_(cfg), loader_(ld) {}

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
        if (cmd.verb == "blocks")      return cmdBlocks(id);
        if (cmd.verb == "pick")        return cmdPick(id);
        if (cmd.verb == "dig")         return cmdDig(id);
        if (cmd.verb == "place")       return cmdPlace(raw, id);
        if (cmd.verb == "fly")         return cmdFly(raw, id);
        if (cmd.verb == "jump")        return cmdJump(id);
        if (cmd.verb == "health")      return cmdHealth(raw, id);
        if (cmd.verb == "debugcube")   return cmdDebugCube(raw, id);
        if (cmd.verb == "sfx")         return cmdSfx(raw, id);
        if (cmd.verb == "hud")         return cmdHud(raw, id);
        if (cmd.verb == "clouds")      return cmdClouds(raw, id);
        if (cmd.verb == "speed")       return cmdSpeed(raw, id);
        if (cmd.verb == "renderdist")  return cmdRenderDist(raw, id);
        if (cmd.verb == "chunks")      return cmdChunks(id);
        if (cmd.verb == "menu")        return cmdMenu(raw, id);
        if (cmd.verb == "inv")         return cmdInv(id);
        if (cmd.verb == "give")        return cmdGive(raw, id);
        if (cmd.verb == "quit")        return cmdQuit(id);

        return "{\"ok\":false,\"id\":" + std::to_string(id) +
               ",\"error\":\"unknown_cmd\",\"verb\":\"" + cmd.verb + "\"}";
    }

    // ---------------- 供主循环驱动：鼠标点击 ----------------
    // 返回给调用方的响应 JSON 仅用于日志，不参与控制通道回包
    std::string doDig() { return cmdDig(0); }
    // 注意：doPlace 必须带方块 ID（真机放置读物品栏选中格），
    // 不再提供零参重载——否则调用点漏传参数会静默退回草方块。
    // 直接指定方块 ID（真机右键用，方块来自物品栏当前选中格）。
    std::string doPlace(uint8_t blockId) {
        const game::ActOutcome o = player_.place(world_, blockId);
        if (o.result == game::ActResult::Ok && blockPlacedCb_) blockPlacedCb_(o);
        return placeJson(o, 0);
    }

    // ---------------- 供主循环查询的状态 ----------------
    // 主循环每帧调用，处理完命令后取走标志
    bool takeQuitRequested() { const bool v = quitRequested_; quitRequested_ = false; return v; }
    bool takeTapReleasePending() { const bool v = tapReleasePending_; tapReleasePending_ = false; return v; }
    void setMainLoopCount(long long n) { mainLoopCount_ = n; }

    // 菜单状态由主循环持有（MenuState 在 main 里），CommandHandler 不引它。
    // 注入一个只读回调，state 命令就能报出菜单开没开——
    // 这是验证「ESC 真的打开了菜单」的唯一客观依据，不能靠看截图猜。
    void setMenuQuery(std::function<std::string()> fn) { menuQuery_ = std::move(fn); }

    // 方块被成功挖掉时回调（主循环接上去生成掉落物）。
    // gctl 的 dig 与真机挖掘共用这一条，保证两边掉落一致。
    void setBlockBrokenCallback(std::function<void(const game::ActOutcome&)> fn) {
        blockBrokenCb_ = std::move(fn);
    }

    // 方块被成功放置时回调（主循环接上去处理床 → 重生点）。
    void setBlockPlacedCallback(std::function<void(const game::ActOutcome&)> fn) {
        blockPlacedCb_ = std::move(fn);
    }

    // 物品栏/掉落物查询回调（主循环持有 Inventory/DropSystem，CommandHandler 不引它们）
    void setInventoryQuery(std::function<std::string()> fn) { inventoryQuery_ = std::move(fn); }

    // gctl give：把物品加入物品栏；返回剩余放不下的数量。
    void setItemGiver(std::function<int(uint8_t, int, int)> fn) { itemGiver_ = std::move(fn); }

private:
    // ---------------- set：设相机位姿 ----------------
    // ---------------- set：设位姿 ----------------
    // x/y/z 的语义是「脚底」，不是眼睛高度。
    std::string cmdSet(const std::string& raw, long long id) {
        double v = 0.0;
        const bool hx = jsonFindNumber(raw, "x", v); const float nx = (float)v;
        const bool hy = jsonFindNumber(raw, "y", v); const float ny = (float)v;
        const bool hz = jsonFindNumber(raw, "z", v); const float nz = (float)v;
        player_.setPose(hx, nx, hy, ny, hz, nz);

        const bool hyaw = jsonFindNumber(raw, "yaw", v); const float nyaw = (float)v;
        const bool hp = jsonFindNumber(raw, "pitch", v); const float np = (float)v;
        const bool hr = jsonFindNumber(raw, "roll", v); const float nr = (float)v;
        player_.setLook(hyaw, nyaw, hp, np, hr, nr);

        return "{\"ok\":true,\"id\":" + std::to_string(id) +
               ",\"frame\":" + std::to_string(renderer_.frame()) +
               "," + playerJson(player_) + "}";
    }

    // ---------------- state：查询运行状态 ----------------
    std::string cmdState(long long id) {
        const input::State ist = input_.state();
        char perf[512];
        std::snprintf(perf, sizeof(perf),
                      "\"fps\":%.2f,\"frame\":%lld,\"angle\":%.2f,\"speed\":%.2f,"
                      "\"mainLoops\":%lld,\"moveSpeed\":%.2f,\"speedScale\":%.4f,"
                      "\"effectiveSpeed\":%.3f,\"debugcube\":%s,"
                      "\"input\":{\"fwd\":%d,\"back\":%d,\"left\":%d,\"right\":%d,"
                      "\"up\":%d,\"down\":%d,\"fast\":%d,\"captured\":%d}",
                      (double)renderer_.fps(), renderer_.frame(),
                      (double)renderer_.spinAngle(), (double)renderer_.spinSpeed(),
                      mainLoopCount_, (double)player_.moveSpeed(),
                      (double)player_.speedScale(),
                      (double)player_.effectiveSpeed(),
                      debugcube::enabled() ? "true" : "false",
                      ist.forward ? 1 : 0, ist.back ? 1 : 0,
                      ist.left ? 1 : 0, ist.right ? 1 : 0,
                      ist.up ? 1 : 0, ist.down ? 1 : 0, ist.fast ? 1 : 0,
                      input_.captured() ? 1 : 0);

        return "{\"ok\":true,\"id\":" + std::to_string(id) + "," +
               std::string(perf) + "," + playerJson(player_) +
               (menuQuery_ ? ("," + menuQuery_()) : std::string()) + "}";
    }

    // ---------------- capture：请求截图（延迟回包） ----------------
    std::string cmdCapture(const std::string& raw, long long id) {
        std::string path;
        if (!jsonFindString(raw, "path", path) || path.empty()) {
            char def[128];
            std::snprintf(def, sizeof(def), "%s/f%06lld.png", paths::kShotsDir, renderer_.frame());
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
        // CLI 的 kvToJson 把纯数字按 JSON 数字序列化（key=3 -> "key":3），
        // 而这里按字符串读会得到空值，于是数字键 0-9 静默失效。
        // 兼容：字符串为空时回退读数字，整数 0-9 还原成单字符键名。
        if (key.empty()) {
            double kn = 0;
            if (jsonFindNumber(raw, "key", kn) && kn >= 0 && kn <= 9 &&
                std::floor(kn) == kn) {
                key = std::string(1, (char)('0' + (int)kn));
            }
        }
        if (!jsonFindString(raw, "action", action)) action = "tap";

        bool ok = true;
        std::string detail;
        if (!key.empty()) {
            // 虚拟移动键（W/A/S/D/SPACE/SHIFT/CTRL）保持原来的 press/release 语义；
            // 其余键（F/G/M/TAB/ESC/方向键/回车/数字键等）走 injectKey，
            // 和真机按键走同一条 applyKeyPress 路径——这样模拟按键能真正验证
            // 按键绑定，而不是像以前那样 ok:false 直接失败。
            const std::string up = [&]{
                std::string s = key;
                for (char& c : s) c = (char)std::toupper((unsigned char)c);
                return s;
            }();
            const bool isVirtual = (up == "W" || up == "A" || up == "S" || up == "D" ||
                                    up == "SPACE" || up == "SHIFT" || up == "CTRL" ||
                                    up == "CONTROL" || up == "FAST" ||
                                    up == "FORWARD" || up == "BACK" ||
                                    up == "LEFT" || up == "RIGHT" ||
                                    up == "UP" || up == "DOWN");
            // 鼠标按键注入：key=MOUSELEFT|LMB / MOUSERIGHT|RMB。
            // 之前 gctl 只能注入键盘，验证挖掘进度/裂纹/放置只能靠 --crack 的
            // 直接调用路径；这条让真实主循环也能被驱动。
            const bool isMouseKey = (up == "MOUSELEFT" || up == "LMB" ||
                                     up == "MOUSERIGHT" || up == "RMB");
            if (isMouseKey) {
                const bool left = (up == "MOUSELEFT" || up == "LMB");
                if (left) {
                    if (action == "release") {
                        input_.setDigHeld(false);
                    } else {
                        input_.setDigHeld(true);
                        input_.queueDigClick();
                    }
                } else {
                    if (action != "release") input_.queuePlaceClick();
                }
                detail = "\"key\":\"" + key + "\",\"action\":\"" + action + "\"";
            } else if (isVirtual) {
                if (action == "press") {
                    ok = input_.setVirtualKey(key, true);
                } else if (action == "release") {
                    ok = input_.setVirtualKey(key, false);
                } else {
                    ok = input_.setVirtualKey(key, true);
                    tapReleasePending_ = true;
                }
            } else {
                // 功能键：只认 tap（按下沿）。press/release 对按下沿无意义。
                ok = input_.injectKey(up);
                if (!ok) {
                    return "{\"ok\":false,\"id\":" + std::to_string(id) +
                           ",\"error\":\"unknown_key\",\"key\":\"" + key + "\"}";
                }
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
        if (jsonFindNumber(raw, "speed", v)) player_.setMoveSpeed((float)v);
        char res[128];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"moveSpeed\":%.2f}",
                      id, (double)player_.moveSpeed());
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

        // 支持两种写法：
        //   setblock x=0 y=70 z=0 block=3        （数字 ID，脚本/自检用）
        //   setblock x=0 y=70 z=0 block=stone    （名字，人手动敲用）
        //
        // 为什么不能只留数字：现在有 16 种方块，靠背 ID 不现实；
        // 也不能只留名字：自检和批量脚本里按 ID 循环最方便。
        // 名字解析失败必须报错而不是静默当空气——否则「敲错一个字母」
        // 的表现是「方块凭空消失」，比报错难查得多。
        uint8_t newId = 0;
        if (hasId) {
            newId = (uint8_t)(int)bid;
        } else {
            std::string blockName;
            if (jsonFindString(raw, "block", blockName)) {
                newId = world::blockIdFromName(blockName.c_str());
                if (newId == world::kBlockAir && blockName != "air") {
                    return "{\"ok\":false,\"id\":" + std::to_string(id) +
                           ",\"error\":\"unknown block name\",\"name\":\"" +
                           blockName + "\"}";
                }
            }
        }

        // 越界 ID 直接拒绝：写进去会变成渲染查表时的空气，
        // 症状是「setblock 成功了但方块没出现」，很难联想到是 ID 越界。
        if (newId >= world::kBlockTypeCount) {
            return "{\"ok\":false,\"id\":" + std::to_string(id) +
                   ",\"error\":\"block id out of range\",\"max\":" +
                   std::to_string(world::kBlockTypeCount - 1) + "}";
        }

        // 先读旧值：必须在写入前读，否则读到的就是新值
        const uint8_t oldId = world_.blockAt((int)wx, (int)wy, (int)wz);

        world_.setBlockAt((int)wx, (int)wy, (int)wz, newId);
        auto chunk = world_.find(cp);
        const uint32_t ver = chunk ? chunk->version.load() : 0;
        const bool dirty = chunk ? chunk->dirty.load() : false;

        char res[640];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"chunk\":[%d,%d,%d],"
                      "\"local\":[%d,%d,%d],\"old\":%d,\"new\":%d,"
                      "\"oldName\":\"%s\",\"newName\":\"%s\","
                      "\"newChunk\":%s,\"version\":%u,\"dirty\":%s}",
                      id, cp.x, cp.y, cp.z, lx, ly, lz,
                      (int)oldId, (int)newId,
                      world::blockName(oldId), world::blockName(newId),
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

        char res[320];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"chunk\":[%d,%d,%d],"
                      "\"local\":[%d,%d,%d],\"block\":%d,\"name\":\"%s\"}",
                      id, cp.x, cp.y, cp.z, lx, ly, lz, block,
                      world::blockName((uint8_t)block));
        return res;
    }

    // ---------------- blocks：列出所有方块类型 ----------------
    // 给人和脚本用：不背 ID 也能知道该 place 什么名字。
    std::string cmdBlocks(long long id) {
        std::string s = "{\"ok\":true,\"id\":" + std::to_string(id) +
                        ",\"count\":" + std::to_string(world::kBlockTypeCount) +
                        ",\"blocks\":[";
        for (int i = 0; i < world::kBlockTypeCount; ++i) {
            if (i) s += ',';
            s += "{\"id\":";
            s += std::to_string(i);
            s += ",\"name\":\"";
            s += world::kBlockDefs[i].name;
            s += "\"}";
        }
        s += "]}";
        return s;
    }

    // ---------------- pick：准星指向的方块 ----------------    // 逻辑全在 Player::pick()，这里只做协议转换。
    std::string cmdPick(long long id) {
        const world::RayHit hit = player_.pick(world_);
        const glm::vec3 eye = player_.eyePos();
        const glm::vec3 dir = player_.forward();

        char res[512];
        if (!hit.hit) {
            std::snprintf(res, sizeof(res),
                          "{\"ok\":true,\"id\":%lld,\"hit\":false,"
                          "\"eye\":[%.3f,%.3f,%.3f],\"dir\":[%.4f,%.4f,%.4f],\"reach\":%.1f}",
                          id, eye.x, eye.y, eye.z, dir.x, dir.y, dir.z,
                          (double)game::kReachDistance);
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

    // ---------------- inv：查询物品栏与掉落物（调试/验收用） ----------------
    std::string cmdInv(long long id) {
        if (!inventoryQuery_) {
            return "{\"ok\":false,\"id\":" + std::to_string(id) +
                   ",\"error\":\"no_inventory_query\"}";
        }
        return "{\"ok\":true,\"id\":" + std::to_string(id) + "," +
               inventoryQuery_() + "}";
    }

    // ---------------- dig：挖掉准星指向的方块 ----------------
    // 逻辑在 Player::dig()，这里只做协议转换。
    std::string cmdDig(long long id) {
        const game::ActOutcome o = player_.dig(world_);
        if (o.result == game::ActResult::Ok && blockBrokenCb_) blockBrokenCb_(o);
        return digJson(o, id);
    }

    // ---------------- place：在命中面外侧放方块 ----------------
    // 不带参数时放草方块（gctl 的默认行为保持不变）。
    std::string cmdPlace(const std::string& raw, long long id) {
        double want = (double)world::kBlockGrass;
        jsonFindNumber(raw, "block", want);
        const game::ActOutcome o = player_.place(world_, (uint8_t)(int)want);
        if (o.result == game::ActResult::Ok && blockPlacedCb_) blockPlacedCb_(o);
        return placeJson(o, id);
    }

    // ---------------- give：发放物品（方块或工具） ----------------
    std::string cmdGive(const std::string& raw, long long id) {
        if (!itemGiver_) {
            return "{\"ok\":false,\"id\":" + std::to_string(id) +
                   ",\"error\":\"no_item_giver\"}";
        }
        std::string name;
        double nid = -1.0;
        uint8_t item = 0;
        if (jsonFindString(raw, "item", name)) item = game::itemIdFromName(name.c_str());
        else if (jsonFindNumber(raw, "id", nid)) item = (uint8_t)(int)nid;
        if (item == 0) {
            return "{\"ok\":false,\"id\":" + std::to_string(id) +
                   ",\"error\":\"bad_item\"}";
        }
        double cnt = 1.0, dur = 0.0;
        jsonFindNumber(raw, "count", cnt);
        jsonFindNumber(raw, "durability", dur);
        int c = (int)cnt;
        if (c < 1) c = 1;
        const int left = itemGiver_(item, c, (int)dur);
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "{\"ok\":true,\"id\":%lld,\"item\":%d,\"name\":\"%s\",\"added\":%d,\"left\":%d}",
                      id, (int)item, game::itemName(item), c - left, left);
        return buf;
    }

    // 把挖掘结果转成协议
    static std::string digJson(const game::ActOutcome& o, long long id) {
        if (o.result != game::ActResult::Ok) {
            return "{\"ok\":false,\"id\":" + std::to_string(id) +
                   ",\"error\":\"" + game::actResultName(o.result) + "\"}";
        }
        char res[448];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"block\":[%d,%d,%d],"
                      "\"old\":%d,\"new\":%d,\"dist\":%.3f}",
                      id, o.bx, o.by, o.bz, (int)o.oldBlock, (int)o.newBlock,
                      (double)o.distance);
        return res;
    }

    // 把放置结果转成协议
    static std::string placeJson(const game::ActOutcome& o, long long id) {
        if (o.result != game::ActResult::Ok) {
            char res[256];
            std::snprintf(res, sizeof(res),
                          "{\"ok\":false,\"id\":%lld,\"error\":\"%s\",\"target\":[%d,%d,%d]}",
                          id, game::actResultName(o.result), o.bx, o.by, o.bz);
            return res;
        }
        char res[384];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"block\":[%d,%d,%d],"
                      "\"placed\":%d,\"newChunk\":%s}",
                      id, o.bx, o.by, o.bz, (int)o.newBlock,
                      o.createdChunk ? "true" : "false");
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
            on = !player_.flyMode();
        }
        player_.setFlyMode(on);
        return "{\"ok\":true,\"id\":" + std::to_string(id) +
               ",\"fly\":" + (on ? "true" : "false") + "}";
    }

    // ---------------- debugcube：调试立方体显示开关 ----------------
    // on=1 开，on=0 关，不传则切换。默认开（见 debugcube.h）。
    std::string cmdDebugCube(const std::string& raw, long long id) {
        double v = 0.0;
        bool on;
        if (jsonFindNumber(raw, "on", v)) {
            on = (v != 0.0);
            debugcube::setEnabled(on);
        } else {
            on = debugcube::toggle();
        }
        return "{\"ok\":true,\"id\":" + std::to_string(id) +
               ",\"debugcube\":" + (on ? "true" : "false") + "}";
    }

    // ---------------- hud：HUD 显示开关 ----------------
    // on=1 开，on=0 关，不传则切换。等价于按 G 键。
    std::string cmdHud(const std::string& raw, long long id) {
        double v = 0.0;
        bool on;
        if (jsonFindNumber(raw, "on", v)) {
            on = (v != 0.0);
            renderer_.setHudEnabled(on);
        } else {
            on = renderer_.toggleHud();
        }
        return "{\"ok\":true,\"id\":" + std::to_string(id) +
               ",\"hud\":" + (on ? "true" : "false") + "}";
    }

    // ---------------- jump：请求一次跳跃 ----------------
    std::string cmdJump(long long id) {
        input_.requestJump();
        return "{\"ok\":true,\"id\":" + std::to_string(id) + "}";
    }

    // ---------------- clouds：体积云显示开关 ----------------
    // on=1 开，on=0 关，不传则切换。
    std::string cmdClouds(const std::string& raw, long long id) {
        double v = 0.0;
        bool on;
        if (jsonFindNumber(raw, "on", v)) {
            on = (v != 0.0);
            renderer_.setCloudsEnabled(on);
        } else {
            on = renderer_.toggleClouds();
        }
        return "{\"ok\":true,\"id\":" + std::to_string(id) +
               ",\"clouds\":" + (on ? "true" : "false") + "}";
    }

    // ---------------- health：查询 / 修改生命值 ----------------
    // health               查询
    // health set=12        设为 12
    // health damage=5      扣 5
    // health heal=5        回 5
    // health respawn=1     请求重生（与 R 键同一条路径）
    std::string cmdHealth(const std::string& raw, long long id) {
        double v = 0.0;
        if (jsonFindNumber(raw, "set", v))    player_.setHealth((float)v);
        if (jsonFindNumber(raw, "damage", v)) player_.damage((float)v);
        if (jsonFindNumber(raw, "heal", v))   player_.heal((float)v);
        if (jsonFindNumber(raw, "respawn", v) && v != 0.0) input_.requestRespawn();
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "{\"ok\":true,\"id\":%lld,\"hp\":%.1f,\"maxHp\":%.1f,\"dead\":%s}",
                      id, (double)player_.health(), (double)player_.maxHealth(),
                      player_.dead() ? "true" : "false");
        return buf;
    }

    // ---------------- menu：模拟菜单按键 ----------------
    // 用途：菜单是键盘交互，Agent 没法按键，但必须验证「ESC 真的能开菜单」
    // 「菜单打开时角色真的不动」这类行为。这里把按键注进 Controller 的
    // 待处理标志，主循环下一轮就会像真人按键一样处理它。
    //   gctl menu key=esc          开/关菜单（等价按一下 ESC）
    //   gctl menu key=up / down    上下移动光标
    //   gctl menu key=left / right 调设置值
    //   gctl menu key=enter        确认
    //   gctl menu key=down count=3 连按 3 次
    std::string cmdMenu(const std::string& raw, long long id) {
        std::string key;
        if (!jsonFindString(raw, "key", key)) {
            return "{\"ok\":false,\"id\":" + std::to_string(id) +
                   ",\"error\":\"missing_key\",\"usage\":\"menu key=esc|up|down|left|right|enter [count=N]\"}";
        }
        double cntV = 1.0;
        const int count = jsonFindNumber(raw, "count", cntV) ? (int)(cntV + 0.5) : 1;
        if (count < 1 || count > 50) {
            return "{\"ok\":false,\"id\":" + std::to_string(id) +
                   ",\"error\":\"count_out_of_range\",\"max\":50}";
        }

        const char* canon = nullptr;
        for (int k = 0; k < count; ++k) {
            if (key == "esc") {
                input_.requestMenuToggle();
                canon = "esc";
            } else if (key == "up") {
                input_.requestMenuUp();
                canon = "up";
            } else if (key == "down") {
                input_.requestMenuDown();
                canon = "down";
            } else if (key == "left") {
                input_.requestMenuLeft();
                canon = "left";
            } else if (key == "right") {
                input_.requestMenuRight();
                canon = "right";
            } else if (key == "enter") {
                input_.requestMenuConfirm();
                canon = "enter";
            } else if (key.size() == 1 && (key[0] == 'n' || key[0] == 'N' ||
                       key[0] == 'c' || key[0] == 'C' ||
                       key[0] == 'r' || key[0] == 'R' ||
                       key[0] == 'd' || key[0] == 'D')) {
                // 世界管理快捷键：注入到 menuChars_ 队列
                for (int j = 0; j < count; ++j) {
                    input_.requestMenuChar((char)std::toupper((unsigned char)key[0]));
                }
                canon = "char";
                break;   // count 已在循环里处理，别再叠加
            } else if (key == "click") {
                // 模拟「把鼠标移到 (x,y) 再点一下」。
                // 必须给坐标：菜单的命中测试靠光标位置，
                // 只给点击次数等于点在一个不知道在哪的地方。
                double xv = 0.0, yv = 0.0;
                if (!jsonFindNumber(raw, "x", xv) || !jsonFindNumber(raw, "y", yv)) {
                    return "{\"ok\":false,\"id\":" + std::to_string(id) +
                           ",\"error\":\"missing_xy\",\"usage\":\"menu key=click x=.. y=..\"}";
                }
                input_.injectMenuClickAt(xv, yv);
                canon = "click";
                break;   // 点击不需要重复
            } else if (key == "rclick") {
                // 右键点击（背包里拿一半/放一个）
                double xv = 0.0, yv = 0.0;
                if (!jsonFindNumber(raw, "x", xv) || !jsonFindNumber(raw, "y", yv)) {
                    return "{\"ok\":false,\"id\":" + std::to_string(id) +
                           ",\"error\":\"missing_xy\",\"usage\":\"menu key=rclick x=.. y=..\"}";
                }
                input_.injectMenuRightClickAt(xv, yv);
                canon = "rclick";
                break;
            } else if (key == "text") {
                // 直接设置输入框内容（跳过逐字符 char 回调），
                // 供自动化一步到位填世界名
                std::string value;
                jsonFindString(raw, "value", value);
                input_.setText(value);
                canon = "text";
                break;
            } else if (key == "backspace") {
                input_.backspaceText();
                canon = "backspace";
            } else {
                return "{\"ok\":false,\"id\":" + std::to_string(id) +
                       ",\"error\":\"unknown_key\",\"key\":\"" + key + "\"}";
            }
        }
        return std::string("{\"ok\":true,\"id\":") + std::to_string(id) +
               ",\"key\":\"" + canon + "\",\"count\":" + std::to_string(count) + "}";
    }

    // ---------------- sfx：直接触发一个音效 ----------------
    // 用途：Agent 无法用耳朵验收，但可以用它确认「播放链路通」
    // （activeVoices 从 0 变 1 再回 0）。也方便单独听某一个音效。
    //   gctl sfx name=dig
    //   gctl sfx name=place gain=0.5 pitch=1.2
    //   gctl sfx mute=1        静音
    //   gctl sfx mute=0        取消静音
    //   gctl sfx status=1      只查状态不触发
    std::string cmdSfx(const std::string& raw, long long id) {
        double v = 0.0;

        // 静音开关优先：给了 mute 就只改静音，不触发音效
        if (jsonFindNumber(raw, "mute", v)) {
            const bool m = (v != 0.0);
            audio::setMuted(m);
            return std::string("{\"ok\":true,\"id\":") + std::to_string(id) +
                   ",\"muted\":" + (m ? "true" : "false") + "}";
        }

        const bool statusOnly = jsonFindNumber(raw, "status", v) && v != 0.0;

        // 音效名 -> 枚举。名字取自 Sfx 枚举，全小写。
        static const struct { const char* name; audio::Sfx id; } kNames[] = {
            {"dig",   audio::Sfx::Dig},
            {"place", audio::Sfx::Place},
            {"step",  audio::Sfx::Step},
            {"jump",  audio::Sfx::Jump},
            {"land",  audio::Sfx::Land},
            {"pickup", audio::Sfx::Pickup},
        };

        std::string want;
        jsonFindString(raw, "name", want);
        float gain = 1.0f;
        float pitch = 1.0f;
        if (jsonFindNumber(raw, "gain", v))  gain  = (float)v;
        if (jsonFindNumber(raw, "pitch", v)) pitch = (float)v;

        bool played = false;
        if (!statusOnly && !want.empty()) {
            bool known = false;
            for (const auto& e : kNames) {
                if (want == e.name) { known = true; break; }
            }
            if (!known) {
                return "{\"ok\":false,\"id\":" + std::to_string(id) +
                       ",\"error\":\"unknown_sfx\",\"name\":\"" + want + "\"" +
                       ",\"known\":[\"dig\",\"place\",\"step\",\"jump\",\"land\",\"pickup\"]}";
            }
            for (const auto& e : kNames) {
                if (want == e.name) {
                    // 静音时 play() 内部直接返回，不会产生 voice。
                    // played 必须如实反映「有没有真的进混音」，
                    // 否则调用方看到 played:true 却听不到声，无从判断是静音还是坏了。
                    if (!audio::muted() && audio::isStarted()) {
                        audio::play(e.id, gain, pitch);
                        played = audio::mixer().activeVoices() > 0;
                    }
                    break;
                }
            }
        }

        char buf[420];
        std::snprintf(buf, sizeof(buf),
                      "{\"ok\":true,\"id\":%lld,\"started\":%s,\"backend\":\"%s\","
                      "\"rate\":%d,\"muted\":%s,\"voices\":%d,\"triggered\":%llu,"
                      "\"frames\":%llu,\"played\":%s}",
                      id,
                      audio::isStarted() ? "true" : "false",
                      audio::backendName(),
                      audio::deviceSampleRate(),
                      audio::muted() ? "true" : "false",
                      audio::mixer().activeVoices(),
                      (unsigned long long)audio::mixer().triggered(),
                      (unsigned long long)audio::framesRendered(),
                      played ? "true" : "false");
        return std::string(buf);
    }

    // ---------------- speed：速度倍率（等价于按 - / = / 0）----------------
    //   up=1     -> 等价按一次 =  (×2)
    //   down=1   -> 等价按一次 -  (×0.5)
    //   reset=1  -> 等价按一次 0  (恢复默认)
    // 不传任何参数则只查询。
    std::string cmdSpeed(const std::string& raw, long long id) {
        double v = 0.0;
        bool acted = false;
        const char* action = "query";

        if (jsonFindNumber(raw, "up", v) && v != 0.0) {
            player_.speedScaleUp();
            action = "up";
            acted = true;
        } else if (jsonFindNumber(raw, "down", v) && v != 0.0) {
            player_.speedScaleDown();
            action = "down";
            acted = true;
        } else if (jsonFindNumber(raw, "reset", v) && v != 0.0) {
            player_.speedScaleReset();
            action = "reset";
            acted = true;
        }

        if (acted) {
            LOG_INFO << "速度倍率 " << action << " -> " << player_.speedScale()
                     << "（" << player_.effectiveSpeed() << " 格/秒）";
        }

        char res[256];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"action\":\"%s\","
                      "\"speedScale\":%.4f,\"baseSpeed\":%.3f,\"effectiveSpeed\":%.3f}",
                      id, action, (double)player_.speedScale(),
                      (double)player_.moveSpeed(),
                      (double)player_.effectiveSpeed());
        return res;
    }

    // ---------------- renderdist：设置区块渲染距离 ----------------
    // 不传参数则返回当前值。渲染距离是唯一可调源，雾距/远平面/加载半径由它派生。
    // 改完需要 loader 重新同步（补加载或卸载），受每帧加载预算限制会分帧完成。
    std::string cmdRenderDist(const std::string& raw, long long id) {
        double v = 0.0;
        const bool has = jsonFindNumber(raw, "dist", v);

        int applied = renderCfg_.renderDistance;
        bool changed = false;
        if (has) {
            const int want = (int)v;
            changed = renderCfg_.setRenderDistance(want);
            applied = renderCfg_.renderDistance;
            if (changed) {
                // 半径变了：把新配置推给 loader 与 renderer，loader 会重新 diff
                loader_.setConfig(renderCfg_);
                renderer_.setRenderConfig(renderCfg_);
                LOG_INFO << "渲染距离改为 R=" << applied
                         << "（加载半径 " << renderCfg_.loadRadiusBlocks
                         << " 格，雾 " << renderCfg_.fogStart << "~"
                         << renderCfg_.fogEnd << " 格，远平面 "
                         << renderCfg_.farPlane << "，预计 "
                         << renderCfg_.totalChunks() << " 个 chunk，"
                         << renderCfg_.estimatedDataMB() << " MB 方块数据）";
                if (renderCfg_.exceedsSoftLimit()) {
                    LOG_WARN << "渲染距离 R=" << applied << " 超过软上限 "
                             << render::RenderConfig::kSoftLimitRenderDistance
                             << "，预计占用 " << renderCfg_.estimatedDataMB()
                             << " MB 方块数据 + " << renderCfg_.estimatedVertexMB()
                             << " MB 顶点显存，可能造成卡顿";
                }
            }
        }

        char res[512];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"renderDistance\":%d,"
                      "\"changed\":%s,\"loadRadius\":%.1f,\"fogStart\":%.1f,"
                      "\"fogEnd\":%.1f,\"farPlane\":%.1f,"
                      "\"expectedChunks\":%d,\"pendingLoad\":%d,"
                      "\"dataMB\":%.1f,\"vertexMB\":%.1f,\"overSoftLimit\":%s}",
                      id, applied, changed ? "true" : "false",
                      (double)renderCfg_.loadRadiusBlocks,
                      (double)renderCfg_.fogStart,
                      (double)renderCfg_.fogEnd,
                      (double)renderCfg_.farPlane,
                      game::WorldLoader::expectedChunkCount(applied),
                      loader_.stats().pendingLoad,
                      renderCfg_.estimatedDataMB(),
                      renderCfg_.estimatedVertexMB(),
                      renderCfg_.exceedsSoftLimit() ? "true" : "false");
        return res;
    }

    // ---------------- chunks：统计 ----------------
    std::string cmdChunks(long long id) {
        char res[512];
        std::snprintf(res, sizeof(res),
                      "{\"ok\":true,\"id\":%lld,\"chunks\":%zu,\"solid\":%d,"
                      "\"gpuChunks\":%d,\"uploadPending\":%d,\"totalVertices\":%lld,"
                      "\"built\":%lld,\"dropped\":%lld,\"uploaded\":%lld,"
                      "\"skipped\":%lld,\"dirty\":%d}",
                      id, world_.chunkCount(), world_.solidCount(),
                      renderer_.chunkGpuCount(), renderer_.uploadPending(),
                      renderer_.totalVertices(),
                      world_.builtChunks(), world_.droppedChunks(),
                      renderer_.uploadedChunks(), renderer_.skippedUploads(),
                      world_.dirtyChunkCount());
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
    game::Player& player_;
    input::Controller& input_;
    GLFWwindow* window_ = nullptr;
    render::RenderConfig& renderCfg_;
    game::WorldLoader& loader_;

    long long mainLoopCount_ = 0;
    bool quitRequested_ = false;
    bool tapReleasePending_ = false;
    // 菜单状态只读回调（由 main 注入），state 命令用它报 menu 字段
    std::function<std::string()> menuQuery_;
    std::function<void(const game::ActOutcome&)> blockBrokenCb_;
    std::function<void(const game::ActOutcome&)> blockPlacedCb_;
    std::function<std::string()> inventoryQuery_;
    std::function<int(uint8_t, int, int)> itemGiver_;
};

} // namespace game
