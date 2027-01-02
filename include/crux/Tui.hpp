#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "crux/Command_History.hpp"
#include "crux/Command_Tree.hpp"
#include "crux/Logger.hpp"
#include "crux/Status.hpp"
#include "crux/Style.hpp"
#include "crux/Ui_Plugin.hpp"

namespace crux {

using PromptHandler = std::function<std::optional<std::string>(
    std::string_view title, std::string_view placeholder, bool secret)>;
using PickHandler = std::function<std::optional<std::size_t>(
    std::string_view title, const std::vector<std::string>& items)>;

struct TuiHooks {
    std::string app_name;
    Command_Tree* tree = nullptr;
    Command_History* history = nullptr;
    Logger* logger = nullptr;
    std::vector<std::unique_ptr<UiPlugin>>* plugins = nullptr;
    std::function<bool(const std::string& line)> on_execute;
    std::function<void(std::function<void(const std::string&, bool)>)> set_console_sink;
    std::function<void(std::function<void(const StyledLine&)>)> set_styled_console_sink;
    std::function<void(std::function<void()>)> set_console_clear_sink;
    std::function<void()> restore_console_sinks;
    std::function<void(std::function<void()>)> set_stop_callback;
    std::function<bool()> should_stop;
    std::function<std::uint64_t()> status_revision;
    std::function<StatusSnapshot()> status_snapshot;
    std::function<void(std::function<void()>)> set_status_notify;
    std::function<void(PromptHandler, PickHandler)> set_interactive_handlers;
    std::function<bool()> on_interrupt;
    const StringMap<std::function<void()>>* key_bindings = nullptr;
};

int run_tui(const TuiHooks& hooks);

} // namespace crux
