#include "crux/Registry.hpp"

#include <cctype>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string_view>
#include <variant>

namespace crux {

namespace {

constexpr std::size_t kMaxConfigLineBytes = 4096;
constexpr std::size_t kMaxConfigPathDepth = 32;
constexpr std::uintmax_t kMaxConfigFileBytes = 1024 * 1024;
constexpr std::size_t kMaxConfigLines = 1024;

std::string_view trim_sv(std::string_view s) {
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

bool is_valid_ident(std::string_view s) {
    if (s.empty()) return false;
    for (char c : s) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (!std::isalnum(uc) && c != '_' && c != '-') {
            return false;
        }
    }
    return true;
}

std::optional<std::vector<std::string>> split_shell_words(std::string_view input) {
    std::vector<std::string> out;
    const std::size_t n = input.size();
    std::size_t i = 0;

    while (i < n) {
        while (i < n && std::isspace(static_cast<unsigned char>(input[i]))) {
            ++i;
        }
        if (i >= n) break;

        std::string word;
        while (i < n && !std::isspace(static_cast<unsigned char>(input[i]))) {
            if (input[i] == '"' || input[i] == '\'') {
                const char quote = input[i++];
                bool closed = false;
                while (i < n) {
                    if (input[i] == '\\' && quote == '"' && i + 1 < n) {
                        word.push_back(input[i + 1]);
                        i += 2;
                    } else if (input[i] == quote) {
                        ++i;
                        closed = true;
                        break;
                    } else {
                        word.push_back(input[i++]);
                    }
                }
                if (!closed) {
                    return std::nullopt;
                }
            } else {
                word.push_back(input[i++]);
            }
        }
        out.push_back(std::move(word));
    }
    return out;
}

std::size_t find_unquoted_pipe(std::string_view s) {
    char quote = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (quote != 0) {
            if (c == '\\' && quote == '"' && i + 1 < s.size()) {
                ++i;
            } else if (c == quote) {
                quote = 0;
            }
        } else {
            if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '|') {
                return i;
            }
        }
    }
    return std::string_view::npos;
}

std::optional<std::vector<std::string_view>> split_pattern_tokens(std::string_view lhs) {
    std::vector<std::string_view> tokens;
    const std::size_t n = lhs.size();
    std::size_t i = 0;

    while (i < n) {
        while (i < n && std::isspace(static_cast<unsigned char>(lhs[i]))) {
            ++i;
        }
        if (i >= n) break;

        const std::size_t start = i;
        if (lhs[i] == '<') {
            ++i;
            while (i < n && lhs[i] != '>') {
                if (lhs[i] == '<') return std::nullopt;
                ++i;
            }
            if (i >= n || lhs[i] != '>') return std::nullopt;
            ++i;
            tokens.push_back(lhs.substr(start, i - start));
        } else {
            while (i < n && !std::isspace(static_cast<unsigned char>(lhs[i]))) {
                if (lhs[i] == '<' || lhs[i] == '>') return std::nullopt;
                ++i;
            }
            tokens.push_back(lhs.substr(start, i - start));
        }
    }
    return tokens;
}

bool parse_int_sv(std::string_view s, std::int64_t& out) {
    s = trim_sv(s);
    if (s.empty()) return false;
    auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
    return ec == std::errc{} && ptr == s.data() + s.size();
}

bool parse_double_sv(std::string_view s, double& out) {
    s = trim_sv(s);
    if (s.empty()) return false;
    auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), out, std::chars_format::general);
    return ec == std::errc{} && ptr == s.data() + s.size() && std::isfinite(out);
}

template <typename T, typename Parser>
bool parse_range(std::string_view type_str,
                 std::string_view prefix,
                 Parser parse_fn,
                 T& lo,
                 T& hi) {
    if (!type_str.starts_with(prefix) || !type_str.ends_with(")")) {
        return false;
    }
    std::string_view body = type_str.substr(prefix.size(), type_str.size() - prefix.size() - 1);
    const std::size_t dots = body.find("..");
    if (dots == std::string_view::npos) {
        return false;
    }
    return parse_fn(body.substr(0, dots), lo) &&
           parse_fn(body.substr(dots + 2), hi) &&
           lo <= hi;
}

