#include "crux/Logger.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <utility>

namespace crux {

const char* log_level_name(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO";
        case LogLevel::Warn:  return "WARN";
        case LogLevel::Error: return "ERROR";
    }
    return "INFO";
}

Logger::Logger(std::size_t max_entries) : max_entries_(max_entries) {}

void Logger::set_min_level(LogLevel level) {
    std::lock_guard lock(mutex_);
    min_level_ = level;
}

LogLevel Logger::min_level() const {
    std::lock_guard lock(mutex_);
    return min_level_;
}

bool Logger::set_log_file(const std::string& path) {
    std::lock_guard lock(mutex_);
    file_.close();
    if (path.empty()) {
        return true;
    }
    file_.open(path, std::ios::app);
    return file_.is_open();
}

void Logger::set_listener(LogListener listener) {
    std::lock_guard lock(mutex_);
    listener_ = std::move(listener);
}

void Logger::log(LogLevel level, const std::string& source, const std::string& message) {
    LogEntry entry;
    LogListener listener_copy;

    {
        std::lock_guard lock(mutex_);
        if (static_cast<int>(level) < static_cast<int>(min_level_)) {
            return;
        }

        entry.timestamp = now_timestamp();
        entry.level = level;
        entry.source = source;
        entry.message = message;

        entries_.push_back(entry);
        if (entries_.size() > max_entries_) {
            entries_.pop_front();
        }

        if (file_.is_open()) {
            file_ << "[" << entry.timestamp << "] "
                  << "[" << log_level_name(entry.level) << "] "
                  << "[" << entry.source << "] "
                  << entry.message << "\n";
            file_.flush();
        }

        listener_copy = listener_;
    }

    if (listener_copy) {
        listener_copy(entry);
    }
}

void Logger::debug(const std::string& source, const std::string& message) {
    log(LogLevel::Debug, source, message);
}

void Logger::info(const std::string& source, const std::string& message) {
    log(LogLevel::Info, source, message);
}

void Logger::warn(const std::string& source, const std::string& message) {
    log(LogLevel::Warn, source, message);
}

void Logger::error(const std::string& source, const std::string& message) {
    log(LogLevel::Error, source, message);
}

std::vector<LogEntry> Logger::snapshot() const {
    std::lock_guard lock(mutex_);
    return {entries_.begin(), entries_.end()};
}

void Logger::clear() {
    std::lock_guard lock(mutex_);
    entries_.clear();
}

std::string Logger::now_timestamp() {
    using namespace std::chrono;
    auto now = system_clock::now();
    auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
    std::time_t tt = system_clock::to_time_t(now);

    std::tm tm_buf{};
    localtime_r(&tt, &tm_buf);

    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%03lld",
                  tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec,
                  static_cast<long long>(ms.count()));
    return buf;
}

} // namespace crux
