#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "crux/Command_History.hpp"
#include "crux/Command_Tree.hpp"
#include "crux/Logger.hpp"
#include "crux/Status.hpp"
#include "crux/Ui_Plugin.hpp"

namespace crux {

using ConsoleSink = std::function<void(const std::string& line, bool is_error)>;
using ConsoleClearSink = std::function<void()>;

class App {
public:
    explicit App(std::string name);

    App(const App&) = delete;
    App& operator=(const App&) = delete;
    App(App&&) = delete;
    App& operator=(App&&) = delete;

    App& set_log_file(const std::string& path);
    App& set_history_file(const std::string& path);
    App& set_console_sink(ConsoleSink sink);
    App& set_console_clear_sink(ConsoleClearSink sink);

    App& command(std::string_view pattern,
                 std::string description,
                 CommandHandler handler);

    bool register_command(std::string_view pattern,
                          std::string description,
                          CommandHandler handler,
                          std::string* error_out = nullptr);

    App& bind(std::vector<std::string> path,
              std::vector<std::string> exec_argv,
              std::string description = {},
              bool allow_args = true,
              bool end_of_options = true);

    App& bind_native(CommandBuilder builder);

    App& set_banner(std::string banner_text);
    bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    App& add_plugin(std::unique_ptr<UiPlugin> plugin);
    App& clear_plugins();

    void print(const std::string& line) const;
    void print_error(const std::string& line) const;
    void clear_console() const;

    // Thread-safe live status bar & progress gauge (rendered in-place in TTY mode).
    void set_status(std::string_view key, std::string_view value);
    void clear_status(std::string_view key = {});
    void set_progress(std::string_view label, double ratio, std::string_view detail = {});
    void clear_progress();
    StatusSnapshot status_snapshot() const;

    Logger& logger() { return logger_; }
    Command_Tree& commands() { return tree_; }
    Command_History& history() { return history_; }

    int run();
    // Thread-safe and idempotent; NOT async-signal-safe (do not call from a POSIX signal handler).
    void stop();

private:
    void register_builtins();
    void emit_console_lines(const std::string& text, bool is_error) const;
    void notify_status_changed();

    std::string name_;
    Logger logger_;
    Command_Tree tree_;
    Command_History history_;
    std::string history_file_;
    mutable std::mutex sink_mu_;
    ConsoleSink console_sink_;
    ConsoleClearSink console_clear_sink_;
    std::vector<std::unique_ptr<UiPlugin>> plugins_;
    std::mutex stop_mu_;
    std::function<void()> stop_callback_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    mutable std::mutex status_mu_;
    std::vector<std::pair<std::string, std::string>> status_items_;
    ProgressState progress_;
    std::mutex status_notify_mu_;
    std::function<void()> status_notify_;
    std::atomic<std::uint64_t> status_revision_{0};
};

} // namespace crux
