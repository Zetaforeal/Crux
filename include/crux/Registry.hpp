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
};

struct OutputSink {
    LineCallback on_stdout;
    LineCallback on_stderr;
};

// Parse a command pattern such as: "build <mode: debug|release> <jobs: int(1..32)>"
std::optional<std::vector<PatternSegment>> parse_pattern(std::string_view pattern,
                                                         std::string* error_out = nullptr);

// Register a native handler using the concise pattern syntax.
bool register_pattern(Command_Tree& tree,
                      std::string_view pattern,
                      std::string description,
                      CommandHandler handler,
                      std::string* error_out = nullptr);

void register_external(Command_Tree& tree,
                       const ExternalCommand& cmd,
                       const OutputSink& sink);

} // namespace crux
