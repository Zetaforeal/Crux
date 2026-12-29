#include "crux/Command_History.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <random>
#include <unordered_set>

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

#include "crux/Command_Tree.hpp"
#include "Text_Sanitize.hpp"

namespace crux {

namespace {

constexpr std::size_t kMaxHistoryLineBytes = 16 * 1024;
constexpr std::size_t kMaxHistoryFileBytes = 1024 * 1024;

bool is_all_whitespace(std::string_view s) noexcept {
    for (char c : s) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

bool has_leading_space(std::string_view s) noexcept {
    return !s.empty() && std::isspace(static_cast<unsigned char>(s.front()));
}

std::optional<std::string> normalize_history_line(std::string_view line) {
    if (line.empty() || has_leading_space(line)) {
        return std::nullopt;
    }
    if (line.size() > kMaxHistoryLineBytes) {
        line = line.substr(0, kMaxHistoryLineBytes);
    }

    std::string clean = detail::sanitize_text(line, /*newline_to_space=*/true, /*keep_tab=*/true);
    // Re-check after stripping ANSI/control prefixes (e.g. "\x1b[0m secret").
    if (clean.empty() || has_leading_space(clean) || is_all_whitespace(clean)) {
        return std::nullopt;
    }
    return clean;
}

#ifdef _WIN32
std::optional<std::wstring> utf8_to_wide(std::string_view s) {
    if (s.empty()) return std::wstring{};
    const int n = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                        s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::nullopt;
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                          s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}
#else
bool write_all(int fd, const char* data, std::size_t len) noexcept {
    std::size_t written = 0;
    while (written < len) {
        ssize_t n = ::write(fd, data + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        written += static_cast<std::size_t>(n);
    }
    return true;
}
#endif

} // namespace

Command_History::Command_History(std::size_t max_entries)
    : max_entries_(std::max<std::size_t>(max_entries, 1)) {}

void Command_History::push(std::string_view line) {
    auto clean = normalize_history_line(line);
    if (!clean) {
        return;
    }

    std::lock_guard lock(mu_);
    const bool was_navigating = (cursor_ < entries_.size());

    auto it = std::find(entries_.begin(), entries_.end(), *clean);
    if (it != entries_.end()) {
        const std::size_t idx = static_cast<std::size_t>(it - entries_.begin());
        entries_.erase(it);
        if (was_navigating && idx < cursor_) {
            --cursor_;
        }
    }

    entries_.push_back(std::move(*clean));
    if (entries_.size() > max_entries_) {
        entries_.pop_front();
        if (was_navigating && cursor_ > 0) {
            --cursor_;
        }
    }

    if (!was_navigating) {
        cursor_ = entries_.size();
        draft_.clear();
        navigating_.store(false, std::memory_order_release);
    } else {
        cursor_ = std::min(cursor_, entries_.size());
        navigating_.store(cursor_ < entries_.size(), std::memory_order_release);
    }
}

std::optional<std::string> Command_History::prev(std::string_view current_input) {
    std::lock_guard lock(mu_);
    cursor_ = std::min(cursor_, entries_.size());
    if (entries_.empty() || cursor_ == 0) {
        return std::nullopt;
    }

    const bool from_bottom = (cursor_ == entries_.size());
    std::string_view prefix = from_bottom ? current_input : std::string_view(draft_);

    for (std::size_t i = cursor_; i-- > 0;) {
        if (entries_[i].starts_with(prefix)) {
            if (from_bottom) {
                draft_.assign(current_input);
            }
            cursor_ = i;
            navigating_.store(true, std::memory_order_release);
            return entries_[cursor_];
        }
    }
    return std::nullopt;
}

std::optional<std::string> Command_History::next() {
    std::lock_guard lock(mu_);
    if (cursor_ >= entries_.size()) {
        return std::nullopt;
    }

    for (std::size_t i = cursor_ + 1; i < entries_.size(); ++i) {
        if (entries_[i].starts_with(draft_)) {
            cursor_ = i;
            return entries_[cursor_];
        }
    }

    cursor_ = entries_.size();
    navigating_.store(false, std::memory_order_release);
    std::string out = std::move(draft_);
    draft_.clear();
    return out;
}

bool Command_History::is_navigating() const noexcept {
    return navigating_.load(std::memory_order_acquire);
}

void Command_History::reset_cursor() {
    if (!navigating_.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard lock(mu_);
    cursor_ = entries_.size();
    draft_.clear();
    navigating_.store(false, std::memory_order_release);
}

bool Command_History::load(const std::string& file_path) {
    if (file_path.empty()) {
        return false;
    }

    std::string raw;
#ifdef _WIN32
    auto wpath = utf8_to_wide(file_path);
    if (!wpath) {
        return false;
    }
    HANDLE h = ::CreateFileW(wpath->c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    BY_HANDLE_FILE_INFORMATION fi{};
    if (::GetFileType(h) != FILE_TYPE_DISK ||
        !::GetFileInformationByHandle(h, &fi) ||
        (fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
        (fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        ::CloseHandle(h);
        return false;
    }
    const std::uint64_t file_bytes =
        (static_cast<std::uint64_t>(fi.nFileSizeHigh) << 32) |
        static_cast<std::uint64_t>(fi.nFileSizeLow);
    if (file_bytes > kMaxHistoryFileBytes) {
        ::CloseHandle(h);
        return false;
    }
    raw.reserve(static_cast<std::size_t>(file_bytes));
    char buf[8192];
    while (true) {
        DWORD n = 0;
        if (!::ReadFile(h, buf, sizeof(buf), &n, nullptr)) {
            ::CloseHandle(h);
            return false;
        }
        if (n == 0) break;
        if (raw.size() + static_cast<std::size_t>(n) > kMaxHistoryFileBytes) {
            ::CloseHandle(h);
            return false;
        }
        raw.append(buf, static_cast<std::size_t>(n));
    }
    ::CloseHandle(h);
#else
    int fd = ::open(file_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }

    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < 0 || static_cast<std::size_t>(st.st_size) > kMaxHistoryFileBytes) {
        ::close(fd);
        return false;
    }

    raw.reserve(static_cast<std::size_t>(st.st_size));
    char buf[8192];
    while (true) {
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return false;
        }
        if (n == 0) break;
        if (raw.size() + static_cast<std::size_t>(n) > kMaxHistoryFileBytes) {
            ::close(fd);
            return false;
        }
        raw.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
#endif

    // Split lines and deduplicate from newest to oldest in O(file_bytes).
    std::vector<std::string_view> lines;
    std::size_t pos = 0;
    while (pos < raw.size()) {
        std::size_t nl = raw.find('\n', pos);
        std::size_t end = (nl == std::string::npos) ? raw.size() : nl;
        std::size_t line_end = end;
        if (line_end > pos && raw[line_end - 1] == '\r') {
            --line_end;
        }
        if (line_end - pos <= kMaxHistoryLineBytes) {
            lines.emplace_back(raw.data() + pos, line_end - pos);
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }

    std::vector<std::string> loaded;
    const std::size_t cap = std::min(lines.size(), max_entries_);
    loaded.reserve(cap);
    {
        std::unordered_set<std::string_view> seen;
        seen.reserve(cap);

        for (std::size_t i = lines.size(); i-- > 0 && loaded.size() < cap;) {
            auto clean = normalize_history_line(lines[i]);
            if (!clean) continue;
            if (!seen.contains(*clean)) {
                loaded.push_back(std::move(*clean));
                // loaded is reserved up to cap, so string addresses stay stable until reverse().
                seen.emplace(loaded.back());
            }
        }
    }
    std::reverse(loaded.begin(), loaded.end());

    std::lock_guard lock(mu_);
    entries_.assign(std::make_move_iterator(loaded.begin()),
                    std::make_move_iterator(loaded.end()));
    cursor_ = entries_.size();
    draft_.clear();
    navigating_.store(false, std::memory_order_release);
    return true;
}

bool Command_History::save(const std::string& file_path) const {
    if (file_path.empty()) {
        return false;
    }

    std::string payload;
    {
        std::lock_guard lock(mu_);
        std::size_t total = 0;
        for (const auto& e : entries_) {
            total += e.size() + 1;
        }
        payload.reserve(total);
        for (const auto& e : entries_) {
            payload.append(e);
            payload.push_back('\n');
        }
    }

#ifdef _WIN32
    auto wtarget = utf8_to_wide(file_path);
    if (!wtarget) {
        return false;
    }
    thread_local std::mt19937_64 gen(std::random_device{}());
    std::uniform_int_distribution<std::uint64_t> dist;

    HANDLE h = INVALID_HANDLE_VALUE;
    std::wstring wtmp;
    for (int attempt = 0; attempt < 16; ++attempt) {
        wchar_t suffix[32]{};
        std::swprintf(suffix, 32, L".tmp.%016llx", static_cast<unsigned long long>(dist(gen)));
        wtmp = *wtarget + suffix;
        h = ::CreateFileW(wtmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                          FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            break;
        }
        if (::GetLastError() != ERROR_FILE_EXISTS) {
            return false;
        }
    }
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    bool ok = true;
    std::size_t written = 0;
    while (ok && written < payload.size()) {
        const DWORD chunk = static_cast<DWORD>(
            std::min<std::size_t>(payload.size() - written, 1U << 20));
        DWORD n = 0;
        if (!::WriteFile(h, payload.data() + written, chunk, &n, nullptr) || n == 0) {
            ok = false;
            break;
        }
        written += static_cast<std::size_t>(n);
    }
    if (ok && !::FlushFileBuffers(h)) {
        ok = false;
    }
    if (!::CloseHandle(h)) {
        ok = false;
    }
    if (!ok || !::MoveFileExW(wtmp.c_str(), wtarget->c_str(),
                              MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ::DeleteFileW(wtmp.c_str());
        return false;
    }
    return true;
#else
    std::string tmp_template = file_path + ".tmp.XXXXXX";
#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    int fd = ::mkostemp(tmp_template.data(), O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
#else
    int fd = ::mkstemp(tmp_template.data());
    if (fd < 0) {
        return false;
    }
    if (::fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) {
        ::close(fd);
        ::unlink(tmp_template.c_str());
        return false;
    }
#endif

    bool ok = (::fchmod(fd, 0600) == 0);
    if (ok && !payload.empty()) {
        ok = write_all(fd, payload.data(), payload.size());
    }
    if (ok && ::fsync(fd) != 0) {
        ok = false;
    }
    if (::close(fd) != 0) {
        ok = false;
    }

    if (!ok || ::rename(tmp_template.c_str(), file_path.c_str()) != 0) {
        ::unlink(tmp_template.c_str());
        return false;
    }
    return true;
#endif
}

std::vector<std::string> Command_History::snapshot() const {
    std::lock_guard lock(mu_);
    return {entries_.begin(), entries_.end()};
}

void Command_History::clear() {
    std::lock_guard lock(mu_);
    entries_.clear();
    cursor_ = 0;
    draft_.clear();
    navigating_.store(false, std::memory_order_release);
}

} // namespace crux
