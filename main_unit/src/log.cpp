/**
 * @file log.cpp
 * @brief Implementation of the Domi Hub logger. See log.hpp.
 */
#include "log.hpp"

#include <chrono>
#include <ctime>
#include <sys/stat.h>

namespace domi {

const char *logLevelName(LogLevel l)
{
    switch (l) {
    case LogLevel::Debug: return "DEBUG";
    case LogLevel::Info: return "INFO";
    case LogLevel::Warn: return "WARN";
    case LogLevel::Error: return "ERROR";
    case LogLevel::Fatal: return "FATAL";
    }
    return "?";
}

LogLevel parseLogLevel(const std::string &s, LogLevel def)
{
    if (s == "debug") return LogLevel::Debug;
    if (s == "info") return LogLevel::Info;
    if (s == "warn" || s == "warning") return LogLevel::Warn;
    if (s == "error") return LogLevel::Error;
    if (s == "fatal") return LogLevel::Fatal;
    return def;
}

std::string isoNow()
{
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto ms = duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000;
    const std::time_t t = system_clock::to_time_t(now);
    std::tm tm{};
    gmtime_r(&t, &tm);
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1,
                  tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<int>(ms));
    return buf;
}

Logger &Logger::instance()
{
    static Logger l;
    return l;
}

void Logger::configure(LogLevel level, const std::string &file_path, size_t max_file_bytes, int max_files,
                       bool to_stderr)
{
    std::lock_guard<std::mutex> lk(mu_);
    level_ = level;
    to_stderr_ = to_stderr;
    max_bytes_ = max_file_bytes;
    max_files_ = max_files < 1 ? 1 : max_files;
    if (file_) {
        std::fclose(file_);
        file_ = nullptr;
    }
    path_ = file_path;
    if (!path_.empty()) {
        file_ = std::fopen(path_.c_str(), "a");
        if (file_) {
            struct stat st{};
            file_bytes_ = (::stat(path_.c_str(), &st) == 0) ? static_cast<size_t>(st.st_size) : 0;
        } else if (to_stderr_) {
            std::fprintf(stderr, "logger: cannot open %s, logging to stderr only\n", path_.c_str());
        }
    }
}

void Logger::rotateLocked()
{
    if (!file_) return;
    std::fclose(file_);
    file_ = nullptr;
    for (int i = max_files_ - 1; i >= 1; i--) {
        const std::string from = path_ + "." + std::to_string(i);
        const std::string to = path_ + "." + std::to_string(i + 1);
        std::rename(from.c_str(), to.c_str());
    }
    std::rename(path_.c_str(), (path_ + ".1").c_str());
    file_ = std::fopen(path_.c_str(), "a");
    file_bytes_ = 0;
}

void Logger::log(LogLevel level, const char *module, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vlog(level, module, fmt, ap);
    va_end(ap);
}

void Logger::vlog(LogLevel level, const char *module, const char *fmt, va_list ap)
{
    if (level < level_) return;
    char msg[1024];
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    char line[1200];
    std::snprintf(line, sizeof(line), "%s %-5s [%s] %s", isoNow().c_str(), logLevelName(level), module, msg);

    std::lock_guard<std::mutex> lk(mu_);
    if (to_stderr_) {
        std::fprintf(stderr, "%s\n", line);
    }
    if (file_) {
        const int n = std::fprintf(file_, "%s\n", line);
        std::fflush(file_);
        if (n > 0) file_bytes_ += static_cast<size_t>(n);
        if (max_bytes_ && file_bytes_ >= max_bytes_) rotateLocked();
    }
    ring_.push_back({level, line});
    while (ring_.size() > kRingSize) ring_.pop_front();
}

std::vector<std::string> Logger::tail(size_t n, LogLevel min) const
{
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<std::string> out;
    for (auto it = ring_.rbegin(); it != ring_.rend() && out.size() < n; ++it) {
        if (it->level >= min) out.push_back(it->text);
    }
    return {out.rbegin(), out.rend()};
}

} // namespace domi
