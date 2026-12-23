#include "crux/Logger.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <deque>
#include <mutex>
#include <string_view>
#include <utility>

#include <spdlog/async.h>
#include <spdlog/async_logger.h>
#include <spdlog/details/thread_pool.h>
#include <spdlog/sinks/rotating_file_sink.h>

namespace crux {

namespace {

spdlog::level::level_enum to_spdlog_level(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return spdlog::level::debug;
        case LogLevel::Info:  return spdlog::level::info;
        case LogLevel::Warn:  return spdlog::level::warn;
        case LogLevel::Error: return spdlog::level::err;
    }
    return spdlog::level::info;
}

std::string sanitize_log_text(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    const std::size_t n = text.size();

    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char ch = static_cast<unsigned char>(text[i]);
        if (ch == 0x1b) {
            if (i + 1 < n && text[i + 1] == '[') {
                i += 2;
                while (i < n && (static_cast<unsigned char>(text[i]) < 0x40 ||
                                 static_cast<unsigned char>(text[i]) > 0x7e)) {
                    ++i;
                }
                continue;
            }
            if (i + 1 < n && text[i + 1] == ']') {
                i += 2;
                while (i < n) {
                    if (text[i] == '\a') break;
                    if (text[i] == 0x1b && i + 1 < n && text[i + 1] == '\\') {
                        ++i;
                        break;
                    }
                    ++i;
                }
                continue;
            }
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            out.push_back(' ');
            continue;
        }
        if (ch < 0x20 || ch == 0x7f) {
            continue;
        }
        out.push_back(static_cast<char>(ch));
    }
    return out;
}

std::string now_timestamp() {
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

} // namespace

struct Logger::Impl {
    mutable std::mutex mutex;
    std::size_t max_entries = 4096;
    LogLevel min_level = LogLevel::Info;
    std::deque<LogEntry> entries;
    LogListener listener;

    std::shared_ptr<spdlog::details::thread_pool> thread_pool;
    std::shared_ptr<spdlog::async_logger> file_logger;

    explicit Impl(std::size_t max_cap) : max_entries(max_cap) {}

    ~Impl() {
        if (file_logger) {
            file_logger->flush();
        }
    }
};

const char* log_level_name(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO";
        case LogLevel::Warn:  return "WARN";
        case LogLevel::Error: return "ERROR";
    }
    return "INFO";
}

Logger::Logger(std::size_t max_entries)
    : impl_(std::make_unique<Impl>(max_entries)) {}

Logger::~Logger() = default;

void Logger::set_min_level(LogLevel level) {
    std::lock_guard lock(impl_->mutex);
    impl_->min_level = level;
    if (impl_->file_logger) {
        impl_->file_logger->set_level(to_spdlog_level(level));
    }
}

LogLevel Logger::min_level() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->min_level;
}

bool Logger::set_log_file(const std::string& path,
                          std::size_t max_file_bytes,
                          std::size_t max_files) {
    std::lock_guard lock(impl_->mutex);
    if (impl_->file_logger) {
        impl_->file_logger->flush();
        impl_->file_logger.reset();
    }
    if (path.empty()) {
        return true;
    }

    try {
        if (!impl_->thread_pool) {
            impl_->thread_pool = std::make_shared<spdlog::details::thread_pool>(8192, 1);
        }
        auto sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
            path, max_file_bytes, max_files);
        sink->set_pattern("[%H:%M:%S.%e] [%l] %v");

        impl_->file_logger = std::make_shared<spdlog::async_logger>(
            "crux_file",
            std::move(sink),
            impl_->thread_pool,
            spdlog::async_overflow_policy::block);
        impl_->file_logger->set_level(to_spdlog_level(impl_->min_level));
        impl_->file_logger->flush_on(spdlog::level::err);
        return true;
    } catch (const spdlog::spdlog_ex&) {
        impl_->file_logger.reset();
        return false;
    }
}

void Logger::set_listener(LogListener listener) {
    std::lock_guard lock(impl_->mutex);
    impl_->listener = std::move(listener);
}

void Logger::log(LogLevel level, const std::string& source, const std::string& message) {
    LogEntry entry;
    LogListener listener_copy;
    std::shared_ptr<spdlog::async_logger> file_logger_copy;

    {
        std::lock_guard lock(impl_->mutex);
        if (static_cast<int>(level) < static_cast<int>(impl_->min_level)) {
            return;
        }

        entry.timestamp = now_timestamp();
        entry.level = level;
        entry.source = sanitize_log_text(source);
        entry.message = sanitize_log_text(message);

        impl_->entries.push_back(entry);
        if (impl_->entries.size() > impl_->max_entries) {
            impl_->entries.pop_front();
        }

        listener_copy = impl_->listener;
        file_logger_copy = impl_->file_logger;
    }

    if (file_logger_copy) {
        file_logger_copy->log(to_spdlog_level(level), "[{}] {}", entry.source, entry.message);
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
    std::lock_guard lock(impl_->mutex);
    return {impl_->entries.begin(), impl_->entries.end()};
}

void Logger::clear() {
    std::lock_guard lock(impl_->mutex);
    impl_->entries.clear();
}

void Logger::flush() {
    std::shared_ptr<spdlog::async_logger> file_logger_copy;
    {
        std::lock_guard lock(impl_->mutex);
        file_logger_copy = impl_->file_logger;
    }
    if (file_logger_copy) {
        file_logger_copy->flush();
    }
}

} // namespace crux
