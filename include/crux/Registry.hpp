#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "crux/Command_Tree.hpp"
#include "crux/Process_Runner.hpp"

namespace crux {

struct PatternSegment {
    std::string literal;
    std::optional<ArgSpec> arg;

    bool is_argument() const noexcept { return arg.has_value(); }
};

struct ExternalCommand {
    std::vector<PatternSegment> segments;
    std::vector<std::string> exec_argv;
    std::string description;
    bool allow_args = true;
    bool end_of_options = false;

    bool has_schema() const noexcept;
};

struct OutputSink {
    LineCallback on_stdout;
    LineCallback on_stderr;
};

std::optional<ExternalCommand> parse_config_line(std::string_view line);
std::vector<ExternalCommand> load_config(const std::string& file_path);

void register_external(Command_Tree& tree,
                       const ExternalCommand& cmd,
                       const OutputSink& sink);

} // namespace crux
