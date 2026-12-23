#pragma once

#include <functional>
#include <string>

#include "crux/Command_Tree.hpp"
#include "crux/Logger.hpp"

namespace crux {

struct TuiHooks {
    std::string app_name;
    Command_Tree* tree = nullptr;
    Logger* logger = nullptr;
    std::function<bool(const std::string& line)> on_execute;
    std::function<void(std::function<void(const std::string&, bool)>)> set_console_sink;
};

int run_tui(const TuiHooks& hooks);

} // namespace crux
