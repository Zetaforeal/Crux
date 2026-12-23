#include "crux/Command_Tree.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace crux {

namespace {

inline bool is_ascii_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

inline char to_lower_ascii(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

inline bool is_ascii_lower(char c) noexcept {
    return c >= 'a' && c <= 'z';
}

inline bool is_ascii_upper(char c) noexcept {
    return c >= 'A' && c <= 'Z';
}

struct Token {
    std::string_view raw;
    std::string unescaped;
    std::size_t start = 0;
    std::size_t end = 0;
    bool quoted = false;
    bool unclosed_quote = false;

    std::string_view value() const noexcept {
        return quoted ? std::string_view(unescaped) : raw;
    }
};

std::vector<Token> tokenize(std::string_view input) {
    std::vector<Token> tokens;
    const std::size_t n = input.size();
    std::size_t i = 0;

    while (i < n) {
        while (i < n && is_ascii_space(input[i])) {
            ++i;
        }
        if (i >= n) {
            break;
        }

        Token tok;
        tok.start = i;

        if (input[i] == '"') {
            tok.quoted = true;
            ++i;
            bool closed = false;
            while (i < n) {
                if (input[i] == '\\' && i + 1 < n) {
                    tok.unescaped.push_back(input[i + 1]);
                    i += 2;
                } else if (input[i] == '"') {
                    ++i;
                    closed = true;
                    break;
                } else {
                    tok.unescaped.push_back(input[i]);
                    ++i;
                }
            }
            tok.end = i;
            tok.unclosed_quote = !closed;
        } else {
            while (i < n && !is_ascii_space(input[i])) {
                ++i;
            }
            tok.end = i;
            tok.raw = input.substr(tok.start, tok.end - tok.start);
        }

        tokens.push_back(std::move(tok));
    }

    return tokens;
}

std::string format_double(double v) {
    char buf[64];
    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), v, std::chars_format::general);
    if (ec == std::errc{}) {
        return std::string(buf, ptr);
    }
    return std::to_string(v);
}

struct ArgParseResult {
    bool ok = false;
    ArgValue value;
    std::string error;
};

ArgParseResult parse_argument(const ArgSpec& spec,
                              std::string_view text,
                              bool need_value,
                              bool need_error) {
    switch (spec.type) {
        case ArgType::Int: {
            std::int64_t val = 0;
            const char* begin = text.data();
            const char* end = text.data() + text.size();
            auto [ptr, ec] = std::from_chars(begin, end, val);
            if (ec != std::errc{} || ptr != end) {
                if (!need_error) return {};
                return {false, {}, "Expected integer for <" + spec.name + ">, got '" + std::string(text) + "'"};
            }
            if (spec.int_min && val < *spec.int_min) {
                if (!need_error) return {};
                return {false, {}, "<" + spec.name + "> must be >= " + std::to_string(*spec.int_min)};
            }
            if (spec.int_max && val > *spec.int_max) {
                if (!need_error) return {};
                return {false, {}, "<" + spec.name + "> must be <= " + std::to_string(*spec.int_max)};
            }
            return {true, need_value ? ArgValue(val) : ArgValue{}, {}};
        }

        case ArgType::Double: {
            double val = 0.0;
            const char* begin = text.data();
            const char* end = text.data() + text.size();
            auto [ptr, ec] = std::from_chars(begin, end, val, std::chars_format::general);
            if (ec != std::errc{} || ptr != end || !std::isfinite(val)) {
                if (!need_error) return {};
                return {false, {}, "Expected finite number for <" + spec.name + ">, got '" + std::string(text) + "'"};
            }
            if (spec.double_min && val < *spec.double_min) {
                if (!need_error) return {};
                return {false, {}, "<" + spec.name + "> must be >= " + format_double(*spec.double_min)};
            }
            if (spec.double_max && val > *spec.double_max) {
                if (!need_error) return {};
                return {false, {}, "<" + spec.name + "> must be <= " + format_double(*spec.double_max)};
            }
            return {true, need_value ? ArgValue(val) : ArgValue{}, {}};
        }

        case ArgType::Bool: {
            if (text == "true") return {true, need_value ? ArgValue(true) : ArgValue{}, {}};
            if (text == "false") return {true, need_value ? ArgValue(false) : ArgValue{}, {}};
            if (!need_error) return {};
            return {false, {}, "Expected 'true' or 'false' for <" + spec.name + ">"};
        }

        case ArgType::Enum: {
            for (const auto& allowed : spec.enum_values) {
                if (text == allowed) {
                    return {true, need_value ? ArgValue(std::string(text)) : ArgValue{}, {}};
                }
            }
            if (!need_error) return {};
            return {false, {}, "Invalid value '" + std::string(text) + "' for <" + spec.name + ">"};
        }

        case ArgType::String:
        case ArgType::GreedyString:
            return {true, need_value ? ArgValue(std::string(text)) : ArgValue{}, {}};
    }
    return {false, {}, need_error ? "Unknown argument type" : ""};
}