std::optional<ArgSpec> parse_arg_slot(std::string_view slot) {
    if (slot.size() < 3 || slot.front() != '<' || slot.back() != '>') {
        return std::nullopt;
    }
    std::string_view inner = trim_sv(slot.substr(1, slot.size() - 2));
    if (inner.empty()) return std::nullopt;

    if (inner.size() > 3 && inner.ends_with("...")) {
        std::string_view name = trim_sv(inner.substr(0, inner.size() - 3));
        if (!is_valid_ident(name)) return std::nullopt;
        ArgSpec spec;
        spec.name = std::string(name);
        spec.type = ArgType::GreedyString;
        return spec;
    }

    const std::size_t colon = inner.find(':');
    if (colon == std::string_view::npos) {
        if (!is_valid_ident(inner)) return std::nullopt;
        ArgSpec spec;
        spec.name = std::string(inner);
        spec.type = ArgType::String;
        return spec;
    }

    std::string_view name = trim_sv(inner.substr(0, colon));
    std::string_view type_str = trim_sv(inner.substr(colon + 1));
    if (!is_valid_ident(name) || type_str.empty()) {
        return std::nullopt;
    }

    ArgSpec spec;
    if (type_str == "int") {
        spec.type = ArgType::Int;
    } else if (std::int64_t lo = 0, hi = 0; parse_range(type_str, "int(", parse_int_sv, lo, hi)) {
        spec.type = ArgType::Int;
        spec.int_min = lo;
        spec.int_max = hi;
    } else if (type_str == "double") {
        spec.type = ArgType::Double;
    } else if (double lo = 0.0, hi = 0.0; parse_range(type_str, "double(", parse_double_sv, lo, hi)) {
        spec.type = ArgType::Double;
        spec.double_min = lo;
        spec.double_max = hi;
    } else if (type_str == "bool") {
        spec.type = ArgType::Bool;
    } else if (type_str == "string") {
        spec.type = ArgType::String;
    } else if (type_str.find('|') != std::string_view::npos) {
        spec.type = ArgType::Enum;
        StringMap<bool> seen;
        std::size_t pos = 0;
        while (pos <= type_str.size()) {
            const std::size_t bar = type_str.find('|', pos);
            std::string_view item = (bar == std::string_view::npos)
                                        ? type_str.substr(pos)
                                        : type_str.substr(pos, bar - pos);
            item = trim_sv(item);
            if (item.empty() || !seen.emplace(std::string(item), true).second) {
                return std::nullopt;
            }
            spec.enum_values.emplace_back(item);
            if (bar == std::string_view::npos) break;
            pos = bar + 1;
        }
    } else {
        return std::nullopt;
    }

    spec.name = std::string(name);
    return spec;
}

struct ArgRef {
    std::string name;
    ArgType type = ArgType::String;
};

struct CompiledArg {
    std::string literal;
    std::vector<std::variant<std::string, ArgRef>> parts;

    bool is_static() const noexcept { return parts.empty(); }
};

// Single-pass O(S) placeholder scanner/compiler shared by validation and registration.
std::optional<CompiledArg> compile_arg_template(std::string_view tmpl,
                                                const StringMap<ArgType>& declared_types) {
    CompiledArg compiled;
    std::size_t pos = 0;
    bool has_ref = false;

    auto append_literal = [&](std::string_view text) {
        if (text.empty()) return;
        if (!compiled.parts.empty() && std::holds_alternative<std::string>(compiled.parts.back())) {
            std::get<std::string>(compiled.parts.back()).append(text);
        } else {
            compiled.parts.emplace_back(std::string(text));
        }
    };

    while (pos < tmpl.size()) {
        const std::size_t brace = tmpl.find('{', pos);
        if (brace == std::string_view::npos) {
            append_literal(tmpl.substr(pos));
            break;
        }

        const std::size_t close = tmpl.find('}', brace + 1);
        if (close == std::string_view::npos) {
            append_literal(tmpl.substr(pos));
            break;
        }

        // If another '{' appears before '}', treat up to it as literal so the inner placeholder is checked.
        const std::size_t nested = tmpl.find('{', brace + 1);
        if (nested != std::string_view::npos && nested < close) {
            append_literal(tmpl.substr(pos, nested - pos));
            pos = nested;
            continue;
        }

        const std::string_view key = tmpl.substr(brace + 1, close - brace - 1);
        if (is_valid_ident(key)) {
            auto it = declared_types.find(key);
            if (it == declared_types.end()) {
                return std::nullopt;
            }
            append_literal(tmpl.substr(pos, brace - pos));
            compiled.parts.emplace_back(ArgRef{std::string(key), it->second});
            has_ref = true;
        } else {
            append_literal(tmpl.substr(pos, close + 1 - pos));
        }
        pos = close + 1;
    }

    if (!has_ref) {
        compiled.parts.clear();
        compiled.literal = std::string(tmpl);
    }
    return compiled;
}

