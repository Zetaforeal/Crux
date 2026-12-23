#pragma once

#include <functional>
#include <string>
#include <vector>

#include "crux/Command_Tree.hpp"
#include "crux/Logger.hpp"

namespace crux {

using ConsoleSink = std::function<void(const std::string& line, bool is_error)>;

struct ExternalCommand;

class App {
public:
    explicit App(std::string name);

    App(const App&) = delete;
    App& operator=(const App&) = delete;
    App(App&&) = delete;
    App& operator=(App&&) = delete;

    App& set_log_file(const std::string& path);
    App& set_console_sink(ConsoleSink sink);

    App& bind(std::vector<std::string> path,
              std::vector<std::string> exec_argv,
              std::string description = {},
              bool allow_args = true,
              bool end_of_options = false);

    App& bind_native(CommandBuilder builder);

    App& load_manifest(const std::string& file_path);

    void print(const std::string& line) const;
    void print_error(const std::string& line) const;

    Logger& logger() { return logger_; }
    Command_Tree& commands() { return tree_; }

    int run();

private:
    void register_builtins();
    void register_bound(const ExternalCommand& cmd);

    std::string name_;
    Logger logger_;
    Command_Tree tree_;
    ConsoleSink console_sink_;
    bool running_ = false;
};

} // namespace crux