std::string format_arg_usage(const ArgSpec& spec) {
    const char open = spec.is_optional() ? '[' : '<';
    const char close = spec.is_optional() ? ']' : '>';
    const std::string def = spec.is_optional() ? ("=" + spec.default_display) : "";

    switch (spec.type) {
        case ArgType::Int:          return std::string(1, open) + spec.name + ": int" + def + close;
        case ArgType::Double:       return std::string(1, open) + spec.name + ": double" + def + close;
        case ArgType::Bool:         return std::string(1, open) + spec.name + ": bool" + def + close;
        case ArgType::String:       return std::string(1, open) + spec.name + ": string" + def + close;
        case ArgType::GreedyString: return std::string(1, open) + spec.name + "..." + def + close;
        case ArgType::Enum: {
            std::string s(1, open);
            s += spec.name + ": ";
            for (std::size_t i = 0; i < spec.enum_values.size(); ++i) {
                if (i > 0) s += '|';
                s += spec.enum_values[i];
            }
            s += def;
            s += close;
            return s;
        }
    }
    return std::string(1, open) + spec.name + def + close;
}

HighlightKind arg_color_for_depth(std::size_t depth) noexcept {
    switch (depth % 4) {
        case 0: return HighlightKind::Arg0;
        case 1: return HighlightKind::Arg1;
        case 2: return HighlightKind::Arg2;
        default: return HighlightKind::Arg3;
    }
}

bool is_word_boundary(std::string_view text, std::size_t idx) noexcept {
    if (idx == 0) return true;
    const char prev = text[idx - 1];
    const char curr = text[idx];
    if (prev == '_' || prev == '-' || prev == '/' || prev == '.') return true;
    return is_ascii_lower(prev) && is_ascii_upper(curr);
}

std::optional<int> fuzzy_score(std::string_view candidate, std::string_view query) noexcept {
    if (query.empty()) {
        return 0;
    }
    if (query.size() > candidate.size()) {
        return std::nullopt;
    }

    bool is_prefix = true;
    bool exact_case = true;
    for (std::size_t i = 0; i < query.size(); ++i) {
        if (to_lower_ascii(candidate[i]) != to_lower_ascii(query[i])) {
            is_prefix = false;
            break;
        }
        if (candidate[i] != query[i]) {
            exact_case = false;
        }
    }
    if (is_prefix) {
        int score = 1000 + (exact_case ? 50 : 0);
        if (candidate.size() == query.size()) {
            score += 100;
        }
        return score;
    }

    int score = 0;
    std::size_t qi = 0;
    std::optional<std::size_t> prev_match;

    for (std::size_t ci = 0; ci < candidate.size() && qi < query.size(); ++ci) {
        if (to_lower_ascii(candidate[ci]) == to_lower_ascii(query[qi])) {
            if (is_word_boundary(candidate, ci)) {
                score += 25;
            }
            if (prev_match) {
                if (ci == *prev_match + 1) {
                    score += 15;
                } else {
                    const std::size_t gap = std::min<std::size_t>(ci - *prev_match - 1, 1000);
                    score -= static_cast<int>(gap);
                }
            } else {
                const std::size_t lead = std::min<std::size_t>(ci, 1000);
                score -= static_cast<int>(lead);
            }
            if (candidate[ci] == query[qi]) {
                score += 2;
            }
            prev_match = ci;
            ++qi;
        }
    }

    if (qi != query.size()) {
        return std::nullopt;
    }
    return score;
}

