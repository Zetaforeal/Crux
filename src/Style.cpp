#include "crux/Style.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <ftxui/screen/string.hpp>

#include "Text_Sanitize.hpp"

namespace crux {

namespace {

constexpr std::size_t kMaxTagWindow = 32;
constexpr std::size_t kMaxStyleDepth = 16;
constexpr std::size_t kMaxSpansPerLine = 96;
constexpr std::size_t kMaxCellBytes = 256;

// Returns the longest prefix length of sv that does not end mid-UTF-8 codepoint (zero-alloc).
std::size_t trimmed_utf8_len(std::string_view sv) noexcept {
    if (sv.empty()) {
        return 0;
    }
    std::size_t back = 0;
    while (back < sv.size() && back < 3 &&
           (static_cast<unsigned char>(sv[sv.size() - 1 - back]) & 0xC0u) == 0x80u) {
        ++back;
    }
    if (back == sv.size()) {
        return 0;
    }
    const std::size_t lead_idx = sv.size() - 1 - back;
    const unsigned char lead = static_cast<unsigned char>(sv[lead_idx]);
    std::size_t expected = 1;
    if ((lead & 0x80u) == 0) {
        expected = 1;
    } else if ((lead & 0xE0u) == 0xC0u) {
        expected = 2;
    } else if ((lead & 0xF0u) == 0xE0u) {
        expected = 3;
    } else if ((lead & 0xF8u) == 0xF0u) {
        expected = 4;
    } else {
        return lead_idx;
    }
    return (back + 1 < expected) ? lead_idx : sv.size();
}

// O(1) first-character switch dispatch over the 12 supported style/color keywords.
bool apply_style_token(std::string_view tok, TextStyle& st) noexcept {
    if (tok.empty()) {
        return false;
    }
    switch (tok[0]) {
        case 'b':
            if (tok == "bold") { st.flags |= kStyleBold; return true; }
            if (tok == "blue") { st.fg = TextColor::Blue; return true; }
            return false;
        case 'c':
            if (tok == "cyan") { st.fg = TextColor::Cyan; return true; }
            return false;
        case 'd':
            if (tok == "dim") { st.flags |= kStyleDim; return true; }
            if (tok == "default") { st.fg = TextColor::Default; return true; }
            return false;
        case 'g':
            if (tok == "green") { st.fg = TextColor::Green; return true; }
            if (tok == "gray") { st.fg = TextColor::Gray; return true; }
            return false;
        case 'm':
            if (tok == "magenta") { st.fg = TextColor::Magenta; return true; }
            return false;
        case 'r':
            if (tok == "red") { st.fg = TextColor::Red; return true; }
            return false;
        case 'u':
            if (tok == "underline") { st.flags |= kStyleUnderline; return true; }
            return false;
        case 'w':
            if (tok == "white") { st.fg = TextColor::White; return true; }
            return false;
        case 'y':
            if (tok == "yellow") { st.fg = TextColor::Yellow; return true; }
            return false;
        default:
            return false;
    }
}

bool parse_style_tag(std::string_view inside, TextStyle base, TextStyle& out) noexcept {
    out = base;
    std::size_t p = 0;
    bool any = false;
    while (p < inside.size()) {
        while (p < inside.size() && inside[p] == ' ') {
            ++p;
        }
        if (p >= inside.size()) {
            break;
        }
        const std::size_t start = p;
        while (p < inside.size() && inside[p] != ' ') {
            ++p;
        }
        if (!apply_style_token(inside.substr(start, p - start), out)) {
            return false;
        }
        any = true;
    }
    return any;
}

void append_styled_span(StyledLine& line,
                        std::string_view clean_seg,
                        TextStyle style,
                        std::size_t max_line_bytes = 0) {
    if (clean_seg.empty()) {
        return;
    }
    if (max_line_bytes > 0 && line.text.size() >= max_line_bytes) {
        return;
    }
    std::size_t take = clean_seg.size();
    if (max_line_bytes > 0) {
        const std::size_t room = max_line_bytes - line.text.size();
        if (take > room) {
            // Trim only the newly appended slice so line.text never shrinks below seg_start.
            take = trimmed_utf8_len(clean_seg.substr(0, room));
        }
    }
    if (take == 0) {
        return;
    }
    const std::uint32_t seg_start = static_cast<std::uint32_t>(line.text.size());
    const std::uint32_t seg_len = static_cast<std::uint32_t>(take);
    line.text.append(clean_seg.data(), take);

    if (style.fg == TextColor::Default && style.flags == kStyleNone) {
        return;
    }
    if (!line.spans.empty()) {
        auto& prev = line.spans.back();
        if (prev.fg == style.fg && prev.flags == style.flags &&
            prev.start + prev.len == seg_start) {
            prev.len += seg_len;
            return;
        }
    }
    if (line.spans.size() < kMaxSpansPerLine) {
        line.spans.push_back(StyleSpan{seg_start, seg_len, style.fg, style.flags});
    }
}

void repeat_utf8(std::string& out, std::string_view unit, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        out.append(unit);
    }
}

StyledLine make_border_line(const std::vector<int>& widths,
                            std::string_view left,
                            std::string_view mid,
                            std::string_view right) {
    StyledLine line;
    std::size_t total_dashes = 0;
    for (int w : widths) {
        total_dashes += static_cast<std::size_t>(std::max(0, w)) + 2;
    }
    const std::size_t sep_bytes = (widths.size() > 1) ? ((widths.size() - 1) * mid.size()) : 0;
    line.text.reserve(left.size() + right.size() + sep_bytes + total_dashes * 3);
    line.text.append(left);
    for (std::size_t c = 0; c < widths.size(); ++c) {
        if (c > 0) {
            line.text.append(mid);
        }
        repeat_utf8(line.text, "─", static_cast<std::size_t>(std::max(0, widths[c])) + 2);
    }
    line.text.append(right);
    line.spans.push_back(StyleSpan{0, static_cast<std::uint32_t>(line.text.size()), TextColor::Gray, kStyleNone});
    return line;
}

} // namespace

