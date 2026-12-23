#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace crux {

struct ProcessLimits {
    int timeout_ms = 30000;
    std::size_t max_line_bytes = 64 * 1024;
    std::size_t max_total_bytes = 4 * 1024 * 1024;
};

struct ProcessResult {
    int exit_code = -1;
    bool launched = false;
    bool timed_out = false;
    bool output_truncated = false;
    std::string error;
};

using LineCallback = std::function<void(const std::string& line)>;

ProcessResult run_process(const std::vector<std::string>& argv,
                          const LineCallback& on_stdout,
                          const LineCallback& on_stderr,
                          ProcessLimits limits = {});

} // namespace crux
