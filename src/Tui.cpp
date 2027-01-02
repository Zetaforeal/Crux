#include "crux/Tui.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/loop.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>

#include "Text_Sanitize.hpp"

namespace crux {

namespace {

constexpr std::size_t kMaxConsoleLines = 2000;
constexpr std::size_t kMaxConsoleLineBytes = 8 * 1024;
constexpr std::size_t kMaxInputBytes = 16 * 1024;
constexpr std::size_t kMaxCommandQueue = 64;
constexpr std::size_t kMaxVisibleSuggestions = 6;
constexpr std::size_t kScrollStep = 5;

enum class LineKind {
    Command,
    Output,
    Error,
};

struct ConsoleLine {
    std::string text;
    LineKind kind = LineKind::Output;
    std::vector<StyleSpan> spans;
};

ftxui::Color to_ftxui_color(TextColor fg) noexcept {
    using namespace ftxui;
    switch (fg) {
        case TextColor::Red:     return Color::RedLight;
        case TextColor::Green:   return Color::GreenLight;
        case TextColor::Yellow:  return Color::YellowLight;
        case TextColor::Blue:    return Color::BlueLight;
        case TextColor::Cyan:    return Color::CyanLight;
        case TextColor::Magenta: return Color::MagentaLight;
        case TextColor::White:   return Color::White;
        case TextColor::Gray:    return Color::GrayDark;
        case TextColor::Default: return Color::GrayLight;
    }
    return Color::GrayLight;
}

ftxui::Element render_styled_console_line(const ConsoleLine& item) {
    using namespace ftxui;
    Elements parts;
    parts.reserve(item.spans.size() * 2 + 2);
    parts.push_back(text("   "));
    std::size_t pos = 0;
    const std::size_t n = item.text.size();
    for (const auto& sp : item.spans) {
        const std::size_t start = std::min<std::size_t>(sp.start, n);
        const std::size_t end = start + std::min<std::size_t>(sp.len, n - start);
        if (start > pos) {
            parts.push_back(text(item.text.substr(pos, start - pos)) | color(Color::GrayLight));
        }
        if (end > start) {
            Element el = text(item.text.substr(start, end - start)) | color(to_ftxui_color(sp.fg));
            if (sp.flags & kStyleBold)      el = el | bold;
            if (sp.flags & kStyleDim)       el = el | dim;
            if (sp.flags & kStyleUnderline) el = el | underlined;
            parts.push_back(std::move(el));
        }
        pos = std::max(pos, end);
    }
    if (pos < n) {
        parts.push_back(text(item.text.substr(pos)) | color(Color::GrayLight));
    }
    return hbox(std::move(parts));
}

bool is_utf8_cont(char c) noexcept {
    return (static_cast<unsigned char>(c) & 0xC0u) == 0x80u;
}

std::size_t utf8_prev(const std::string& s, std::size_t pos) noexcept {
    pos = std::min(pos, s.size());
    if (pos == 0) return 0;
    --pos;
    while (pos > 0 && is_utf8_cont(s[pos])) {
        --pos;
    }
    return pos;
}

std::size_t utf8_next(const std::string& s, std::size_t pos) noexcept {
    if (pos >= s.size()) return s.size();
    ++pos;
    while (pos < s.size() && is_utf8_cont(s[pos])) {
        ++pos;
    }
    return pos;
}

ftxui::Decorator style_for_highlight(HighlightKind kind) {
    using namespace ftxui;
    switch (kind) {
        case HighlightKind::Literal: return color(Color::White) | bold;
        case HighlightKind::Arg0:    return color(Color::CyanLight);
        case HighlightKind::Arg1:    return color(Color::YellowLight);
        case HighlightKind::Arg2:    return color(Color::GreenLight);
        case HighlightKind::Arg3:    return color(Color::MagentaLight);
        case HighlightKind::Error:   return color(Color::RedLight) | underlined;
    }
    return color(Color::Default);
}

ftxui::Element render_highlighted_input(const std::string& input,
                                        std::size_t cursor,
                                        const std::vector<HighlightSpan>& spans) {
    using namespace ftxui;

    if (input.empty()) {
        return hbox({
            text(" ") | inverted,
            text(" Type a command, Tab to complete, 'help' for list...") | color(Color::GrayDark),
        });
    }

    cursor = std::min(cursor, input.size());

    Elements elems;
    elems.reserve(spans.size() * 2 + 3);

    auto emit_segment = [&](std::size_t seg_start,
                            std::size_t seg_end,
                            std::optional<HighlightKind> kind) {
        if (seg_start >= seg_end) return;

        auto make_styled = [&](std::size_t from, std::size_t to, bool is_cursor) {
            Element el = text(input.substr(from, to - from));
            if (is_cursor) el = el | inverted;
            if (kind) el = el | style_for_highlight(*kind);
            elems.push_back(std::move(el));
        };

        if (cursor >= seg_start && cursor < seg_end) {
            if (cursor > seg_start) {
                make_styled(seg_start, cursor, false);
            }
            const std::size_t cur_end = std::min(utf8_next(input, cursor), seg_end);
            make_styled(cursor, cur_end, true);
            if (cur_end < seg_end) {
                make_styled(cur_end, seg_end, false);
            }
        } else {
            make_styled(seg_start, seg_end, false);
        }
    };

    // One-dimensional scanline over ordered, non-overlapping spans: O(|spans|) extra space O(1).
    std::size_t pos = 0;
    for (const auto& sp : spans) {
        const std::size_t s = std::min(sp.start, input.size());
        const std::size_t e = std::min(sp.end, input.size());
        if (e <= pos || s >= e) {
            continue;
        }
        const std::size_t seg_start = std::max(s, pos);
        if (seg_start > pos) {
            emit_segment(pos, seg_start, std::nullopt);
        }
        emit_segment(seg_start, e, sp.kind);
        pos = e;
    }
    if (pos < input.size()) {
        emit_segment(pos, input.size(), std::nullopt);
    }

    if (cursor >= input.size()) {
        elems.push_back(text(" ") | inverted);
    }

    return hbox(std::move(elems));
}

ftxui::Element render_suggestions_popup(const std::vector<Suggestion>& active_list,
                                        const CompletionSession& completion) {
    using namespace ftxui;

    const std::size_t count = std::min(active_list.size(), kMaxVisibleSuggestions);
    std::size_t window_start = 0;
    if (completion.is_active() && completion.active_index() >= count) {
        window_start = completion.active_index() - count + 1;
    }

    Elements sug_elems;
    sug_elems.reserve(count);
    int max_w = 0;
    for (std::size_t i = window_start; i < window_start + count; ++i) {
        max_w = std::max(max_w, string_width(active_list[i].text));
    }

    for (std::size_t i = window_start; i < window_start + count; ++i) {
        const auto& s = active_list[i];
        const bool selected = completion.is_active() && (i == completion.active_index());

        Element row = hbox({
            text(selected ? " ▸ " : "   "),
            text(s.text) | (s.insertable ? bold : dim) | size(WIDTH, EQUAL, max_w + 2),
            text(s.description) | color(selected ? Color::Black : Color::GrayDark),
        });
        if (selected) {
            row = row | bgcolor(Color::CyanLight) | color(Color::Black);
        } else {
            row = row | color(s.insertable ? Color::White : Color::GrayDark);
        }
        sug_elems.push_back(std::move(row));
    }

    return vbox(std::move(sug_elems)) | borderRounded | color(Color::GrayDark);
}

bool handle_edit_event(const ftxui::Event& event, std::string& input, std::size_t& cursor) {
    using namespace ftxui;
    cursor = std::min(cursor, input.size());

    if (event == Event::Backspace) {
        if (cursor > 0) {
            const std::size_t prev = utf8_prev(input, cursor);
            input.erase(prev, cursor - prev);
            cursor = prev;
        }
        return true;
    }
    if (event == Event::Delete) {
        if (cursor < input.size()) {
            const std::size_t next = utf8_next(input, cursor);
            input.erase(cursor, next - cursor);
        }
        return true;
    }
    if (event == Event::ArrowLeft) {
        cursor = utf8_prev(input, cursor);
        return true;
    }
    if (event == Event::ArrowRight) {
        cursor = utf8_next(input, cursor);
        return true;
    }
    if (event == Event::Home) {
        cursor = 0;
        return true;
    }
    if (event == Event::End) {
        cursor = input.size();
        return true;
    }
    if (event == Event::Special("\x15")) {
        input.clear();
        cursor = 0;
        return true;
    }
    if (event.is_character()) {
        const std::string& ch = event.character();
        if (input.size() + ch.size() <= kMaxInputBytes) {
            input.insert(cursor, ch);
            cursor += ch.size();
        }
        return true;
    }
    return false;
}

void wipe_string(std::string& s) noexcept {
    detail::wipe_string(s);
}

std::string_view event_to_key_spec(const ftxui::Event& event) noexcept {
    using namespace ftxui;
    const std::string& raw = event.input();
    if (raw.empty()) {
        return {};
    }
    if (raw.size() == 1) {
        const unsigned char c = static_cast<unsigned char>(raw[0]);
        if (c == 0x1b) return "esc";
        if (c >= 1 && c <= 26 && c != 3) {
            static constexpr std::string_view kCtrlKeys[26] = {
                "ctrl+a", "ctrl+b", "", "ctrl+d", "ctrl+e", "ctrl+f", "ctrl+g",
                "ctrl+h", "ctrl+i", "ctrl+j", "ctrl+k", "ctrl+l", "ctrl+m", "ctrl+n",
                "ctrl+o", "ctrl+p", "ctrl+q", "ctrl+r", "ctrl+s", "ctrl+t", "ctrl+u",
                "ctrl+v", "ctrl+w", "ctrl+x", "ctrl+y", "ctrl+z",
            };
            return kCtrlKeys[c - 1];
        }
        return {};
    }
    if (raw[0] != '\x1b') {
        return {};
    }
    if (event == Event::F1) return "f1";
    if (event == Event::F2) return "f2";
    if (event == Event::F3) return "f3";
    if (event == Event::F4) return "f4";
    if (event == Event::F5) return "f5";
    if (event == Event::F6) return "f6";
    if (event == Event::F7) return "f7";
    if (event == Event::F8) return "f8";
    if (event == Event::F9) return "f9";
    if (event == Event::F10) return "f10";
    if (event == Event::F11) return "f11";
    if (event == Event::F12) return "f12";
    return {};
}

ftxui::Element render_secret_input(const std::string& input, std::size_t cursor) {
    using namespace ftxui;
    std::size_t before_dots = 0;
    std::size_t after_dots = 0;
    std::size_t i = 0;
    while (i < input.size()) {
        const std::size_t next = utf8_next(input, i);
        if (i < cursor) {
            ++before_dots;
        } else if (i > cursor) {
            ++after_dots;
        }
        i = next;
    }

    auto repeat_dots = [](std::size_t n) {
        std::string out;
        out.reserve(n * 3);
        for (std::size_t k = 0; k < n; ++k) {
            out += "•";
        }
        return out;
    };

    Elements parts;
    parts.reserve(3);
    if (before_dots > 0) {
        parts.push_back(text(repeat_dots(before_dots)) | color(Color::White));
    }
    if (cursor < input.size()) {
        parts.push_back(text("•") | inverted);
        if (after_dots > 0) {
            parts.push_back(text(repeat_dots(after_dots)) | color(Color::White));
        }
    } else {
        parts.push_back(text(" ") | inverted);
    }
    return hbox(std::move(parts));
}

ftxui::Element render_picker_popup(const std::string& title,
                                   const std::vector<std::string>& items,
                                   std::size_t selected) {
    using namespace ftxui;
    constexpr std::size_t kMaxVisiblePick = 8;
    const std::size_t total = items.size();
    const std::size_t limit = std::min(total, kMaxVisiblePick);
    std::size_t start = 0;
    if (total > limit && selected > limit / 2) {
        start = std::min(selected - limit / 2, total - limit);
    }

    Elements rows;
    rows.reserve(limit + 1);
    rows.push_back(hbox({
        text(" " + (title.empty() ? std::string("Select") : title)) | color(Color::YellowLight) | bold,
        text("  (" + std::to_string(selected + 1) + "/" + std::to_string(total) + ")") | color(Color::GrayLight),
        text("  ↑↓ select · Enter confirm · Esc cancel") | color(Color::GrayDark),
    }));

    for (std::size_t idx = start; idx < start + limit; ++idx) {
        const bool is_sel = (idx == selected);
        Element row = hbox({
            text(is_sel ? " › " : "   ") | color(is_sel ? Color::CyanLight : Color::GrayDark) | bold,
            text(items[idx]) | color(is_sel ? Color::White : Color::GrayLight),
        });
        if (is_sel) {
            row = std::move(row) | bold | bgcolor(Color::GrayDark);
        }
        rows.push_back(std::move(row));
    }
    return vbox(std::move(rows)) | borderRounded | color(Color::YellowLight);
}

struct InteractiveState {
    enum class Mode { None, Prompt, Pick };