void collect_suggestions(const CommandNode& node,
                         std::string_view query,
                         std::size_t replace_start,
                         std::size_t replace_end,
                         std::vector<Suggestion>& out) {
    out.reserve(out.size() + node.literals.size() + node.arguments.size() * 2);

    auto try_add = [&](std::string_view text, const std::string& desc) {
        if (auto sc = fuzzy_score(text, query)) {
            out.push_back(Suggestion{
                std::string(text),
                desc,
                replace_start,
                replace_end,
                *sc,
                true,
            });
        }
    };

    for (const auto& [word, child] : node.literals) {
        try_add(word, child->description);
    }

    for (const auto& child : node.arguments) {
        const auto& spec = *child->arg_spec;
        if (spec.custom_suggester) {
            for (const auto& cand : spec.custom_suggester(query)) {
                try_add(cand, child->description);
            }
        } else if (spec.type == ArgType::Enum) {
            for (const auto& val : spec.enum_values) {
                try_add(val, child->description);
            }
        } else if (spec.type == ArgType::Bool) {
            try_add("true", child->description);
            try_add("false", child->description);
        } else if (query.empty()) {
            out.push_back(Suggestion{
                format_arg_usage(spec),
                child->description,
                replace_start,
                replace_end,
                -1000,
                false,
            });
        }
    }

    std::sort(out.begin(), out.end(),
              [](const Suggestion& a, const Suggestion& b) {
                  if (a.insertable != b.insertable) return a.insertable > b.insertable;
                  if (a.score != b.score) return a.score > b.score;
                  if (a.text.size() != b.text.size()) return a.text.size() < b.text.size();
                  return a.text < b.text;
              });
}

constexpr std::size_t kMaxTreeDepth = 32;

bool merge_child_node(CommandNode& parent, std::unique_ptr<CommandNode> child, std::size_t depth = 0) {
    if (!child || depth >= kMaxTreeDepth) return false;

    auto merge_into = [depth](CommandNode& existing, std::unique_ptr<CommandNode> incoming) -> bool {
        if (existing.protected_node && !incoming->protected_node) {
            return false;
        }
        if (!incoming->description.empty()) {
            existing.description = std::move(incoming->description);
        }
        if (incoming->action) {
            existing.action = std::move(incoming->action);
            existing.hidden_in_help = incoming->hidden_in_help;
        }
        if (incoming->arg_spec) {
            existing.arg_spec = std::move(incoming->arg_spec);
        }
        if (incoming->protected_node) {
            existing.protected_node = true;
        }

        bool ok = true;
        for (auto& [_, sub] : incoming->literals) {
            if (!merge_child_node(existing, std::move(sub), depth + 1)) ok = false;
        }
        for (auto& sub : incoming->arguments) {
            if (!merge_child_node(existing, std::move(sub), depth + 1)) ok = false;
        }
        return ok;
    };

    if (!child->is_argument()) {
        if (auto it = parent.literals.find(child->name); it != parent.literals.end()) {
            return merge_into(*it->second, std::move(child));
        }
        std::string key = child->name;
        parent.literals.emplace(std::move(key), std::move(child));
        return true;
    }

    for (auto& existing : parent.arguments) {
        if (existing->arg_spec->name == child->arg_spec->name &&
            existing->arg_spec->type == child->arg_spec->type) {
            return merge_into(*existing, std::move(child));
        }
    }
    parent.arguments.push_back(std::move(child));
    return true;
}

