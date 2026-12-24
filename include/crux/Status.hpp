#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace crux {

struct ProgressState {
    bool active = false;
    std::string label;
    float ratio = 0.0f;
    std::string detail;
};

struct StatusSnapshot {
    std::uint64_t revision = 0;
    std::vector<std::pair<std::string, std::string>> items;
    ProgressState progress;
};

} // namespace crux
