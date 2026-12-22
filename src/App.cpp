#include "crux/App.hpp"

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

} // namespace

App::App(std::string name) : name_(std::move(name)) {
    register_builtins();
}

App& App::set_log_file(const std::string& path) {
    if (!logger_.set_log_file(path)) {
        logger_.warn(name_, "Failed to open log file: " + path);
    }
    return *this;
}

App& App::bind(std::vector<std::string> path,
               std::vector<std::string> exec_argv,
               std::string description) {
    const std::string source = join_path(path);
    ExternalCommand cmd{std::move(path), std::move(exec_argv), std::move(description)};

    OutputSink sink{
        .on_stdout = [this, source](const std::string& line) {
            logger_.info(source, line);
        },
        .on_stderr = [this, source](const std::string& line) {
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
            for (const auto& cmd : tree_.list_commands()) {
                logger_.info(name_, cmd.usage + (cmd.description.empty() ? "" : "  - " + cmd.description));
            }
        }));

    tree_.add(literal("clear")
        .desc("Clear log buffer")
        .executes([this](const CommandContext&) {
            logger_.clear();
        }));

    tree_.add(literal("log")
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
                }))));

    tree_.add(literal("quit")
        .desc("Exit application")
        .executes([this](const CommandContext&) {
            running_ = false;
        }));
}

int App::run() {
    logger_.set_listener([](const LogEntry& e) {
        std::ostream& os = (e.level == LogLevel::Error) ? std::cerr : std::cout;
        os << "[" << e.timestamp << "] "
           << "[" << log_level_name(e.level) << "] "
           << "[" << e.source << "] "
           << e.message << "\n";
    });

    running_ = true;
    logger_.info(name_, "Ready. Type 'help' for available commands.");

    std::string line;
    while (running_) {
        std::cout << name_ << "> " << std::flush;
        if (!std::getline(std::cin, line)) {
            break;
        }
        if (line.empty()) {
            continue;
        }

        auto res = tree_.execute_command(line);
        if (!res.ok) {
            logger_.error(name_, res.error_message + " (at col " + std::to_string(res.error_pos) + ")");
        }
    }

    return 0;
}

} // namespace crux
