
/*
    copyright: Qwen3.8 Max Preview
    time: 2026-07-21 00:01:00
    method: 网页版（chat.qwen.ai）
*/

/*
使用示例：
        #include "logger.h"

        // 设置最低日志级别
        log::Logger::instance().set_level(log::Level::Debug);

        // 打开日志文件
        log::Logger::instance().open_file("app.log");

        // 使用宏
        LOG_TRACE << "this is trace log";
        LOG_DEBUG << "this is debug log, value = " << 123;
        LOG_INFO  << "server started, port = " << 8080;
        LOG_WARN  << "this is warning";
        LOG_ERROR << "this is error";
        LOG_FATAL << "this is fatal";

        // 不使用宏也可以
        log::Logger::instance().info() << "hello log without macro";

        // 使用别名 log::Log
        log::Log::instance().warn() << "use log::Log alias";

        // 关闭日志文件
        log::Logger::instance().close_file();
*/

#pragma once

#include <chrono>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <filesystem>


//创建log目录
namespace fs = std::filesystem;

inline bool create_log_directory() {
    fs::path log_dir = "log";
    try {
        if (fs::exists(log_dir)) {
            if (fs::is_directory(log_dir)) {
                std::cout << "日志目录已存在: " << log_dir << std::endl;
                return true;
            }
            else {
                std::cerr << "存在同名文件但不是目录，无法创建" << std::endl;
                return false;
            }
        }
        // 创建目录（如果父目录不存在，用 create_directories 递归创建）
        if (fs::create_directories(log_dir)) {
            std::cout << "成功创建日志目录: " << log_dir << std::endl;
            return true;
        }
        else {
            std::cerr << "创建目录失败" << std::endl;
            return false;
        }
    }
    catch (const fs::filesystem_error& e) {
        std::cerr << "文件系统异常: " << e.what() << std::endl;
        return false;
    }
}


//获取当前时间字符串
inline std::string get_current_time_str() {
    auto now = std::chrono::system_clock::now();
    auto time_t_now = std::chrono::system_clock::to_time_t(now);

    std::tm tm_buf;
#if defined(_WIN32)
    localtime_s(&tm_buf, &time_t_now);   // Windows 安全版本
#else
    localtime_r(&time_t_now, &tm_buf);   // Linux/Unix 线程安全版本
#endif

    std::stringstream ss;
    ss << std::put_time(&tm_buf, "%Y-%m-%d %H-%M-%S");
    return ss.str();
}


namespace logger {

    enum class Level {
        Trace = 0,
        Debug,
        Info,
        Warn,
        Error,
        Critical,
        Fatal,
        Off
    };
    
    inline const char* level_to_string(Level level) {
        switch (level) {
        case Level::Trace: return "TRACE";
        case Level::Debug: return "DEBUG";
        case Level::Info:  return "INFO";
        case Level::Warn:  return "WARN";
        case Level::Error: return "ERROR";
        case Level::Critical: return "CRITICAL";
        case Level::Fatal: return "FATAL";
        case Level::Off:   return "OFF";
        }
        return "UNKNOWN";
    }

    class Logger {
    public:
        class Message {
        public:
            Message(Logger& logger, Level level, const char* file, int line)
                : logger_(logger),
                level_(level),
                file_(file),
                line_(line),
                enabled_(logger.should_log(level)) {
            }

            Message(const Message&) = delete;
            Message& operator=(const Message&) = delete;

            Message(Message&& other)
                : logger_(other.logger_),
                level_(other.level_),
                file_(other.file_),
                line_(other.line_),
                enabled_(other.enabled_),
                ss_(std::move(other.ss_)) {
                other.enabled_ = false;
            }

            ~Message() noexcept {
                if (enabled_) {
                    try {
                        logger_.write(level_, ss_.str(), file_, line_);
                    }
                    catch (...) {
                        // 日志析构时不允许异常逃逸
                    }
                }
            }

            template <typename T>
            Message& operator<<(const T& value) {
                if (enabled_) {
                    ss_ << value;
                }
                return *this;
            }

        private:
            Logger& logger_;
            Level level_;
            const char* file_;
            int line_;
            bool enabled_;
            std::ostringstream ss_;
        };

        static Logger& instance() {
            static Logger logger;
            return logger;
        }

        Logger(const Logger&) = delete;
        Logger& operator=(const Logger&) = delete;

        void set_level(Level level) {
            std::lock_guard<std::mutex> lock(mutex_);
            level_ = level;
        }

        Level level() const {
            std::lock_guard<std::mutex> lock(mutex_);
            return level_;
        }

        void set_console(bool enabled) {
            std::lock_guard<std::mutex> lock(mutex_);
            console_ = enabled;
        }

        bool open_file(const std::string& path, bool append = true) {
            std::lock_guard<std::mutex> lock(mutex_);

            if (file_.is_open()) {
                file_.flush();
                file_.close();
            }

            file_.open(path, append ? std::ios::app : std::ios::trunc);
            return file_.is_open();
        }

