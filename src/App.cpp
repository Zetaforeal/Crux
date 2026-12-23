#include "crux/App.hpp"

#include <algorithm>
#include <cctype>
#include <exception>
#include <filesystem>
#include <iostream>
#include <unistd.h>
#include <utility>

#include "crux/Registry.hpp"
#include "crux/Tui.hpp"
#include "Text_Sanitize.hpp"

namespace crux {

namespace {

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

void App::print(const std::string& line) const {
    std::lock_guard lock(sink_mu_);
    if (console_sink_) {
        console_sink_(line, false);
    }
}

void App::print_error(const std::string& line) const {
    std::lock_guard lock(sink_mu_);
    if (console_sink_) {
        console_sink_(line, true);
    }
}

void App::clear_console() const {
    std::lock_guard lock(sink_mu_);
    if (console_clear_sink_) {
        console_clear_sink_();
    }
}

App& App::command(std::string_view pattern,
                  std::string description,
                  CommandHandler handler) {
    if (!register_command(pattern, std::move(description), std::move(handler))) {
        logger_.warn(name_, "Failed to register command pattern: " + std::string(pattern));
    }
    return *this;
}

bool App::register_command(std::string_view pattern,
                           std::string description,
                           CommandHandler handler) {
    if (is_running()) {
        return false;
    }
    return register_pattern(tree_, pattern, std::move(description), std::move(handler));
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
            running_.store(false, std::memory_order_relaxed);
        }));
}

int App::run() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return -1;
    }

    struct RunGuard {
        std::atomic<bool>& flag;
        ~RunGuard() { flag.store(false, std::memory_order_release); }
    } run_guard{running_};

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
        return running_.load(std::memory_order_acquire);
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
            decltype(restore_sinks)& fn;
            ~SinkGuard() { fn(); }
        } guard{restore_sinks};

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
        };
        rc = run_tui(hooks);
    } else {
        print(name_ + " ready. Type 'help' for available commands.");

        std::string line;
        while (running_.load(std::memory_order_acquire)) {
            std::cout << name_ << "> " << std::flush;
            line.clear();
            int ch = 0;
            bool got_any = false;
            bool overlong = false;
            while ((ch = std::cin.get()) != std::char_traits<char>::eof()) {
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
            if (!got_any) {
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

    running_.store(false, std::memory_order_release);

    if (!history_file_.empty() && !history_.save(history_file_)) {
        logger_.warn(name_, "Failed to save history file: " + history_file_);
    }

    logger_.info(name_, "Application exiting");
    logger_.flush();
    return rc;
}

} // namespace crux
