#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace crux::detail {

inline std::string sanitize_text(std::string_view text,
                                 bool newline_to_space,
                                 bool keep_tab) {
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
        if (newline_to_space && (ch == '\r' || ch == '\n')) {
            out.push_back(' ');
            continue;
        }
        if (keep_tab && ch == '\t') {
            out.push_back('\t');
            continue;
        }
        if (ch < 0x20 || ch == 0x7f) {
            continue;
        }
        out.push_back(static_cast<char>(ch));
    }
    return out;
}

} // namespace crux::detail
