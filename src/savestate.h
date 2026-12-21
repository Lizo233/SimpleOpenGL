// savestate.h —— 玩家存档状态的序列化（纯数据 + 纯函数，不碰 GL / SQLite）
//
// 为什么单独抽一个头：
//   存档格式一旦写下去就有历史包袱，改动必须能向后兼容。把「格式」
//   和「存哪里」分开，格式就能脱离数据库单测——不然验证格式要先建
//   一个 SQLite 库，测试成本高到没人愿意写。
//
// 格式设计：
//   一行文本，key=value 用空格分隔，第一项固定是 v=<版本号>。
//   不用 JSON：这个文件只在自己程序里读写，JSON 的解析器与转义
//   规则是纯负担；也不用二进制：文本出问题时肉眼能看懂，改起来
//   不用写工具。
//
//     v=2 x=14.69 y=67 z=-9.33 yaw=-90.5 pitch=12 fly=0 slot=2
//         hotbar=1,2,3,4,5,8,7,14,15 rd=16
//
//   为什么带版本号：将来加字段时，旧存档要能读、新存档被旧程序
//   读到时要能优雅降级而不是崩。没有版本号就只能靠「字段缺失就
//   用默认值」硬猜，猜错了表现为"存档莫名其妙被重置"。
//
// 向后兼容：
//   旧版只存了 player_pos，格式是 "x,y,z"（逗号分隔）。parse() 认识
//   两种格式，靠有没有 '=' 区分。所以老存档不会丢位置。
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "tools.h"

namespace game {

// 当前格式版本。加字段时递增，并在 parse() 里按版本分支。
// v3：新增完整物品栏 inv=id:count,...（36 格）；hotbar 字段继续写，
//     方便旧程序读到至少前 9 格的方块 ID。
// v4：新增生命值 hp=20.0（缺省按满血 20 处理）。
// v5：物品栏每格追加耐久 inv=id:count:durability（旧格式 id:count 仍可读，
//     工具耐久缺省按满耐久补齐）。
inline constexpr int kSaveVersion = 5;

inline constexpr int kSaveHotbarSlots = 9;
inline constexpr int kSaveInventorySlots = 36;

struct PlayerSave {
    // 位置：脚底坐标
    float x = 0.0f, y = 0.0f, z = 0.0f;

    // 视角：yaw 水平（度，-180..180），pitch 俯仰（度，限幅内）
    float yaw = 0.0f, pitch = 0.0f;

    // 飞行模式。存了它才能"下次进来还在飞"——
    // 否则玩家在飞行途中退出，重进会从半空自由落体。
    bool fly = false;

    // 快捷栏：选中的槽位 + 每格的方块 ID。
    // 存格子内容是因为它可能被改过（将来支持换方块时），
    // 只存 selected 会在玩家自定义过物品栏后回退成默认值。
    int     slot = 0;
    uint8_t hotbar[kSaveHotbarSlots] = { 0 };

    // 完整物品栏（v3）：36 格，每格 id + count。
    // 用平行数组而不是 ItemStack 结构，避免 savestate 依赖 inventory.h。
    uint8_t invId[kSaveInventorySlots] = { 0 };
    uint8_t invCount[kSaveInventorySlots] = { 0 };
    uint8_t invDur[kSaveInventorySlots] = { 0 };   // 工具剩余耐久（方块为 0）
    int version = 0;   // 读到的存档版本（0 = 旧位置格式），供迁移判断

    // 渲染距离。属于「本世界的观感设置」，跟着存档走比跟着全局配置走
    // 更符合直觉：低配世界和高配世界可以各自记住自己的视距。
    int renderDistance = 0;   // 0 = 未存过，用全局默认

    // 生命值（v4）。1 HP = 半颗心，20 HP = 10 颗心。
    // 缺省 20：v3 及更早的存档没有这个字段，读进来就是满血。
    float hp = 20.0f;