struct CursorTarget {
    std::size_t token_index = 0;
    std::string query;
    std::size_t replace_start = 0;
    std::size_t replace_end = 0;
};

CursorTarget resolve_cursor_target(std::string_view input,
                                   const std::vector<Token>& tokens,
                                   std::size_t cursor) {
    const std::size_t clamped = std::min(cursor, input.size());
    CursorTarget target;
    target.replace_start = clamped;
    target.replace_end = clamped;

    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const Token& tok = tokens[i];
        if (clamped < tok.start) {
            target.token_index = i;
            return target;
        }
        if (clamped <= tok.end) {
            if (clamped == tok.start) {
                target.token_index = i;
                return target;
            }
            target.token_index = i;
            target.replace_start = tok.start;
            target.replace_end = tok.end;
            if (!tok.quoted) {
                target.query = std::string(input.substr(tok.start, clamped - tok.start));
            } else {
                auto sub = tokenize(input.substr(tok.start, clamped - tok.start));
                if (!sub.empty()) {
                    target.query = std::move(sub[0].unescaped);
                }
            }
            return target;
        }
    }

    target.token_index = tokens.size();
    return target;
}

std::string quote_if_needed(const std::string& text) {
    bool needs_quote = false;
    for (char c : text) {
        if (is_ascii_space(c) || c == '"') {
            needs_quote = true;
            break;
        }
    }
    if (!needs_quote) {
        return text;
    }
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (char c : text) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

} // namespace

void CommandContext::set(std::string_view name, ArgValue value) {
    if (auto it = args_.find(name); it != args_.end()) {
        it->second = std::move(value);
        return;
    }
    args_.emplace(std::string(name), std::move(value));
}

bool CommandContext::try_set(std::string_view name, const ArgValue& value) {
    if (args_.contains(name)) {
        return false;
    }
    args_.emplace(std::string(name), value);
    return true;
}

bool CommandContext::has(std::string_view name) const {
    return args_.contains(name);
}

std::int64_t CommandContext::get_int(std::string_view name) const {
    auto it = args_.find(name);
    if (it == args_.end()) throw std::out_of_range("Missing argument: " + std::string(name));
    return std::get<std::int64_t>(it->second);
}

double CommandContext::get_double(std::string_view name) const {
    auto it = args_.find(name);
    if (it == args_.end()) throw std::out_of_range("Missing argument: " + std::string(name));
    return std::get<double>(it->second);
}

bool CommandContext::get_bool(std::string_view name) const {
    auto it = args_.find(name);
    if (it == args_.end()) throw std::out_of_range("Missing argument: " + std::string(name));
    return std::get<bool>(it->second);
}

const std::string& CommandContext::get_string(std::string_view name) const {
    auto it = args_.find(name);
    if (it == args_.end()) throw std::out_of_range("Missing argument: " + std::string(name));
    return std::get<std::string>(it->second);
}

bool CommandContext::try_get_int(std::string_view name, std::int64_t& out) const noexcept {
    auto it = args_.find(name);
    if (it == args_.end()) return false;
    if (const auto* v = std::get_if<std::int64_t>(&it->second)) {
        out = *v;
        return true;
    }
    return false;
}

bool CommandContext::try_get_double(std::string_view name, double& out) const noexcept {
    auto it = args_.find(name);
    if (it == args_.end()) return false;
    if (const auto* v = std::get_if<double>(&it->second)) {
        out = *v;
        return true;
    }
    return false;
}

bool CommandContext::try_get_bool(std::string_view name, bool& out) const noexcept {
    auto it = args_.find(name);
    if (it == args_.end()) return false;
    if (const auto* v = std::get_if<bool>(&it->second)) {
        out = *v;
        return true;
    }
    return false;
}

