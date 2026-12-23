#pragma once

#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#if defined(__APPLE__)
#include <xlocale.h>
#endif

namespace crux::detail {

inline bool parse_double_strict(std::string_view text, double& out) {
    if (text.empty()) {
        return false;
    }
#if !defined(__APPLE__)
    double val = 0.0;
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(begin, end, val, std::chars_format::general);
    if (ec != std::errc{} || ptr != end || !std::isfinite(val)) {
        return false;
    }
    out = val;
    return true;
#else
    const unsigned char first = static_cast<unsigned char>(text[0]);
    if (std::isspace(first) || text[0] == '+') {
        return false;
    }
    // Reject hex floats (0x... / -0x...) to match std::chars_format::general.
    const std::size_t num_start = (text[0] == '-') ? 1 : 0;
    if (text.size() >= num_start + 2 && text[num_start] == '0' &&
        (text[num_start + 1] == 'x' || text[num_start + 1] == 'X')) {
        return false;
    }

    char stack_buf[128];
    std::string heap_buf;
    const char* cstr = nullptr;
    if (text.size() < sizeof(stack_buf)) {
        std::memcpy(stack_buf, text.data(), text.size());
        stack_buf[text.size()] = '\0';
        cstr = stack_buf;
    } else {
        heap_buf.assign(text);
        cstr = heap_buf.c_str();
    }

    errno = 0;
    char* end_ptr = nullptr;
    const double val = ::strtod_l(cstr, &end_ptr, nullptr);
    if (errno != 0 || end_ptr != cstr + text.size() || !std::isfinite(val)) {
        return false;
    }
    out = val;
    return true;
#endif
}

inline std::string format_double_compact(double v) {
    char buf[64];
#if !defined(__APPLE__)
    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), v, std::chars_format::general);
    if (ec == std::errc{}) {
        return std::string(buf, ptr);
    }
#else
    const int n = ::snprintf_l(buf, sizeof(buf), nullptr, "%.15g", v);
    if (n > 0 && static_cast<std::size_t>(n) < sizeof(buf)) {
        return std::string(buf, static_cast<std::size_t>(n));
    }
#endif
    return std::to_string(v);
}

} // namespace crux::detail
