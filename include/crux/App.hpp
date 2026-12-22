#pragma once

#include <string>
#include <vector>

#include "crux/Command_Tree.hpp"
#include "crux/Logger.hpp"

namespace crux {

class App {
public:
    explicit App(std::string name);

    App& set_log_file(const std::string& path);

    App& bind(std::vector<std::string> path,
              std::vector<std::string> exec_argv,
              std::string description = {});

    App& bind_native(CommandBuilder builder);

    App& load_manifest(const std::string& file_path);

    Logger& logger() { return logger_; }
    Command_Tree& commands() { return tree_; }

    int run();

private:
    void register_builtins();

    std::string name_;
    Logger logger_;
    Command_Tree tree_;
    bool running_ = false;
};

} // namespace crux
