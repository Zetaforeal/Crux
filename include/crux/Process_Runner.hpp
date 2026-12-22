#pragma once

#include <functional>
#include <string>
#include <vector>

namespace crux {

struct ProcessResult {
    int exit_code = -1;
    bool launched = false;
    std::string error;
};

using LineCallback = std::function<void(const std::string& line)>;

ProcessResult run_process(const std::vector<std::string>& argv,
                          const LineCallback& on_stdout,
                          const LineCallback& on_stderr);

} // namespace crux
