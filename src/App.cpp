#include "crux/App.hpp"

#include <algorithm>
#include <iostream>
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

std::string format_log_entry(const LogEntry& e) {
    return "[" + e.timestamp + "] [" + log_level_name(e.level) + "] [" + e.source + "] " + e.message;
}

} // namespace

App::App(std::string name)
    : name_(std::move(name)),
      console_sink_([](const std::string& line, bool is_error) {
          if (is_error) {
              std::cout << "\x1b[31m" << line << "\x1b[0m\n";
          } else {
              std::cout << line << "\n";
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
               std::string description) {
    const std::string source = join_path(path);
    ExternalCommand cmd{std::move(path), std::move(exec_argv), std::move(description)};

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
        bind(std::move(cmd.path), std::move(cmd.exec_argv), std::move(cmd.description));
    }
    return *this;
}

void App::register_builtins() {
    tree_.add(literal("help")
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
        .then(literal("show")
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
            .desc("Clear in-memory log buffer")
            .executes([this](const CommandContext&) {
                logger_.clear();
                print("Log buffer cleared.");
            }))
        .then(literal("level")
            .then(arg_enum("lvl", {"debug", "info", "warn", "error"})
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
        auto res = tree_.execute_command(line);
        if (!res.ok) {
            print_error("Error: " + res.error_message);
            print_error("  " + line);
            print_error("  " + std::string(res.error_pos, ' ') + "^");
        }
    }

    logger_.info(name_, "Application exiting");
    logger_.flush();
    return 0;
}

} // namespace crux
