#pragma once

#include <cstddef>
#include <deque>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace crux {

enum class LogLevel {
    Debug = 0,
    Info = 1,
    Warn = 2,
    Error = 3,
};

struct LogEntry {
    std::string timestamp;
    LogLevel level = LogLevel::Info;
    std::string source;
    std::string message;
};

using LogListener = std::function<void(const LogEntry&)>;

const char* log_level_name(LogLevel level);

class Logger {
public:
    explicit Logger(std::size_t max_entries = 4096);

    void set_min_level(LogLevel level);
    LogLevel min_level() const;

    bool set_log_file(const std::string& path);
    void set_listener(LogListener listener);

    void log(LogLevel level, const std::string& source, const std::string& message);
    void debug(const std::string& source, const std::string& message);
    void info(const std::string& source, const std::string& message);
    void warn(const std::string& source, const std::string& message);
    void error(const std::string& source, const std::string& message);

    std::vector<LogEntry> snapshot() const;
    void clear();

private:
    static std::string now_timestamp();

    mutable std::mutex mutex_;
    std::size_t max_entries_;
    LogLevel min_level_ = LogLevel::Info;
    std::deque<LogEntry> entries_;
    std::ofstream file_;
    LogListener listener_;
};

} // namespace crux
