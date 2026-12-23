#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace crux {

enum class ArgType {
    Int,
    Double,
    Bool,
    String,
    Enum,
    GreedyString,
};

using ArgValue = std::variant<std::int64_t, double, bool, std::string>;
using Suggester = std::function<std::vector<std::string>(const std::string& prefix)>;

struct ArgSpec {
    std::string name;
    ArgType type = ArgType::String;
    std::optional<std::int64_t> int_min;
    std::optional<std::int64_t> int_max;
    std::optional<double> double_min;
    std::optional<double> double_max;
    std::vector<std::string> enum_values;
    Suggester custom_suggester;
};

class CommandContext {
public:
    void set(const std::string& name, ArgValue value);
    bool has(const std::string& name) const;

    std::int64_t get_int(const std::string& name) const;
    double get_double(const std::string& name) const;
    bool get_bool(const std::string& name) const;
    const std::string& get_string(const std::string& name) const;

private:
    std::unordered_map<std::string, ArgValue> args_;
};

using CommandHandler = std::function<void(const CommandContext&)>;

enum class HighlightKind {
    Literal,
    Arg0,
    Arg1,
    Arg2,
    Arg3,
    Error,
};

struct HighlightSpan {
    std::size_t start = 0;
    std::size_t end = 0;
    HighlightKind kind = HighlightKind::Literal;
};

struct Suggestion {
    std::string text;
    std::string description;
    std::size_t replace_start = 0;
    std::size_t replace_end = 0;
    int score = 0;
    bool insertable = true;
};

struct CommandInfo {
    std::string usage;
    std::string description;
};

struct CommandNode {
    std::string name;
    std::string description;
    std::optional<ArgSpec> arg_spec;
    CommandHandler action;
    std::unordered_map<std::string, std::unique_ptr<CommandNode>> literals;
    std::vector<std::unique_ptr<CommandNode>> arguments;

    bool is_argument() const { return arg_spec.has_value(); }
};

struct ParseResult {
    bool ok = false;
    std::string error_message;
    std::size_t error_pos = 0;
    std::vector<HighlightSpan> spans;
    std::vector<Suggestion> suggestions;
    CommandContext context;
    const CommandNode* matched_node = nullptr;
};

class CommandBuilder {
public:
    explicit CommandBuilder(std::unique_ptr<CommandNode> node);

    CommandBuilder&& then(CommandBuilder child);
    CommandBuilder&& desc(std::string description);
    CommandBuilder&& executes(CommandHandler handler);

    std::unique_ptr<CommandNode> build();

private:
    std::unique_ptr<CommandNode> node_;
};

CommandBuilder literal(std::string name);
CommandBuilder arg_int(std::string name,
                       std::optional<std::int64_t> min = std::nullopt,
                       std::optional<std::int64_t> max = std::nullopt);
CommandBuilder arg_double(std::string name,
                          std::optional<double> min = std::nullopt,
                          std::optional<double> max = std::nullopt);
CommandBuilder arg_bool(std::string name);
CommandBuilder arg_string(std::string name, Suggester suggester = nullptr);
CommandBuilder arg_enum(std::string name, std::vector<std::string> values);
CommandBuilder arg_greedy(std::string name);

class Command_Tree {
public:
    void add(CommandBuilder builder);
    ParseResult analyze(const std::string& input,
                        std::size_t cursor = std::string::npos) const;
    ParseResult execute_command(const std::string& input) const;
    std::vector<CommandInfo> list_commands() const;

private:
    CommandNode root_;

    static void merge_node(CommandNode& parent, std::unique_ptr<CommandNode> child);
    static void collect_commands(const CommandNode& node,
                                 const std::string& prefix,
                                 std::vector<CommandInfo>& out);
};

class CompletionSession {
public:
    bool tab_next(const Command_Tree& tree, std::string& input, std::size_t& cursor);
    bool tab_prev(const Command_Tree& tree, std::string& input, std::size_t& cursor);
    void reset();

    bool is_active() const { return active_; }
    std::size_t active_index() const { return index_; }
    const std::vector<Suggestion>& candidates() const { return candidates_; }

private:
    bool step(const Command_Tree& tree, std::string& input, std::size_t& cursor, int delta);
    void apply_current(std::string& input, std::size_t& cursor);

    bool active_ = false;
    std::vector<Suggestion> candidates_;
    std::size_t index_ = 0;
    std::size_t anchor_start_ = 0;
    std::size_t current_end_ = 0;
};

} // namespace crux
