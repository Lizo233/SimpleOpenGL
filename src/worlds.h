// worlds.h —— 存档目录扫描（列出可选的 .db 文件）
//
// 只做文件名 + 大小 + 修改时间的枚举，不打开数据库。
// 打开数据库要建连接、跑 SQLite，成本高且会创建文件；
// 选存档界面只需要「有哪些存档、多大、什么时候玩的」。
//
// 用 Win32 的 FindFirstFile，不引 <filesystem>：
// 项目其他地方都没用过 std::filesystem，它的 error_code 版本在 MSVC 上
// 行为容易踩坑（抛异常 vs 返回错误），这里用 Find API 直白得多。
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace game {

struct WorldEntry {
    std::string name;          // 文件名（含 .db 后缀）
    std::string title;         // 去掉后缀的显示名
    long long   bytes = 0;
    long long   modifiedUnix = 0;   // 最后修改时间（Unix 秒）
    bool        exists = true;
};

// 把 Unix 秒格式化成 "2026-12-04 16:30"，失败时返回 "从未"
inline std::string formatUnixTime(long long t) {
    if (t <= 0) return "从未";
#ifdef _WIN32
    // FILETIME 起点是 1601-01-01，Unix 起点是 1970-01-01，差 11644473600 秒
    const long long kUnixToFile = 116444736000000000LL;   // 100ns 单位
    ULARGE_INTEGER u;
    u.QuadPart = (ULONGLONG)(t * 10000000LL + kUnixToFile);
    FILETIME ft;
    ft.dwLowDateTime = u.LowPart;
    ft.dwHighDateTime = u.HighPart;
    FILETIME local;
    SYSTEMTIME st;
    if (!FileTimeToLocalFileTime(&ft, &local)) return "?";
    if (!FileTimeToSystemTime(&local, &st)) return "?";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return buf;
#else
    return "?";
#endif
}

// 把字节数格式化成 "16 KB" / "3.4 MB"
inline std::string formatBytes(long long n) {
    char buf[64];
    if (n < 1024) {
        std::snprintf(buf, sizeof(buf), "%lld B", n);
    } else if (n < 1024LL * 1024) {
        std::snprintf(buf, sizeof(buf), "%.1f KB", (double)n / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%.1f MB", (double)n / (1024.0 * 1024.0));
    }
    return buf;
}

// 去掉末尾的 .db（不区分大小写），得到显示名
inline std::string stripDbSuffix(const std::string& file) {
    if (file.size() > 3) {
        const char* tail = file.c_str() + file.size() - 3;
        if (tail[0] == '.' && (tail[1] == 'd' || tail[1] == 'D')
            && (tail[2] == 'b' || tail[2] == 'B')) {
            return file.substr(0, file.size() - 3);
        }
    }
    return file;
}

// 扫描目录下所有 *.db，按修改时间从新到旧排序。
// dir 为空或 "." 表示当前目录。
inline std::vector<WorldEntry> scanWorlds(const std::string& dir = ".") {
    std::vector<WorldEntry> out;
#ifdef _WIN32
    std::string pattern = dir;
    if (!pattern.empty() && pattern.back() != '\\' && pattern.back() != '/') {
        pattern += '\\';
    }
    pattern += "*.db";

    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;

    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;

        WorldEntry e;
        e.name = fd.cFileName;
        e.title = stripDbSuffix(e.name);
        e.bytes = ((long long)fd.nFileSizeHigh << 32) | (long long)fd.nFileSizeLow;
        // FILETIME -> Unix 秒
        ULARGE_INTEGER u;
        u.LowPart = fd.ftLastWriteTime.dwLowDateTime;
        u.HighPart = fd.ftLastWriteTime.dwHighDateTime;
        const long long kUnixToFile = 116444736000000000LL;
        e.modifiedUnix = ((long long)u.QuadPart - kUnixToFile) / 10000000LL;
        out.push_back(std::move(e));
    } while (FindNextFileA(h, &fd));
    FindClose(h);

    // 最近的排前面。修改时间相同（同一秒内创建）时按名字，保证顺序稳定。
    std::sort(out.begin(), out.end(), [](const WorldEntry& a, const WorldEntry& b) {
        if (a.modifiedUnix != b.modifiedUnix) return a.modifiedUnix > b.modifiedUnix;
        return a.name < b.name;
    });
#else
    (void)dir;
#endif
    return out;
}

} // namespace game
