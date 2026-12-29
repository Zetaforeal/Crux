#include "crux/Logger.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>
#include <optional>
#include <stdio.h>
#include <string_view>
#include <utility>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

#include <spdlog/async_logger.h>
#include <spdlog/details/thread_pool.h>
#include <spdlog/sinks/rotating_file_sink.h>

#include "Text_Sanitize.hpp"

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

std::string now_timestamp() {
    using namespace std::chrono;
    auto now = system_clock::now();
    auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
    if (ms.count() < 0) {
        ms += milliseconds(1000);
    }
    const std::time_t tt = system_clock::to_time_t(now);

    thread_local std::time_t cached_sec = -1;
    thread_local char cached_prefix[10] = "00:00:00.";

    if (tt != cached_sec) {
        std::tm tm_buf{};
#ifdef _WIN32
        localtime_s(&tm_buf, &tt);
#else
        localtime_r(&tt, &tm_buf);
#endif
        std::snprintf(cached_prefix, sizeof(cached_prefix), "%02d:%02d:%02d.",
                      tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
        cached_sec = tt;
    }

    char buf[13];
    std::memcpy(buf, cached_prefix, 9);
    const int m = static_cast<int>(ms.count());
    buf[9]  = static_cast<char>('0' + (m / 100));
    buf[10] = static_cast<char>('0' + ((m / 10) % 10));
    buf[11] = static_cast<char>('0' + (m % 10));
    buf[12] = '\0';
    return std::string(buf, 12);
}

} // namespace

struct Logger::Impl {
    mutable std::mutex mutex;
    std::mutex listener_mu;
    std::size_t max_entries = 4096;
    std::atomic<LogLevel> min_level{LogLevel::Info};
    std::deque<LogEntry> entries;
    LogListener listener;
    std::atomic<bool> has_listener{false};
    std::atomic<std::uint64_t> revision{0};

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
    impl_->min_level.store(level, std::memory_order_release);
    std::lock_guard lock(impl_->mutex);
    if (impl_->file_logger) {
        impl_->file_logger->set_level(to_spdlog_level(level));
    }
}

LogLevel Logger::min_level() const {
    return impl_->min_level.load(std::memory_order_acquire);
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

#ifdef _WIN32
    // Reject symlinks/reparse points, directories, and non-disk files (e.g. CON/NUL/pipes).
    const int wlen = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                           path.data(), static_cast<int>(path.size()), nullptr, 0);
    if (wlen <= 0) {
        return false;
    }
    std::wstring wpath(static_cast<std::size_t>(wlen), L'\0');
    ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                          path.data(), static_cast<int>(path.size()), wpath.data(), wlen);

    HANDLE h = ::CreateFileW(wpath.c_str(), FILE_APPEND_DATA,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    BY_HANDLE_FILE_INFORMATION fi{};
    const bool valid_file = (::GetFileType(h) == FILE_TYPE_DISK) &&
                            (::GetFileInformationByHandle(h, &fi) != 0) &&
                            ((fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) &&
                            ((fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0);
    ::CloseHandle(h);
    if (!valid_file) {
        return false;
    }
#else
    // Reject symlinks / non-regular files and enforce 0600 permissions before spdlog opens the file.
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    struct stat st{};
    const bool valid_file = (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && ::fchmod(fd, 0600) == 0);
    ::close(fd);
    if (!valid_file) {
        return false;
    }
#endif

    try {
        if (!impl_->thread_pool) {
            impl_->thread_pool = std::make_shared<spdlog::details::thread_pool>(8192, 1);
        }
        spdlog::file_event_handlers handlers;
#ifndef _WIN32
        handlers.after_open = [](const spdlog::filename_t&, std::FILE* fp) {
            if (fp) {
                if (int fd = fileno(fp); fd >= 0) {
                    (void)::fchmod(fd, 0600);
                }
            }
        };
#endif
#ifdef _WIN32
        auto sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
            wpath, max_file_bytes, max_files, /*rotate_on_open=*/false, handlers);
#else
        auto sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
            path, max_file_bytes, max_files, /*rotate_on_open=*/false, handlers);
#endif
        sink->set_pattern("[%H:%M:%S.%e] [%l] %v");

        impl_->file_logger = std::make_shared<spdlog::async_logger>(
            "crux_file",
            std::move(sink),
            impl_->thread_pool,
            spdlog::async_overflow_policy::overrun_oldest);
        impl_->file_logger->set_level(to_spdlog_level(impl_->min_level.load(std::memory_order_acquire)));
        impl_->file_logger->flush_on(spdlog::level::err);
        return true;
    } catch (const spdlog::spdlog_ex&) {
        impl_->file_logger.reset();
        return false;
    }
}

