// storage.h —— 区块存档（SQLite）+ 独立 I/O 线程
//
// 职责边界（用户指定）：
//   主线程      ── 只算「该加载/卸载哪些 chunk」（WorldLoader 的事），
//                  以及把结果装进 World、标脏、通知渲染
//   存储线程    ── 取数据（先查库，库里没有就跑噪声生成）与存数据
//
// 为什么把「跑噪声」也放到这个线程：地形生成每块要算 256 次 fBm
// （每次 4 个 octave），实测约 0.3~0.5 ms/块。一帧加载 64 块就是 30 ms，
// 主线程直接卡死。放进这个线程后主线程完全不参与，帧率不受加载影响。
//
// 线程模型：
//   一个线程 + 一个 FIFO 任务队列 + 一个结果队列。
//   FIFO 顺序是正确性的关键：玩家走出卸载半径（入队 Save）再走回来
//   （入队 Load），同一个队列保证 Load 一定在 Save 之后执行，
//   读到的就是刚写进去的数据，不会「卸载后立刻回来结果方块复活」。
//
// 只存被改过的 chunk：
//   从噪声生成、一个方块都没动过的 chunk 不写库——重新生成得到的结果
//   和它一模一样，存了纯属浪费（R=16 时 26301 块 × 4096 字节 = 103 MB）。
//   靠 Chunk::modified 标志判断，见 chunk.h。
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "chunk.h"
#include "chunkgen.h"
#include "terrain.h"
#include "paths.h"

// SQLite 的 C 接口。用它而不是 winsqlite3.dll：
//   - 系统自带的 winsqlite3 是 3.43.2，版本随 Windows 更新漂移；
//   - amalgamation 是 3.54.1，源码固定在仓库里，行为可复现。
// 只有 storage.h 这一处接触 sqlite3.h，其余代码不依赖它。
#include "sqlite3.h"

namespace world {

// ---------------- 存储配置 ----------------
struct StorageConfig {
    // 数据库文件路径。相对路径按进程工作目录解析。
    // 默认落在存档目录下；目录布局统一由 paths.h 提供。
    std::string dbPath = std::string(paths::kSavesDir) + "/world.db";

    // 地形参数：库里没有这一块时按它现生成。
    // 必须与主线程用的完全一致，否则存档区域与新区接不上。
    terrain::Config terrain;
};

// ---------------- 统计 ----------------
struct StorageStats {
    long long loadRequests = 0;   // 请求加载次数
    long long dbHits       = 0;   // 其中库里有数据的次数
    long long generated    = 0;   // 库里没有、现生成的次数
    long long saveRequests = 0;   // 请求保存次数
    long long savedChunks  = 0;   // 实际写入的 chunk 数
    long long errors       = 0;   // SQLite 报错次数
    int       queueDepth   = 0;   // 当前排队任务数
};

// ---------------- ChunkStorage ----------------
class ChunkStorage {
public:
    // 加载结果：主线程通过 takeResult() 取回。
    // 无论数据来自数据库还是现生成，found 恒为 true——
    // 因为「这个位置一定有一块数据」，来源差异主线程不关心。
    struct LoadResult {
        ChunkPos pos;
        bool     fromDb = false;                 // 仅用于统计与诊断
        uint8_t  blocks[kChunkVolume] = {};
    };

    ChunkStorage() = default;
    ~ChunkStorage() { shutdown(); }

    ChunkStorage(const ChunkStorage&) = delete;
    ChunkStorage& operator=(const ChunkStorage&) = delete;

    // 打开数据库并启动存储线程。返回 false 表示打开失败
    // （路径不可写、文件损坏等），此时对象处于「不可用」状态：
    // 所有 request* 变成空操作，游戏照常跑（只是不存档）。
    //
    // 阻塞到存储线程确认数据库可用为止（最多几百毫秒），
    // 这样调用方能立刻知道成功与否，不用异步查询状态。
    bool open(const StorageConfig& cfg) {
        if (thread_.joinable()) return false;
        cfg_ = cfg;
        openOk_ = false;
        openDone_ = false;
        quit_ = false;

        thread_ = std::thread(&ChunkStorage::threadMain, this);

        std::unique_lock<std::mutex> lk(mutex_);
        cvOpen_.wait(lk, [this] { return openDone_; });
        running_.store(openOk_);
        return openOk_;
    }

    // 停止存储线程。会先把队列里所有任务（含待保存的 chunk）执行完，
    // 再退出——否则玩家最后一次挖的方块会丢。
    void shutdown() {
        if (!thread_.joinable()) return;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            quit_ = true;
        }
        cvWork_.notify_all();
        thread_.join();
        running_.store(false);
    }

