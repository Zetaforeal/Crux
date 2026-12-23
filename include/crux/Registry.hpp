#pragma once

#include <optional>
#include <string>
#include <vector>

#include "crux/Command_Tree.hpp"
#include "crux/Process_Runner.hpp"

namespace crux {

struct ExternalCommand {
    std::vector<std::string> path;
    std::vector<std::string> exec_argv;
    std::string description;
    bool allow_args = true;
    bool end_of_options = false;
};

struct OutputSink {
    LineCallback on_stdout;
    LineCallback on_stderr;
};

std::optional<ExternalCommand> parse_config_line(const std::string& line);
std::vector<ExternalCommand> load_config(const std::string& file_path);

void register_external(Command_Tree& tree,
                       const ExternalCommand& cmd,
                       const OutputSink& sink);

} // namespace crux
