#include "crux/App.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cerrno>
#include <exception>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <poll.h>
#include <unistd.h>
#include <utility>

#include "crux/Registry.hpp"
#include "crux/Tui.hpp"
#include "Text_Sanitize.hpp"

namespace crux {

namespace {

constexpr std::size_t kMaxStatusItems = 32;
constexpr std::size_t kMaxStatusKeyBytes = 64;
constexpr std::size_t kMaxStatusValBytes = 128;
constexpr std::size_t kMaxProgressTextBytes = 128;

std::string join_segments(const std::vector<PatternSegment>& segments) {
    std::string out;
    for (const auto& seg : segments) {
        if (seg.is_argument()) break;
        if (!out.empty()) out.push_back(' ');
        out += seg.literal;
    }
    return out;
}

std::string format_log_entry(const LogEntry& e) {
    return "[" + e.timestamp + "] [" + log_level_name(e.level) + "] [" + e.source + "] " + e.message;
}

} // namespace

App::App(std::string name)
    : name_(std::move(name)),
      console_sink_([](const std::string& line, bool is_error) {
          std::string safe = detail::sanitize_text(line, /*newline_to_space=*/false, /*keep_tab=*/true);
          if (is_error) {
              std::cout << "\x1b[31m" << safe << "\x1b[0m\n";
          } else {
              std::cout << safe << "\n";
          }
      }),
      console_clear_sink_([]() {
          std::cout << "\x1b[2J\x1b[H" << std::flush;
      }) {
    register_builtins();
    plugins_.push_back(make_banner_plugin());
    plugins_.push_back(make_log_drawer_plugin());
}

App& App::set_log_file(const std::string& path) {
    if (!logger_.set_log_file(path)) {
        logger_.warn(name_, "Failed to open log file: " + path);
    }
    return *this;
}

App& App::set_history_file(const std::string& path) {
    if (is_running()) {
        return *this;
    }
    history_file_.clear();
    if (path.empty()) {
        return *this;
    }
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (exists && !history_.load(path)) {
        logger_.warn(name_, "Failed to load history file (auto-save disabled to avoid overwriting): " + path);
        return *this;
    }
    history_file_ = path;
    return *this;
}

App& App::set_console_sink(ConsoleSink sink) {
    if (sink) {
        std::lock_guard lock(sink_mu_);
        console_sink_ = std::move(sink);
    }
    return *this;
}

App& App::set_console_clear_sink(ConsoleClearSink sink) {
    if (sink) {
        std::lock_guard lock(sink_mu_);
        console_clear_sink_ = std::move(sink);
    }
    return *this;
}

void App::emit_console_lines(const std::string& text, bool is_error) const {
    std::lock_guard lock(sink_mu_);
    if (!console_sink_) {
        return;
    }
    const std::size_t first_nl = text.find('\n');
    if (first_nl == std::string::npos) {
        console_sink_(text, is_error);
        return;
    }

    std::string segment;
    std::size_t pos = 0;
    std::size_t nl = first_nl;
    while (true) {
        const std::size_t end = (nl == std::string::npos) ? text.size() : nl;
        std::size_t len = end - pos;
        if (len > 0 && text[pos + len - 1] == '\r') {
            --len;
        }
        segment.assign(text.data() + pos, len);
        console_sink_(segment, is_error);
        if (nl == std::string::npos) {
            break;
        }
        pos = nl + 1;
        // Omit spurious empty line after a single trailing '\n' (e.g. "a\nb\n").
        if (pos == text.size()) {
            break;
        }
        nl = text.find('\n', pos);
    }
}

void App::print(const std::string& line) const {
    emit_console_lines(line, false);
}

void App::print_error(const std::string& line) const {
    emit_console_lines(line, true);
}

void App::clear_console() const {
    std::lock_guard lock(sink_mu_);
    if (console_clear_sink_) {
        console_clear_sink_();
    }
}

void App::notify_status_changed() {
    status_revision_.fetch_add(1, std::memory_order_seq_cst);
    std::lock_guard lock(status_notify_mu_);
    if (status_notify_) {
        status_notify_();
    }
}

void App::set_status(std::string_view key, std::string_view value) {
    std::string safe_key = detail::sanitize_text(key, true, false, kMaxStatusKeyBytes);
    if (safe_key.empty()) {
        return;
    }
    std::string safe_val = detail::sanitize_text(value, true, false, kMaxStatusValBytes);

    bool changed = false;
    {
        std::lock_guard lock(status_mu_);
        bool found = false;
        for (auto& [k, v] : status_items_) {
            if (k == safe_key) {
                found = true;
                if (v != safe_val) {
                    v = std::move(safe_val);
                    changed = true;
                }
                break;
            }
        }
        if (!found && status_items_.size() < kMaxStatusItems) {
            status_items_.emplace_back(std::move(safe_key), std::move(safe_val));
            changed = true;
        }
    }
    if (changed) {
        notify_status_changed();
    }
}

void App::clear_status(std::string_view key) {
    const bool clear_all = key.empty();
    std::string safe_key = clear_all ? std::string{} : detail::sanitize_text(key, true, false, kMaxStatusKeyBytes);

    bool changed = false;
    {
        std::lock_guard lock(status_mu_);
        if (clear_all) {
            if (!status_items_.empty()) {
                status_items_.clear();
                changed = true;
            }
        } else {
            for (auto it = status_items_.begin(); it != status_items_.end(); ++it) {
                if (it->first == safe_key) {
                    status_items_.erase(it);
                    changed = true;
                    break;
                }
            }
        }
    }
    if (changed) {
        notify_status_changed();
    }
}

void App::set_progress(std::string_view label, double ratio, std::string_view detail_text) {
    const float clamped = std::isnan(ratio) ? 0.0f : static_cast<float>(std::clamp(ratio, 0.0, 1.0));
    std::string safe_label = detail::sanitize_text(label, true, false, kMaxProgressTextBytes);
    std::string safe_detail = detail::sanitize_text(detail_text, true, false, kMaxProgressTextBytes);

    bool changed = false;
    {
        std::lock_guard lock(status_mu_);
        if (!progress_.active || progress_.ratio != clamped ||
            progress_.label != safe_label || progress_.detail != safe_detail) {
            progress_.active = true;
            progress_.label = std::move(safe_label);
            progress_.ratio = clamped;
            progress_.detail = std::move(safe_detail);
            changed = true;
        }
    }
    if (changed) {
        notify_status_changed();
    }
}

void App::clear_progress() {
    bool changed = false;
    {
        std::lock_guard lock(status_mu_);
        if (progress_.active) {
            progress_ = ProgressState{};
            changed = true;
        }
    }
    if (changed) {
        notify_status_changed();
    }
}

StatusSnapshot App::status_snapshot() const {
    std::lock_guard lock(status_mu_);
    return StatusSnapshot{
        .revision = status_revision_.load(std::memory_order_seq_cst),
        .items = status_items_,
        .progress = progress_,
    };
}

App& App::command(std::string_view pattern,
                  std::string description,
                  CommandHandler handler) {
    std::string err;
    if (!register_command(pattern, std::move(description), std::move(handler), &err)) {
        logger_.warn(name_, "Failed to register command pattern '" + std::string(pattern) + "': " + err);
    }
    return *this;
}

bool App::register_command(std::string_view pattern,
                           std::string description,
                           CommandHandler handler,
                           std::string* error_out) {
    if (is_running()) {
        if (error_out) *error_out = "cannot register commands while app is running";
        return false;
    }
    return register_pattern(tree_, pattern, std::move(description), std::move(handler), error_out);
}

App& App::bind(std::vector<std::string> path,
               std::vector<std::string> exec_argv,
               std::string description,
               bool allow_args,
               bool end_of_options) {
    if (is_running()) {
        return *this;
    }
    ExternalCommand cmd;
    cmd.segments.reserve(path.size());
    for (auto& word : path) {
        cmd.segments.push_back(PatternSegment{std::move(word), std::nullopt});
    }
    cmd.exec_argv = std::move(exec_argv);
    cmd.description = std::move(description);
    cmd.allow_args = allow_args;
    cmd.end_of_options = end_of_options;

    const std::string source = join_segments(cmd.segments);
    OutputSink sink{
        .on_stdout = [this](const std::string& line) {
            print(line);
        },
        .on_stderr = [this, source](const std::string& line) {
            print_error(line);
            logger_.error(source, line);
        },
    };
    register_external(tree_, cmd, sink);
    return *this;
}

App& App::bind_native(CommandBuilder builder) {
    if (!is_running()) {
        tree_.add(std::move(builder));
    }
    return *this;
}

App& App::set_banner(std::string banner_text) {
    if (is_running()) {
        return *this;
    }
    for (auto& plugin : plugins_) {
        if (plugin && plugin->name() == "banner") {
            plugin = make_banner_plugin(std::move(banner_text));
            return *this;
        }
    }
    plugins_.insert(plugins_.begin(), make_banner_plugin(std::move(banner_text)));
    return *this;
}

App& App::add_plugin(std::unique_ptr<UiPlugin> plugin) {
    if (!is_running() && plugin) {
        plugins_.push_back(std::move(plugin));
    }
    return *this;
}

App& App::clear_plugins() {
    if (!is_running()) {
        plugins_.clear();
    }
    return *this;
}

void App::register_builtins() {
    tree_.add(literal("clear")
        .protect()
        .desc("Clear console output")
        .executes([this](const CommandContext&) {
            clear_console();
        }));

    tree_.add(literal("help")
        .protect()
        .desc("List available commands")
        .executes([this](const CommandContext&) {
            auto cmds = tree_.list_commands();
            std::size_t max_len = 0;
            for (const auto& cmd : cmds) {
                max_len = std::max(max_len, cmd.usage.size());
            }
            for (const auto& cmd : cmds) {
                if (cmd.description.empty()) {
                    print("  " + cmd.usage);
                } else {
                    std::string pad(max_len - cmd.usage.size() + 2, ' ');
                    print("  " + cmd.usage + pad + "- " + cmd.description);
                }
            }
        }));

    tree_.add(literal("log")
        .protect()
        .then(literal("show")
            .protect()
            .desc("Show recent log entries")
            .executes([this](const CommandContext&) {
                auto entries = logger_.snapshot();
                if (entries.empty()) {
                    print("(no log entries)");
                    return;
                }
                for (const auto& e : entries) {
                    print(format_log_entry(e));
                }
            }))
        .then(literal("clear")
            .protect()
            .desc("Clear in-memory log buffer")
            .executes([this](const CommandContext&) {
                logger_.clear();
                print("Log buffer cleared.");
            }))
        .then(literal("level")
            .protect()
            .then(arg_enum("lvl", {"debug", "info", "warn", "error"})
                .protect()
                .desc("Set minimum log level")
                .executes([this](const CommandContext& ctx) {
                    const std::string& lvl = ctx.get_string("lvl");
                    if (lvl == "debug")      logger_.set_min_level(LogLevel::Debug);
                    else if (lvl == "info")  logger_.set_min_level(LogLevel::Info);
                    else if (lvl == "warn")  logger_.set_min_level(LogLevel::Warn);
                    else if (lvl == "error") logger_.set_min_level(LogLevel::Error);
                    logger_.info(name_, "Log level set to " + lvl);
                    print("Log level set to " + lvl);
                }))));

    tree_.add(literal("history")
        .protect()
        .desc("Show recent command history")
        .executes([this](const CommandContext&) {
            auto entries = history_.snapshot();
            if (entries.empty()) {
                print("(no command history)");
                return;
            }
            for (std::size_t i = 0; i < entries.size(); ++i) {
                print("  " + std::to_string(i + 1) + "  " + entries[i]);
            }
        })
        .then(literal("clear")
            .protect()
            .desc("Clear command history")
            .executes([this](const CommandContext&) {
                history_.clear();
                print("Command history cleared.");
            })));

    tree_.add(literal("quit")
        .protect()
        .desc("Exit application")
        .executes([this](const CommandContext&) {
            stop();
        }));
}

void App::stop() {
    stop_requested_.store(true, std::memory_order_release);
    std::lock_guard lock(stop_mu_);
    if (stop_callback_) {
        stop_callback_();
    }
}

int App::run() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return -1;
    }
    stop_requested_.store(false, std::memory_order_release);

    struct RunGuard {
        std::atomic<bool>& flag;
        std::atomic<bool>& stop_flag;
        ~RunGuard() {
            stop_flag.store(false, std::memory_order_release);
            flag.store(false, std::memory_order_release);
        }
    } run_guard{running_, stop_requested_};

    logger_.info(name_, "Application started");

    constexpr std::size_t kMaxNonTtyLineBytes = 16 * 1024;

    auto execute_line = [this](const std::string& line) -> bool {
        constexpr std::size_t kMaxCaretIndent = 256;
        history_.push(line);

        // Redact leading-space (ignorespace) commands from logs just like history.
        const bool is_sensitive =
            (!line.empty() && std::isspace(static_cast<unsigned char>(line[0]))) ||
            [&] {
                const std::string clean = detail::sanitize_text(line, false, true);
                return !clean.empty() && std::isspace(static_cast<unsigned char>(clean[0]));
            }();
        logger_.info(name_, is_sensitive ? "exec: <redacted>" : ("exec: " + line));

        try {
            auto res = tree_.execute_command(line);
            if (!res.ok) {
                print_error("Error: " + res.error_message);
                print_error("  " + line);
                const std::size_t indent = std::min(res.error_pos, kMaxCaretIndent);
                print_error("  " + std::string(indent, ' ') + "^");
            }
        } catch (const std::exception& ex) {
            print_error(std::string("Command failed: ") + ex.what());
            logger_.error(name_, std::string("Unhandled exception: ") + ex.what());
        } catch (...) {
            print_error("Command failed: unknown error");
            logger_.error(name_, "Unhandled non-standard exception");
        }
        return !stop_requested_.load(std::memory_order_acquire);
    };

    auto set_stop_cb = [this](std::function<void()> cb) {
        std::lock_guard lock(stop_mu_);
        stop_callback_ = std::move(cb);
    };

    auto set_status_notify_cb = [this](std::function<void()> cb) {
        std::lock_guard lock(status_notify_mu_);
        status_notify_ = std::move(cb);
    };

    int rc = 0;
    if (::isatty(STDIN_FILENO) && ::isatty(STDOUT_FILENO)) {
        ConsoleSink saved_sink;
        ConsoleClearSink saved_clear;
        {
            std::lock_guard lock(sink_mu_);
            saved_sink = console_sink_;
            saved_clear = console_clear_sink_;
        }
        auto restore_sinks = [this, saved_sink, saved_clear]() {
            set_console_sink(saved_sink);
            set_console_clear_sink(saved_clear);
        };
        struct SinkGuard {
            decltype(set_stop_cb)& clear_stop;
            decltype(set_status_notify_cb)& clear_status_notify;
            decltype(restore_sinks)& fn;
            ~SinkGuard() {
                clear_stop(nullptr);
                clear_status_notify(nullptr);
                fn();
            }
        } guard{set_stop_cb, set_status_notify_cb, restore_sinks};

        TuiHooks hooks{
            .app_name = name_,
            .tree = &tree_,
            .history = &history_,
            .logger = &logger_,
            .plugins = &plugins_,
            .on_execute = execute_line,
            .set_console_sink = [this](ConsoleSink sink) { set_console_sink(std::move(sink)); },
            .set_console_clear_sink = [this](ConsoleClearSink sink) { set_console_clear_sink(std::move(sink)); },
            .restore_console_sinks = restore_sinks,
            .set_stop_callback = set_stop_cb,
            .should_stop = [this]() { return stop_requested_.load(std::memory_order_acquire); },
            .status_revision = [this]() { return status_revision_.load(std::memory_order_seq_cst); },
            .status_snapshot = [this]() { return status_snapshot(); },
            .set_status_notify = set_status_notify_cb,
        };
        rc = run_tui(hooks);
    } else {
        print(name_ + " ready. Type 'help' for available commands.");

        int stop_pipe[2]{-1, -1};
        if (::pipe(stop_pipe) == 0) {
            (void)::fcntl(stop_pipe[0], F_SETFD, FD_CLOEXEC);
            (void)::fcntl(stop_pipe[1], F_SETFD, FD_CLOEXEC);
            (void)::fcntl(stop_pipe[0], F_SETFL, O_NONBLOCK);
            (void)::fcntl(stop_pipe[1], F_SETFL, O_NONBLOCK);
            const int write_fd = stop_pipe[1];
            set_stop_cb([write_fd]() {
                const char byte = 1;
                const ssize_t ignored = ::write(write_fd, &byte, 1);
                (void)ignored;
            });
        }

        struct PipeGuard {
            decltype(set_stop_cb)& clear_stop;
            int (&fds)[2];
            ~PipeGuard() {
                clear_stop(nullptr);
                if (fds[0] >= 0) ::close(fds[0]);
                if (fds[1] >= 0) ::close(fds[1]);
            }
        } pipe_guard{set_stop_cb, stop_pipe};

        std::string line;
        std::string read_buf;
        std::size_t buf_pos = 0;
        bool eof_reached = false;

        auto next_char = [&](int& out_ch) -> bool {
            while (true) {
                if (buf_pos < read_buf.size()) {
                    out_ch = static_cast<unsigned char>(read_buf[buf_pos++]);
                    return true;
                }
                if (eof_reached || stop_requested_.load(std::memory_order_acquire)) {
                    return false;
                }
                if (stop_pipe[0] >= 0) {
                    struct pollfd pfds[2]{};
                    pfds[0].fd = STDIN_FILENO;
                    pfds[0].events = POLLIN;
                    pfds[1].fd = stop_pipe[0];
                    pfds[1].events = POLLIN;
                    int ready = ::poll(pfds, 2, -1);
                    if (ready < 0) {
                        if (errno == EINTR) continue;
                        return false;
                    }
                    if (stop_requested_.load(std::memory_order_acquire) ||
                        (pfds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
                        return false;
                    }
                    if (!(pfds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
                        continue;
                    }
                }
                char tmp[1024];
                ssize_t n = ::read(STDIN_FILENO, tmp, sizeof(tmp));
                if (n < 0) {
                    if (errno == EINTR) continue;
                    return false;
                }
                if (n == 0) {
                    eof_reached = true;
                    return false;
                }
                read_buf.assign(tmp, static_cast<std::size_t>(n));
                buf_pos = 0;
            }
        };

        while (!stop_requested_.load(std::memory_order_acquire)) {
            std::cout << name_ << "> " << std::flush;
            line.clear();
            int ch = 0;
            bool got_any = false;
            bool overlong = false;
            while (next_char(ch)) {
                got_any = true;
                if (ch == '\n') {
                    break;
                }
                if (line.size() < kMaxNonTtyLineBytes) {
                    line.push_back(static_cast<char>(ch));
                } else {
                    overlong = true;
                }
            }
            if (!got_any || stop_requested_.load(std::memory_order_acquire)) {
                break;
            }
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (overlong) {
                print_error("Error: Input line exceeds maximum length");
                continue;
            }
            if (line.empty()) {
                continue;
            }
            execute_line(line);
        }
    }

    if (!history_file_.empty() && !history_.save(history_file_)) {
        logger_.warn(name_, "Failed to save history file: " + history_file_);
    }

    logger_.info(name_, "Application exiting");
    logger_.flush();
    return rc;
}

} // namespace crux
