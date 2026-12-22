#include "crux/Command_Tree.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <sstream>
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

LexResult tokenize(const std::string& input) {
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

bool starts_with(const std::string& text, const std::string& prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

void collect_suggestions(const CommandNode& node,
                         const std::string& prefix,
                         std::size_t replace_start,
                         std::size_t replace_end,
                         std::vector<Suggestion>& out) {
    for (const auto& [word, child] : node.literals) {
        if (starts_with(word, prefix)) {
            out.push_back(Suggestion{word, child->description, replace_start, replace_end});
        }
    }

    for (const auto& child : node.arguments) {
        const auto& spec = *child->arg_spec;
        if (spec.custom_suggester) {
            for (const auto& cand : spec.custom_suggester(prefix)) {
                if (starts_with(cand, prefix)) {
                    out.push_back(Suggestion{cand, child->description, replace_start, replace_end});
                }
            }
        } else if (spec.type == ArgType::Enum) {
            for (const auto& val : spec.enum_values) {
                if (starts_with(val, prefix)) {
                    out.push_back(Suggestion{val, child->description, replace_start, replace_end});
                }
            }
        } else if (spec.type == ArgType::Bool) {
            for (const char* val : {"true", "false"}) {
                if (starts_with(val, prefix)) {
                    out.push_back(Suggestion{val, child->description, replace_start, replace_end});
                }
            }
        } else if (prefix.empty()) {
            out.push_back(Suggestion{
                format_arg_usage(spec),
                child->description,
                replace_start,
                replace_end,
            });
        }
    }

    std::sort(out.begin(), out.end(),
              [](const Suggestion& a, const Suggestion& b) {
                  return a.text < b.text;
              });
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

ParseResult Command_Tree::analyze(const std::string& input) const {
    ParseResult result;
    const LexResult lex = tokenize(input);

    if (lex.tokens.empty()) {
        collect_suggestions(root_, "", 0, input.size(), result.suggestions);
        result.error_message = "Empty command";
        result.error_pos = 0;
        return result;
    }

    const CommandNode* cur = &root_;
    std::size_t arg_depth = 0;

    for (std::size_t idx = 0; idx < lex.tokens.size(); ++idx) {
        const Token& tok = lex.tokens[idx];
        const bool is_last = (idx + 1 == lex.tokens.size());

        if (tok.unclosed_quote) {
            result.spans.push_back({tok.start, tok.end, HighlightKind::Error});
            result.error_message = "Unclosed quote";
            result.error_pos = tok.start;
            return result;
        }

        if (auto it = cur->literals.find(tok.value); it != cur->literals.end()) {
            result.spans.push_back({tok.start, tok.end, HighlightKind::Literal});
            const CommandNode* parent_node = cur;
            cur = it->second.get();

            if (is_last && !lex.ends_with_space) {
                collect_suggestions(*parent_node, tok.value, tok.start, tok.end, result.suggestions);
            }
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

                if (is_last && !lex.ends_with_space) {
                    collect_suggestions(*cur, tok.value, tok.start, tok.end, result.suggestions);
                }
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

        if (is_last && !lex.ends_with_space) {
            collect_suggestions(*cur, tok.value, tok.start, tok.end, result.suggestions);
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

    if (lex.ends_with_space) {
        collect_suggestions(*cur, "", input.size(), input.size(), result.suggestions);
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

} // namespace crux
