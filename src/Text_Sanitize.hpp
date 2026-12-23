#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace crux::detail {

inline void trim_incomplete_utf8(std::string& s) {
    if (s.empty()) {
        return;
    }
    std::size_t back = 0;
    while (back < s.size() && back < 3 &&
           (static_cast<unsigned char>(s[s.size() - 1 - back]) & 0xC0) == 0x80) {
        ++back;
    }
    if (back == s.size()) {
        s.clear();
        return;
    }
    const std::size_t lead_idx = s.size() - 1 - back;
    const unsigned char lead = static_cast<unsigned char>(s[lead_idx]);
    std::size_t expected = 1;
    if ((lead & 0x80) == 0) {
        expected = 1;
    } else if ((lead & 0xE0) == 0xC0) {
        expected = 2;
    } else if ((lead & 0xF0) == 0xE0) {
        expected = 3;
    } else if ((lead & 0xF8) == 0xF0) {
        expected = 4;
    } else {
        // Invalid trailing continuation or lead byte.
        s.resize(lead_idx);
        return;
    }
    if (back + 1 < expected) {
        s.resize(lead_idx);
    }
}

inline std::string sanitize_text(std::string_view text,
                                 bool newline_to_space,
                                 bool keep_tab,
                                 std::size_t max_out_bytes = 0) {
    const std::size_t n = text.size();
    std::string out;
    out.reserve(max_out_bytes > 0 ? std::min(n, max_out_bytes) : n);

    bool truncated = false;
    auto append_span = [&](std::size_t start, std::size_t end) -> bool {
        if (end <= start) return true;
        std::size_t len = end - start;
        if (max_out_bytes > 0) {
            if (out.size() >= max_out_bytes) {
                truncated = true;
                return false;
            }
            const std::size_t avail = max_out_bytes - out.size();
            if (len > avail) {
                out.append(text.data() + start, avail);
                truncated = true;
                return false;
            }
        }
        out.append(text.data() + start, len);
        return true;
    };

    auto push_char = [&](char c) -> bool {
        if (max_out_bytes > 0 && out.size() >= max_out_bytes) {
            truncated = true;
            return false;
        }
        out.push_back(c);
        return true;
    };

    std::size_t run_start = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char ch = static_cast<unsigned char>(text[i]);
        if (ch >= 0x20 && ch != 0x7f) {
            continue;
        }
        if (keep_tab && ch == '\t') {
            continue;
        }

        if (!append_span(run_start, i)) {
            break;
        }

        if (ch == 0x1b) {
            if (i + 1 < n && text[i + 1] == '[') {
                i += 2;
                while (i < n && (static_cast<unsigned char>(text[i]) < 0x40 ||
                                 static_cast<unsigned char>(text[i]) > 0x7e)) {
                    ++i;
                }
            } else if (i + 1 < n && text[i + 1] == ']') {
                i += 2;
                while (i < n) {
                    if (text[i] == '\a') break;
                    if (text[i] == 0x1b && i + 1 < n && text[i + 1] == '\\') {
                        ++i;
                        break;
                    }
                    ++i;
                }
            }
            run_start = i + 1;
            continue;
        }

        if (newline_to_space && (ch == '\r' || ch == '\n')) {
            if (!push_char(' ')) {
                run_start = n;
                break;
            }
        }
        run_start = i + 1;
    }

    if (!truncated && run_start < n) {
        append_span(run_start, n);
    }
    if (truncated) {
        trim_incomplete_utf8(out);
    }
    return out;
}

} // namespace crux::detail
