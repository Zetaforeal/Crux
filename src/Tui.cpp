#include "crux/Tui.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>

#include "Text_Sanitize.hpp"

namespace crux {

namespace {

constexpr std::size_t kMaxConsoleLines = 2000;
constexpr std::size_t kMaxVisibleSuggestions = 6;

enum class LineKind {
    Command,
    Output,
    Error,
};

struct ConsoleLine {
    std::string text;
    LineKind kind = LineKind::Output;
};

bool is_utf8_cont(char c) noexcept {
    return (static_cast<unsigned char>(c) & 0xC0u) == 0x80u;
}

std::size_t utf8_prev(const std::string& s, std::size_t pos) noexcept {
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

// Render the input line with syntax-highlight spans and an inverted block cursor.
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

    // Build per-byte highlight lookup (input length is small).
    std::vector<HighlightKind> char_kind(input.size(), HighlightKind::Literal);
    std::vector<bool> has_span(input.size(), false);
    for (const auto& sp : spans) {
        const std::size_t end = std::min(sp.end, input.size());
        for (std::size_t i = sp.start; i < end; ++i) {
            char_kind[i] = sp.kind;
            has_span[i] = true;
        }
    }

    Elements elems;
    std::size_t i = 0;
    while (i < input.size()) {
        const std::size_t next = utf8_next(input, i);
        const bool at_cursor = (i == cursor);
        if (at_cursor) {
            Element ch = text(input.substr(i, next - i)) | inverted;
            if (has_span[i]) ch = ch | style_for_highlight(char_kind[i]);
            elems.push_back(std::move(ch));
            i = next;
            continue;
        }

        // Merge consecutive non-cursor bytes with the same highlight style.
        const bool styled = has_span[i];
        const HighlightKind kind = char_kind[i];
        std::size_t run_end = next;
        while (run_end < input.size() && run_end != cursor &&
               has_span[run_end] == styled &&
               (!styled || char_kind[run_end] == kind)) {
            run_end = utf8_next(input, run_end);
        }

        Element chunk = text(input.substr(i, run_end - i));
        if (styled) {
            chunk = chunk | style_for_highlight(kind);
        }
        elems.push_back(std::move(chunk));
        i = run_end;
    }

    if (cursor >= input.size()) {
        elems.push_back(text(" ") | inverted);
    }

    return hbox(std::move(elems));
}

} // namespace

int run_tui(const TuiHooks& hooks) {
    using namespace ftxui;

    if (!hooks.tree || !hooks.logger || !hooks.on_execute) {
        return 1;
    }

    auto screen = ScreenInteractive::Fullscreen();

    // Shared UI state protected by mutex (updated by worker / logger threads).
    std::mutex state_mu;
    std::deque<ConsoleLine> console_lines;
    std::size_t scroll_offset = 0; // 0 = pinned to bottom

    // UI-thread-only input state.
    std::string input;
    std::size_t cursor = 0;
    CompletionSession completion;
    bool show_logs = false;
    std::atomic<bool> cmd_running{false};

    auto push_console = [&](const std::string& line, LineKind kind) {
        std::string safe = detail::sanitize_text(line, false, true);
        {
            std::lock_guard lock(state_mu);
            console_lines.push_back(ConsoleLine{std::move(safe), kind});
            if (console_lines.size() > kMaxConsoleLines) {
                console_lines.pop_front();
            }
            if (scroll_offset > 0) {
                ++scroll_offset;
            }
        }
        screen.PostEvent(Event::Custom);
    };

    if (hooks.set_console_sink) {
        hooks.set_console_sink([&](const std::string& line, bool is_error) {
            push_console(line, is_error ? LineKind::Error : LineKind::Output);
        });
    }

    hooks.logger->set_listener([&](const LogEntry&) {
        screen.PostEvent(Event::Custom);
    });

    // Dedicated single command worker thread so external commands never freeze the TUI.
    std::mutex queue_mu;
    std::condition_variable queue_cv;
    std::deque<std::string> cmd_queue;
    bool worker_stop = false;

    std::thread worker([&] {
        while (true) {
            std::string cmd;
            {
                std::unique_lock lock(queue_mu);
                queue_cv.wait(lock, [&] { return worker_stop || !cmd_queue.empty(); });
                if (worker_stop && cmd_queue.empty()) {
                    break;
                }
                cmd = std::move(cmd_queue.front());
                cmd_queue.pop_front();
            }

            cmd_running.store(true);
            screen.PostEvent(Event::Custom);

            const bool keep_running = hooks.on_execute(cmd);

            cmd_running.store(false);
            if (!keep_running) {
                screen.Exit();
                break;
            }
            screen.PostEvent(Event::Custom);
        }
    });

    auto component = Renderer([&] {
        const ParseResult analysis = hooks.tree->analyze(input, cursor);

        // 1. Main scrollable console output pane
        Elements out_elems;
        {
            std::lock_guard lock(state_mu);
            const std::size_t total = console_lines.size();
            const std::size_t clamped_offset = std::min(scroll_offset, total);
            const std::size_t end_idx = total - clamped_offset;
            const std::size_t start_idx = (end_idx > 200) ? (end_idx - 200) : 0;
            for (std::size_t idx = start_idx; idx < end_idx; ++idx) {
                const auto& item = console_lines[idx];
                if (item.kind == LineKind::Command) {
                    out_elems.push_back(hbox({
                        text(" ❯ ") | color(Color::CyanLight) | bold,
                        text(item.text) | color(Color::White) | bold,
                    }));
                } else if (item.kind == LineKind::Error) {
                    out_elems.push_back(text("   " + item.text) | color(Color::RedLight));
                } else {
                    out_elems.push_back(text("   " + item.text) | color(Color::GrayLight));
                }
            }
        }
        Element console_pane = vbox({
            filler(),
            vbox(std::move(out_elems)),
        }) | yframe | flex;

        // 2. Optional collapsible Logs drawer (F2)
        Elements body;
        body.push_back(std::move(console_pane));

        if (show_logs) {
            auto entries = hooks.logger->snapshot();
            Elements log_elems;
            const std::size_t start_idx = (entries.size() > 8) ? (entries.size() - 8) : 0;
            for (std::size_t i = start_idx; i < entries.size(); ++i) {
                const auto& e = entries[i];
                log_elems.push_back(hbox({
                    text(" [" + e.timestamp + "] ") | color(Color::GrayDark),
                    text("[" + std::string(log_level_name(e.level)) + "] ") | color(color_for_level(e.level)) | bold,
                    text("[" + e.source + "] ") | color(Color::White),
                    text(e.message) | color(Color::GrayLight),
                }));
            }
            if (log_elems.empty()) {
                log_elems.push_back(text(" (no log entries)") | color(Color::GrayDark));
            }
            Element log_box = window(
                text(" Logs ") | color(Color::CyanLight) | bold,
                vbox(std::move(log_elems)) | size(HEIGHT, LESS_THAN, 9)
            ) | color(Color::GrayDark);
            body.push_back(std::move(log_box));
        }

        // 4. Floating autocomplete popup (above input bar)
        const std::vector<Suggestion>& active_list =
            completion.is_active() ? completion.candidates() : analysis.suggestions;

        if (!input.empty() && !active_list.empty()) {
            const std::size_t count = std::min(active_list.size(), kMaxVisibleSuggestions);
            std::size_t window_start = 0;
            if (completion.is_active() && completion.active_index() >= count) {
                window_start = completion.active_index() - count + 1;
            }

            Elements sug_elems;
            std::size_t max_w = 0;
            for (std::size_t i = window_start; i < window_start + count; ++i) {
                max_w = std::max(max_w, active_list[i].text.size());
            }

            for (std::size_t i = window_start; i < window_start + count; ++i) {
                const auto& s = active_list[i];
                const bool selected = completion.is_active() && (i == completion.active_index());
                std::string pad(max_w - s.text.size() + 2, ' ');

                Element row = hbox({
                    text(selected ? " ▸ " : "   "),
                    text(s.text) | (s.insertable ? bold : dim),
                    text(pad),
                    text(s.description) | color(selected ? Color::Black : Color::GrayDark),
                });
                if (selected) {
                    row = row | bgcolor(Color::CyanLight) | color(Color::Black);
                } else {
                    row = row | color(s.insertable ? Color::White : Color::GrayDark);
                }
                sug_elems.push_back(std::move(row));
            }

            body.push_back(vbox(std::move(sug_elems)) | borderRounded | color(Color::GrayDark));
        }

        // 5. Inline syntax error hint (when non-empty and invalid)
        if (!input.empty() && !analysis.ok && !analysis.error_message.empty()) {
            body.push_back(hbox({
                text("  ✗ ") | color(Color::RedLight) | bold,
                text(analysis.error_message) | color(Color::RedLight),
            }));
        }

    // 5. Bottom rounded command input bar with live syntax highlighting
        Element prompt_elem = cmd_running.load()
                                  ? (text(" … ") | color(Color::YellowLight) | bold)
                                  : (text(" ❯ ") | color(Color::CyanLight) | bold);
        Element input_bar = hbox({
            std::move(prompt_elem),
            render_highlighted_input(input, cursor, analysis.spans) | flex,
        }) | borderRounded | color(Color::CyanLight);

        body.push_back(std::move(input_bar));
        return vbox(std::move(body));
    });

    auto handler = CatchEvent(component, [&](Event event) {
        if (event == Event::F2) {
            show_logs = !show_logs;
            return true;
        }
        if (event == Event::PageUp) {
            std::lock_guard lock(state_mu);
            scroll_offset = std::min(scroll_offset + 5, console_lines.size());
            return true;
        }
        if (event == Event::PageDown) {
            std::lock_guard lock(state_mu);
            scroll_offset = (scroll_offset > 5) ? (scroll_offset - 5) : 0;
            return true;
        }
        if (event == Event::Tab) {
            completion.tab_next(*hooks.tree, input, cursor);
            return true;
        }
        if (event == Event::TabReverse) {
            completion.tab_prev(*hooks.tree, input, cursor);
            return true;
        }
        if (event == Event::Return) {
            completion.reset();
            std::string cmd = input;
            input.clear();
            cursor = 0;
            {
                std::lock_guard lock(state_mu);
                scroll_offset = 0;
            }
            if (!cmd.empty()) {
                push_console(cmd, LineKind::Command);
                {
                    std::lock_guard lock(queue_mu);
                    cmd_queue.push_back(std::move(cmd));
                }
                queue_cv.notify_one();
            }
            return true;
        }
        if (event == Event::Backspace) {
            completion.reset();
            if (cursor > 0) {
                const std::size_t prev = utf8_prev(input, cursor);
                input.erase(prev, cursor - prev);
                cursor = prev;
            }
            return true;
        }
        if (event == Event::Delete) {
            completion.reset();
            if (cursor < input.size()) {
                const std::size_t next = utf8_next(input, cursor);
                input.erase(cursor, next - cursor);
            }
            return true;
        }
        if (event == Event::ArrowLeft) {
            completion.reset();
            cursor = utf8_prev(input, cursor);
            return true;
        }
        if (event == Event::ArrowRight) {
            completion.reset();
            cursor = utf8_next(input, cursor);
            return true;
        }
        if (event == Event::Home) {
            completion.reset();
            cursor = 0;
            return true;
        }
        if (event == Event::End) {
            completion.reset();
            cursor = input.size();
            return true;
        }
        if (event == Event::Special("\x15")) { // Ctrl+U: clear line
            completion.reset();
            input.clear();
            cursor = 0;
            return true;
        }
        if (event.is_character()) {
            completion.reset();
            const std::string& ch = event.character();
            input.insert(cursor, ch);
            cursor += ch.size();
            return true;
        }
        return false;
    });

    screen.Loop(handler);

    // Clean shutdown of logger listener & command worker thread.
    hooks.logger->set_listener(nullptr);
    {
        std::lock_guard lock(queue_mu);
        worker_stop = true;
    }
    queue_cv.notify_one();
    if (worker.joinable()) {
        worker.join();
    }

    return 0;
}

} // namespace crux