void Logger::set_listener(LogListener listener) {
    // Synchronize with in-flight listener callbacks so set_listener(nullptr) never returns
    // while another thread is still invoking the previous callback.
    std::lock_guard lock(impl_->listener_mu);
    impl_->has_listener.store(static_cast<bool>(listener), std::memory_order_release);
    impl_->listener = std::move(listener);
}

void Logger::log(LogLevel level, std::string_view source, std::string_view message) {
    if (static_cast<int>(level) < static_cast<int>(impl_->min_level.load(std::memory_order_acquire))) {
        return;
    }

    LogEntry entry;
    entry.timestamp = now_timestamp();
    entry.level = level;
    entry.source = detail::sanitize_text(source, /*newline_to_space=*/true, /*keep_tab=*/false);
    entry.message = detail::sanitize_text(message, /*newline_to_space=*/true, /*keep_tab=*/false);

    const bool need_listener = impl_->has_listener.load(std::memory_order_acquire);
    std::shared_ptr<spdlog::async_logger> file_logger_copy;
    std::optional<LogEntry> external_copy;

    {
        std::lock_guard lock(impl_->mutex);
        if (static_cast<int>(level) < static_cast<int>(impl_->min_level.load(std::memory_order_relaxed))) {
            return;
        }

        file_logger_copy = impl_->file_logger;
        if (file_logger_copy || need_listener) {
            external_copy = entry;
        }
        impl_->entries.push_back(std::move(entry));
        if (impl_->entries.size() > impl_->max_entries) {
            impl_->entries.pop_front();
        }
        impl_->revision.fetch_add(1, std::memory_order_relaxed);
    }

    if (file_logger_copy && external_copy) {
        file_logger_copy->log(to_spdlog_level(level), "[{}] {}", external_copy->source, external_copy->message);
    }

    if (need_listener && external_copy) {
        std::lock_guard lock(impl_->listener_mu);
        if (impl_->listener) {
            impl_->listener(*external_copy);
        }
    }
}

void Logger::debug(std::string_view source, std::string_view message) {
    log(LogLevel::Debug, source, message);
}

void Logger::info(std::string_view source, std::string_view message) {
    log(LogLevel::Info, source, message);
}

void Logger::warn(std::string_view source, std::string_view message) {
    log(LogLevel::Warn, source, message);
}

void Logger::error(std::string_view source, std::string_view message) {
    log(LogLevel::Error, source, message);
}

std::vector<LogEntry> Logger::snapshot() const {
    std::lock_guard lock(impl_->mutex);
    return {impl_->entries.begin(), impl_->entries.end()};
}

std::vector<LogEntry> Logger::snapshot_tail(std::size_t max_count) const {
    std::lock_guard lock(impl_->mutex);
    const std::size_t total = impl_->entries.size();
    const std::size_t start = (total > max_count) ? (total - max_count) : 0;
    return {impl_->entries.begin() + static_cast<std::ptrdiff_t>(start), impl_->entries.end()};
}

std::uint64_t Logger::revision() const noexcept {
    return impl_->revision.load(std::memory_order_relaxed);
}

void Logger::clear() {
    std::lock_guard lock(impl_->mutex);
    impl_->entries.clear();
    impl_->revision.fetch_add(1, std::memory_order_relaxed);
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
