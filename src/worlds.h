// worlds.h —— 世界（存档）管理
//
// 目录结构（Minecraft 风格：一个世界一个文件夹）：
//   saves/
//     MyWorld/
//       world.db        ← 区块与 meta
//       world.db-wal    ← SQLite WAL（打开期间临时存在）
//       world.db-shm
//     AnotherWorld/
//       world.db
//   回收站/
//     MyWorld_20261205_164500/    ← 删掉的世界搬到这里，可恢复
//
// 历史兼容：老版本把存档放在当前目录的 *.db（world.db / foo.db）。
// migrateLegacy() 会把它们一个个搬进 saves/<名字>/world.db，
// 原文件用 MoveFile 移动（同盘是原子重命名，不丢数据）。
//
// 约定：
//   - 本文件只做文件系统操作，不碰 SQLite、不碰 World。
//   - 所有「删」都是移进回收站，绝不永久删除；要彻底清除由用户手动完成。
//   - 用 Win32 FindFirstFile / SHFileOperation，不引 <filesystem>：
//     项目其他地方都没用过它，且 SHFileOperation 能走回收站语义。
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "paths.h"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <shellapi.h>
#endif

namespace game {

// ---------------- 固定布局 ----------------
// 目录位置统一来自 paths.h，不在这里另写一份字符串。
inline constexpr const char* kSavesDir = paths::kSavesDir;
inline constexpr const char* kTrashDir = "回收站";
inline constexpr const char* kDbName = "world.db";

struct WorldEntry {
    std::string name;          // 世界名（文件夹名，也是显示名）
    std::string dbPath;        // saves/<name>/world.db
    long long   bytes = 0;     // 该世界目录内所有文件总大小
    long long   modifiedUnix = 0;  // world.db 最后修改时间（Unix 秒）
};

// ---------------- 时间 / 大小格式化 ----------------

// Unix 秒 -> "2026-12-05 16:45"，失败返回 "从未"
inline std::string formatUnixTime(long long t) {
    if (t <= 0) return "从未";
#ifdef _WIN32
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
    (void)t;
    return "?";
#endif
}

// 字节 -> "16.0 KB" / "3.4 MB"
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

// ---------------- 路径工具 ----------------

inline std::string joinPath(const std::string& dir, const std::string& leaf) {
    if (dir.empty()) return leaf;
    const char last = dir.back();
    if (last == '\\' || last == '/') return dir + leaf;
    return dir + '\\' + leaf;
}

inline std::string worldDir(const std::string& name) {
    return joinPath(kSavesDir, name);
}

inline std::string worldDbPath(const std::string& name) {
    return joinPath(worldDir(name), kDbName);
}

// 去掉末尾的 .db（不区分大小写），用于迁移旧档时取世界名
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

// ---------------- 目录 / 文件基础操作 ----------------

inline bool dirExists(const std::string& path) {
#ifdef _WIN32
    const DWORD a = GetFileAttributesA(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    (void)path;
    return false;
#endif
}

inline bool fileExists(const std::string& path) {
#ifdef _WIN32
    const DWORD a = GetFileAttributesA(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
    (void)path;
    return false;
#endif
}

inline bool ensureDir(const std::string& path) {
#ifdef _WIN32
    if (dirExists(path)) return true;
    return CreateDirectoryA(path.c_str(), nullptr) != 0;
#else
    (void)path;
    return false;
#endif
}

// 目录内所有普通文件的字节数总和（只算一层，够用）
inline long long dirSize(const std::string& path) {
    long long sum = 0;
#ifdef _WIN32
    const std::string pattern = joinPath(path, "*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const long long sz = ((long long)fd.nFileSizeHigh << 32) | (long long)fd.nFileSizeLow;
        sum += sz;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    (void)path;
#endif
    return sum;
}

// ---------------- 世界名校验 ----------------
//
// 世界名直接当文件夹名，必须挡掉：
//   - 空名 / 纯空白
//   - 路径分隔符（.. \ /）与盘符（:）—— 防目录穿越
//   - Windows 保留字符 <>:"|?* 与控制字符
//   - 以点开头或结尾（Windows 会自动去掉）
//   - 保留名 CON/PRN/AUX/NUL/COM1..9/LPT1..9
inline bool validWorldName(const std::string& name, std::string* why = nullptr) {
    const auto fail = [why](const char* msg) {
        if (why) *why = msg;
        return false;
    };
    if (name.empty()) return fail("名字不能为空");
    if (name.size() > 64) return fail("名字不能超过 64 字符");

    for (unsigned char c : name) {
        if (c <= 0x20) return fail("不能包含控制字符或空格开头");
        if (c == '<' || c == '>' || c == ':' || c == '"' || c == '/'
            || c == '\\' || c == '|' || c == '?' || c == '*') {
            return fail("包含 Windows 不允许的字符");
        }
    }
    if (name.front() == '.') return fail("不能以点开头");
    if (name.back() == '.') return fail("不能以点结尾");

    // 保留设备名（大小写不敏感）
    std::string up;
    up.reserve(name.size());
    for (unsigned char c : name) up.push_back((char)std::toupper(c));
    static const char* kReserved[] = {
        "CON", "PRN", "AUX", "NUL",
        "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
        "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
    };
    for (const char* r : kReserved) {
        if (up == r) return fail("这是 Windows 保留名");
    }
    if (why) why->clear();
    return true;
}

// ---------------- 扫描 ----------------

// 扫描 saves/ 下所有含 world.db 的子目录，按修改时间从新到旧排序。
// 不打开数据库，只读文件名、大小与修改时间。
inline std::vector<WorldEntry> scanWorlds(const std::string& root = kSavesDir) {
    std::vector<WorldEntry> out;
#ifdef _WIN32
    const std::string pattern = joinPath(root, "*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        const std::string dname = fd.cFileName;
        if (dname == "." || dname == "..") continue;

        const std::string db = joinPath(joinPath(root, dname), kDbName);
        WIN32_FIND_DATAA dbFd;
        HANDLE dh = FindFirstFileA(db.c_str(), &dbFd);
        if (dh == INVALID_HANDLE_VALUE) continue;   // 没有 world.db，不算世界
        FindClose(dh);

        WorldEntry e;
        e.name = dname;
        e.dbPath = db;
        e.bytes = dirSize(joinPath(root, dname));
        ULARGE_INTEGER u;
        u.LowPart = dbFd.ftLastWriteTime.dwLowDateTime;
        u.HighPart = dbFd.ftLastWriteTime.dwHighDateTime;
        const long long kUnixToFile = 116444736000000000LL;
        e.modifiedUnix = ((long long)u.QuadPart - kUnixToFile) / 10000000LL;
        out.push_back(std::move(e));
    } while (FindNextFileA(h, &fd));
    FindClose(h);

    std::sort(out.begin(), out.end(), [](const WorldEntry& a, const WorldEntry& b) {
        if (a.modifiedUnix != b.modifiedUnix) return a.modifiedUnix > b.modifiedUnix;
        return a.name < b.name;
    });
#else
    (void)root;
#endif
    return out;
}

// ---------------- 创建 / 复制 / 重命名 ----------------

struct OpResult {
    bool ok = false;
    std::string error;
};

// 新建空世界：建目录即可，world.db 由 storage.open() 时创建。
// 这样即使 SQLite 打不开，也不会留下一个「有目录没数据库」的假世界。
inline OpResult createWorld(const std::string& name, const std::string& root = kSavesDir) {
    std::string why;
    if (!validWorldName(name, &why)) return { false, why };
    if (!ensureDir(root)) return { false, "无法创建 saves 目录" };
    const std::string dir = joinPath(root, name);
    if (dirExists(dir) || fileExists(dir)) return { false, "同名世界已存在" };
#ifdef _WIN32
    if (!CreateDirectoryA(dir.c_str(), nullptr)) return { false, "创建世界目录失败" };
#else
    (void)dir;
#endif
    return { true, "" };
}

// 目录整体复制（递归一层足够：世界目录里只有 world.db / -wal / -shm）。
// 复制前会校验目标不存在；复制失败会把已复制的文件删掉，不留半成品。
inline OpResult copyWorld(const std::string& srcName, const std::string& dstName,
                          const std::string& root = kSavesDir) {
    std::string why;
    if (!validWorldName(dstName, &why)) return { false, why };
    const std::string src = joinPath(root, srcName);
    const std::string dst = joinPath(root, dstName);
    if (!dirExists(src)) return { false, "源世界不存在" };
    if (dirExists(dst) || fileExists(dst)) return { false, "目标世界已存在" };

#ifdef _WIN32
    if (!CreateDirectoryA(dst.c_str(), nullptr)) return { false, "创建目标目录失败" };
    const std::string pattern = joinPath(src, "*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        RemoveDirectoryA(dst.c_str());
        return { false, "源目录为空或不可读" };
    }
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const std::string from = joinPath(src, fd.cFileName);
        const std::string to = joinPath(dst, fd.cFileName);
        if (!CopyFileA(from.c_str(), to.c_str(), TRUE)) {
            FindClose(h);
            // 回滚：删掉本次复制的文件（不递归，世界目录本就只有一层）
            WIN32_FIND_DATAA cd;
            HANDLE ch = FindFirstFileA(joinPath(dst, "*").c_str(), &cd);
            if (ch != INVALID_HANDLE_VALUE) {
                do {
                    if (!(cd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                        DeleteFileA(joinPath(dst, cd.cFileName).c_str());
                    }
                } while (FindNextFileA(ch, &cd));
                FindClose(ch);
            }
            RemoveDirectoryA(dst.c_str());
            return { false, "复制文件失败" };
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    (void)src; (void)dst;
#endif
    return { true, "" };
}

inline OpResult renameWorld(const std::string& oldName, const std::string& newName,
                            const std::string& root = kSavesDir) {
    std::string why;
    if (!validWorldName(newName, &why)) return { false, why };
    const std::string src = joinPath(root, oldName);
    const std::string dst = joinPath(root, newName);
    if (!dirExists(src)) return { false, "源世界不存在" };
    if (dirExists(dst) || fileExists(dst)) return { false, "目标世界已存在" };
#ifdef _WIN32
    if (!MoveFileA(src.c_str(), dst.c_str())) return { false, "重命名失败" };
#else
    (void)src; (void)dst;
#endif
    return { true, "" };
}

// ---------------- 删除到回收站 ----------------
//
// 用 SHFileOperation + FOF_ALLOWUNDO 走 Windows 回收站，
// 这样删错了还能还原。二次确认由 UI 层负责（本函数不弹窗）。
inline OpResult recycleWorld(const std::string& name,
                             const std::string& root = kSavesDir) {
    const std::string dir = joinPath(root, name);
    if (!dirExists(dir)) return { false, "世界不存在" };
#ifdef _WIN32
    // SHFILEOPSTRUCT 的 pFrom 必须是双 null 结尾
    std::string from = dir;
    from.push_back('\0');
    from.push_back('\0');

    SHFILEOPSTRUCTA op = {};
    op.hwnd = nullptr;
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT;

    const int rc = SHFileOperationA(&op);
    if (rc != 0) return { false, "移入回收站失败（错误码 " + std::to_string(rc) + "）" };
    if (op.fAnyOperationsAborted) return { false, "操作被取消" };
#else
    (void)dir;
#endif
    return { true, "" };
}

// ---------------- 旧档迁移 ----------------
//
// 把当前目录下散落的 *.db 搬进 saves/<名字>/world.db。
// 用 MoveFileA（同盘原子重命名），失败时原文件仍在，不丢数据。
// 返回成功迁移的个数；跳过名字非法的、目标已存在的。
inline int migrateLegacy(const std::string& fromDir = ".",
                         const std::string& toRoot = kSavesDir) {
    int moved = 0;
#ifdef _WIN32
    const std::string pattern = joinPath(fromDir, "*.db");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;

    std::vector<std::string> files;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            files.push_back(fd.cFileName);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);

    ensureDir(toRoot);
    for (const std::string& file : files) {
        const std::string name = stripDbSuffix(file);
        std::string why;
        if (!validWorldName(name, &why)) continue;   // 名字不合法，跳过不动
        const std::string dir = joinPath(toRoot, name);
        if (dirExists(dir) || fileExists(dir)) continue;   // 目标已存在，别覆盖
        if (!CreateDirectoryA(dir.c_str(), nullptr)) continue;
        const std::string src = joinPath(fromDir, file);
        const std::string dst = joinPath(dir, kDbName);
        if (MoveFileA(src.c_str(), dst.c_str())) ++moved;
        else RemoveDirectoryA(dir.c_str());   // 没搬成就别留空目录
    }
#else
    (void)fromDir; (void)toRoot;
#endif
    return moved;
}

} // namespace game