    // 该存档是否真的读到过东西（全默认值的存档等于没有存档）
    bool valid = false;
};

// ---------------- 序列化 ----------------
inline std::string serialize(const PlayerSave& s) {
    std::string out;
    out.reserve(256);

    char buf[64];
    std::snprintf(buf, sizeof(buf), "v=%d", kSaveVersion);
    out += buf;

    std::snprintf(buf, sizeof(buf), " x=%.4f y=%.4f z=%.4f", (double)s.x, (double)s.y, (double)s.z);
    out += buf;

    std::snprintf(buf, sizeof(buf), " yaw=%.2f pitch=%.2f", (double)s.yaw, (double)s.pitch);
    out += buf;

    std::snprintf(buf, sizeof(buf), " fly=%d slot=%d", s.fly ? 1 : 0, s.slot);
    out += buf;

    // 快捷栏：逗号分隔的一串 ID。用逗号不用空格，因为空格是字段分隔符。
    out += " hotbar=";
    for (int i = 0; i < kSaveHotbarSlots; ++i) {
        if (i) out += ',';
        std::snprintf(buf, sizeof(buf), "%u", (unsigned)s.hotbar[i]);
        out += buf;
    }

    // 完整物品栏（v5）：id:count:durability 用逗号分隔。
    out += " inv=";
    for (int i = 0; i < kSaveInventorySlots; ++i) {
        if (i) out += ',';
        std::snprintf(buf, sizeof(buf), "%u:%u:%u",
                      (unsigned)s.invId[i], (unsigned)s.invCount[i],
                      (unsigned)s.invDur[i]);
        out += buf;
    }

    std::snprintf(buf, sizeof(buf), " rd=%d", s.renderDistance);
    out += buf;

    std::snprintf(buf, sizeof(buf), " hp=%.1f", (double)s.hp);
    out += buf;

    return out;
}

// ---------------- 解析辅助 ----------------
namespace detail {

// 在一行里找 " key=" 并返回其后的值指针；找不到返回 nullptr。
//
// 为什么要匹配 " key=" 而不是直接 strstr("key=")：
// 否则 "slot=" 会命中 "hotbar_slot=" 这种前缀相同的键。
// 前面补一个空格（或在行首）才算真正的键起点。
inline const char* findKey(const std::string& line, const char* key) {
    const size_t klen = std::strlen(key);
    const char* base = line.c_str();
    const char* p = base;
    while ((p = std::strstr(p, key)) != nullptr) {
        const bool atStart = (p == base) || (p[-1] == ' ');
        const bool hasEq   = (p[klen] == '=');
        if (atStart && hasEq) return p + klen + 1;
        p += klen;
    }
    return nullptr;
}

inline bool getFloat(const std::string& line, const char* key, float& out) {
    const char* v = findKey(line, key);
    if (!v) return false;
    char* end = nullptr;
    const double d = std::strtod(v, &end);
    if (end == v) return false;
    out = (float)d;
    return true;
}

inline bool getInt(const std::string& line, const char* key, int& out) {
    const char* v = findKey(line, key);
    if (!v) return false;
    char* end = nullptr;
    const long n = std::strtol(v, &end, 10);
    if (end == v) return false;
    out = (int)n;
    return true;
}

} // namespace detail

// ---------------- 反序列化 ----------------
//
// 任何一项缺失或写坏都不整体失败：能读多少读多少，读不到的保留
// 调用方传进来的默认值（在 out 里）。这样即使存档被手改坏一行，
// 玩家也只是丢一部分状态，而不是"存档打不开"。
inline bool parse(const std::string& line, PlayerSave& out) {
    if (line.empty()) return false;

    // ---- 旧格式：只有 "x,y,z" ----
    if (line.find('=') == std::string::npos) {
        float x = 0.0f, y = 0.0f, z = 0.0f;
        if (std::sscanf(line.c_str(), "%f,%f,%f", &x, &y, &z) == 3) {
            out.x = x; out.y = y; out.z = z;
            out.valid = true;
            return true;
        }
        return false;
    }

    // ---- 新格式 ----
    int ver = 0;
    if (!detail::getInt(line, "v", ver)) return false;
    out.version = ver;

    bool any = false;
    float f = 0.0f;
    if (detail::getFloat(line, "x", f)) { out.x = f; any = true; }
    if (detail::getFloat(line, "y", f)) { out.y = f; any = true; }
    if (detail::getFloat(line, "z", f)) { out.z = f; any = true; }
    if (detail::getFloat(line, "yaw", f))   { out.yaw = f;   any = true; }
    if (detail::getFloat(line, "pitch", f)) { out.pitch = f; any = true; }

    int n = 0;
    if (detail::getInt(line, "fly", n))  { out.fly = (n != 0); any = true; }
    if (detail::getInt(line, "slot", n)) {
        // 夹到合法范围而不是拒绝：存档里的槽位越界说明是被改坏了，
        // 夹到 0 比"整份存档作废"对玩家更友好。
        if (n < 0) n = 0;
        if (n >= kSaveHotbarSlots) n = kSaveHotbarSlots - 1;
        out.slot = n;
        any = true;
    }
    if (detail::getInt(line, "rd", n)) { out.renderDistance = n; any = true; }
    if (detail::getFloat(line, "hp", f)) {
        // 夹到 0..20：写坏的值不致命，但也不能让血量越界
        if (f < 0.0f) f = 0.0f;
        if (f > 20.0f) f = 20.0f;
        out.hp = f;
        any = true;
    }

    // 快捷栏：逐项解析，遇到非数字就停（后面全用默认值）
    if (const char* hv = detail::findKey(line, "hotbar")) {
        const char* p = hv;
        for (int i = 0; i < kSaveHotbarSlots; ++i) {
            char* end = nullptr;
            const long v = std::strtol(p, &end, 10);
            if (end == p) break;                 // 这一格没有数字，停止
            if (v < 0) continue;                 // 负数当无效，保留默认
            out.hotbar[i] = (uint8_t)((v > 255) ? 255 : v);
            p = end;
            if (*p == ',') ++p;                  // 跳过分隔符
        }
        // v2 兼容：只有 hotbar（方块 ID 列表）时，迁移成快捷栏满堆叠。
        // 旧版没有数量概念，按满堆叠 64 处理最接近玩家原来的体验。
        if (!detail::findKey(line, "inv")) {
            for (int i = 0; i < kSaveHotbarSlots; ++i) {
                out.invId[i] = out.hotbar[i];
                out.invCount[i] = (out.hotbar[i] != 0) ? 64 : 0;
            }
        }
        any = true;
    }

    // 完整物品栏（v5）：id:count[:durability] 逐项解析；越界/坏项跳过保留默认
    if (const char* iv = detail::findKey(line, "inv")) {
        const char* p = iv;
        for (int i = 0; i < kSaveInventorySlots; ++i) {
            char* end = nullptr;
            const long id = std::strtol(p, &end, 10);
            if (end == p) break;
            if (id < 0 || id > 255) {
                if (*end == ':') { ++end; std::strtol(end, &end, 10); }
                if (*end == ':') { ++end; std::strtol(end, &end, 10); }
                p = end;
                if (*p == ',') ++p;
                continue;
            }
            long cnt = 0;
            long dur = 0;
            if (*end == ':') {
                char* e2 = nullptr;
                cnt = std::strtol(end + 1, &e2, 10);
                end = e2;
            }
            if (*end == ':') {
                char* e3 = nullptr;
                dur = std::strtol(end + 1, &e3, 10);
                end = e3;
            }
            if (cnt < 0) cnt = 0;
            if (cnt > 64) cnt = 64;
            if (id == 0) cnt = 0;
            out.invId[i] = (uint8_t)id;
            out.invCount[i] = (uint8_t)cnt;
            if (isTool((uint8_t)id) && cnt > 0) {
                const int maxD = maxDurabilityFor((uint8_t)id);
                if (dur <= 0 || dur > maxD) dur = maxD;   // 旧存档/坏值 -> 满耐久
                out.invDur[i] = (uint8_t)dur;
            } else {
                out.invDur[i] = 0;
            }
            p = end;
            if (*p == ',') ++p;
        }
        any = true;
    }

    out.valid = any;
    return any;
}

} // namespace game
