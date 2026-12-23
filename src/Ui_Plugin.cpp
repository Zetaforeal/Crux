#include "crux/Ui_Plugin.hpp"

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

#include "crux/Ascii_Art.hpp"
#include "Text_Sanitize.hpp"

namespace crux {

namespace {

constexpr std::size_t kMaxDrawerLogs = 8;

ftxui::Color color_for_level(LogLevel level) {
    using namespace ftxui;
    switch (level) {
        case LogLevel::Debug: return Color::GrayDark;
        case LogLevel::Info:  return Color::CyanLight;
        case LogLevel::Warn:  return Color::YellowLight;
        case LogLevel::Error: return Color::RedLight;
    }
    return Color::White;
}

class BannerPlugin final : public UiPlugin {
public:
    explicit BannerPlugin(std::string custom_text)
        : custom_text_(std::move(custom_text)) {}

    std::string_view name() const override { return "banner"; }

    void on_attach(const std::string& app_name) override {
        const std::string raw_title = custom_text_.empty() ? app_name : custom_text_;
        title_ = detail::sanitize_text(raw_title, /*newline_to_space=*/true, /*keep_tab=*/false);
        art_ = render_3d_banner(title_);
    }

    ftxui::Element render(UiSlot slot, const UiViewState& state) override {
        using namespace ftxui;
        const bool fits_hero = !art_.lines.empty() &&
                               state.term_width > 4 &&
                               state.term_height > 8 &&
                               static_cast<std::size_t>(state.term_width - 4) >= art_.width &&
                               static_cast<std::size_t>(state.term_height - 8) >= art_.height;
        const bool show_hero = !state.has_output && fits_hero;

        if (slot == UiSlot::Hero) {
            if (!show_hero) return nullptr;
            static constexpr std::array<Color::Palette16, 6> kRowColors = {
                Color::CyanLight,
                Color::CyanLight,
                Color::Cyan,
                Color::BlueLight,
                Color::BlueLight,
                Color::Blue,
            };
            Elements rows;
            rows.reserve(art_.lines.size());
            for (std::size_t i = 0; i < art_.lines.size(); ++i) {
                rows.push_back(text(art_.lines[i]) | color(kRowColors[i % kRowColors.size()]) | bold);
            }
            return vbox(std::move(rows));
        }

        if (slot == UiSlot::Corner) {
            if (show_hero) return nullptr;
            return hbox({
                text(" ◆ ") | color(Color::CyanLight) | bold,
                text(title_) | color(Color::White) | bold,
            });
        }
        return nullptr;
    }

private:
    std::string custom_text_;
    std::string title_;
    BannerArt art_;
};

class LogDrawerPlugin final : public UiPlugin {
public:
    std::string_view name() const override { return "log_drawer"; }

    bool on_event(const ftxui::Event& event) override {
        if (event == ftxui::Event::F2) {
            visible_ = !visible_;
            return true;
        }
        return false;
    }

    ftxui::Element render(UiSlot slot, const UiViewState& state) override {
        using namespace ftxui;
        if (slot != UiSlot::Drawer || !visible_ || !state.logger) {
            return nullptr;
        }

        const std::uint64_t rev = state.logger->revision();
        if (!has_cache_ || rev != cached_rev_) {
            cached_entries_ = state.logger->snapshot_tail(kMaxDrawerLogs);
            cached_rev_ = rev;
            has_cache_ = true;
        }

        Elements log_elems;
        log_elems.reserve(cached_entries_.size() + 1);
        for (const auto& e : cached_entries_) {
            log_elems.push_back(hbox({
                text(" [" + e.timestamp + "] ") | color(Color::GrayDark),
                text("[" + std::string(log_level_name(e.level)) + "] ") |
                    color(color_for_level(e.level)) | bold,
                text("[" + e.source + "] ") | color(Color::White),
                text(e.message) | color(Color::GrayLight),
            }));
        }
        if (log_elems.empty()) {
            log_elems.push_back(text(" (no log entries)") | color(Color::GrayDark));
        }

        return window(
            text(" Logs (F2) ") | color(Color::CyanLight) | bold,
            vbox(std::move(log_elems)) | size(HEIGHT, LESS_THAN, static_cast<int>(kMaxDrawerLogs + 1))
        ) | color(Color::GrayDark);
    }

private:
    bool visible_ = false;
    bool has_cache_ = false;
    std::uint64_t cached_rev_ = 0;
    std::vector<LogEntry> cached_entries_;
};

} // namespace

std::unique_ptr<UiPlugin> make_banner_plugin(std::string custom_text) {
    return std::make_unique<BannerPlugin>(std::move(custom_text));
}

std::unique_ptr<UiPlugin> make_log_drawer_plugin() {
    return std::make_unique<LogDrawerPlugin>();
}

} // namespace crux
