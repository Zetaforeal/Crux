#pragma once

#include <memory>
#include <string>
#include <string_view>

#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>

#include "crux/Logger.hpp"

namespace crux {

enum class UiSlot {
    Hero,   // Center splash area when no command output exists
    Corner, // Compact top-left header when output exists or window is narrow
    Drawer, // Optional collapsible panel above the autocomplete/input area
};

struct UiViewState {
    std::string_view app_name;
    bool has_output = false;
    bool cmd_running = false;
    int term_width = 80;
    int term_height = 24;
    const Logger* logger = nullptr;
};

class UiPlugin {
public:
    virtual ~UiPlugin() = default;

    virtual std::string_view name() const = 0;
    virtual void on_attach(const std::string& app_name) { (void)app_name; }
    virtual bool on_event(const ftxui::Event& event) {
        (void)event;
        return false;
    }
    virtual ftxui::Element render(UiSlot slot, const UiViewState& state) = 0;
};

// Built-in default plugins:
// 1. Pre-baked 3D ANSI Shadow banner that shrinks to top-left corner on output or narrow terminal.
std::unique_ptr<UiPlugin> make_banner_plugin(std::string custom_text = {});

// 2. Collapsible F2 log drawer subscribed to Logger.
std::unique_ptr<UiPlugin> make_log_drawer_plugin();

} // namespace crux
