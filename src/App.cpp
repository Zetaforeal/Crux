#include "crux/App.hpp"

#include <algorithm>
#include <exception>
#include <iostream>
#include <string_view>
#include <utility>

#include "crux/Registry.hpp"

namespace crux {

namespace {

std::string join_path(const std::vector<std::string>& path) {
    std::string out;
    for (std::size_t i = 0; i < path.size(); ++i) {
        if (i > 0) out.push_back(' ');
        out += path[i];
    }
    return out;
}

std::string sanitize_terminal_text(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    const std::size_t n = text.size();

    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char ch = static_cast<unsigned char>(text[i]);
        if (ch == 0x1b) {
            if (i + 1 < n && text[i + 1] == '[') {
                // Skip CSI sequence: ESC [ ... final_byte(0x40..0x7e)
                i += 2;
                while (i < n && (static_cast<unsigned char>(text[i]) < 0x40 ||
                                 static_cast<unsigned char>(text[i]) > 0x7e)) {
                    ++i;
                }
                continue;
            }
            if (i + 1 < n && text[i + 1] == ']') {
                // Skip OSC sequence: ESC ] ... (BEL or ST)
                i += 2;
                while (i < n) {
                    if (text[i] == '\a') break;
                    if (text[i] == 0x1b && i + 1 < n && text[i + 1] == '\\') {
                        ++i;
                        break;
                    }
                    ++i;
                }
                continue;
            }
            continue;
        }
        if (ch < 0x20 && ch != '\t') {
            continue;
        }
        if (ch == 0x7f) {
            continue;
        }
        out.push_back(static_cast<char>(ch));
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
          std::string safe = sanitize_terminal_text(line);
          if (is_error) {
              std::cout << "\x1b[31m" << safe << "\x1b[0m\n";
          } else {
              std::cout << safe << "\n";
          }
      }) {
    register_builtins();
}

App& App::set_log_file(const std::string& path) {
    if (!logger_.set_log_file(path)) {
        logger_.warn(name_, "Failed to open log file: " + path);
    }
    return *this;
}

App& App::set_console_sink(ConsoleSink sink) {
    if (sink) {
        console_sink_ = std::move(sink);
    }
    return *this;
}

void App::print(const std::string& line) const {
    if (console_sink_) {
        console_sink_(line, false);
    }
}

void App::print_error(const std::string& line) const {
    if (console_sink_) {
        console_sink_(line, true);
    }
}

App& App::bind(std::vector<std::string> path,
               std::vector<std::string> exec_argv,
               std::string description,
               bool allow_args,
               bool end_of_options) {
    const std::string source = join_path(path);
    ExternalCommand cmd{
        std::move(path),
        std::move(exec_argv),
        std::move(description),
        allow_args,
        end_of_options,
    };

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
    tree_.add(std::move(builder));
    return *this;
}

App& App::load_manifest(const std::string& file_path) {
    for (auto& cmd : load_config(file_path)) {
        bind(std::move(cmd.path),
             std::move(cmd.exec_argv),
             std::move(cmd.description),
             cmd.allow_args,
             cmd.end_of_options);
    }
    return *this;
}

void App::register_builtins() {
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

    tree_.add(literal("quit")
        .protect()
        .desc("Exit application")
        .executes([this](const CommandContext&) {
            running_ = false;
        }));
}

int App::run() {
    running_ = true;
    logger_.info(name_, "Application started");
    print(name_ + " ready. Type 'help' for available commands.");

    std::string line;
    while (running_) {
        std::cout << name_ << "> " << std::flush;
        if (!std::getline(std::cin, line)) {
            break;
        }
        if (line.empty()) {
            continue;
        }

        logger_.info(name_, "exec: " + line);
        try {
            auto res = tree_.execute_command(line);
            if (!res.ok) {
                print_error("Error: " + res.error_message);
                print_error("  " + line);
                print_error("  " + std::string(res.error_pos, ' ') + "^");
            }
        } catch (const std::exception& ex) {
            print_error(std::string("Command failed: ") + ex.what());
            logger_.error(name_, std::string("Unhandled exception: ") + ex.what());
        }
    }

    logger_.info(name_, "Application exiting");
    logger_.flush();
    return 0;
}

} // namespace crux