bool append_context_arg(std::string& out, const CommandContext& ctx, const ArgRef& ref) {
    if (!ctx.has(ref.name)) {
        return false;
    }
    switch (ref.type) {
        case ArgType::Int: {
            char buf[32];
            auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), ctx.get_int(ref.name));
            if (ec == std::errc{}) {
                out.append(buf, ptr);
            }
            return true;
        }
        case ArgType::Double: {
            char buf[64];
            const double v = ctx.get_double(ref.name);
            auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), v, std::chars_format::general);
            if (ec == std::errc{}) {
                out.append(buf, ptr);
            } else {
                out += std::to_string(v);
            }
            return true;
        }
        case ArgType::Bool:
            out.append(ctx.get_bool(ref.name) ? "true" : "false");
            return true;
        case ArgType::String:
        case ArgType::Enum:
        case ArgType::GreedyString:
            out.append(ctx.get_string(ref.name));
            return true;
    }
    return false;
}

bool is_safe_program_name(std::string_view prog) {
    return !prog.empty() && prog.find('{') == std::string_view::npos &&
           prog.find('}') == std::string_view::npos;
}

CommandBuilder make_segment_builder(const PatternSegment& seg) {
    if (!seg.is_argument()) {
        return literal(seg.literal);
    }
    const ArgSpec& spec = *seg.arg;
    switch (spec.type) {
        case ArgType::Int:          return arg_int(spec.name, spec.int_min, spec.int_max);
        case ArgType::Double:       return arg_double(spec.name, spec.double_min, spec.double_max);
        case ArgType::Bool:         return arg_bool(spec.name);
        case ArgType::String:       return arg_string(spec.name, spec.custom_suggester);
        case ArgType::Enum:         return arg_enum(spec.name, spec.enum_values);
        case ArgType::GreedyString: return arg_greedy(spec.name);
    }
    return arg_string(spec.name);
}

} // namespace

bool ExternalCommand::has_schema() const noexcept {
    for (const auto& seg : segments) {
        if (seg.is_argument()) return true;
    }
    return false;
}

std::optional<ExternalCommand> parse_config_line(std::string_view raw_line) {
    if (raw_line.size() > kMaxConfigLineBytes) {
        return std::nullopt;
    }
    std::string_view line = trim_sv(raw_line);
    if (line.empty() || line[0] == '#') {
        return std::nullopt;
    }

    const std::size_t eq = line.find('=');
    if (eq == std::string_view::npos) {
        return std::nullopt;
    }

    std::string_view lhs = trim_sv(line.substr(0, eq));
    std::string_view rhs = trim_sv(line.substr(eq + 1));

    std::string desc;
    if (std::size_t pipe_pos = find_unquoted_pipe(rhs); pipe_pos != std::string_view::npos) {
        desc = std::string(trim_sv(rhs.substr(pipe_pos + 1)));
        rhs = trim_sv(rhs.substr(0, pipe_pos));
    }

    auto raw_tokens = split_pattern_tokens(lhs);
    if (!raw_tokens || raw_tokens->empty() || raw_tokens->size() > kMaxConfigPathDepth) {
        return std::nullopt;
    }

    auto parsed_argv = split_shell_words(rhs);
    if (!parsed_argv || parsed_argv->empty() || !is_safe_program_name((*parsed_argv)[0])) {
        return std::nullopt;
    }

    ExternalCommand cmd;
    cmd.exec_argv = std::move(*parsed_argv);
    cmd.description = std::move(desc);
    cmd.segments.reserve(raw_tokens->size());

    StringMap<ArgType> declared_types;
    for (std::size_t i = 0; i < raw_tokens->size(); ++i) {
        std::string_view tok = (*raw_tokens)[i];
        PatternSegment seg;
        if (tok.front() == '<') {
            if (i == 0) {
                return std::nullopt;
            }
            auto parsed = parse_arg_slot(tok);
            if (!parsed) {
                return std::nullopt;
            }
            if (parsed->type == ArgType::GreedyString && i + 1 != raw_tokens->size()) {
                return std::nullopt;
            }
            if (!declared_types.emplace(parsed->name, parsed->type).second) {
                return std::nullopt;
            }
            seg.arg = std::move(*parsed);
        } else {
            seg.literal = std::string(tok);
        }
        cmd.segments.push_back(std::move(seg));
    }

    if (!declared_types.empty()) {
        for (std::size_t i = 1; i < cmd.exec_argv.size(); ++i) {
            if (!compile_arg_template(cmd.exec_argv[i], declared_types)) {
                return std::nullopt;
            }
        }
        cmd.allow_args = false;
    }

    return cmd;
}

