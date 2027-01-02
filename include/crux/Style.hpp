#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace crux {

inline constexpr std::size_t kMaxTableCols = 32;
inline constexpr std::size_t kMaxTableRows = 500;

enum class TextColor : std::uint8_t {
    Default = 0,
    Red,
    Green,
    Yellow,
    Blue,
    Cyan,
    Magenta,
    White,
    Gray,
};

enum TextStyleFlags : std::uint8_t {
    kStyleNone      = 0,
    kStyleBold      = 1u << 0,
    kStyleDim       = 1u << 1,
    kStyleUnderline = 1u << 2,
};

struct TextStyle {
    TextColor fg = TextColor::Default;
    std::uint8_t flags = kStyleNone;

    bool operator==(const TextStyle&) const noexcept = default;
};

struct StyleSpan {
    std::uint32_t start = 0;
    std::uint32_t len = 0;
    TextColor fg = TextColor::Default;
    std::uint8_t flags = kStyleNone;
};

struct StyledLine {
    std::string text;
    std::vector<StyleSpan> spans;
};

// Single-pass O(N) zero-backtrack inline markup parser with O(1) first-char switch dispatch.
// Every text run is passed through sanitize_text to block ANSI/CSI/OSC/C1/BiDi injection.
std::vector<StyledLine> parse_styled_markup(std::string_view markup,
                                            std::size_t max_line_bytes = 8 * 1024);

// Formats a sanitized, display-width-aligned Unicode table into StyledLines.
std::vector<StyledLine> format_styled_table(const std::vector<std::string>& headers,
                                            const std::vector<std::vector<std::string>>& rows);

} // namespace crux