std::vector<StyledLine> parse_styled_markup(std::string_view markup,
                                            std::size_t max_line_bytes) {
    std::vector<StyledLine> lines;
    std::array<TextStyle, kMaxStyleDepth> stack{};
    std::size_t stack_top = 1; // stack[0] is default style

    auto parse_one_line = [&](std::string_view raw_line) {
        // Sanitize each line BEFORE parsing '[' tags so ANSI CSI "\x1b[" sequences are
        // stripped intact and cannot split across tag boundaries.
        constexpr std::size_t kMaxSafeLimit = (std::numeric_limits<std::size_t>::max() - 256) / 2;
        const std::size_t raw_cap =
            (max_line_bytes > 0 && max_line_bytes <= kMaxSafeLimit) ? (max_line_bytes * 2 + 256) : 0;
        const std::string clean = detail::sanitize_text(raw_line, /*newline_to_space=*/false, /*keep_tab=*/true, raw_cap);
        const std::string_view sv(clean);

        StyledLine cur;
        cur.text.reserve(max_line_bytes > 0 ? std::min(sv.size(), max_line_bytes) : sv.size());

        std::size_t i = 0;
        while (i < sv.size()) {
            const std::size_t open = sv.find('[', i);
            if (open == std::string_view::npos) {
                append_styled_span(cur, sv.substr(i), stack[stack_top - 1], max_line_bytes);
                break;
            }
            if (open > i) {
                append_styled_span(cur, sv.substr(i, open - i), stack[stack_top - 1], max_line_bytes);
            }
            if (open + 1 < sv.size() && sv[open + 1] == '[') {
                append_styled_span(cur, "[", stack[stack_top - 1], max_line_bytes);
                i = open + 2;
                continue;
            }

            // Single-pass scan with zero backtracking: stop on '[', ']', or kMaxTagWindow.
            const std::size_t limit = std::min(sv.size(), open + 1 + kMaxTagWindow);
            std::size_t j = open + 1;
            bool found_close = false;
            while (j < limit) {
                const char ch = sv[j];
                if (ch == ']') {
                    found_close = true;
                    break;
                }
                if (ch == '[') {
                    break;
                }
                ++j;
            }

            if (found_close) {
                const std::string_view inside = sv.substr(open + 1, j - open - 1);
                if (inside == "/") {
                    if (stack_top > 1) {
                        --stack_top;
                    }
                    i = j + 1;
                    continue;
                }
                TextStyle next_style{};
                if (parse_style_tag(inside, stack[stack_top - 1], next_style)) {
                    if (stack_top < kMaxStyleDepth) {
                        stack[stack_top++] = next_style;
                    } else {
                        stack[stack_top - 1] = next_style;
                    }
                    i = j + 1;
                    continue;
                }
                // Unrecognized tag (e.g. "[INFO]", "[1/4]"): emit literally.
                append_styled_span(cur, sv.substr(open, j + 1 - open), stack[stack_top - 1], max_line_bytes);
                i = j + 1;
                continue;
            }

            // No closing ']' within window (or hit '['): emit up to j without backtracking.
            append_styled_span(cur, sv.substr(open, j - open), stack[stack_top - 1], max_line_bytes);
            i = j;
        }
        lines.push_back(std::move(cur));
    };

    if (markup.empty()) {
        lines.emplace_back();
        return lines;
    }

    std::size_t pos = 0;
    while (pos < markup.size()) {
        const std::size_t nl = markup.find('\n', pos);
        const std::size_t end = (nl == std::string_view::npos) ? markup.size() : nl;
        std::size_t len = end - pos;
        if (len > 0 && markup[pos + len - 1] == '\r') {
            --len;
        }
        parse_one_line(markup.substr(pos, len));
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    return lines;
}

std::vector<StyledLine> format_styled_table(const std::vector<std::string>& headers,
                                            const std::vector<std::vector<std::string>>& rows) {
    std::size_t col_count = headers.size();
    const std::size_t row_count = std::min(rows.size(), kMaxTableRows);
    for (std::size_t r = 0; r < row_count; ++r) {
        col_count = std::max(col_count, rows[r].size());
    }
    col_count = std::min(col_count, kMaxTableCols);
    if (col_count == 0) {
        return {};
    }

    std::vector<int> widths(col_count, 1);
    std::vector<std::string> clean_headers;
    std::vector<int> header_widths;
    if (!headers.empty()) {
        clean_headers.resize(col_count);
        header_widths.resize(col_count, 0);
        for (std::size_t c = 0; c < col_count; ++c) {
            if (c < headers.size()) {
                clean_headers[c] = detail::sanitize_text(headers[c], true, false, kMaxCellBytes);
                header_widths[c] = std::max(0, ftxui::string_width(clean_headers[c]));
                widths[c] = std::max(widths[c], header_widths[c]);
            }
        }
    }

    std::vector<std::vector<std::string>> clean_rows(row_count);
    std::vector<std::vector<int>> cell_widths(row_count);
    for (std::size_t r = 0; r < row_count; ++r) {
        clean_rows[r].resize(col_count);
        cell_widths[r].resize(col_count, 0);
        for (std::size_t c = 0; c < col_count; ++c) {
            if (c < rows[r].size()) {
                clean_rows[r][c] = detail::sanitize_text(rows[r][c], true, false, kMaxCellBytes);
                cell_widths[r][c] = std::max(0, ftxui::string_width(clean_rows[r][c]));
                widths[c] = std::max(widths[c], cell_widths[r][c]);
            }
        }
    }

    const TextStyle border_style{TextColor::Gray, kStyleNone};
    const TextStyle header_style{TextColor::Cyan, kStyleBold};
    const TextStyle cell_style{TextColor::Default, kStyleNone};

    std::size_t est_data_bytes = (col_count + 1) * 3 + col_count * 2;
    for (int w : widths) {
        est_data_bytes += static_cast<std::size_t>(std::max(0, w)) * 2;
    }

    auto make_data_line = [&](const std::vector<std::string>& vals,
                              const std::vector<int>& val_widths,
                              TextStyle val_style) {
        StyledLine line;
        line.text.reserve(est_data_bytes);
        const bool styled_vals = (val_style.fg != TextColor::Default || val_style.flags != kStyleNone);
        line.spans.reserve(styled_vals ? (col_count * 2 + 1) : (col_count + 1));
        for (std::size_t c = 0; c < col_count; ++c) {
            append_styled_span(line, "│", border_style);
            append_styled_span(line, " ", cell_style);
            append_styled_span(line, vals[c], val_style);
            const std::size_t pad = static_cast<std::size_t>(std::max(0, widths[c] - val_widths[c])) + 1;
            line.text.append(pad, ' ');
        }
        append_styled_span(line, "│", border_style);
        return line;
    };

    std::vector<StyledLine> out;
    out.reserve(row_count + (clean_headers.empty() ? 2 : 4));
    out.push_back(make_border_line(widths, "┌", "┬", "┐"));
    if (!clean_headers.empty()) {
        out.push_back(make_data_line(clean_headers, header_widths, header_style));
        out.push_back(make_border_line(widths, "├", "┼", "┤"));
    }
    for (std::size_t r = 0; r < row_count; ++r) {
        out.push_back(make_data_line(clean_rows[r], cell_widths[r], cell_style));
    }
    out.push_back(make_border_line(widths, "└", "┴", "┘"));
    return out;
}

} // namespace crux
