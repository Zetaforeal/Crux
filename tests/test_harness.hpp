#pragma once

#include <atomic>
#include <iostream>

namespace crux::test {

inline std::atomic<int> g_failures{0};
inline std::atomic<int> g_checks{0};

inline void check(bool cond, const char* expr, const char* file, int line) {
    g_checks.fetch_add(1, std::memory_order_relaxed);
    if (!cond) {
        g_failures.fetch_add(1, std::memory_order_relaxed);
        std::cerr << "[FAIL] " << file << ":" << line << ": " << expr << "\n";
    }
}

inline int finish(const char* suite) {
    const int fails = g_failures.load(std::memory_order_relaxed);
    const int checks = g_checks.load(std::memory_order_relaxed);
    if (fails > 0) {
        std::cerr << "[SUITE FAILED] " << suite << ": " << fails
                  << " failed / " << checks << " checks\n";
        return 1;
    }
    std::cout << "[PASS] " << suite << " (" << checks << " checks)\n";
    return 0;
}

} // namespace crux::test

#define CRUX_CHECK(expr) ::crux::test::check(static_cast<bool>(expr), #expr, __FILE__, __LINE__)
