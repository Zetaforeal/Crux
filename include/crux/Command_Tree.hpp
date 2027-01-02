#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace crux {

struct StringHash {
    using is_transparent = void;

    std::size_t operator()(std::string_view sv) const noexcept {
        return std::hash<std::string_view>{}(sv);
    }
    std::size_t operator()(const std::string& s) const noexcept {
        return std::hash<std::string_view>{}(s);
    }
    std::size_t operator()(const char* s) const noexcept {
        return std::hash<std::string_view>{}(s);
    }
};

template <typename V>
using StringMap = std::unordered_map<std::string, V, StringHash, std::equal_to<>>;

enum class ArgType {
    Int,
    Double,
    Bool,
    String,
    Enum,
    GreedyString,
};

using ArgValue = std::variant<std::int64_t, double, bool, std::string>;
using Suggester = std::function<std::vector<std::string>(std::string_view prefix)>;

struct ArgSpec {
    std::string name;
    ArgType type = ArgType::String;
    std::optional<std::int64_t> int_min;
    std::optional<std::int64_t> int_max;
    std::optional<double> double_min;
    std::optional<double> double_max;
    std::vector<std::string> enum_values;
    Suggester custom_suggester;
    std::optional<ArgValue> default_value;
    std::string default_display;
    bool is_named_option = false;

    bool is_optional() const noexcept { return default_value.has_value(); }
};

class CommandContext {
public:
    void set(std::string_view name, ArgValue value);
    bool try_set(std::string_view name, const ArgValue& value);
    bool has(std::string_view name) const;

    std::int64_t get_int(std::string_view name) const;
    double get_double(std::string_view name) const;
    bool get_bool(std::string_view name) const;
    const std::string& get_string(std::string_view name) const;

    bool try_get_int(std::string_view name, std::int64_t& out) const noexcept;
    bool try_get_double(std::string_view name, double& out) const noexcept;
    bool try_get_bool(std::string_view name, bool& out) const noexcept;
    const std::string* try_get_string(std::string_view name) const noexcept;

private:
    std::vector<std::pair<std::string, ArgValue>> args_;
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

struct CommandNode;

// Contiguous Structure-of-Arrays (SoA) literal index for SIMD bitmask prefiltering
// and cache-local inter-sequence SIMD Smith-Waterman fuzzy matching.
struct LiteralIndex {
    std::vector<std::uint64_t> masks;
    std::vector<std::uint32_t> offsets;
    std::vector<std::uint32_t> lengths;
    std::vector<char> orig_arena;
    std::vector<char> lower_arena;
    std::vector<const CommandNode*> nodes;
};

struct CommandNode {
    std::string name;
    std::string description;
    std::optional<ArgSpec> arg_spec;
    CommandHandler action;
    bool protected_node = false;
    bool hidden_in_help = false;
    StringMap<std::unique_ptr<CommandNode>> literals;
    LiteralIndex literal_index;
    std::vector<std::unique_ptr<CommandNode>> arguments;
    std::vector<ArgSpec> options;

    bool is_argument() const noexcept { return arg_spec.has_value(); }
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
    CommandBuilder&& protect(bool enabled = true);
    CommandBuilder&& hide_in_help(bool hidden = true);
    CommandBuilder&& with_default(ArgValue value, std::string display);
    CommandBuilder&& option(ArgSpec spec);
    CommandBuilder&& options(std::vector<ArgSpec> specs);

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
    bool add(CommandBuilder builder);
    bool remove_protected_top_level(std::string_view name);
    ParseResult analyze(std::string_view input,
                        std::size_t cursor = std::string::npos,
                        bool need_context = true) const;
    std::vector<Suggestion> suggest(std::string_view input,
                                    std::size_t cursor = std::string::npos) const;
    ParseResult execute_command(std::string_view input) const;
    std::vector<CommandInfo> list_commands() const;

private:
    ParseResult run_pipeline(std::string_view input,
                             std::size_t cursor,
                             bool need_spans,
                             bool need_suggestions,
                             bool need_context) const;

    static void collect_commands(const CommandNode& node,
                                 std::string& prefix_buf,
                                 std::vector<CommandInfo>& out);

    CommandNode root_;
};

class CompletionSession {
public:
    bool tab_next(const Command_Tree& tree, std::string& input, std::size_t& cursor);
    bool tab_prev(const Command_Tree& tree, std::string& input, std::size_t& cursor);
    void reset();

    bool is_active() const noexcept { return active_; }
    std::size_t active_index() const noexcept { return index_; }
    const std::vector<Suggestion>& candidates() const noexcept { return candidates_; }

private:
    bool step(const Command_Tree& tree, std::string& input, std::size_t& cursor, int delta);
    void apply_current(std::string& input, std::size_t& cursor);

    bool active_ = false;
    std::vector<Suggestion> candidates_;
    std::size_t index_ = 0;
    std::size_t anchor_start_ = 0;
    std::size_t current_end_ = 0;
    std::string last_input_;
    std::size_t last_cursor_ = 0;
};

} // namespace crux