        void close_file() {
            std::lock_guard<std::mutex> lock(mutex_);

            if (file_.is_open()) {
                file_.flush();
                file_.close();
            }
        }

        void flush() {
            std::lock_guard<std::mutex> lock(mutex_);

            if (file_.is_open()) {
                file_.flush();
            }

            if (console_) {
                std::cout.flush();
                std::cerr.flush();
            }
        }

        bool should_log(Level level) const {
            std::lock_guard<std::mutex> lock(mutex_);
            return should_log_unlocked(level);
        }

        Message stream(Level level, const char* file = nullptr, int line = 0) {
            return Message(*this, level, file, line);
        }

        Message trace(const char* file = nullptr, int line = 0) {
            return stream(Level::Trace, file, line);
        }

        Message debug(const char* file = nullptr, int line = 0) {
            return stream(Level::Debug, file, line);
        }

        Message info(const char* file = nullptr, int line = 0) {
            return stream(Level::Info, file, line);
        }

        Message warn(const char* file = nullptr, int line = 0) {
            return stream(Level::Warn, file, line);
        }

        Message error(const char* file = nullptr, int line = 0) {
            return stream(Level::Error, file, line);
        }

        Message critical(const char* file = nullptr, int line = 0) {
            return stream(Level::Critical, file, line);
        }

        Message fatal(const char* file = nullptr, int line = 0) {
            return stream(Level::Fatal, file, line);
        }

        void write(Level level, const std::string& message, const char* file = nullptr, int line = 0) {
            std::lock_guard<std::mutex> lock(mutex_);

            if (!should_log_unlocked(level)) {
                return;
            }

            std::ostringstream oss;
            oss << '[' << timestamp() << "] ["
                << level_to_string(level) << ']';

            const char* name = filename(file);
            if (name != nullptr && name[0] != '\0') {
                oss << " [" << name << ':' << line << ']';
            }

            oss << ' ' << message;

            const std::string output = oss.str();

            if (console_) {
                if (level >= Level::Error) {
                    std::cerr << output << '\n' << std::flush;
                }
                else {
                    std::cout << output << '\n' << std::flush;
                }
            }

            if (file_.is_open()) {
                file_ << output << '\n';
                file_.flush();
            }
        }

    private:
        Logger() = default;

        ~Logger() {
            if (file_.is_open()) {
                file_.flush();
                file_.close();
            }
        }

        bool should_log_unlocked(Level level) const {
            return level_ != Level::Off && level >= level_;
        }

        static const char* filename(const char* path) {
            if (path == nullptr) {
                return nullptr;
            }

            const char* slash = std::strrchr(path, '/');
            const char* backslash = std::strrchr(path, '\\');

            if (backslash != nullptr && (slash == nullptr || backslash > slash)) {
                slash = backslash;
            }

            return slash != nullptr ? slash + 1 : path;
        }

        static std::string timestamp() {
            using namespace std::chrono;

            const auto now = system_clock::now();
            const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
            const std::time_t time = system_clock::to_time_t(now);

            std::tm tm_buf{};
#if defined(_WIN32)
            localtime_s(&tm_buf, &time);
#else
            localtime_r(&time, &tm_buf);
#endif

            std::ostringstream oss;
            oss << std::put_time(&tm_buf, "%Y-%m-%d %H:%M:%S")
                << '.'
                << std::setfill('0')
                << std::setw(3)
                << ms.count();

            return oss.str();
        }

        mutable std::mutex mutex_;
        Level level_ = Level::Info;
        bool console_ = true;
        std::ofstream file_;
    };

    // 如果你希望类名是 Log，可以直接使用 log::Log
    using Log = Logger;

} // namespace log


// ======================
// 可选宏定义
// ======================
#ifndef LOG_DISABLE_MACROS

#ifndef LOG_TRACE
#define LOG_TRACE logger::Logger::instance().stream(logger::Level::Trace, __FILE__, __LINE__)
#endif

#ifndef LOG_DEBUG
#define LOG_DEBUG logger::Logger::instance().stream(logger::Level::Debug, __FILE__, __LINE__)
#endif

#ifndef LOG_INFO
#define LOG_INFO logger::Logger::instance().stream(logger::Level::Info, __FILE__, __LINE__)
#endif

#ifndef LOG_WARN
#define LOG_WARN logger::Logger::instance().stream(logger::Level::Warn, __FILE__, __LINE__)
#endif

#ifndef LOG_ERROR
#define LOG_ERROR logger::Logger::instance().stream(logger::Level::Error, __FILE__, __LINE__)
#endif

#ifndef LOG_CRITICAL
#define LOG_CRITICAL logger::Logger::instance().stream(logger::Level::Critical, __FILE__, __LINE__)
#endif

#ifndef LOG_FATAL
#define LOG_FATAL logger::Logger::instance().stream(logger::Level::Fatal, __FILE__, __LINE__)
#endif

#endif

//Release时将__FILE__和__LINE__改成0