std::vector<ExternalCommand> load_config(const std::string& file_path) {
    std::vector<ExternalCommand> cmds;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file_path, ec) || ec) {
        return cmds;
    }
    const std::uintmax_t size = std::filesystem::file_size(file_path, ec);
    if (ec || size > kMaxConfigFileBytes) {
        return cmds;
    }

    std::ifstream ifs(file_path);
    if (!ifs.is_open()) {
        return cmds;
    }

    std::string line;
    std::size_t line_count = 0;
    while (line_count < kMaxConfigLines && std::getline(ifs, line)) {
        ++line_count;
        if (auto cmd = parse_config_line(line)) {
            cmds.push_back(std::move(*cmd));
        }
    }
    return cmds;
}

void register_external(Command_Tree& tree,
                       const ExternalCommand& cmd,
                       const OutputSink& sink) {
    if (cmd.segments.empty() || cmd.segments.size() > kMaxConfigPathDepth ||
        cmd.exec_argv.empty() || !is_safe_program_name(cmd.exec_argv[0])) {
        return;
    }

    StringMap<ArgType> declared_types;
    for (const auto& seg : cmd.segments) {
        if (seg.is_argument()) {
            if (!declared_types.emplace(seg.arg->name, seg.arg->type).second) {
                return;
            }
        }
    }

    const bool schema_mode = !declared_types.empty();
    std::vector<CompiledArg> compiled_args;
    if (schema_mode) {
        compiled_args.reserve(cmd.exec_argv.size() - 1);
        for (std::size_t i = 1; i < cmd.exec_argv.size(); ++i) {
            auto compiled = compile_arg_template(cmd.exec_argv[i], declared_types);
            if (!compiled) {
                return;
            }
            compiled_args.push_back(std::move(*compiled));
        }
    }

    auto runner = [program = cmd.exec_argv[0],
                   base_argv = schema_mode ? std::vector<std::string>{} : cmd.exec_argv,
                   compiled_args = std::move(compiled_args),
                   sink,
                   schema_mode,
                   end_opts = cmd.end_of_options](const CommandContext& ctx) {
        std::vector<std::string> full_argv;
        if (schema_mode) {
            full_argv.reserve(compiled_args.size() + 1);
            full_argv.push_back(program);
            for (const auto& arg : compiled_args) {
                if (arg.is_static()) {
                    full_argv.push_back(arg.literal);
                    continue;
                }
                std::string expanded;
                for (const auto& part : arg.parts) {
                    if (std::holds_alternative<std::string>(part)) {
                        expanded.append(std::get<std::string>(part));
                    } else if (!append_context_arg(expanded, ctx, std::get<ArgRef>(part))) {
                        if (sink.on_stderr) {
                            sink.on_stderr("Missing argument: " + std::get<ArgRef>(part).name);
                        }
                        return;
                    }
                }
                full_argv.push_back(std::move(expanded));
            }
        } else {
            full_argv = base_argv;
            if (ctx.has("args")) {
                auto extra = split_shell_words(ctx.get_string("args"));
                if (!extra) {
                    if (sink.on_stderr) {
                        sink.on_stderr("Unclosed quote in arguments");
                    }
                    return;
                }
                if (!extra->empty()) {
                    full_argv.reserve(full_argv.size() + extra->size() + (end_opts ? 1 : 0));
                    if (end_opts) {
                        full_argv.emplace_back("--");
                    }
                    full_argv.insert(full_argv.end(),
                                     std::make_move_iterator(extra->begin()),
                                     std::make_move_iterator(extra->end()));
                }
            }
        }

        ProcessResult res = run_process(full_argv, sink.on_stdout, sink.on_stderr);
        if ((!res.launched || res.timed_out || res.output_truncated) && sink.on_stderr) {
            sink.on_stderr(res.error);
        } else if (res.exit_code != 0 && sink.on_stderr) {
            sink.on_stderr("Exited with code " + std::to_string(res.exit_code));
        }
    };

    CommandBuilder leaf = make_segment_builder(cmd.segments.back()).desc(cmd.description);
    if (!schema_mode && cmd.allow_args) {
        leaf.executes(runner)
            .then(arg_greedy("args")
                .desc(cmd.description)
                .executes(std::move(runner)));
    } else {
        leaf.executes(std::move(runner));
    }

    for (std::size_t i = cmd.segments.size() - 1; i > 0; --i) {
        leaf = make_segment_builder(cmd.segments[i - 1]).then(std::move(leaf));
    }

    tree.add(std::move(leaf));
}

} // namespace crux
