#include "crux/Command_Tree.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <sstream>
#include <string_view>
#include <utility>

namespace crux {

namespace {

struct Token {
    std::string value;
    std::size_t start = 0;
    std::size_t end = 0;
    bool unclosed_quote = false;
};

struct LexResult {
    std::vector<Token> tokens;
    bool ends_with_space = false;
};

LexResult tokenize(std::string_view input) {
    LexResult res;
    const std::size_t n = input.size();
    std::size_t i = 0;

    while (i < n) {
        while (i < n && std::isspace(static_cast<unsigned char>(input[i]))) {
            ++i;
        }
        if (i >= n) {
            break;
        }

        Token tok;
        tok.start = i;

        if (input[i] == '"') {
            ++i;
            bool closed = false;
            while (i < n) {
                if (input[i] == '\\' && i + 1 < n) {
                    tok.value.push_back(input[i + 1]);
                    i += 2;
                } else if (input[i] == '"') {
                    ++i;
                    closed = true;
                    break;
                } else {
                    tok.value.push_back(input[i]);
                    ++i;
                }
            }
            tok.end = i;
            tok.unclosed_quote = !closed;
        } else {
            while (i < n && !std::isspace(static_cast<unsigned char>(input[i]))) {
                tok.value.push_back(input[i]);
                ++i;
            }
            tok.end = i;
        }

        res.tokens.push_back(std::move(tok));
    }

    if (!input.empty() && std::isspace(static_cast<unsigned char>(input.back()))) {
        res.ends_with_space = true;
    }
    return res;
}

std::string format_double(double v) {
    std::ostringstream oss;
    oss << v;
    return oss.str();
}

struct ArgParseResult {
    bool ok = false;
    ArgValue value;
    std::string error;
};

ArgParseResult parse_argument(const ArgSpec& spec, const std::string& text) {
    switch (spec.type) {
        case ArgType::Int: {
            std::int64_t val = 0;
            const char* begin = text.data();
            const char* end = text.data() + text.size();
            auto [ptr, ec] = std::from_chars(begin, end, val);
            if (ec != std::errc{} || ptr != end) {
                return {false, {}, "Expected integer for <" + spec.name + ">, got '" + text + "'"};
            }
            if (spec.int_min && val < *spec.int_min) {
                return {false, {}, "<" + spec.name + "> must be >= " + std::to_string(*spec.int_min)};
            }
            if (spec.int_max && val > *spec.int_max) {
                return {false, {}, "<" + spec.name + "> must be <= " + std::to_string(*spec.int_max)};
            }
            return {true, val, {}};
        }

        case ArgType::Double: {
            if (text.empty()) {
                return {false, {}, "Expected number for <" + spec.name + ">"};
            }
            errno = 0;
            char* endptr = nullptr;
            double val = std::strtod(text.c_str(), &endptr);
            if (errno == ERANGE || endptr != text.c_str() + text.size()) {
                return {false, {}, "Expected number for <" + spec.name + ">, got '" + text + "'"};
            }
            if (spec.double_min && val < *spec.double_min) {
                return {false, {}, "<" + spec.name + "> must be >= " + format_double(*spec.double_min)};
            }
            if (spec.double_max && val > *spec.double_max) {
                return {false, {}, "<" + spec.name + "> must be <= " + format_double(*spec.double_max)};
            }
            return {true, val, {}};
        }

        case ArgType::Bool: {
            if (text == "true") return {true, true, {}};
            if (text == "false") return {true, false, {}};
            return {false, {}, "Expected 'true' or 'false' for <" + spec.name + ">"};
        }

        case ArgType::Enum: {
            for (const auto& allowed : spec.enum_values) {
                if (text == allowed) {
                    return {true, text, {}};
                }
            }
            return {false, {}, "Invalid value '" + text + "' for <" + spec.name + ">"};
        }

        case ArgType::String:
        case ArgType::GreedyString:
            return {true, text, {}};
    }
    return {false, {}, "Unknown argument type"};
}

std::string format_arg_usage(const ArgSpec& spec) {
    switch (spec.type) {
        case ArgType::Int:          return "<" + spec.name + ": int>";
        case ArgType::Double:       return "<" + spec.name + ": double>";
        case ArgType::Bool:         return "<" + spec.name + ": bool>";
        case ArgType::String:       return "<" + spec.name + ": string>";
        case ArgType::GreedyString: return "<" + spec.name + "...>";
        case ArgType::Enum: {
            std::string s = "<" + spec.name + ": ";
            for (std::size_t i = 0; i < spec.enum_values.size(); ++i) {
                if (i > 0) s += '|';
                s += spec.enum_values[i];
            }
            s += '>';
            return s;
        }
    }
    return "<" + spec.name + ">";
}

HighlightKind arg_color_for_depth(std::size_t depth) {
    switch (depth % 4) {
        case 0: return HighlightKind::Arg0;
        case 1: return HighlightKind::Arg1;
        case 2: return HighlightKind::Arg2;
        default: return HighlightKind::Arg3;
    }
}

char to_lower_ascii(char c) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

bool is_word_boundary(std::string_view text, std::size_t idx) {
    if (idx == 0) return true;
    const char prev = text[idx - 1];
    const char curr = text[idx];
    if (prev == '_' || prev == '-' || prev == '/' || prev == '.') return true;
    return std::islower(static_cast<unsigned char>(prev)) &&
           std::isupper(static_cast<unsigned char>(curr));
}

// Prefix-prioritized case-insensitive fuzzy subsequence scorer.
std::optional<int> fuzzy_score(std::string_view candidate, std::string_view query) {
    if (query.empty()) {
        return 0;
    }
    if (query.size() > candidate.size()) {
        return std::nullopt;
    }

    // Fast path: exact case-insensitive prefix always ranks above non-prefix matches.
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
                    score -= static_cast<int>(ci - *prev_match - 1);
                }
            } else {
                score -= static_cast<int>(ci);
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
                         const std::string& query,
                         std::size_t replace_start,
                         std::size_t replace_end,
                         std::vector<Suggestion>& out) {
    auto try_add = [&](std::string text, const std::string& desc) {
        if (auto sc = fuzzy_score(text, query)) {
            out.push_back(Suggestion{
                std::move(text),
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

void collect_suggestions_at_cursor(const CommandNode& root,
                                   const std::string& input,
                                   std::size_t cursor,
                                   std::vector<Suggestion>& out) {
    const std::size_t clamped = std::min(cursor, input.size());
    const LexResult prefix_lex = tokenize(std::string_view(input).substr(0, clamped));

    if (prefix_lex.tokens.empty()) {
        collect_suggestions(root, "", clamped, clamped, out);
        return;
    }

    // If cursor sits inside a token, extend replace_end to the full token end.
    std::size_t replace_end = clamped;
    if (!prefix_lex.ends_with_space) {
        const LexResult full_lex = tokenize(input);
        const std::size_t last_start = prefix_lex.tokens.back().start;
        for (const auto& t : full_lex.tokens) {
            if (t.start == last_start) {
                replace_end = t.end;
                break;
            }
        }
    }

    const std::size_t complete_count = prefix_lex.ends_with_space
                                           ? prefix_lex.tokens.size()
                                           : prefix_lex.tokens.size() - 1;

    const CommandNode* cur = &root;
    for (std::size_t i = 0; i < complete_count; ++i) {
        const Token& tok = prefix_lex.tokens[i];
        if (tok.unclosed_quote) {
            return;
        }

        if (auto it = cur->literals.find(tok.value); it != cur->literals.end()) {
            cur = it->second.get();
            continue;
        }

        const CommandNode* next_node = nullptr;
        for (const auto& arg_node : cur->arguments) {
            const ArgSpec& spec = *arg_node->arg_spec;
            if (spec.type == ArgType::GreedyString) {
                return;
            }
            if (parse_argument(spec, tok.value).ok) {
                next_node = arg_node.get();
                break;
            }
        }
        if (!next_node) {
            return;
        }
        cur = next_node;
    }

    if (prefix_lex.ends_with_space) {
        collect_suggestions(*cur, "", clamped, clamped, out);
    } else {
        const Token& active_tok = prefix_lex.tokens.back();
        collect_suggestions(*cur, active_tok.value, active_tok.start, replace_end, out);
    }
}

} // namespace

void CommandContext::set(const std::string& name, ArgValue value) {
    args_[name] = std::move(value);
}

bool CommandContext::has(const std::string& name) const {
    return args_.contains(name);
}

std::int64_t CommandContext::get_int(const std::string& name) const {
    return std::get<std::int64_t>(args_.at(name));
}

double CommandContext::get_double(const std::string& name) const {
    return std::get<double>(args_.at(name));
}

bool CommandContext::get_bool(const std::string& name) const {
    return std::get<bool>(args_.at(name));
}

const std::string& CommandContext::get_string(const std::string& name) const {
    return std::get<std::string>(args_.at(name));
}

CommandBuilder::CommandBuilder(std::unique_ptr<CommandNode> node)
    : node_(std::move(node)) {}

CommandBuilder&& CommandBuilder::then(CommandBuilder child) {
    auto child_node = child.build();
    if (child_node->is_argument()) {
        node_->arguments.push_back(std::move(child_node));
    } else {
        std::string key = child_node->name;
        node_->literals[key] = std::move(child_node);
    }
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
    node->name = name;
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
    node->name = name;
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
    node->name = name;
    ArgSpec spec;
    spec.name = std::move(name);
    spec.type = ArgType::Bool;
    node->arg_spec = std::move(spec);
    return CommandBuilder(std::move(node));
}

CommandBuilder arg_string(std::string name, Suggester suggester) {
    auto node = std::make_unique<CommandNode>();
    node->name = name;
    ArgSpec spec;
    spec.name = std::move(name);
    spec.type = ArgType::String;
    spec.custom_suggester = std::move(suggester);
    node->arg_spec = std::move(spec);
    return CommandBuilder(std::move(node));
}

CommandBuilder arg_enum(std::string name, std::vector<std::string> values) {
    auto node = std::make_unique<CommandNode>();
    node->name = name;
    ArgSpec spec;
    spec.name = std::move(name);
    spec.type = ArgType::Enum;
    spec.enum_values = std::move(values);
    node->arg_spec = std::move(spec);
    return CommandBuilder(std::move(node));
}

CommandBuilder arg_greedy(std::string name) {
    auto node = std::make_unique<CommandNode>();
    node->name = name;
    ArgSpec spec;
    spec.name = std::move(name);
    spec.type = ArgType::GreedyString;
    node->arg_spec = std::move(spec);
    return CommandBuilder(std::move(node));
}

void Command_Tree::add(CommandBuilder builder) {
    merge_node(root_, builder.build());
}

void Command_Tree::merge_node(CommandNode& parent, std::unique_ptr<CommandNode> child) {
    if (!child) return;

    if (!child->is_argument()) {
        auto it = parent.literals.find(child->name);
        if (it == parent.literals.end()) {
            std::string key = child->name;
            parent.literals[key] = std::move(child);
            return;
        }
        CommandNode& existing = *it->second;
        if (!child->description.empty()) {
            existing.description = std::move(child->description);
        }
        if (child->action) {
            existing.action = std::move(child->action);
        }
        for (auto& [_, sub] : child->literals) {
            merge_node(existing, std::move(sub));
        }
        for (auto& sub : child->arguments) {
            merge_node(existing, std::move(sub));
        }
    } else {
        parent.arguments.push_back(std::move(child));
    }
}

ParseResult Command_Tree::analyze(const std::string& input, std::size_t cursor) const {
    ParseResult result;
    collect_suggestions_at_cursor(root_, input, cursor, result.suggestions);

    const LexResult lex = tokenize(input);
    if (lex.tokens.empty()) {
        result.error_message = "Empty command";
        result.error_pos = 0;
        return result;
    }

    const CommandNode* cur = &root_;
    std::size_t arg_depth = 0;

    for (std::size_t idx = 0; idx < lex.tokens.size(); ++idx) {
        const Token& tok = lex.tokens[idx];

        if (tok.unclosed_quote) {
            result.spans.push_back({tok.start, tok.end, HighlightKind::Error});
            result.error_message = "Unclosed quote";
            result.error_pos = tok.start;
            return result;
        }

        if (auto it = cur->literals.find(tok.value); it != cur->literals.end()) {
            result.spans.push_back({tok.start, tok.end, HighlightKind::Literal});
            cur = it->second.get();
            continue;
        }

        const CommandNode* matched_arg = nullptr;
        std::string first_error;

        for (const auto& arg_node : cur->arguments) {
            const ArgSpec& spec = *arg_node->arg_spec;

            if (spec.type == ArgType::GreedyString) {
                result.context.set(spec.name, input.substr(tok.start));
                result.spans.push_back({tok.start, input.size(), arg_color_for_depth(arg_depth)});
                cur = arg_node.get();
                matched_arg = arg_node.get();
                idx = lex.tokens.size();
                break;
            }

            ArgParseResult parsed = parse_argument(spec, tok.value);
            if (parsed.ok) {
                result.context.set(spec.name, std::move(parsed.value));
                result.spans.push_back({tok.start, tok.end, arg_color_for_depth(arg_depth)});
                ++arg_depth;
                matched_arg = arg_node.get();
                cur = arg_node.get();
                break;
            } else if (first_error.empty()) {
                first_error = std::move(parsed.error);
            }
        }

        if (matched_arg) {
            continue;
        }

        result.spans.push_back({tok.start, tok.end, HighlightKind::Error});
        for (std::size_t rest_i = idx + 1; rest_i < lex.tokens.size(); ++rest_i) {
            result.spans.push_back({lex.tokens[rest_i].start, lex.tokens[rest_i].end, HighlightKind::Error});
        }

        result.error_pos = tok.start;
        if (!first_error.empty()) {
            result.error_message = std::move(first_error);
        } else if (cur == &root_) {
            result.error_message = "Unknown command '" + tok.value + "'";
        } else {
            result.error_message = "Unexpected argument '" + tok.value + "'";
        }
        return result;
    }

    if (cur->action) {
        result.ok = true;
        result.matched_node = cur;
    } else {
        result.ok = false;
        result.error_pos = input.size();
        result.error_message = "Incomplete command";
    }

    return result;
}

ParseResult Command_Tree::execute_command(const std::string& input) const {
    ParseResult result = analyze(input);
    if (result.ok && result.matched_node && result.matched_node->action) {
        result.matched_node->action(result.context);
    }
    return result;
}

std::vector<CommandInfo> Command_Tree::list_commands() const {
    std::vector<CommandInfo> result;
    collect_commands(root_, "", result);
    std::sort(result.begin(), result.end(),
              [](const CommandInfo& a, const CommandInfo& b) {
                  return a.usage < b.usage;
              });
    return result;
}

void Command_Tree::collect_commands(const CommandNode& node,
                                    const std::string& prefix,
                                    std::vector<CommandInfo>& out) {
    if (node.action) {
        out.push_back(CommandInfo{prefix, node.description});
    }

    for (const auto& [word, child] : node.literals) {
        std::string next = prefix.empty() ? word : (prefix + " " + word);
        collect_commands(*child, next, out);
    }

    for (const auto& child : node.arguments) {
        std::string label = format_arg_usage(*child->arg_spec);
        std::string next = prefix.empty() ? label : (prefix + " " + label);
        collect_commands(*child, next, out);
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
}

bool CompletionSession::step(const Command_Tree& tree,
                             std::string& input,
                             std::size_t& cursor,
                             int delta) {
    if (!active_) {
        ParseResult res = tree.analyze(input, cursor);
        candidates_.clear();
        for (auto& s : res.suggestions) {
            if (s.insertable) {
                candidates_.push_back(std::move(s));
            }
        }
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

    if (candidates_.empty()) {
        reset();
        return false;
    }

    const std::size_t n = candidates_.size();
    index_ = (delta >= 0) ? ((index_ + 1) % n) : ((index_ + n - 1) % n);
    apply_current(input, cursor);
    return true;
}

void CompletionSession::apply_current(std::string& input, std::size_t& cursor) {
    const std::string& replacement = candidates_[index_].text;
    input.replace(anchor_start_, current_end_ - anchor_start_, replacement);
    current_end_ = anchor_start_ + replacement.size();
    cursor = current_end_;
}

} // namespace crux
