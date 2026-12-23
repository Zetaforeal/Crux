#include "crux/Command_History.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <unistd.h>

#include "Text_Sanitize.hpp"

namespace crux {

namespace {

constexpr std::size_t kMaxHistoryLineBytes = 16 * 1024;
constexpr std::uintmax_t kMaxHistoryFileBytes = 1024 * 1024;

bool is_all_whitespace(std::string_view s) noexcept {
    for (char c : s) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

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

} // namespace

Command_History::Command_History(std::size_t max_entries)
    : max_entries_(std::max<std::size_t>(max_entries, 1)) {}

void Command_History::push(std::string_view line) {
    // ignorespace: commands starting with whitespace are never recorded.
    if (line.empty() || std::isspace(static_cast<unsigned char>(line.front()))) {
        return;
    }
    if (line.size() > kMaxHistoryLineBytes) {
        line = line.substr(0, kMaxHistoryLineBytes);
    }

    std::string clean = detail::sanitize_text(line, /*newline_to_space=*/true, /*keep_tab=*/true);
    if (is_all_whitespace(clean)) {
        return;
    }

    std::lock_guard lock(mu_);
    std::erase(entries_, clean);
    entries_.push_back(std::move(clean));
    if (entries_.size() > max_entries_) {
        entries_.pop_front();
    }
    cursor_ = entries_.size();
    draft_.clear();
}

std::optional<std::string> Command_History::prev(std::string_view current_input) {
    std::lock_guard lock(mu_);
    if (entries_.empty() || cursor_ == 0) {
        return std::nullopt;
    }

    const bool from_bottom = (cursor_ == entries_.size());
    std::string_view prefix = from_bottom ? current_input : std::string_view(draft_);

    for (std::size_t i = cursor_; i-- > 0;) {
        if (prefix.empty() || entries_[i].starts_with(prefix)) {
            if (from_bottom) {
                draft_ = std::string(current_input);
            }
            cursor_ = i;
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
        if (draft_.empty() || entries_[i].starts_with(draft_)) {
            cursor_ = i;
            return entries_[cursor_];
        }
    }

    cursor_ = entries_.size();
    return draft_;
}

void Command_History::reset_cursor() {
    std::lock_guard lock(mu_);
    cursor_ = entries_.size();
    draft_.clear();
}

bool Command_History::is_navigating() const {
    std::lock_guard lock(mu_);
    return cursor_ < entries_.size();
}

bool Command_History::load(const std::string& file_path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file_path, ec) || ec) {
        return false;
    }
    const std::uintmax_t size = std::filesystem::file_size(file_path, ec);
    if (ec || size > kMaxHistoryFileBytes) {
        return false;
    }

    std::ifstream ifs(file_path);
    if (!ifs.is_open()) {
        return false;
    }

    std::string line;
    while (std::getline(ifs, line)) {
        if (line.size() <= kMaxHistoryLineBytes) {
            push(line);
        }
    }
    return true;
}

bool Command_History::save(const std::string& file_path) const {
    if (file_path.empty()) {
        return false;
    }

    std::vector<std::string> copy = snapshot();
    const std::string tmp_path = file_path + ".tmp." + std::to_string(::getpid());

    int fd = ::open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }

    bool ok = true;
    for (const auto& entry : copy) {
        if (!write_all(fd, entry.data(), entry.size()) || !write_all(fd, "\n", 1)) {
            ok = false;
            break;
        }
    }

    if (ok && ::fsync(fd) != 0) {
        ok = false;
    }
    if (::close(fd) != 0) {
        ok = false;
    }

    if (!ok) {
        ::unlink(tmp_path.c_str());
        return false;
    }

    if (::rename(tmp_path.c_str(), file_path.c_str()) != 0) {
        ::unlink(tmp_path.c_str());
        return false;
    }
    return true;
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
}

} // namespace crux
