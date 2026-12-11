// worlds_selftest.cpp —— 世界管理（saves/ 目录）自检
//
// 只在临时目录里造文件，不碰真正的 saves/：
// 用 _rmdir / _unlink + 自建目录树，跑完清理干净。
// 删除到回收站涉及 Windows shell，不在自检里做（真机验证）。
#include "../src/worlds.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_fail = 0;
int g_total = 0;

#define CHECK(cond, fmt, ...)                                      \
    do {                                                           \
        ++g_total;                                                 \
        if (!(cond)) {                                             \
            ++g_fail;                                              \
            std::printf("  [FAIL] " fmt "\n", ##__VA_ARGS__);      \
        } else {                                                   \
            std::printf("  [ok]   " fmt "\n", ##__VA_ARGS__);      \
        }                                                          \
    } while (0)

const char* kRoot = "_worlds_test";

// 删除一个目录里所有文件，并递归删子目录（深度不限）。
// 测试专用，别在生产代码里用这么粗暴的写法。
void purgeDir(const std::string& dir) {
#ifdef _WIN32
    const std::string pattern = game::joinPath(dir, "*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    std::vector<std::string> dirs;
    do {
        const std::string name = fd.cFileName;
        if (name == "." || name == "..") continue;
        const std::string full = game::joinPath(dir, name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            dirs.push_back(full);
        } else {
            DeleteFileA(full.c_str());
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    for (const auto& d : dirs) {
        purgeDir(d);
        RemoveDirectoryA(d.c_str());
    }
#endif
}

void resetTestRoot() {
#ifdef _WIN32
    // 迁档测试会在 root 下再建 saves/ 和 legacy/ 两层，
    // 所以必须递归删，不能只删两层——之前就是这样残留导致跨用例污染。
    purgeDir(kRoot);
    RemoveDirectoryA(kRoot);
#endif
    game::ensureDir(kRoot);
}

void putFile(const std::string& path, const char* text) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fputs(text, f);
    std::fclose(f);
}

// ---------------- 1. 名字校验 ----------------
void testNameValidation() {
    std::printf("\n[1] 世界名校验\n");
    std::string why;

    CHECK(game::validWorldName("MyWorld", &why), "普通名字 OK");
    CHECK(game::validWorldName("世界1", &why), "中文名字 OK");
    CHECK(game::validWorldName("a_b-c", &why), "下划线连字符 OK");

    CHECK(!game::validWorldName("", &why), "空名被拒");
    CHECK(!game::validWorldName("..", &why), "\"..\" 被拒（目录穿越）");
    CHECK(!game::validWorldName("a\\b", &why), "反斜杠被拒");
    CHECK(!game::validWorldName("a/b", &why), "正斜杠被拒");
    CHECK(!game::validWorldName("C:foo", &why), "盘符被拒");
    CHECK(!game::validWorldName("a<b>", &why), "尖括号被拒");
    CHECK(!game::validWorldName("a?b", &why), "问号被拒");
    CHECK(!game::validWorldName("a*b", &why), "星号被拒");
    CHECK(!game::validWorldName(".hidden", &why), "点开头被拒");
    CHECK(!game::validWorldName("trail.", &why), "点结尾被拒");
    CHECK(!game::validWorldName("CON", &why), "保留名 CON 被拒");
    CHECK(!game::validWorldName("com1", &why), "保留名 com1 被拒（大小写不敏感）");
    CHECK(!game::validWorldName(std::string(65, 'a'), &why), "超长名字被拒");
    CHECK(why == "名字不能超过 64 字符", "超长给出正确原因");
}

// ---------------- 2. 路径与格式化 ----------------
void testHelpers() {
    std::printf("\n[2] 路径与格式化\n");
    CHECK(game::joinPath("saves", "a") == "saves\\a", "joinPath 补反斜杠");
    CHECK(game::joinPath("saves\\", "a") == "saves\\a", "已有反斜杠不重复");
    // 期望值从常量派生，不写死目录名——目录布局由 paths.h 单源决定，
    // 写死会让"改布局"看起来像"功能坏了"（实测：搬进 .local/saves 后
    // 这两条断言失败，但代码是对的）。
    CHECK(game::worldDir("Foo") == game::joinPath(game::kSavesDir, "Foo"), "worldDir");
    CHECK(game::worldDbPath("Foo") == game::joinPath(game::joinPath(game::kSavesDir, "Foo"), "world.db"),
          "worldDbPath");

    CHECK(game::stripDbSuffix("world.db") == "world", "world.db -> world");
    CHECK(game::stripDbSuffix("WORLD.DB") == "WORLD", "大写后缀也去掉");
    CHECK(game::stripDbSuffix("my.world.db") == "my.world", "只去最后一个 .db");
    CHECK(game::stripDbSuffix("world") == "world", "无后缀原样");

    CHECK(game::formatBytes(0) == "0 B", "0 -> 0 B");
    CHECK(game::formatBytes(1024) == "1.0 KB", "1024 -> 1.0 KB");
    CHECK(game::formatBytes(1024 * 1024) == "1.0 MB", "1 MiB -> 1.0 MB");
    CHECK(game::formatUnixTime(0) == "从未", "时间 0 -> 从未");
    const std::string t = game::formatUnixTime(1764837000LL);
    CHECK(t.size() == 16 && t[4] == '-' && t[13] == ':', "有效时间格式：%s", t.c_str());
}

// ---------------- 3. 新建 + 扫描 ----------------
void testCreateScan() {
    std::printf("\n[3] 新建与扫描\n");
    resetTestRoot();

    CHECK(game::scanWorlds(kRoot).empty(), "空目录扫描结果为空");

    auto r = game::createWorld("Alpha", kRoot);
    CHECK(r.ok, "新建 Alpha 成功");
    CHECK(game::dirExists(game::joinPath(kRoot, "Alpha")), "Alpha 目录存在");
    // 只建目录、没建 db 不算世界
    CHECK(game::scanWorlds(kRoot).size() == 0, "没有 world.db 的目录不算世界");

    putFile(game::joinPath(game::joinPath(kRoot, "Alpha"), game::kDbName), "alpha-data");

    r = game::createWorld("Beta", kRoot);
    CHECK(r.ok, "新建 Beta 成功");
    putFile(game::joinPath(game::joinPath(kRoot, "Beta"), game::kDbName), "beta-data-longer");

    // 造一个没有 db 的目录，扫描时要忽略
    game::ensureDir(game::joinPath(kRoot, "NoDb"));

    const auto list = game::scanWorlds(kRoot);
    CHECK(list.size() == 2, "扫描到 2 个世界（实际 %zu）", list.size());
    if (list.size() == 2) {
        CHECK(list[0].name == "Beta" || list[0].name == "Alpha", "首项是世界名");
        CHECK(list[0].bytes > 0, "世界大小 > 0");
        CHECK(list[0].modifiedUnix > 0, "修改时间 > 0");
        CHECK(!list[0].dbPath.empty(), "dbPath 非空");
    }
}

// ---------------- 4. 重名与非法名 ----------------
void testDuplicate() {
    std::printf("\n[4] 重名保护\n");
    resetTestRoot();
    game::createWorld("Same", kRoot);
    putFile(game::joinPath(game::joinPath(kRoot, "Same"), game::kDbName), "data");

    auto r = game::createWorld("Same", kRoot);
    CHECK(!r.ok && r.error == "同名世界已存在", "重名被拒：%s", r.error.c_str());

    r = game::createWorld("bad/name", kRoot);
    CHECK(!r.ok, "非法名字被拒：%s", r.error.c_str());
}

// ---------------- 5. 复制 ----------------
void testCopy() {
    std::printf("\n[5] 复制世界\n");
    resetTestRoot();
    game::createWorld("Src", kRoot);
    putFile(game::joinPath(game::joinPath(kRoot, "Src"), game::kDbName), "important-data");

    auto r = game::copyWorld("Src", "Copy", kRoot);
    CHECK(r.ok, "复制成功：%s", r.error.c_str());
    CHECK(game::scanWorlds(kRoot).size() == 2, "复制后 2 个世界");

    // 读回内容逐字节相同
    std::FILE* f = std::fopen(game::joinPath(game::joinPath(kRoot, "Copy"), game::kDbName).c_str(), "rb");
    CHECK(f != nullptr, "副本 db 存在");
    if (f) {
        char buf[64] = {};
        const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
        std::fclose(f);
        CHECK(std::string(buf, n) == "important-data", "副本内容与源相同");
    }

    // 目标已存在时不覆盖
    r = game::copyWorld("Src", "Copy", kRoot);
    CHECK(!r.ok && r.error == "目标世界已存在", "目标重名被拒");

    // 非法目标名
    r = game::copyWorld("Src", "../escape", kRoot);
    CHECK(!r.ok, "非法目标名被拒");
}

// ---------------- 6. 重命名 ----------------
void testRename() {
    std::printf("\n[6] 重命名世界\n");
    resetTestRoot();
    game::createWorld("Old", kRoot);
    putFile(game::joinPath(game::joinPath(kRoot, "Old"), game::kDbName), "keep-me");

    auto r = game::renameWorld("Old", "New", kRoot);
    CHECK(r.ok, "重命名成功：%s", r.error.c_str());
    CHECK(!game::dirExists(game::joinPath(kRoot, "Old")), "旧目录消失");
    CHECK(game::dirExists(game::joinPath(kRoot, "New")), "新目录存在");

    const auto list = game::scanWorlds(kRoot);
    CHECK(list.size() == 1 && list[0].name == "New", "扫描只见 New");

    std::FILE* f = std::fopen(game::joinPath(game::joinPath(kRoot, "New"), game::kDbName).c_str(), "rb");
    CHECK(f != nullptr, "数据文件跟着改名");
    if (f) {
        char buf[32] = {};
        const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
        std::fclose(f);
        CHECK(std::string(buf, n) == "keep-me", "内容未丢");
    }

    r = game::renameWorld("New", "New", kRoot);
    CHECK(!r.ok, "同名重命名被拒");
}

// ---------------- 7. 旧档迁移 ----------------
void testMigrate() {
    std::printf("\n[7] 旧档迁移\n");
    resetTestRoot();

    // 在 fromDir 造两个旧档
    const std::string from = game::joinPath(kRoot, "legacy");
    game::ensureDir(from);
    putFile(game::joinPath(from, "world.db"), "legacy-world");
    putFile(game::joinPath(from, "Second.db"), "legacy-second");
    // 不是 .db 的不能动
    putFile(game::joinPath(from, "notes.txt"), "keep");

    const std::string to = game::joinPath(kRoot, "saves");
    const int n = game::migrateLegacy(from, to);
    CHECK(n == 2, "迁移 2 个旧档（实际 %d）", n);

    CHECK(game::fileExists(game::joinPath(to, "world\\world.db")), "world.db 就位");
    CHECK(game::fileExists(game::joinPath(to, "Second\\world.db")), "Second.db 改名 world.db");
    CHECK(!game::fileExists(game::joinPath(from, "world.db")), "原文件已移走");
    CHECK(game::fileExists(game::joinPath(from, "notes.txt")), "非 db 文件未动");

    // 再跑一次应幂等（源没了，不动目标）
    const int n2 = game::migrateLegacy(from, to);
    CHECK(n2 == 0, "重复迁移不动已有世界（第二次 %d）", n2);
    CHECK(game::scanWorlds(to).size() == 2, "目标仍是 2 个世界");
}

// ---------------- 8. 端到端 ----------------
void testEndToEnd() {
    std::printf("\n[8] 端到端：迁移 -> 选 -> 复制 -> 改名 -> 进游戏路径\n");
    resetTestRoot();

    const std::string from = game::joinPath(kRoot, "legacy");
    game::ensureDir(from);
    putFile(game::joinPath(from, "world.db"), "old-save");
    const std::string to = game::joinPath(kRoot, "saves");
    CHECK(game::migrateLegacy(from, to) == 1, "迁移旧档");

    auto list = game::scanWorlds(to);
    CHECK(list.size() == 1, "选档列表 1 项");
    const std::string chosen = list[0].name;

    CHECK(game::copyWorld(chosen, "Backup", to).ok, "备份");
    CHECK(game::renameWorld(chosen, "Main", to).ok, "改名");

    list = game::scanWorlds(to);
    CHECK(list.size() == 2, "最终 2 个世界");
    CHECK(game::fileExists(game::joinPath(to, "Main\\world.db")),
          "进游戏路径 saves/Main/world.db 存在");
}

} // namespace

int main() {
    std::printf("=== 世界管理自检 ===\n");
    testNameValidation();
    testHelpers();
    testCreateScan();
    testDuplicate();
    testCopy();
    testRename();
    testMigrate();
    testEndToEnd();
    resetTestRoot();
    game::ensureDir("_worlds_test");
#ifdef _WIN32
    RemoveDirectoryA("_worlds_test");
#endif

    std::printf("\n=== 结果：%s（%d 项，失败 %d）===\n",
                g_fail == 0 ? "PASS" : "FAIL", g_total, g_fail);
    return g_fail == 0 ? 0 : 1;
}
