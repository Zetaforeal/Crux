#include "crux/Registry.hpp"

#include <cctype>
#include <filesystem>
#include <fstream>

namespace crux {

namespace {

constexpr std::size_t kMaxConfigLineBytes = 4096;
constexpr std::size_t kMaxConfigPathDepth = 32;

std::string trim(const std::string& s) {
    std::size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    std::size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::vector<std::string> split_shell_words(const std::string& input) {
    std::vector<std::string> out;
    const std::size_t n = input.size();
    std::size_t i = 0;

    while (i < n) {
        while (i < n && std::isspace(static_cast<unsigned char>(input[i]))) {
            ++i;
        }
        if (i >= n) break;

        std::string word;
        if (input[i] == '"' || input[i] == '\'') {
            char quote = input[i++];
            while (i < n && input[i] != quote) {
                if (input[i] == '\\' && i + 1 < n && quote == '"') {
                    word.push_back(input[i + 1]);
                    i += 2;
                } else {
                    word.push_back(input[i++]);
                }
            }
            if (i < n && input[i] == quote) ++i;
        } else {
            while (i < n && !std::isspace(static_cast<unsigned char>(input[i]))) {
                word.push_back(input[i++]);
            }
        }
        out.push_back(std::move(word));
    }
    return out;
}

} // namespace

std::optional<ExternalCommand> parse_config_line(const std::string& raw_line) {
    if (raw_line.size() > kMaxConfigLineBytes) {
        return std::nullopt;
    }
    std::string line = trim(raw_line);
    if (line.empty() || line[0] == '#') {
        return std::nullopt;
    }

    std::size_t eq = line.find('=');
    if (eq == std::string::npos) {
        return std::nullopt;
    }

    std::string lhs = trim(line.substr(0, eq));
    std::string rhs = trim(line.substr(eq + 1));

    std::string desc;
    if (std::size_t pipe_pos = rhs.find('|'); pipe_pos != std::string::npos) {
        desc = trim(rhs.substr(pipe_pos + 1));
        rhs = trim(rhs.substr(0, pipe_pos));
    }

    ExternalCommand cmd;
    cmd.path = split_shell_words(lhs);
    cmd.exec_argv = split_shell_words(rhs);
    cmd.description = std::move(desc);

    if (cmd.path.empty() || cmd.path.size() > kMaxConfigPathDepth || cmd.exec_argv.empty()) {
        return std::nullopt;
    }
    return cmd;
}

std::vector<ExternalCommand> load_config(const std::string& file_path) {
    std::vector<ExternalCommand> cmds;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file_path, ec) || ec) {
        return cmds;
    }

    std::ifstream ifs(file_path);
    if (!ifs.is_open()) {
        return cmds;
    }

    std::string line;
    while (std::getline(ifs, line)) {
        if (auto cmd = parse_config_line(line)) {
            cmds.push_back(std::move(*cmd));
        }
    }
    return cmds;
}

void register_external(Command_Tree& tree,
                       const ExternalCommand& cmd,
                       const OutputSink& sink) {
    if (cmd.path.empty() || cmd.path.size() > kMaxConfigPathDepth || cmd.exec_argv.empty()) {
        return;
    }

    auto make_runner = [base_argv = cmd.exec_argv, sink, end_opts = cmd.end_of_options](bool has_extra_args) {
        return [base_argv, sink, end_opts, has_extra_args](const CommandContext& ctx) {
            std::vector<std::string> full_argv = base_argv;
            if (has_extra_args && ctx.has("args")) {
                auto extra = split_shell_words(ctx.get_string("args"));
                if (!extra.empty()) {
                    if (end_opts) {
                        full_argv.emplace_back("--");
                    }
                    full_argv.insert(full_argv.end(), extra.begin(), extra.end());
                }
            }

            ProcessResult res = run_process(full_argv, sink.on_stdout, sink.on_stderr);
            if ((!res.launched || res.timed_out || res.output_truncated) && sink.on_stderr) {
                sink.on_stderr(res.error);
            } else if (res.exit_code != 0 && sink.on_stderr) {
                sink.on_stderr("Exited with code " + std::to_string(res.exit_code));
            }
        };
    };

    CommandBuilder leaf = literal(cmd.path.back())
        .desc(cmd.description)
        .executes(make_runner(false));

    if (cmd.allow_args) {
        leaf.then(arg_greedy("args")
            .desc(cmd.description)
            .executes(make_runner(true)));
    }

    for (std::size_t i = cmd.path.size() - 1; i > 0; --i) {
        leaf = literal(cmd.path[i - 1]).then(std::move(leaf));
    }

    tree.add(std::move(leaf));
}

} // namespace crux