const std::string* CommandContext::try_get_string(std::string_view name) const noexcept {
    auto it = args_.find(name);
    if (it == args_.end()) return nullptr;
    return std::get_if<std::string>(&it->second);
}

CommandBuilder::CommandBuilder(std::unique_ptr<CommandNode> node)
    : node_(std::move(node)) {}

CommandBuilder&& CommandBuilder::then(CommandBuilder child) {
    merge_child_node(*node_, child.build());
    return std::move(*this);
}

CommandBuilder&& CommandBuilder::desc(std::string description) {
    node_->description = std::move(description);
    return std::move(*this);
}

CommandBuilder&& CommandBuilder::executes(CommandHandler handler) {
    node_->action = std::move(handler);
    return std::move(*this);
}

CommandBuilder&& CommandBuilder::protect(bool enabled) {
    node_->protected_node = enabled;
    return std::move(*this);
}

CommandBuilder&& CommandBuilder::hide_in_help(bool hidden) {
    node_->hidden_in_help = hidden;
    return std::move(*this);
}

CommandBuilder&& CommandBuilder::with_default(ArgValue value, std::string display) {
    if (node_->arg_spec) {
        node_->arg_spec->default_value = std::move(value);
        node_->arg_spec->default_display = std::move(display);
    }
    return std::move(*this);
}

std::unique_ptr<CommandNode> CommandBuilder::build() {
    return std::move(node_);
}

CommandBuilder literal(std::string name) {
    auto node = std::make_unique<CommandNode>();
    node->name = std::move(name);
    return CommandBuilder(std::move(node));
}

CommandBuilder arg_int(std::string name,
                       std::optional<std::int64_t> min,
                       std::optional<std::int64_t> max) {
    auto node = std::make_unique<CommandNode>();
    ArgSpec spec;
    spec.name = std::move(name);
    spec.type = ArgType::Int;
    spec.int_min = min;
    spec.int_max = max;
    node->arg_spec = std::move(spec);
    return CommandBuilder(std::move(node));
}

CommandBuilder arg_double(std::string name,
                          std::optional<double> min,
                          std::optional<double> max) {
    auto node = std::make_unique<CommandNode>();
    ArgSpec spec;
    spec.name = std::move(name);
    spec.type = ArgType::Double;
    spec.double_min = min;
    spec.double_max = max;
    node->arg_spec = std::move(spec);
    return CommandBuilder(std::move(node));
}

CommandBuilder arg_bool(std::string name) {
    auto node = std::make_unique<CommandNode>();
    ArgSpec spec;
    spec.name = std::move(name);
    spec.type = ArgType::Bool;
    node->arg_spec = std::move(spec);
    return CommandBuilder(std::move(node));
}

CommandBuilder arg_string(std::string name, Suggester suggester) {
    auto node = std::make_unique<CommandNode>();
    ArgSpec spec;
    spec.name = std::move(name);
    spec.type = ArgType::String;
    spec.custom_suggester = std::move(suggester);
    node->arg_spec = std::move(spec);
    return CommandBuilder(std::move(node));
}

CommandBuilder arg_enum(std::string name, std::vector<std::string> values) {
    auto node = std::make_unique<CommandNode>();
    ArgSpec spec;
    spec.name = std::move(name);
    spec.type = ArgType::Enum;
    spec.enum_values = std::move(values);
    node->arg_spec = std::move(spec);
    return CommandBuilder(std::move(node));
}

CommandBuilder arg_greedy(std::string name) {
    auto node = std::make_unique<CommandNode>();
    ArgSpec spec;
    spec.name = std::move(name);
    spec.type = ArgType::GreedyString;
    node->arg_spec = std::move(spec);
    return CommandBuilder(std::move(node));
}

bool Command_Tree::add(CommandBuilder builder) {
    return merge_child_node(root_, builder.build());
}

