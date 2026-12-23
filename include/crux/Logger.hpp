#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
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
    ~Logger();

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    void set_min_level(LogLevel level);
    LogLevel min_level() const;

    bool set_log_file(const std::string& path,
                      std::size_t max_file_bytes = 5 * 1024 * 1024,
                      std::size_t max_files = 3);
    void set_listener(LogListener listener);

    void log(LogLevel level, std::string_view source, std::string_view message);
    void debug(std::string_view source, std::string_view message);
    void info(std::string_view source, std::string_view message);
    void warn(std::string_view source, std::string_view message);
    void error(std::string_view source, std::string_view message);

    std::vector<LogEntry> snapshot() const;
    std::vector<LogEntry> snapshot_tail(std::size_t max_count) const;
    std::uint64_t revision() const noexcept;
    void clear();
    void flush();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace crux
