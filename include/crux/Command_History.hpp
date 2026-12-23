#pragma once

#include <atomic>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace crux {

class Command_History {
public:
    explicit Command_History(std::size_t max_entries = 500);

    // Records a command (skips empty/whitespace-only lines and leading-space lines).
    void push(std::string_view line);

    // Prefix-aware Fish-style navigation with draft preservation.
    std::optional<std::string> prev(std::string_view current_input);
    std::optional<std::string> next();
    bool is_navigating() const noexcept;
    void reset_cursor();

    bool load(const std::string& file_path);
    bool save(const std::string& file_path) const;

    std::vector<std::string> snapshot() const;
    void clear();

private:
    mutable std::mutex mu_;
    std::size_t max_entries_;
    std::deque<std::string> entries_;
    std::size_t cursor_ = 0;
    std::string draft_;
    std::atomic<bool> navigating_{false};
};

} // namespace crux