ParseResult Command_Tree::run_pipeline(std::string_view input,
                                       std::size_t cursor,
                                       bool need_spans,
                                       bool need_suggestions,
                                       bool need_context) const {
    ParseResult result;
    const std::vector<Token> tokens = tokenize(input);

    CursorTarget target;
    if (need_suggestions) {
        target = resolve_cursor_target(input, tokens, cursor);
    }

    if (tokens.empty()) {
        if (need_suggestions) {
            collect_suggestions(root_, target.query, target.replace_start, target.replace_end, result.suggestions);
        }
        result.error_message = "Empty command";
        result.error_pos = 0;
        return result;
    }

    if (need_spans) {
        result.spans.reserve(tokens.size());
    }

    const CommandNode* cur = &root_;
    std::size_t arg_depth = 0;
    bool suggestions_collected = false;

    for (std::size_t idx = 0; idx < tokens.size(); ++idx) {
        if (need_suggestions && !suggestions_collected && idx == target.token_index) {
            collect_suggestions(*cur, target.query, target.replace_start, target.replace_end, result.suggestions);
            suggestions_collected = true;
            if (!need_spans && !need_context) {
                return result;
            }
        }

        const Token& tok = tokens[idx];

        if (tok.unclosed_quote) {
            if (need_spans) {
                result.spans.push_back({tok.start, tok.end, HighlightKind::Error});
            }
            result.error_message = "Unclosed quote";
            result.error_pos = tok.start;
            return result;
        }

        const std::string_view tok_val = tok.value();
        if (auto it = cur->literals.find(tok_val); it != cur->literals.end()) {
            if (need_spans) {
                result.spans.push_back({tok.start, tok.end, HighlightKind::Literal});
            }
            cur = it->second.get();
            continue;
        }

        const CommandNode* matched_arg = nullptr;
        std::string first_error;

        for (const auto& arg_node : cur->arguments) {
            const ArgSpec& spec = *arg_node->arg_spec;

            if (spec.type == ArgType::GreedyString) {
                if (need_context) {
                    result.context.set(spec.name, std::string(input.substr(tok.start)));
                }
                if (need_spans) {
                    result.spans.push_back({tok.start, input.size(), arg_color_for_depth(arg_depth)});
                }
                cur = arg_node.get();
                matched_arg = arg_node.get();
                idx = tokens.size();
                break;
            }

            const bool want_err = (need_spans || need_context) && first_error.empty();
            ArgParseResult parsed = parse_argument(spec, tok_val, need_context, want_err);
            if (parsed.ok) {
                if (need_context) {
                    result.context.set(spec.name, std::move(parsed.value));
                }
                if (need_spans) {
                    result.spans.push_back({tok.start, tok.end, arg_color_for_depth(arg_depth)});
                }
                ++arg_depth;
                matched_arg = arg_node.get();
                cur = arg_node.get();
                break;
            } else if (want_err && !parsed.error.empty()) {
                first_error = std::move(parsed.error);
            }
        }

        if (matched_arg) {
            continue;
        }

        if (need_spans) {
            result.spans.push_back({tok.start, tok.end, HighlightKind::Error});
            for (std::size_t rest_i = idx + 1; rest_i < tokens.size(); ++rest_i) {
                result.spans.push_back({tokens[rest_i].start, tokens[rest_i].end, HighlightKind::Error});
            }
        }

        result.error_pos = tok.start;
        if (!first_error.empty()) {
            result.error_message = std::move(first_error);
        } else if (cur == &root_) {
            result.error_message = "Unknown command '" + std::string(tok_val) + "'";
        } else {
            result.error_message = "Unexpected argument '" + std::string(tok_val) + "'";
        }
        return result;
    }

    if (need_suggestions && !suggestions_collected && target.token_index == tokens.size()) {
        collect_suggestions(*cur, target.query, target.replace_start, target.replace_end, result.suggestions);
    }

    if (cur->action) {
        result.ok = true;
        result.matched_node = cur;
    } else {
        result.error_pos = input.size();
        result.error_message = "Incomplete command";
    }

    return result;
}

