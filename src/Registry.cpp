#include "crux/Registry.hpp"
#include "Float_Conv.hpp"

#include <cctype>
#include <charconv>
#include <cmath>
#include <iterator>
#include <memory>
#include <variant>

#include "Text_Sanitize.hpp"

namespace crux {

namespace {

constexpr std::size_t kMaxPatternBytes = 4096;
constexpr std::size_t kMaxPatternDepth = 32;
constexpr std::size_t kMaxDefaultDisplayBytes = 32;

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
    const unsigned char first = static_cast<unsigned char>(s[0]);
    if (!std::isalnum(first) && s[0] != '_') {
        return false;
    }
    for (std::size_t i = 1; i < s.size(); ++i) {
        const unsigned char uc = static_cast<unsigned char>(s[i]);
        if (!std::isalnum(uc) && s[i] != '_' && s[i] != '-') {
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
        if (lhs[i] == '<' || lhs[i] == '[') {
            const char open = lhs[i];
            const char close = (open == '<') ? '>' : ']';
            ++i;
            bool in_quote = false;
            while (i < n && (in_quote || lhs[i] != close)) {
                if (in_quote) {
                    if (lhs[i] == '\\' && i + 1 < n) {
                        i += 2;
                        continue;
                    }
                    if (lhs[i] == '"') {
                        in_quote = false;
                    }
                    ++i;
                } else {
                    if (lhs[i] == '"') {
                        in_quote = true;
                        ++i;
                    } else if (lhs[i] == '<' || lhs[i] == '[') {
                        return std::nullopt;
                    } else {
                        ++i;
                    }
                }
            }
            if (in_quote || i >= n || lhs[i] != close) return std::nullopt;
            ++i;
            tokens.push_back(lhs.substr(start, i - start));
        } else {
            while (i < n && !std::isspace(static_cast<unsigned char>(lhs[i]))) {
                if (lhs[i] == '<' || lhs[i] == '>' || lhs[i] == '[' || lhs[i] == ']') {
                    return std::nullopt;
                }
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
    return detail::parse_double_strict(trim_sv(s), out);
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

std::optional<std::string> unquote_default(std::string_view raw) {
    raw = trim_sv(raw);
    if (raw.empty() || raw.front() != '"') {
        if (raw.find('"') != std::string_view::npos) {
            return std::nullopt;
        }
        return std::string(raw);
    }
    if (raw.size() < 2 || raw.back() != '"') {
        return std::nullopt;
    }
    std::string out;
    out.reserve(raw.size() - 2);
    for (std::size_t i = 1; i + 1 < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 2 < raw.size()) {
            out.push_back(raw[++i]);
        } else if (raw[i] == '"') {
            return std::nullopt;
        } else {
            out.push_back(raw[i]);
        }
    }
    return out;
}

std::optional<ArgValue> parse_default_value(const ArgSpec& spec, std::string_view raw) {
    auto unquoted = unquote_default(raw);
    if (!unquoted) {
        return std::nullopt;
    }
    const std::string_view val_sv = *unquoted;

    switch (spec.type) {
        case ArgType::Int: {
            std::int64_t val = 0;
            if (!parse_int_sv(val_sv, val)) return std::nullopt;
            if (spec.int_min && val < *spec.int_min) return std::nullopt;
            if (spec.int_max && val > *spec.int_max) return std::nullopt;
            return ArgValue(val);
        }
        case ArgType::Double: {
            double val = 0.0;
            if (!parse_double_sv(val_sv, val)) return std::nullopt;
            if (spec.double_min && val < *spec.double_min) return std::nullopt;
            if (spec.double_max && val > *spec.double_max) return std::nullopt;
            return ArgValue(val);
        }
        case ArgType::Bool: {
            if (val_sv == "true") return ArgValue(true);
            if (val_sv == "false") return ArgValue(false);
            return std::nullopt;
        }
        case ArgType::Enum: {
            for (const auto& allowed : spec.enum_values) {
                if (val_sv == allowed) return ArgValue(std::string(val_sv));
            }
            return std::nullopt;
        }
        case ArgType::String:
        case ArgType::GreedyString:
            return ArgValue(std::move(*unquoted));
    }
    return std::nullopt;
}

std::optional<ArgSpec> parse_arg_slot(std::string_view slot) {
    const bool is_optional = (slot.size() >= 3 && slot.front() == '[' && slot.back() == ']');
    const bool is_required = (slot.size() >= 3 && slot.front() == '<' && slot.back() == '>');
    if (!is_optional && !is_required) {
        return std::nullopt;
    }

    std::string_view inner = trim_sv(slot.substr(1, slot.size() - 2));
    if (inner.empty()) return std::nullopt;

    std::optional<std::string_view> default_raw;
    if (is_optional) {
        const std::size_t eq = inner.find('=');
        if (eq == std::string_view::npos) {
            return std::nullopt;
        }
        default_raw = trim_sv(inner.substr(eq + 1));
        inner = trim_sv(inner.substr(0, eq));
        if (inner.empty()) return std::nullopt;
    }

    ArgSpec spec;
    if (inner.size() > 3 && inner.ends_with("...")) {
        std::string_view name = trim_sv(inner.substr(0, inner.size() - 3));
        if (!is_valid_ident(name)) return std::nullopt;
        spec.name = std::string(name);
        spec.type = ArgType::GreedyString;
    } else {
        const std::size_t colon = inner.find(':');
        std::string_view raw_name;
        std::string_view type_str;
        if (colon == std::string_view::npos) {
            raw_name = inner;
            type_str = "string";
        } else {
            raw_name = trim_sv(inner.substr(0, colon));
            type_str = trim_sv(inner.substr(colon + 1));
        }

        if (is_optional && raw_name.starts_with("--")) {
            spec.is_named_option = true;
            raw_name = raw_name.substr(2);
        }
        if (!is_valid_ident(raw_name) || type_str.empty()) {
            return std::nullopt;
        }

        if (type_str == "int") {
            spec.type = ArgType::Int;
        } else if (std::int64_t lo = 0, hi = 0; parse_range(type_str, "int(", parse_int_sv, lo, hi)) {
            spec.type = ArgType::Int;
            spec.int_min = lo;
            spec.int_max = hi;
        } else if (type_str == "double") {
            spec.type = ArgType::Double;
        } else if (double dlo = 0.0, dhi = 0.0; parse_range(type_str, "double(", parse_double_sv, dlo, dhi)) {
            spec.type = ArgType::Double;
            spec.double_min = dlo;
            spec.double_max = dhi;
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
        spec.name = std::string(raw_name);
    }

    if (default_raw) {
        auto parsed_def = parse_default_value(spec, *default_raw);
        if (!parsed_def) {
            return std::nullopt;
        }
        spec.default_value = std::move(*parsed_def);
        std::string disp = detail::sanitize_text(*default_raw, /*newline_to_space=*/true, /*keep_tab=*/false);
        if (disp.size() > kMaxDefaultDisplayBytes) {
            disp.resize(kMaxDefaultDisplayBytes);
            disp += "...";
        }
        spec.default_display = std::move(disp);
    }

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

    std::size_t cached_close = 0;
    while (pos < tmpl.size()) {
        const std::size_t brace = tmpl.find('{', pos);
        if (brace == std::string_view::npos) {
            append_literal(tmpl.substr(pos));
            break;
        }

        if (cached_close <= brace) {
            cached_close = tmpl.find('}', brace + 1);
        }
        const std::size_t close = cached_close;
        if (close == std::string_view::npos) {
            append_literal(tmpl.substr(pos));
            break;
        }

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
    switch (ref.type) {
        case ArgType::Int: {
            std::int64_t val = 0;
            if (!ctx.try_get_int(ref.name, val)) return false;
            char buf[32];
            auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), val);
            if (ec == std::errc{}) {
                out.append(buf, ptr);
            }
            return true;
        }
        case ArgType::Double: {
            double val = 0.0;
            if (!ctx.try_get_double(ref.name, val)) return false;
            out += detail::format_double_compact(val);
            return true;
        }
        case ArgType::Bool: {
            bool val = false;
            if (!ctx.try_get_bool(ref.name, val)) return false;
            out.append(val ? "true" : "false");
            return true;
        }
        case ArgType::String:
        case ArgType::Enum:
        case ArgType::GreedyString: {
            const std::string* val = ctx.try_get_string(ref.name);
            if (!val) return false;
            out.append(*val);
            return true;
        }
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
    CommandBuilder b = [&]() {
        switch (spec.type) {
            case ArgType::Int:          return arg_int(spec.name, spec.int_min, spec.int_max);
            case ArgType::Double:       return arg_double(spec.name, spec.double_min, spec.double_max);
            case ArgType::Bool:         return arg_bool(spec.name);
            case ArgType::String:       return arg_string(spec.name, spec.custom_suggester);
            case ArgType::Enum:         return arg_enum(spec.name, spec.enum_values);
            case ArgType::GreedyString: return arg_greedy(spec.name);
        }
        return arg_string(spec.name);
    }();
    if (spec.is_optional()) {
        b.with_default(*spec.default_value, spec.default_display);
    }
    return b;
}

} // namespace

std::optional<std::vector<PatternSegment>> parse_pattern(std::string_view pattern,
                                                         std::string* error_out) {
    auto fail = [&](std::string_view prefix, std::string_view detail = {})
        -> std::optional<std::vector<PatternSegment>> {
        if (error_out) {
            error_out->clear();
            error_out->reserve(prefix.size() + detail.size());
            error_out->append(prefix);
            error_out->append(detail);
        }
        return std::nullopt;
    };
    if (pattern.size() > kMaxPatternBytes) {
        return fail("command pattern exceeds maximum length");
    }
    auto raw_tokens = split_pattern_tokens(trim_sv(pattern));
    if (!raw_tokens) {
        return fail("unterminated bracket or quote in command pattern");
    }
    if (raw_tokens->empty()) {
        return fail("command pattern cannot be empty");
    }
    if (raw_tokens->size() > kMaxPatternDepth) {
        return fail("command pattern exceeds maximum token depth");
    }

    std::vector<PatternSegment> segments;
    segments.reserve(raw_tokens->size());
    StringMap<bool> declared_names;
    bool seen_optional = false;
    bool seen_named = false;

    for (std::size_t i = 0; i < raw_tokens->size(); ++i) {
        std::string_view tok = (*raw_tokens)[i];
        PatternSegment seg;
        if (tok.front() == '<' || tok.front() == '[') {
            if (i == 0) {
                return fail("command pattern must start with a literal command name");
            }
            auto parsed = parse_arg_slot(tok);
            if (!parsed) {
                return fail("invalid argument slot: ", tok);
            }
            if (parsed->is_named_option) {
                seen_named = true;
            } else if (seen_named) {
                return fail("positional argument cannot follow named option: ", tok);
            } else if (parsed->is_optional()) {
                seen_optional = true;
            } else if (seen_optional) {
                return fail("required argument cannot follow optional argument: ", tok);
            }
            if (parsed->type == ArgType::GreedyString && i + 1 != raw_tokens->size()) {
                return fail("greedy argument must be the last token: ", tok);
            }
            if (!declared_names.emplace(parsed->name, true).second) {
                return fail("duplicate argument name: ", parsed->name);
            }
            seg.arg = std::move(*parsed);
        } else {
            if (seen_optional || seen_named) {
                return fail("literal token cannot follow optional or named argument: ", tok);
            }
            seg.literal = std::string(tok);
        }
        segments.push_back(std::move(seg));
    }
    return segments;
}

bool register_pattern(Command_Tree& tree,
                      std::string_view pattern,
                      std::string description,
                      CommandHandler handler,
                      std::string* error_out) {
    if (!handler) {
        if (error_out) *error_out = "command handler cannot be null";
        return false;
    }
    auto segments = parse_pattern(pattern, error_out);
    if (!segments) {
        return false;
    }

    // Separate positional segments from trailing named options ([--name: type=default]).
    std::vector<ArgSpec> named_options;
    std::size_t positional_count = segments->size();
    while (positional_count > 0 && (*segments)[positional_count - 1].is_argument() &&
           (*segments)[positional_count - 1].arg->is_named_option) {
        --positional_count;
    }
    if (positional_count == 0) {
        if (error_out) *error_out = "command pattern must start with a literal command name";
        return false;
    }
    named_options.reserve(segments->size() - positional_count);
    for (std::size_t i = positional_count; i < segments->size(); ++i) {
        named_options.push_back(std::move(*(*segments)[i].arg));
    }

    struct DefaultEntry {
        std::size_t seg_idx;
        std::string name;
        ArgValue value;
    };
    std::vector<DefaultEntry> opt_entries;
    for (std::size_t i = 0; i < positional_count; ++i) {
        const auto& seg = (*segments)[i];
        if (seg.is_argument() && seg.arg->is_optional()) {
            opt_entries.push_back(DefaultEntry{i, seg.arg->name, *seg.arg->default_value});
        }
    }

    auto commit_node = [&](CommandBuilder&& root) -> bool {
        if (!tree.add(std::move(root))) {
            if (error_out) {
                *error_out = "command name is invalid or conflicts with an existing/built-in command: " +
                             (*segments)[0].literal;
            }
            return false;
        }
        return true;
    };

    const std::size_t last = positional_count - 1;
    if (opt_entries.empty()) {
        CommandBuilder node = make_segment_builder((*segments)[last])
            .desc(std::move(description))
            .executes(std::move(handler));
        if (!named_options.empty()) {
            node.options(std::move(named_options));
        }
        for (std::size_t i = last; i-- > 0;) {
            node = make_segment_builder((*segments)[i]).then(std::move(node));
        }
        return commit_node(std::move(node));
    }

    auto shared_handler = std::make_shared<CommandHandler>(std::move(handler));
    auto shared_defaults = std::make_shared<std::vector<DefaultEntry>>(std::move(opt_entries));

    CommandBuilder node = make_segment_builder((*segments)[last])
        .desc(std::move(description))
        .executes([shared_handler](const CommandContext& ctx) { (*shared_handler)(ctx); });
    if (!named_options.empty()) {
        node.options(named_options);
    }

    for (std::size_t i = last; i-- > 0;) {
        CommandBuilder parent = make_segment_builder((*segments)[i]);
        const auto& next_seg = (*segments)[i + 1];
        if (next_seg.is_argument() && next_seg.arg->is_optional()) {
            parent.hide_in_help(true)
                  .executes([shared_handler, shared_defaults, i](const CommandContext& ctx) {
                      CommandContext filled = ctx;
                      for (const auto& entry : *shared_defaults) {
                          if (entry.seg_idx > i) {
                              filled.try_set(entry.name, entry.value);
                          }
                      }
                      (*shared_handler)(filled);
                  });
            if (!named_options.empty()) {
                parent.options(named_options);
            }
        }
        parent.then(std::move(node));
        node = std::move(parent);
    }

    return commit_node(std::move(node));
}

void register_external(Command_Tree& tree,
                       const ExternalCommand& cmd,
                       const OutputSink& sink) {
    if (cmd.segments.empty() || cmd.segments.size() > kMaxPatternDepth ||
        cmd.exec_argv.empty() || !is_safe_program_name(cmd.exec_argv[0])) {
        return;
    }

    StringMap<ArgType> declared_types;
    for (const auto& seg : cmd.segments) {
        if (seg.is_argument()) {
            if (seg.arg->is_named_option) {
                return;
            }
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