    bool isOpen() const { return openOk_; }

    // ---------------- 主线程接口 ----------------

    // 请求加载一块。存储线程会先查库，查不到就按 terrain 配置现生成。
    // 结果通过 takeResult() 取回。
    //
    // 调用方必须自己保证「同一块不要重复请求」——重复请求不会出错，
    // 只是多做一次生成（白烧 CPU）。WorldLoader 用 pending 集合去重。
    void requestLoad(const ChunkPos& p) {
        if (!openOk_) return;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            Task t;
            t.kind = Task::Load;
            t.pos = p;
            tasks_.push_back(std::move(t));
            ++stats_.loadRequests;
        }
        cvWork_.notify_one();
    }

    // 请求保存一块。blocks 必须是 kChunkVolume 字节的快照，
    // 本函数内部拷贝一份——调用方随后可以立刻销毁自己的副本
    // （World 会在卸载时丢掉这个 chunk）。
    void requestSave(const ChunkPos& p, const uint8_t* blocks) {
        if (!openOk_ || !blocks) return;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            Task t;
            t.kind = Task::Save;
            t.pos = p;
            t.blocks.assign(blocks, blocks + kChunkVolume);
            tasks_.push_back(std::move(t));
            ++stats_.saveRequests;
        }
        cvWork_.notify_one();
    }

    // 取回一个已完成的加载结果。没有则返回 false。
    bool takeResult(LoadResult& out) {
        std::lock_guard<std::mutex> lk(mutex_);
        if (results_.empty()) return false;
        out = std::move(results_.front());
        results_.pop_front();
        return true;
    }

    // 等队列清空（退出前确认全部落盘、自检里同步用）。
    bool flush(int timeoutMs = 5000) {
        if (!openOk_) return true;
        std::unique_lock<std::mutex> lk(mutex_);
        return cvIdle_.wait_for(lk, std::chrono::milliseconds(timeoutMs),
                                [this] { return tasks_.empty() && !busy_; });
    }

    StorageStats stats() const {
        std::lock_guard<std::mutex> lk(mutex_);
        StorageStats s = stats_;
        s.queueDepth = (int)(tasks_.size() + results_.size());
        return s;
    }

    // ---------------- 玩家状态（简单键值） ----------------
    // 存成 meta 表里的字符串。写入走队列（异步）；
    // 读取阻塞到处理完——只在启动时调一次，那时队列本来就是空的。
    void setMeta(const std::string& key, const std::string& value) {
        if (!openOk_) return;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            Task t;
            t.kind = Task::Meta;
            t.key = key;
            t.value = value;
            tasks_.push_back(std::move(t));
        }
        cvWork_.notify_one();
    }

    // 同步读一个键值。找不到返回 false。
    // 用 shared_ptr 传递结果，避免依赖 deque 元素地址稳定。
    bool getMeta(const std::string& key, std::string& out) {
        if (!openOk_) return false;
        auto slot = std::make_shared<MetaSlot>();
        {
            std::lock_guard<std::mutex> lk(mutex_);
            Task t;
            t.kind = Task::GetMeta;
            t.key = key;
            t.slot = slot;
            tasks_.push_back(std::move(t));
        }
        cvWork_.notify_one();

        std::unique_lock<std::mutex> lk(mutex_);
        cvMeta_.wait(lk, [&slot] { return slot->done; });
        if (!slot->found) return false;
        out = slot->value;
        return true;
    }