ParseResult Command_Tree::analyze(std::string_view input, std::size_t cursor) const {
    return run_pipeline(input, cursor, true, true, true);
}

std::vector<Suggestion> Command_Tree::suggest(std::string_view input, std::size_t cursor) const {
    return run_pipeline(input, cursor, false, true, false).suggestions;
}

ParseResult Command_Tree::execute_command(std::string_view input) const {
    ParseResult result = run_pipeline(input, input.size(), false, false, true);
    if (result.ok && result.matched_node && result.matched_node->action) {
        result.matched_node->action(result.context);
    }
    return result;
}

std::vector<CommandInfo> Command_Tree::list_commands() const {
    std::vector<CommandInfo> result;
    std::string prefix_buf;
    collect_commands(root_, prefix_buf, result);
    std::sort(result.begin(), result.end(),
              [](const CommandInfo& a, const CommandInfo& b) {
                  return a.usage < b.usage;
              });
    return result;
}

void Command_Tree::collect_commands(const CommandNode& node,
                                    std::string& prefix_buf,
                                    std::vector<CommandInfo>& out) {
    if (node.action && !node.hidden_in_help) {
        out.push_back(CommandInfo{prefix_buf, node.description});
    }

    const std::size_t base_len = prefix_buf.size();

    for (const auto& [word, child] : node.literals) {
        if (base_len > 0) prefix_buf.push_back(' ');
        prefix_buf.append(word);
        collect_commands(*child, prefix_buf, out);
        prefix_buf.resize(base_len);
    }

    for (const auto& child : node.arguments) {
        if (base_len > 0) prefix_buf.push_back(' ');
        prefix_buf.append(format_arg_usage(*child->arg_spec));
        collect_commands(*child, prefix_buf, out);
        prefix_buf.resize(base_len);
    }
}

bool CompletionSession::tab_next(const Command_Tree& tree, std::string& input, std::size_t& cursor) {
    return step(tree, input, cursor, +1);
}

bool CompletionSession::tab_prev(const Command_Tree& tree, std::string& input, std::size_t& cursor) {
    return step(tree, input, cursor, -1);
}

void CompletionSession::reset() {
    active_ = false;
    candidates_.clear();
    index_ = 0;
    anchor_start_ = 0;
    current_end_ = 0;
    last_input_.clear();
    last_cursor_ = 0;
}

bool CompletionSession::step(const Command_Tree& tree,
                             std::string& input,
                             std::size_t& cursor,
                             int delta) {
    // Auto-reset if caller mutated input or moved cursor without calling reset().
    if (active_ && (input != last_input_ || cursor != last_cursor_ ||
                    anchor_start_ > current_end_ || current_end_ > input.size())) {
        reset();
    }

    if (!active_) {
        candidates_ = tree.suggest(input, cursor);
        std::erase_if(candidates_, [](const Suggestion& s) { return !s.insertable; });
        if (candidates_.empty()) {
            return false;
        }
        anchor_start_ = candidates_[0].replace_start;
        current_end_ = candidates_[0].replace_end;
        index_ = (delta >= 0) ? 0 : (candidates_.size() - 1);
        active_ = true;
        apply_current(input, cursor);
        return true;
    }

    const std::size_t n = candidates_.size();
    index_ = (delta >= 0) ? ((index_ + 1) % n) : ((index_ + n - 1) % n);
    apply_current(input, cursor);
    return true;
}

void CompletionSession::apply_current(std::string& input, std::size_t& cursor) {
    const std::string replacement = quote_if_needed(candidates_[index_].text);
    input.replace(anchor_start_, current_end_ - anchor_start_, replacement);
    current_end_ = anchor_start_ + replacement.size();
    cursor = current_end_;
    last_input_ = input;
    last_cursor_ = cursor;
}

} // namespace crux
