// paths.h —— 运行时数据目录的唯一来源
//
// 为什么要有这个文件：原先 "log/"、"shots/"、"control/"、"saves/" 这些
// 字符串散落在 8 个文件里，各写各的。想换布局就得逐个改，漏一个就
// 出现"一半写到新位置、一半还在旧位置"的分裂状态。
//
// 布局约定：
//   .local/            所有运行期产物（不入库，.gitignore 忽略）
//     ├─ log/          日志
//     ├─ shots/        截图
//     ├─ control/      gctl 控制通道的端口文件
//     ├─ saves/        存档
//     ├─ out/          --capture 等自检产物
//     └─ work/         临时诊断
//   assets/            只读素材（入库）
//
// 关键区分：**入库的东西用相对路径，不入库的可以用绝对路径**。
// assets/ 是仓库的一部分，跟随 exe 所在目录，拷到别的机器也能用；
// .local/ 是本机运行状态，跟机器绑定，路径里有用户名无所谓。
//
// 这个区分不是洁癖：assets/ 若写成绝对路径，仓库就不是可移植的了，
// 别人 clone 下来直接跑不了。而 .local/ 写绝对路径反而是对的——
// 它本来就只属于这台机器。
#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>

namespace paths {

namespace fs = std::filesystem;

// 运行期数据根目录（相对 exe 当前工作目录）。
inline constexpr const char* kLocalDir = ".local";

inline constexpr const char* kLogDir     = ".local/log";
inline constexpr const char* kShotsDir   = ".local/shots";
inline constexpr const char* kControlDir = ".local/control";
inline constexpr const char* kSavesDir   = ".local/saves";
inline constexpr const char* kOutDir     = ".local/out";
inline constexpr const char* kWorkDir    = ".local/work";

// 只读素材目录（入库，相对路径）。
inline constexpr const char* kAssetsDir = "assets";

// 递归建目录，已存在返回 true。
inline bool ensureDir(const std::string& dir) {
    std::error_code ec;
    if (fs::exists(dir, ec)) return fs::is_directory(dir, ec);
    fs::create_directories(dir, ec);
    return !ec;
}

// 拼接子路径，自动补分隔符。
inline std::string join(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    const char last = a.back();
    if (last == '/' || last == '\\') return a + b;
    return a + "/" + b;
}

// 一次性建好所有运行期目录。启动时调一次。
// 返回 false 表示至少一个目录建不出来——调用方应当记日志但继续跑
// （没有 log 目录不该导致游戏起不来）。
inline bool ensureLayout() {
    bool ok = ensureDir(kLocalDir);
    ok = ensureDir(kLogDir)     && ok;
    ok = ensureDir(kShotsDir)   && ok;
    ok = ensureDir(kControlDir) && ok;
    ok = ensureDir(kSavesDir)   && ok;
    ok = ensureDir(kOutDir)     && ok;
    ok = ensureDir(kWorkDir)    && ok;
    return ok;
}

// 注意本头刻意**不 include windows.h**：paths.h 会被 storage.h 这类
// 纯数据头包含，而 windows.h 的 far/near/min/max 是宏，会破坏正常代码
// （实测：persistence_selftest 里一个叫 far 的变量被宏替换成空，于是
// requestLoad(far) 变成 requestLoad() 编译失败）。需要 Win32 API 时
// 在调用点自己包含 windows.h。

} // namespace paths