    std::mutex mu;
    std::condition_variable cv;
    std::thread::id ui_thread_id;
    std::function<void()> notify_redraw;
    bool closed = false;

    std::atomic<Mode> active_mode{Mode::None};
    Mode mode = Mode::None;
    std::string title;
    std::string placeholder;
    bool secret = false;
    std::string prompt_input;
    std::size_t prompt_cursor = 0;

    std::shared_ptr<const std::vector<std::string>> pick_items;
    std::size_t pick_selected = 0;

    bool done = false;
    bool accepted = false;
    std::string result_text;
    std::size_t result_index = 0;

    void set_mode_locked(Mode m) noexcept {
        mode = m;
        active_mode.store(m, std::memory_order_release);
    }

    void cancel_locked() noexcept {
        if (secret) {
            wipe_string(prompt_input);
            wipe_string(result_text);
        } else {
            prompt_input.clear();
            result_text.clear();
        }
        accepted = false;
        done = true;
    }
};

} // namespace

int run_tui(const TuiHooks& hooks) {
    using namespace ftxui;

    if (!hooks.tree || !hooks.logger || !hooks.on_execute) {
        return 1;
    }

    if (hooks.plugins) {
        for (auto& plugin : *hooks.plugins) {
            if (plugin) {
                plugin->on_attach(hooks.app_name);
            }
        }
    }

    auto screen = ScreenInteractive::Fullscreen();
    screen.TrackMouse(false);
    screen.ForceHandleCtrlC(false);

    std::atomic<bool> redraw_pending{false};
    auto request_redraw = [&] {
        if (!redraw_pending.exchange(true, std::memory_order_seq_cst)) {
            screen.PostEvent(Event::Custom);
        }
    };

    std::mutex state_mu;
    std::deque<ConsoleLine> console_lines;
    std::size_t scroll_offset = 0;

    std::string input;
    std::size_t cursor = 0;
    CompletionSession completion;
    std::atomic<bool> cmd_running{false};

    std::uint64_t input_version = 1;
    std::uint64_t cached_version = 0;
    std::size_t cached_cursor = std::string::npos;
    ParseResult cached_analysis;

    auto get_analysis = [&]() -> const ParseResult& {
        if (input_version != cached_version || cursor != cached_cursor) {
            cached_version = input_version;
            cached_cursor = cursor;
            cached_analysis = hooks.tree->analyze(input, cursor, false);
        }
        return cached_analysis;
    };

    auto push_console_entry = [&](ConsoleLine entry) {
        {
            std::lock_guard lock(state_mu);
            console_lines.push_back(std::move(entry));
            if (console_lines.size() > kMaxConsoleLines) {
                console_lines.pop_front();
            }
            if (scroll_offset > 0) {
                scroll_offset = std::min(scroll_offset + 1, console_lines.size());
            }
        }
        request_redraw();
    };

    auto push_console = [&](const std::string& line, LineKind kind) {
        std::string safe = detail::sanitize_text(line, false, true, kMaxConsoleLineBytes);
        push_console_entry(ConsoleLine{std::move(safe), kind, {}});
    };

    auto push_styled_console = [&](const StyledLine& line) {
        push_console_entry(ConsoleLine{line.text, LineKind::Output, line.spans});
    };

    std::mutex queue_mu;
    std::condition_variable queue_cv;
    std::deque<std::string> cmd_queue;
    bool worker_stop = false;
    std::atomic<bool> exit_posted{false};
    std::thread worker;

    auto trigger_exit = [&]() {
        if (!exit_posted.exchange(true, std::memory_order_acq_rel)) {
            screen.Exit();
        }
    };

    // Constructed BEFORE registering callbacks or spawning worker so exceptions always unwind safely.
    auto ist = std::make_shared<InteractiveState>();
    ist->ui_thread_id = std::this_thread::get_id();
    ist->notify_redraw = request_redraw;

    struct TuiCleanup {
        Logger* logger;
        const std::function<void(std::function<void()>)>& set_stop_callback;
        const std::function<void(std::function<void()>)>& set_status_notify;
        const std::function<void(PromptHandler, PickHandler)>& set_interactive_handlers;
        const std::function<void()>& restore_console_sinks;
        std::shared_ptr<InteractiveState> ist;
        std::mutex& queue_mu;
        std::condition_variable& queue_cv;
        std::deque<std::string>& cmd_queue;
        bool& worker_stop;
        std::thread& worker;

        ~TuiCleanup() {
            if (set_stop_callback) {
                set_stop_callback(nullptr);
            }
            if (set_status_notify) {
                set_status_notify(nullptr);
            }
            if (set_interactive_handlers) {
                set_interactive_handlers(nullptr, nullptr);
            }
            if (ist) {
                std::lock_guard lock(ist->mu);
                ist->closed = true;
                ist->notify_redraw = nullptr;
                ist->cancel_locked();
                ist->set_mode_locked(InteractiveState::Mode::None);
            }
            if (ist) {
                ist->cv.notify_all();
            }
            logger->set_listener(nullptr);
            {
                std::lock_guard lock(queue_mu);
                worker_stop = true;
                cmd_queue.clear();
            }
            queue_cv.notify_one();
            if (worker.joinable()) {
                worker.join();
            }
            if (restore_console_sinks) {
                restore_console_sinks();
            }
        }
    } cleanup{hooks.logger, hooks.set_stop_callback, hooks.set_status_notify, hooks.set_interactive_handlers, hooks.restore_console_sinks, ist, queue_mu, queue_cv, cmd_queue, worker_stop, worker};

    if (hooks.should_stop && hooks.should_stop()) {
        return 0;
    }

    if (hooks.set_interactive_handlers) {
        hooks.set_interactive_handlers(
            [ist](std::string_view title, std::string_view placeholder, bool secret)
                -> std::optional<std::string> {
                if (std::this_thread::get_id() == ist->ui_thread_id) {
                    return std::nullopt;
                }
                std::string safe_title = detail::sanitize_text(title, true, false, 128);
                std::string safe_ph = detail::sanitize_text(placeholder, true, false, 128);
                std::unique_lock lock(ist->mu);
                if (ist->closed || ist->mode != InteractiveState::Mode::None) {
                    return std::nullopt;
                }
                ist->set_mode_locked(InteractiveState::Mode::Prompt);
                ist->title = std::move(safe_title);
                ist->placeholder = std::move(safe_ph);
                ist->secret = secret;
                ist->prompt_input.clear();
                ist->prompt_cursor = 0;
                ist->done = false;
                ist->accepted = false;
                ist->result_text.clear();
                if (ist->notify_redraw) ist->notify_redraw();

                ist->cv.wait(lock, [&] { return ist->done || ist->closed; });

                std::optional<std::string> out;
                if (ist->accepted && !ist->closed) {
                    if (secret) {
                        out = ist->result_text;
                    } else {
                        out = std::move(ist->result_text);
                    }
                }
                if (secret) {
                    wipe_string(ist->prompt_input);
                    wipe_string(ist->result_text);
                } else {
                    ist->prompt_input.clear();
                    ist->result_text.clear();
                }
                ist->set_mode_locked(InteractiveState::Mode::None);
                ist->secret = false;
                if (ist->notify_redraw) ist->notify_redraw();
                return out;
            },
            [ist](std::string_view title, const std::vector<std::string>& items)
                -> std::optional<std::size_t> {
                if (items.empty() || std::this_thread::get_id() == ist->ui_thread_id) {
                    return std::nullopt;
                }
                std::string safe_title = detail::sanitize_text(title, true, false, 128);
                auto safe_items = std::make_shared<std::vector<std::string>>();
                safe_items->reserve(items.size());
                for (const auto& item : items) {
                    safe_items->push_back(detail::sanitize_text(item, true, false, 128));
                }

                std::unique_lock lock(ist->mu);
                if (ist->closed || ist->mode != InteractiveState::Mode::None) {
                    return std::nullopt;
                }
                ist->set_mode_locked(InteractiveState::Mode::Pick);
                ist->title = std::move(safe_title);
                ist->pick_items = std::move(safe_items);
                ist->pick_selected = 0;
                ist->done = false;
                ist->accepted = false;
                ist->result_index = 0;
                if (ist->notify_redraw) ist->notify_redraw();

                ist->cv.wait(lock, [&] { return ist->done || ist->closed; });

                std::optional<std::size_t> out;
                if (ist->accepted && !ist->closed) {
                    out = ist->result_index;
                }
                ist->pick_items.reset();
                ist->set_mode_locked(InteractiveState::Mode::None);
                if (ist->notify_redraw) ist->notify_redraw();
                return out;
            });
    }

    if (hooks.set_console_sink) {
        hooks.set_console_sink([&](const std::string& line, bool is_error) {
            push_console(line, is_error ? LineKind::Error : LineKind::Output);
        });
    }

    if (hooks.set_styled_console_sink) {
        hooks.set_styled_console_sink([&](const StyledLine& line) {
            push_styled_console(line);
        });
    }

    if (hooks.set_console_clear_sink) {
        hooks.set_console_clear_sink([&] {
            {
                std::lock_guard lock(state_mu);
                console_lines.clear();
                scroll_offset = 0;
            }
            request_redraw();
        });
    }

    hooks.logger->set_listener([&](const LogEntry&) {
        request_redraw();
    });

    if (hooks.set_status_notify) {
        hooks.set_status_notify([&] {
            request_redraw();
        });
    }

    StatusSnapshot cached_status;

    worker = std::thread([&] {
        while (true) {
            std::string cmd;
            {
                std::unique_lock lock(queue_mu);
                queue_cv.wait(lock, [&] { return worker_stop || !cmd_queue.empty(); });
                if (worker_stop) {
                    break;
                }
                cmd = std::move(cmd_queue.front());
                cmd_queue.pop_front();
            }

            cmd_running.store(true, std::memory_order_relaxed);
            request_redraw();

            const bool keep_running = hooks.on_execute(cmd);

            cmd_running.store(false, std::memory_order_relaxed);
            if (!keep_running) {
                trigger_exit();
                break;
            }
            request_redraw();
        }
    });

    auto component = Renderer([&] {
        redraw_pending.store(false, std::memory_order_seq_cst);

        const ParseResult& analysis = get_analysis();
        const Dimensions term_dim = Terminal::Size();
        const std::size_t visible_cap =
            static_cast<std::size_t>(std::max(term_dim.dimy, 24)) + 4;

        bool has_output = false;
        Elements out_elems;
        {
            std::lock_guard lock(state_mu);
            has_output = !console_lines.empty();
            const std::size_t total = console_lines.size();
            const std::size_t clamped_offset = std::min(scroll_offset, total);
            const std::size_t end_idx = total - clamped_offset;
            const std::size_t start_idx = (end_idx > visible_cap) ? (end_idx - visible_cap) : 0;
            out_elems.reserve(end_idx - start_idx);
            for (std::size_t idx = start_idx; idx < end_idx; ++idx) {
                const auto& item = console_lines[idx];
                if (item.kind == LineKind::Command) {
                    out_elems.push_back(hbox({
                        text(" ❯ ") | color(Color::CyanLight) | bold,
                        text(item.text) | color(Color::White) | bold,
                    }));
                } else if (item.kind == LineKind::Error) {
                    out_elems.push_back(hbox({text("   "), text(item.text)}) | color(Color::RedLight));
                } else if (!item.spans.empty()) {
                    out_elems.push_back(render_styled_console_line(item));
                } else {
                    out_elems.push_back(hbox({text("   "), text(item.text)}) | color(Color::GrayLight));
                }
            }
        }

        const UiViewState view_state{
            .app_name = hooks.app_name,
            .has_output = has_output,
            .cmd_running = cmd_running.load(std::memory_order_relaxed),
            .term_width = term_dim.dimx,
            .term_height = term_dim.dimy,
            .logger = hooks.logger,
        };

        auto collect_slot = [&](UiSlot slot) {
            Elements list;
            if (!hooks.plugins) return list;
            for (auto& plugin : *hooks.plugins) {
                if (!plugin) continue;
                if (Element el = plugin->render(slot, view_state)) {
                    list.push_back(std::move(el));
                }
            }
            return list;
        };

        Elements body;

        if (Elements corners = collect_slot(UiSlot::Corner); !corners.empty()) {
            body.push_back(hbox(std::move(corners)));
        }

        bool rendered_hero = false;
        if (!has_output) {
            if (Elements heroes = collect_slot(UiSlot::Hero); !heroes.empty()) {
                body.push_back(vbox(std::move(heroes)) | center | flex);
                rendered_hero = true;
            }
        }
        if (!rendered_hero) {
            body.push_back(vbox({
                filler(),
                vbox(std::move(out_elems)) | focusPositionRelative(0.f, 1.f) | yframe,
            }) | flex);
        }

        for (auto& drawer : collect_slot(UiSlot::Drawer)) {
            body.push_back(std::move(drawer));
        }

        if (hooks.status_revision && hooks.status_snapshot) {
            const std::uint64_t rev = hooks.status_revision();
            if (rev != cached_status.revision) {
                cached_status = hooks.status_snapshot();
            }
        }

        if (!cached_status.items.empty()) {
            Elements badges;
            badges.reserve(cached_status.items.size() * 2 + 1);
            badges.push_back(text("  "));
            for (std::size_t i = 0; i < cached_status.items.size(); ++i) {
                if (i > 0) {
                    badges.push_back(text("  "));
                }
                const auto& [k, v] = cached_status.items[i];
                badges.push_back(hbox({
                    text("[") | color(Color::GrayDark),
                    text(k) | color(Color::GrayLight),
                    text(": ") | color(Color::GrayDark),
                    text(v) | color(Color::CyanLight) | bold,
                    text("]") | color(Color::GrayDark),
                }));
            }
            body.push_back(hbox(std::move(badges)));
        }

        if (cached_status.progress.active) {
            const auto& prog = cached_status.progress;
            const int pct = static_cast<int>(prog.ratio * 100.0f + 0.5f);
            const Color bar_color = (pct >= 100) ? Color::GreenLight : Color::CyanLight;
            Elements row;
            row.reserve(6);
            row.push_back(text("  "));
            if (!prog.label.empty()) {
                row.push_back(text(prog.label) | color(Color::White) | bold);
                row.push_back(text("  "));
            }
            row.push_back(gauge(prog.ratio) | color(bar_color) | size(WIDTH, EQUAL, 24));
            row.push_back(text(" " + std::to_string(pct) + "%") | color(bar_color) | bold);
            if (!prog.detail.empty()) {
                row.push_back(text("  " + prog.detail) | color(Color::GrayLight));
            }
            body.push_back(hbox(std::move(row)));
        }

        const InteractiveState::Mode fast_mode = ist->active_mode.load(std::memory_order_acquire);
        if (fast_mode != InteractiveState::Mode::None) {
            InteractiveState::Mode active_mode = InteractiveState::Mode::None;
            std::string active_title;
            std::string active_placeholder;
            bool active_secret = false;
            std::string active_prompt_input;
            std::size_t active_prompt_cursor = 0;
            std::shared_ptr<const std::vector<std::string>> active_pick_items;
            std::size_t active_pick_selected = 0;
            {
                std::lock_guard lock(ist->mu);
                active_mode = ist->mode;
                if (active_mode == InteractiveState::Mode::Prompt) {
                    active_title = ist->title;
                    active_placeholder = ist->placeholder;
                    active_secret = ist->secret;
                    active_prompt_input = ist->prompt_input;
                    active_prompt_cursor = ist->prompt_cursor;
                } else if (active_mode == InteractiveState::Mode::Pick) {
                    active_title = ist->title;
                    active_pick_items = ist->pick_items;
                    active_pick_selected = ist->pick_selected;
                }
            }

            if (active_mode == InteractiveState::Mode::Pick && active_pick_items && !active_pick_items->empty()) {
                body.push_back(render_picker_popup(active_title, *active_pick_items, active_pick_selected));
            }

            if (active_mode == InteractiveState::Mode::Prompt) {
                struct WipeGuard {
                    bool enabled;
                    std::string& s;
                    ~WipeGuard() {
                        if (enabled) wipe_string(s);
                    }
                } wipe_guard{active_secret, active_prompt_input};

                Element field;
                if (active_prompt_input.empty() && !active_placeholder.empty()) {
                    field = hbox({
                        text(" ") | inverted,
                        text(active_placeholder) | color(Color::GrayDark),
                    });
                } else if (active_secret) {
                    field = render_secret_input(active_prompt_input, active_prompt_cursor);
                } else {
                    static const std::vector<HighlightSpan> kNoSpans;
                    field = render_highlighted_input(active_prompt_input, active_prompt_cursor, kNoSpans);
                }
                std::string prefix = active_title.empty() ? " ? ❯ " : (" " + active_title + " ❯ ");
                body.push_back(hbox({
                    text(prefix) | color(Color::YellowLight) | bold,
                    std::move(field) | flex,
                }) | borderRounded | color(Color::YellowLight));
                body.push_back(text("  Enter confirm · Esc cancel") | color(Color::GrayDark));
                return vbox(std::move(body));
            }
        }

        const std::vector<Suggestion>& active_list =
            completion.is_active() ? completion.candidates() : analysis.suggestions;
        if (fast_mode == InteractiveState::Mode::None && !input.empty() && !active_list.empty()) {
            body.push_back(render_suggestions_popup(active_list, completion));
        }

        if (fast_mode == InteractiveState::Mode::None && !input.empty() && !analysis.ok && !analysis.error_message.empty()) {
            body.push_back(hbox({
                text("  ✗ ") | color(Color::RedLight) | bold,
                text(analysis.error_message) | color(Color::RedLight),
                text(" (col " + std::to_string(analysis.error_pos + 1) + ")") | color(Color::GrayDark),
            }));
        }

        Element prompt_elem = view_state.cmd_running
                                  ? (text(" … ") | color(Color::YellowLight) | bold)
                                  : (text(" ❯ ") | color(Color::CyanLight) | bold);
        Element input_bar = hbox({
            std::move(prompt_elem),
            render_highlighted_input(input, cursor, analysis.spans) | flex,
        }) | borderRounded | color(Color::CyanLight);

        body.push_back(std::move(input_bar));
        return vbox(std::move(body));
    });

    auto dispatch_key_binding = [&](std::string_view spec) -> bool {
        if (!hooks.key_bindings || spec.empty()) {
            return false;
        }
        auto it = hooks.key_bindings->find(spec);
        if (it == hooks.key_bindings->end()) {
            return false;
        }
        try {
            if (it->second) it->second();
        } catch (...) {
        }
        request_redraw();
        return true;
    };

    auto handler = CatchEvent(component, [&](Event event) {
        if (event == Event::CtrlC) {
            if (ist->active_mode.load(std::memory_order_acquire) != InteractiveState::Mode::None) {
                bool cancelled_interactive = false;
                {
                    std::lock_guard lock(ist->mu);
                    if (ist->mode != InteractiveState::Mode::None) {
                        if (!ist->done) {
                            ist->cancel_locked();
                            cancelled_interactive = true;
                        } else {
                            return true;
                        }
                    }
                }
                if (cancelled_interactive) {
                    ist->cv.notify_all();
                    return true;
                }
            }
            if (hooks.on_interrupt) {
                try {
                    if (hooks.on_interrupt()) {
                        request_redraw();
                        return true;
                    }
                } catch (...) {
                }
            }
            trigger_exit();
            return true;
        }

        if (ist->active_mode.load(std::memory_order_acquire) != InteractiveState::Mode::None) {
            bool handled_interactive = false;
            bool should_notify = false;
            {
                std::lock_guard lock(ist->mu);
                if (ist->mode != InteractiveState::Mode::None) {
                    handled_interactive = true;
                    if (!ist->done) {
                        if (ist->mode == InteractiveState::Mode::Prompt) {
                            if (event == Event::Escape) {
                                ist->cancel_locked();
                                should_notify = true;
                            } else if (event == Event::Return) {
                                if (ist->secret) {
                                    ist->result_text = ist->prompt_input;
                                    wipe_string(ist->prompt_input);
                                } else {
                                    ist->result_text = std::move(ist->prompt_input);
                                    ist->prompt_input.clear();
                                }
                                ist->prompt_cursor = 0;
                                ist->accepted = true;
                                ist->done = true;
                                should_notify = true;
                            } else {
                                handle_edit_event(event, ist->prompt_input, ist->prompt_cursor);
                            }
                        } else if (ist->mode == InteractiveState::Mode::Pick) {
                            const std::size_t n = ist->pick_items ? ist->pick_items->size() : 0;
                            if (event == Event::Escape) {
                                ist->cancel_locked();
                                should_notify = true;
                            } else if (event == Event::Return) {
                                ist->result_index = ist->pick_selected;
                                ist->accepted = true;
                                ist->done = true;
                                should_notify = true;
                            } else if (n > 0 && (event == Event::ArrowUp || event == Event::Character('k'))) {
                                ist->pick_selected = (ist->pick_selected + n - 1) % n;
                            } else if (n > 0 && (event == Event::ArrowDown || event == Event::Character('j'))) {
                                ist->pick_selected = (ist->pick_selected + 1) % n;
                            }
                        }
                    }
                }
            }
            if (should_notify) {
                ist->cv.notify_all();
            }
            if (handled_interactive) {
                return true;
            }
        }

        if (hooks.plugins) {
            for (auto& plugin : *hooks.plugins) {
                if (plugin && plugin->on_event(event)) {
                    return true;
                }
            }
        }
        if (hooks.key_bindings && !hooks.key_bindings->empty()) {
            const std::string_view key_spec = event_to_key_spec(event);
            if (!key_spec.empty() && key_spec != "esc" && dispatch_key_binding(key_spec)) {
                return true;
            }
        }
        if (event == Event::PageUp) {
            std::lock_guard lock(state_mu);
            scroll_offset = std::min(scroll_offset + kScrollStep, console_lines.size());
            return true;
        }
        if (event == Event::PageDown) {
            std::lock_guard lock(state_mu);
            scroll_offset = (scroll_offset > kScrollStep) ? (scroll_offset - kScrollStep) : 0;
            return true;
        }
        auto reset_history = [&] {
            if (hooks.history) hooks.history->reset_cursor();
        };

        if (event == Event::Escape) {
            if (completion.is_active()) {
                completion.reset();
                return true;
            }
            if (hooks.history && hooks.history->is_navigating()) {
                hooks.history->reset_cursor();
                return true;
            }
            if (!input.empty()) {
                input.clear();
                cursor = 0;
                ++input_version;
                return true;
            }
            return dispatch_key_binding("esc");
        }
        if (event == Event::ArrowUp || event == Event::ArrowDown) {
            const bool is_up = (event == Event::ArrowUp);
            const bool history_active = hooks.history && hooks.history->is_navigating();

            auto has_insertable_suggestions = [&]() -> bool {
                if (input.empty()) return false;
                const ParseResult& analysis = get_analysis();
                return !analysis.suggestions.empty() && analysis.suggestions[0].insertable;
            };

            if (completion.is_active() || (!history_active && has_insertable_suggestions())) {
                reset_history();
                if (is_up) {
                    completion.tab_prev(*hooks.tree, input, cursor);
                } else {
                    completion.tab_next(*hooks.tree, input, cursor);
                }
                ++input_version;
                return true;
            }

            if (hooks.history) {
                auto entry = is_up ? hooks.history->prev(input) : hooks.history->next();
                if (entry) {
                    input = std::move(*entry);
                    cursor = input.size();
                    ++input_version;
                }
            }
            return true;
        }
        if (event == Event::Tab || event == Event::TabReverse) {
            reset_history();
            if (event == Event::Tab) {
                completion.tab_next(*hooks.tree, input, cursor);
            } else {
                completion.tab_prev(*hooks.tree, input, cursor);
            }
            ++input_version;
            return true;
        }
        if (event == Event::Return) {
            completion.reset();
            reset_history();
            std::string cmd = std::move(input);
            input.clear();
            cursor = 0;
            ++input_version;
            {
                std::lock_guard lock(state_mu);
                scroll_offset = 0;
            }
            if (!cmd.empty()) {
                bool accepted = false;
                {
                    std::lock_guard lock(queue_mu);
                    if (cmd_queue.size() < kMaxCommandQueue) {
                        cmd_queue.push_back(cmd);
                        accepted = true;
                    }
                }
                if (accepted) {
                    push_console(cmd, LineKind::Command);
                    queue_cv.notify_one();
                } else {
                    push_console("Command queue full; please wait.", LineKind::Error);
                }
            }
            return true;
        }
        if (handle_edit_event(event, input, cursor)) {
            completion.reset();
            reset_history();
            ++input_version;
            return true;
        }
        return false;
    });

    // Loop constructor initializes FTXUI's task_sender_ so screen.Exit() is never dropped.
    Loop loop(&screen, handler);
    struct StopCallbackGuard {
        const std::function<void(std::function<void()>)>& set_stop_callback;
        ~StopCallbackGuard() {
            if (set_stop_callback) {
                set_stop_callback(nullptr);
            }
        }
    } stop_guard{hooks.set_stop_callback};

    if (hooks.set_stop_callback) {
        hooks.set_stop_callback(trigger_exit);
        if (hooks.should_stop && hooks.should_stop()) {
            trigger_exit();
        }
    }

    loop.Run();
    return 0;
}

} // namespace crux
