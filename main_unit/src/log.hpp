/**
 * @file log.hpp
 * @brief Domi Hub logging: levels, stderr (journald), rotating file, in-memory tail.
 *
 * Usage:  LOGI("bus", "device %04x online", id);
 * Format: 2026-12-14T18:53:02.123Z INFO  [bus] device 0010 online
 * See docs/10_Logging_and_Faults.md.
 */
#pragma once

#include <cstdarg>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>
#include <cstdio>

namespace domi {

enum class LogLevel { Debug = 0, Info, Warn, Error, Fatal };

const char *logLevelName(LogLevel l);
LogLevel parseLogLevel(const std::string &s, LogLevel def = LogLevel::Info);

class Logger {
public:
    static Logger &instance();

    /** Configure outputs. Empty path = no file. Safe to call again (reopens file). */
    void configure(LogLevel level, const std::string &file_path, size_t max_file_bytes = 2 * 1024 * 1024,
                   int max_files = 5, bool to_stderr = true);

    void log(LogLevel level, const char *module, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
    void vlog(LogLevel level, const char *module, const char *fmt, va_list ap);

    /** Last @p n log lines (oldest first), optionally only >= min level. */
    std::vector<std::string> tail(size_t n, LogLevel min = LogLevel::Debug) const;

    LogLevel level() const { return level_; }
    void setLevel(LogLevel l) { level_ = l; }

private:
    Logger() = default;
    void rotateLocked();

    mutable std::mutex mu_;
    LogLevel level_ = LogLevel::Info;
    std::string path_;
    FILE *file_ = nullptr;
    size_t file_bytes_ = 0;
    size_t max_bytes_ = 0;
    int max_files_ = 5;
    bool to_stderr_ = true;
    struct Line { LogLevel level; std::string text; };
    std::deque<Line> ring_;
    static constexpr size_t kRingSize = 2000;
};

std::string isoNow();

} // namespace domi

#define LOGD(mod, ...) ::domi::Logger::instance().log(::domi::LogLevel::Debug, mod, __VA_ARGS__)
#define LOGI(mod, ...) ::domi::Logger::instance().log(::domi::LogLevel::Info, mod, __VA_ARGS__)
#define LOGW(mod, ...) ::domi::Logger::instance().log(::domi::LogLevel::Warn, mod, __VA_ARGS__)
#define LOGE(mod, ...) ::domi::Logger::instance().log(::domi::LogLevel::Error, mod, __VA_ARGS__)
#define LOGF(mod, ...) ::domi::Logger::instance().log(::domi::LogLevel::Fatal, mod, __VA_ARGS__)