private:
    struct MetaSlot {
        bool done = false;
        bool found = false;
        std::string value;
    };

    struct Task {
        enum Kind { Load, Save, Meta, GetMeta } kind = Load;
        ChunkPos pos;
        std::vector<uint8_t> blocks;          // Save 用
        std::string key, value;               // Meta 用
        std::shared_ptr<MetaSlot> slot;       // GetMeta 用
    };

    // ---------------- 存储线程 ----------------
    void threadMain() {
        // 数据库在这个线程里打开、也只在这个线程里使用。
        // SQLite 默认线程模式是 serialized，但「只在一个线程用」
        // 比依赖它的内部锁更不容易出错。
        std::string err;
        if (!openDb(err)) {
            {
                std::lock_guard<std::mutex> lk(mutex_);
                openOk_ = false;
                openErr_ = err;
                openDone_ = true;
            }
            cvOpen_.notify_all();
            return;
        }
        {
            std::lock_guard<std::mutex> lk(mutex_);
            openOk_ = true;
            openDone_ = true;
        }
        cvOpen_.notify_all();

        for (;;) {
            std::deque<Task> batch;
            {
                std::unique_lock<std::mutex> lk(mutex_);
                busy_ = false;
                cvIdle_.notify_all();
                cvWork_.wait(lk, [this] { return quit_ || !tasks_.empty(); });
                if (tasks_.empty() && quit_) break;
                busy_ = true;
                batch.swap(tasks_);
            }

            for (auto& t : batch) {
                switch (t.kind) {
                    case Task::Load:    doLoad(t);    break;
                    case Task::Save:    doSave(t);    break;
                    case Task::Meta:    doSetMeta(t); break;
                    case Task::GetMeta: doGetMeta(t); break;
                }
            }
            batch.clear();

            {
                std::lock_guard<std::mutex> lk(mutex_);
                busy_ = false;
            }
            cvIdle_.notify_all();
            cvMeta_.notify_all();
        }

        closeDb();
    }

    // ---------------- SQLite 具体操作 ----------------

    bool openDb(std::string& err) {
        const int rc = sqlite3_open_v2(cfg_.dbPath.c_str(), &db_,
                                       SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                                       nullptr);
        if (rc != SQLITE_OK) {
            err = db_ ? sqlite3_errmsg(db_) : "sqlite3_open_v2 failed";
            if (db_) { sqlite3_close(db_); db_ = nullptr; }
            return false;
        }

        // WAL：写入不阻塞读取，崩溃恢复更稳。
        // synchronous=NORMAL 在 WAL 下已能保证「进程崩溃不丢已提交事务」，
        // 只有断电可能丢最后一个事务——对游戏存档够用。
        if (!exec("PRAGMA journal_mode=WAL;") ||
            !exec("PRAGMA synchronous=NORMAL;")) {
            err = sqlite3_errmsg(db_);
            return false;
        }

        if (!exec("CREATE TABLE IF NOT EXISTS chunks("
                  "  cx INTEGER NOT NULL,"
                  "  cy INTEGER NOT NULL,"
                  "  cz INTEGER NOT NULL,"
                  "  blocks BLOB NOT NULL,"
                  "  PRIMARY KEY(cx,cy,cz)"
                  ") WITHOUT ROWID;")) {
            err = sqlite3_errmsg(db_);
            return false;
        }

        if (!exec("CREATE TABLE IF NOT EXISTS meta("
                  "  key TEXT PRIMARY KEY,"
                  "  value TEXT NOT NULL"
                  ") WITHOUT ROWID;")) {
            err = sqlite3_errmsg(db_);
            return false;
        }

        // 预编译语句：每次 prepare 都要解析 SQL，批量写时开销明显
        if (sqlite3_prepare_v2(db_,
                "INSERT OR REPLACE INTO chunks(cx,cy,cz,blocks) VALUES(?,?,?,?)",
                -1, &stmtSave_, nullptr) != SQLITE_OK) {
            err = sqlite3_errmsg(db_);
            return false;
        }
        if (sqlite3_prepare_v2(db_,
                "SELECT blocks FROM chunks WHERE cx=? AND cy=? AND cz=?",
                -1, &stmtLoad_, nullptr) != SQLITE_OK) {
            err = sqlite3_errmsg(db_);
            return false;
        }
        if (sqlite3_prepare_v2(db_,
                "INSERT OR REPLACE INTO meta(key,value) VALUES(?,?)",
                -1, &stmtMeta_, nullptr) != SQLITE_OK) {
            err = sqlite3_errmsg(db_);
            return false;
        }
        if (sqlite3_prepare_v2(db_,
                "SELECT value FROM meta WHERE key=?",
                -1, &stmtGetMeta_, nullptr) != SQLITE_OK) {
            err = sqlite3_errmsg(db_);
            return false;
        }
        return true;
    }

    void closeDb() {
        if (stmtSave_)    { sqlite3_finalize(stmtSave_);    stmtSave_ = nullptr; }
        if (stmtLoad_)    { sqlite3_finalize(stmtLoad_);    stmtLoad_ = nullptr; }
        if (stmtMeta_)    { sqlite3_finalize(stmtMeta_);    stmtMeta_ = nullptr; }
        if (stmtGetMeta_) { sqlite3_finalize(stmtGetMeta_); stmtGetMeta_ = nullptr; }
        if (db_) {
            // 把 WAL 合并回主库，避免退出后留下 -wal / -shm 文件
            exec("PRAGMA wal_checkpoint(TRUNCATE);");
            sqlite3_close(db_);
            db_ = nullptr;
        }
    }

    bool exec(const char* sql) {
        return sqlite3_exec(db_, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
    }

    void doLoad(Task& t) {
        LoadResult r;
        r.pos = t.pos;

        // ---- 先查库 ----
        sqlite3_bind_int(stmtLoad_, 1, t.pos.x);
        sqlite3_bind_int(stmtLoad_, 2, t.pos.y);
        sqlite3_bind_int(stmtLoad_, 3, t.pos.z);

        const int rc = sqlite3_step(stmtLoad_);
        bool badBlob = false;
        if (rc == SQLITE_ROW) {
            const void* blob = sqlite3_column_blob(stmtLoad_, 0);
            const int n = sqlite3_column_bytes(stmtLoad_, 0);
            if (blob && n == kChunkVolume) {
                std::memcpy(r.blocks, blob, kChunkVolume);
                r.fromDb = true;
            } else {
                badBlob = true;   // 长度不对：存档损坏，当作没有
            }
        } else if (rc != SQLITE_DONE) {
            badBlob = true;       // SQL 出错，也当作没有
        }
        sqlite3_reset(stmtLoad_);
        sqlite3_clear_bindings(stmtLoad_);

        // ---- 库里没有：现生成 ----
        if (!r.fromDb) {
            Chunk tmp;
            tmp.pos = t.pos;
            generateChunkTerrain(tmp, cfg_.terrain);
            std::memcpy(r.blocks, tmp.blocks, kChunkVolume);
        }

        std::lock_guard<std::mutex> lk(mutex_);
        if (r.fromDb) ++stats_.dbHits;
        else          ++stats_.generated;
        if (badBlob)  ++stats_.errors;
        results_.push_back(std::move(r));
    }

    void doSave(Task& t) {
        sqlite3_bind_int(stmtSave_, 1, t.pos.x);
        sqlite3_bind_int(stmtSave_, 2, t.pos.y);
        sqlite3_bind_int(stmtSave_, 3, t.pos.z);
        sqlite3_bind_blob(stmtSave_, 4, t.blocks.data(), kChunkVolume, SQLITE_TRANSIENT);

        const int rc = sqlite3_step(stmtSave_);
        sqlite3_reset(stmtSave_);
        sqlite3_clear_bindings(stmtSave_);

        std::lock_guard<std::mutex> lk(mutex_);
        if (rc == SQLITE_DONE) ++stats_.savedChunks;
        else                   ++stats_.errors;
    }

    void doSetMeta(Task& t) {
        sqlite3_bind_text(stmtMeta_, 1, t.key.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmtMeta_, 2, t.value.c_str(), -1, SQLITE_TRANSIENT);
        const int rc = sqlite3_step(stmtMeta_);
        sqlite3_reset(stmtMeta_);
        sqlite3_clear_bindings(stmtMeta_);
        if (rc != SQLITE_DONE) {
            std::lock_guard<std::mutex> lk(mutex_);
            ++stats_.errors;
        }
    }

    void doGetMeta(Task& t) {
        sqlite3_bind_text(stmtGetMeta_, 1, t.key.c_str(), -1, SQLITE_TRANSIENT);
        const int rc = sqlite3_step(stmtGetMeta_);
        std::string val;
        bool found = false;
        if (rc == SQLITE_ROW) {
            const unsigned char* txt = sqlite3_column_text(stmtGetMeta_, 0);
            if (txt) { val = (const char*)txt; found = true; }
        }
        sqlite3_reset(stmtGetMeta_);
        sqlite3_clear_bindings(stmtGetMeta_);

        std::lock_guard<std::mutex> lk(mutex_);
        t.slot->value = std::move(val);
        t.slot->found = found;
        t.slot->done = true;
    }

    StorageConfig cfg_;
    sqlite3* db_ = nullptr;
    sqlite3_stmt* stmtSave_ = nullptr;
    sqlite3_stmt* stmtLoad_ = nullptr;
    sqlite3_stmt* stmtMeta_ = nullptr;
    sqlite3_stmt* stmtGetMeta_ = nullptr;

    mutable std::mutex mutex_;
    std::condition_variable cvWork_;   // 有新任务
    std::condition_variable cvOpen_;   // 打开完成
    std::condition_variable cvMeta_;   // GetMeta 完成
    std::condition_variable cvIdle_;   // 队列清空

    std::deque<Task> tasks_;
    std::deque<LoadResult> results_;

    std::thread thread_;
    std::atomic<bool> running_{false};
    bool quit_ = false;
    bool busy_ = false;
    bool openOk_ = false;
    bool openDone_ = false;
    std::string openErr_;

    StorageStats stats_;
};

} // namespace world
