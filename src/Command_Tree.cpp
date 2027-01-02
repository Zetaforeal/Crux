#include "crux/Command_Tree.hpp"
#include "Float_Conv.hpp"
#include "Fuzzy_Simd.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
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
    return detail::format_double_compact(v);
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
            if (!detail::parse_double_strict(text, val)) {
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
    const bool optional = spec.is_optional();
    std::string out;
    out.reserve(spec.name.size() + spec.default_display.size() + 16);
    out.push_back(optional ? '[' : '<');
    if (spec.is_named_option) out.append("--");
    out.append(spec.name);

    switch (spec.type) {
        case ArgType::Int:          out.append(": int"); break;
        case ArgType::Double:       out.append(": double"); break;
        case ArgType::Bool:         out.append(": bool"); break;
        case ArgType::String:       out.append(": string"); break;
        case ArgType::GreedyString: out.append("..."); break;
        case ArgType::Enum:
            out.append(": ");
            for (std::size_t i = 0; i < spec.enum_values.size(); ++i) {
                if (i > 0) out.push_back('|');
                out.append(spec.enum_values[i]);
            }
            break;
    }
    if (optional) {
        out.push_back('=');
        out.append(spec.default_display);
    }
    out.push_back(optional ? ']' : '>');
    return out;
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

    // Fast O(N) subsequence check + tightest lossless window [first_pos, last_pos].
    std::size_t qi = 0;
    std::size_t first_pos = candidate.size();
    for (std::size_t ci = 0; ci < candidate.size() && qi < query.size(); ++ci) {
        if (to_lower_ascii(candidate[ci]) == to_lower_ascii(query[qi])) {
            if (qi == 0) {
                first_pos = ci;
            }
            ++qi;
        }
    }
    if (qi != query.size()) {
        return std::nullopt;
    }

    const char last_q_lo = to_lower_ascii(query.back());
    std::size_t last_pos = candidate.size() - 1;
    while (last_pos > first_pos && to_lower_ascii(candidate[last_pos]) != last_q_lo) {
        --last_pos;
    }

    const std::size_t m = query.size();
    const std::size_t w = last_pos - first_pos + 1;
    constexpr std::size_t kMaxDpWindow = 256;
    constexpr std::size_t kMaxDpWork = 4096;

    if (w <= kMaxDpWindow && m * w <= kMaxDpWork) {
        constexpr int kNegInf = -100000000;
        int dp_a[kMaxDpWindow];
        int dp_b[kMaxDpWindow];
        int* prev_dp = dp_a;
        int* curr_dp = dp_b;

        auto char_bonus = [&](std::size_t ci, std::size_t qidx) noexcept -> int {
            int bonus = 0;
            if (is_word_boundary(candidate, ci)) {
                bonus += 25;
            }
            if (candidate[ci] == query[qidx]) {
                bonus += 2;
            }
            return bonus;
        };

        const char q0_lo = to_lower_ascii(query[0]);
        for (std::size_t j = 0; j < w; ++j) {
            const std::size_t ci = first_pos + j;
            if (to_lower_ascii(candidate[ci]) == q0_lo) {
                const int lead = static_cast<int>(std::min<std::size_t>(ci, 1000));
                prev_dp[j] = char_bonus(ci, 0) - lead;
            } else {
                prev_dp[j] = kNegInf;
            }
        }

        for (std::size_t i = 1; i < m; ++i) {
            const char qi_lo = to_lower_ascii(query[i]);
            int best_gap = kNegInf;
            for (std::size_t j = 0; j < w; ++j) {
                if (j >= 2 && prev_dp[j - 2] > kNegInf / 2) {
                    const int cand_gap = prev_dp[j - 2] + static_cast<int>(j - 2);
                    if (cand_gap > best_gap) {
                        best_gap = cand_gap;
                    }
                }
                const std::size_t ci = first_pos + j;
                if (j < i || to_lower_ascii(candidate[ci]) != qi_lo) {
                    curr_dp[j] = kNegInf;
                    continue;
                }
                int best = kNegInf;
                if (prev_dp[j - 1] > kNegInf / 2) {
                    best = prev_dp[j - 1] + 15;
                }
                if (best_gap > kNegInf / 2) {
                    const int via_gap = best_gap - static_cast<int>(j - 1);
                    if (via_gap > best) {
                        best = via_gap;
                    }
                }
                curr_dp[j] = (best > kNegInf / 2) ? (best + char_bonus(ci, i)) : kNegInf;
            }
            std::swap(prev_dp, curr_dp);
        }

        int best_total = kNegInf;
        for (std::size_t j = m - 1; j < w; ++j) {
            if (prev_dp[j] > best_total) {
                best_total = prev_dp[j];
            }
        }
        return (best_total > kNegInf / 2) ? std::optional<int>(best_total) : std::nullopt;
    }

    // Greedy fallback for unusually long candidates/queries.
    int score = 0;
    qi = 0;
    std::optional<std::size_t> prev_match;
    for (std::size_t ci = first_pos; ci <= last_pos && qi < m; ++ci) {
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
    return score;
}

void collect_arg_value_suggestions(const ArgSpec& spec,
                                   const std::string& desc,
                                   std::string_view query,
                                   std::size_t replace_start,
                                   std::size_t replace_end,
                                   std::vector<Suggestion>& out) {
    auto try_add = [&](std::string_view text) {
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

    if (spec.custom_suggester) {
        for (const auto& cand : spec.custom_suggester(query)) {
            try_add(cand);
        }
    } else if (spec.type == ArgType::Enum) {
        for (const auto& val : spec.enum_values) {
            try_add(val);
        }
    } else if (spec.type == ArgType::Bool) {
        try_add("true");
        try_add("false");
    } else if (query.empty()) {
        std::string text = (spec.is_named_option && !desc.empty()) ? desc : format_arg_usage(spec);
        out.push_back(Suggestion{
            std::move(text),
            desc,
            replace_start,
            replace_end,
            -1000,
            false,
        });
    }
}

class SeenBits {
public:
    explicit SeenBits(std::size_t count) : count_(count) {
        if (count > 64) {
            overflow_.assign(count, false);
        }
    }

    bool test(std::size_t idx) const noexcept {
        if (idx >= count_) return false;
        if (overflow_.empty()) return (mask_ & (std::uint64_t{1} << idx)) != 0;
        return overflow_[idx];
    }

    void set(std::size_t idx) noexcept {
        if (idx >= count_) return;
        if (overflow_.empty()) {
            mask_ |= (std::uint64_t{1} << idx);
        } else {
            overflow_[idx] = true;
        }
    }

private:
    std::size_t count_ = 0;
    std::uint64_t mask_ = 0;
    std::vector<bool> overflow_;
};

void sort_suggestions(std::vector<Suggestion>& out) {
    std::sort(out.begin(), out.end(),
              [](const Suggestion& a, const Suggestion& b) {
                  if (a.insertable != b.insertable) return a.insertable > b.insertable;
                  if (a.score != b.score) return a.score > b.score;
                  if (a.text.size() != b.text.size()) return a.text.size() < b.text.size();
                  return a.text < b.text;
              });
}

void append_option_suggestions(const CommandNode& node,
                               const SeenBits* seen,
                               std::string_view query,
                               std::size_t replace_start,
                               std::size_t replace_end,
                               std::vector<Suggestion>& out) {
    out.reserve(out.size() + node.options.size());
    std::string flag;
    for (std::size_t k = 0; k < node.options.size(); ++k) {
        if (seen && seen->test(k)) continue;
        const ArgSpec& opt = node.options[k];
        flag.clear();
        flag.append("--");
        flag.append(opt.name);
        if (auto sc = fuzzy_score(flag, query)) {
            out.push_back(Suggestion{
                flag,
                format_arg_usage(opt),
                replace_start,
                replace_end,
                *sc,
                true,
            });
        }
    }
}

void collect_option_suggestions(const CommandNode& node,
                                const SeenBits& seen,
                                std::string_view query,
                                std::size_t replace_start,
                                std::size_t replace_end,
                                std::vector<Suggestion>& out) {
    append_option_suggestions(node, &seen, query, replace_start, replace_end, out);
    sort_suggestions(out);
}

void append_literal_index(CommandNode& parent, std::string_view name, const CommandNode* child) {
    auto& idx = parent.literal_index;
    constexpr std::size_t kU32Max = std::numeric_limits<std::uint32_t>::max();
    if (name.size() > kU32Max || idx.orig_arena.size() > kU32Max - name.size() || idx.masks.size() >= kU32Max) {
        throw std::length_error("LiteralIndex capacity exceeded");
    }
    const std::uint32_t off = static_cast<std::uint32_t>(idx.orig_arena.size());
    const std::uint32_t len = static_cast<std::uint32_t>(name.size());
    idx.masks.push_back(detail::compute_char_mask(name));
    idx.offsets.push_back(off);
    idx.lengths.push_back(len);
    idx.orig_arena.insert(idx.orig_arena.end(), name.begin(), name.end());
    const std::size_t old_sz = idx.lower_arena.size();
    idx.lower_arena.resize(old_sz + len);
    char* dst = idx.lower_arena.data() + old_sz;
    for (std::size_t i = 0; i < len; ++i) {
        dst[i] = detail::to_lower_fast(name[i]);
    }
    idx.nodes.push_back(child);
}

void rebuild_literal_index(CommandNode& parent) {
    auto& idx = parent.literal_index;
    idx.masks.clear();
    idx.offsets.clear();
    idx.lengths.clear();
    idx.orig_arena.clear();
    idx.lower_arena.clear();
    idx.nodes.clear();
    idx.masks.reserve(parent.literals.size());
    idx.offsets.reserve(parent.literals.size());
    idx.lengths.reserve(parent.literals.size());
    idx.nodes.reserve(parent.literals.size());
    for (const auto& [word, child] : parent.literals) {
        append_literal_index(parent, word, child.get());
    }
}

void collect_suggestions(const CommandNode& node,
                         std::string_view query,
                         std::size_t replace_start,
                         std::size_t replace_end,
                         std::vector<Suggestion>& out) {
    const auto& lidx = node.literal_index;
    const std::size_t lit_n = lidx.nodes.size();
    out.reserve(out.size() + std::min<std::size_t>(lit_n, 64) + node.arguments.size() * 2 + node.options.size());

    if (query.empty()) {
        for (std::size_t k = 0; k < lit_n; ++k) {
            const std::string_view word(lidx.orig_arena.data() + lidx.offsets[k], lidx.lengths[k]);
            out.push_back(Suggestion{
                std::string(word),
                lidx.nodes[k]->description,
                replace_start,
                replace_end,
                0,
                true,
            });
        }
    } else if (lit_n > 0) {
        const std::uint64_t qmask = detail::compute_char_mask(query);

        // Zero-allocation stack buffer for common command counts (<= 512 per level).
        constexpr std::size_t kStackSurv = 512;
        std::uint32_t stack_surv[kStackSurv];
        std::vector<std::uint32_t> heap_surv;
        std::uint32_t* surv_ptr = stack_surv;
        if (lit_n > kStackSurv) {
            heap_surv.resize(lit_n);
            surv_ptr = heap_surv.data();
        }

        const std::size_t surv_n = detail::prefilter_masks(lidx.masks.data(), lit_n, qmask, surv_ptr);
        if (surv_n > 0) {
        char qlo_stack[detail::kSimdMaxQueryLen];
        std::string qlo_heap;
        std::string_view query_lo;
        if (query.size() <= detail::kSimdMaxQueryLen) {
            for (std::size_t i = 0; i < query.size(); ++i) {
                qlo_stack[i] = detail::to_lower_fast(query[i]);
            }
            query_lo = std::string_view(qlo_stack, query.size());
        } else {
            qlo_heap.resize(query.size());
            for (std::size_t i = 0; i < query.size(); ++i) {
                qlo_heap[i] = detail::to_lower_fast(query[i]);
            }
            query_lo = qlo_heap;
        }

        const std::size_t simd_lanes = detail::simd_lane_width();
        const bool can_simd_query = (simd_lanes > 0 && query.size() <= detail::kSimdMaxQueryLen);

        std::uint32_t batch_idx[16];
        std::string_view batch_orig[16];
        std::string_view batch_lower[16];
        std::size_t batch_n = 0;

        auto flush_simd_batch = [&]() {
            if (batch_n == 0) return;
            if (batch_n == 1) {
                const std::uint32_t k = batch_idx[0];
                if (auto sc = fuzzy_score(batch_orig[0], query)) {
                    out.push_back(Suggestion{
                        std::string(batch_orig[0]),
                        lidx.nodes[k]->description,
                        replace_start,
                        replace_end,
                        *sc,
                        true,
                    });
                }
                batch_n = 0;
                return;
            }
            std::int16_t scores[16];
            detail::score_simd_chunk(batch_orig, batch_lower, batch_n, query, scores);
            for (std::size_t b = 0; b < batch_n; ++b) {
                if (scores[b] > detail::kHalfNegInf16) {
                    const std::uint32_t k = batch_idx[b];
                    out.push_back(Suggestion{
                        std::string(batch_orig[b]),
                        lidx.nodes[k]->description,
                        replace_start,
                        replace_end,
                        static_cast<int>(scores[b]),
                        true,
                    });
                }
            }
            batch_n = 0;
        };

        for (std::size_t s = 0; s < surv_n; ++s) {
            const std::uint32_t k = surv_ptr[s];
            const std::uint32_t len = lidx.lengths[k];
            if (query.size() > len) {
                continue;
            }
            const std::uint32_t off = lidx.offsets[k];
            const std::string_view orig(lidx.orig_arena.data() + off, len);
            const std::string_view lower(lidx.lower_arena.data() + off, len);

            if (auto psc = detail::try_prefix_score(orig, lower, query, query_lo)) {
                out.push_back(Suggestion{
                    std::string(orig),
                    lidx.nodes[k]->description,
                    replace_start,
                    replace_end,
                    *psc,
                    true,
                });
                continue;
            }

            if (can_simd_query && len <= detail::kSimdMaxCandLen) {
                batch_idx[batch_n] = k;
                batch_orig[batch_n] = orig;
                batch_lower[batch_n] = lower;
                ++batch_n;
                if (batch_n == simd_lanes) {
                    flush_simd_batch();
                }
            } else {
                if (auto sc = fuzzy_score(orig, query)) {
                    out.push_back(Suggestion{
                        std::string(orig),
                        lidx.nodes[k]->description,
                        replace_start,
                        replace_end,
                        *sc,
                        true,
                    });
                }
            }
        }
        flush_simd_batch();
        }
    }

    for (const auto& child : node.arguments) {
        collect_arg_value_suggestions(*child->arg_spec, child->description, query,
                                      replace_start, replace_end, out);
    }

    append_option_suggestions(node, nullptr, query, replace_start, replace_end, out);
    sort_suggestions(out);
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
            existing.options = std::move(incoming->options);
        } else if (!incoming->options.empty()) {
            existing.options = std::move(incoming->options);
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
        const CommandNode* raw_child = child.get();
        parent.literals.emplace(std::move(key), std::move(child));
        append_literal_index(parent, raw_child->name, raw_child);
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
    for (auto& [k, v] : args_) {
        if (k == name) {
            v = std::move(value);
            return;
        }
    }
    args_.emplace_back(std::string(name), std::move(value));
}

bool CommandContext::try_set(std::string_view name, const ArgValue& value) {
    for (const auto& [k, _] : args_) {
        if (k == name) {
            return false;
        }
    }
    args_.emplace_back(std::string(name), value);
    return true;
}

bool CommandContext::has(std::string_view name) const {
    for (const auto& [k, _] : args_) {
        if (k == name) return true;
    }
    return false;
}

std::int64_t CommandContext::get_int(std::string_view name) const {
    for (const auto& [k, v] : args_) {
        if (k == name) return std::get<std::int64_t>(v);
    }
    throw std::out_of_range("Missing argument: " + std::string(name));
}

double CommandContext::get_double(std::string_view name) const {
    for (const auto& [k, v] : args_) {
        if (k == name) return std::get<double>(v);
    }
    throw std::out_of_range("Missing argument: " + std::string(name));
}

bool CommandContext::get_bool(std::string_view name) const {
    for (const auto& [k, v] : args_) {
        if (k == name) return std::get<bool>(v);
    }
    throw std::out_of_range("Missing argument: " + std::string(name));
}

const std::string& CommandContext::get_string(std::string_view name) const {
    for (const auto& [k, v] : args_) {
        if (k == name) return std::get<std::string>(v);
    }
    throw std::out_of_range("Missing argument: " + std::string(name));
}

bool CommandContext::try_get_int(std::string_view name, std::int64_t& out) const noexcept {
    for (const auto& [k, v] : args_) {
        if (k == name) {
            if (const auto* p = std::get_if<std::int64_t>(&v)) {
                out = *p;
                return true;
            }
            return false;
        }
    }
    return false;
}

bool CommandContext::try_get_double(std::string_view name, double& out) const noexcept {
    for (const auto& [k, v] : args_) {
        if (k == name) {
            if (const auto* p = std::get_if<double>(&v)) {
                out = *p;
                return true;
            }
            return false;
        }
    }
    return false;
}

bool CommandContext::try_get_bool(std::string_view name, bool& out) const noexcept {
    for (const auto& [k, v] : args_) {
        if (k == name) {
            if (const auto* p = std::get_if<bool>(&v)) {
                out = *p;
                return true;
            }
            return false;
        }
    }
    return false;
}

const std::string* CommandContext::try_get_string(std::string_view name) const noexcept {
    for (const auto& [k, v] : args_) {
        if (k == name) return std::get_if<std::string>(&v);
    }
    return nullptr;
}

CommandBuilder::CommandBuilder(std::unique_ptr<CommandNode> node)
    : node_(std::move(node)) {}

CommandBuilder&& CommandBuilder::then(CommandBuilder child) {
    if (node_) {
        merge_child_node(*node_, child.build());
    }
    return std::move(*this);
}

CommandBuilder&& CommandBuilder::desc(std::string description) {
    if (node_) {
        node_->description = std::move(description);
    }
    return std::move(*this);
}

CommandBuilder&& CommandBuilder::executes(CommandHandler handler) {
    if (node_) {
        node_->action = std::move(handler);
    }
    return std::move(*this);
}

CommandBuilder&& CommandBuilder::protect(bool enabled) {
    if (node_) {
        node_->protected_node = enabled;
    }
    return std::move(*this);
}

CommandBuilder&& CommandBuilder::hide_in_help(bool hidden) {
    if (node_) {
        node_->hidden_in_help = hidden;
    }
    return std::move(*this);
}

CommandBuilder&& CommandBuilder::with_default(ArgValue value, std::string display) {
    if (node_ && node_->arg_spec) {
        node_->arg_spec->default_value = std::move(value);
        node_->arg_spec->default_display = std::move(display);
    }
    return std::move(*this);
}

CommandBuilder&& CommandBuilder::option(ArgSpec spec) {
    if (!node_ || spec.name.empty()) {
        return std::move(*this);
    }
    spec.is_named_option = true;
    for (auto& existing : node_->options) {
        if (existing.name == spec.name) {
            existing = std::move(spec);
            return std::move(*this);
        }
    }
    node_->options.push_back(std::move(spec));
    return std::move(*this);
}

CommandBuilder&& CommandBuilder::options(std::vector<ArgSpec> specs) {
    if (!node_) {
        return std::move(*this);
    }
    node_->options.reserve(node_->options.size() + specs.size());
    for (auto& spec : specs) {
        option(std::move(spec));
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

bool Command_Tree::remove_protected_top_level(std::string_view name) {
    auto it = root_.literals.find(name);
    if (it == root_.literals.end() || !it->second || !it->second->protected_node) {
        return false;
    }
    root_.literals.erase(it);
    rebuild_literal_index(root_);
    return true;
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

        auto mark_error_tail = [&](std::size_t from) {
            if (!need_spans) return;
            for (std::size_t r = from; r < tokens.size(); ++r) {
                result.spans.push_back({tokens[r].start, tokens[r].end, HighlightKind::Error});
            }
        };
        auto fail_unclosed_quote = [&](const Token& t) -> ParseResult {
            if (need_spans) {
                result.spans.push_back({t.start, t.end, HighlightKind::Error});
            }
            result.error_message = "Unclosed quote";
            result.error_pos = t.start;
            return std::move(result);
        };

        const Token& tok = tokens[idx];

        if (tok.unclosed_quote) {
            return fail_unclosed_quote(tok);
        }

        const std::string_view tok_val = tok.value();
        if (auto it = cur->literals.find(tok_val); it != cur->literals.end()) {
            if (need_spans) {
                result.spans.push_back({tok.start, tok.end, HighlightKind::Literal});
            }
            cur = it->second.get();
            continue;
        }

        // Named options (--flag value) in any order; checked before positional args so
        // optional positional strings do not swallow unquoted --flags.
        if (!tok.quoted && !cur->options.empty() && tok_val.starts_with("--")) {
            SeenBits seen_opts(cur->options.size());
            for (std::size_t oidx = idx; oidx < tokens.size();) {
                if (need_suggestions && !suggestions_collected && oidx == target.token_index) {
                    collect_option_suggestions(*cur, seen_opts, target.query,
                                               target.replace_start, target.replace_end,
                                               result.suggestions);
                    suggestions_collected = true;
                    if (!need_spans && !need_context) {
                        return result;
                    }
                }

                const Token& flag_tok = tokens[oidx];
                if (flag_tok.unclosed_quote) {
                    return fail_unclosed_quote(flag_tok);
                }

                const std::string_view flag_val = flag_tok.value();
                std::size_t match_k = cur->options.size();
                if (!flag_tok.quoted && flag_val.starts_with("--")) {
                    const std::string_view opt_name = flag_val.substr(2);
                    for (std::size_t k = 0; k < cur->options.size(); ++k) {
                        if (cur->options[k].name == opt_name) {
                            match_k = k;
                            break;
                        }
                    }
                }

                if (match_k == cur->options.size()) {
                    mark_error_tail(oidx);
                    result.error_pos = flag_tok.start;
                    result.error_message = "Unknown option '" + std::string(flag_val) + "'";
                    return result;
                }

                if (seen_opts.test(match_k)) {
                    mark_error_tail(oidx);
                    result.error_pos = flag_tok.start;
                    result.error_message = "Duplicate option '" + std::string(flag_val) + "'";
                    return result;
                }

                seen_opts.set(match_k);
                if (need_spans) {
                    result.spans.push_back({flag_tok.start, flag_tok.end, HighlightKind::Literal});
                }

                const ArgSpec& spec = cur->options[match_k];
                const std::size_t vidx = oidx + 1;

                if (need_suggestions && !suggestions_collected && vidx == target.token_index) {
                    collect_arg_value_suggestions(spec, format_arg_usage(spec), target.query,
                                                  target.replace_start, target.replace_end,
                                                  result.suggestions);
                    sort_suggestions(result.suggestions);
                    suggestions_collected = true;
                    if (!need_spans && !need_context) {
                        return result;
                    }
                }

                if (vidx >= tokens.size()) {
                    result.error_pos = input.size();
                    result.error_message = "Missing value for '--" + spec.name + "'";
                    return result;
                }

                const Token& val_tok = tokens[vidx];
                if (val_tok.unclosed_quote) {
                    return fail_unclosed_quote(val_tok);
                }

                const bool want_err = (need_spans || need_context);
                ArgParseResult parsed = parse_argument(spec, val_tok.value(), need_context, want_err);
                if (!parsed.ok) {
                    mark_error_tail(vidx);
                    result.error_pos = val_tok.start;
                    result.error_message = std::move(parsed.error);
                    return result;
                }

                if (need_context) {
                    result.context.set(spec.name, std::move(parsed.value));
                }
                if (need_spans) {
                    result.spans.push_back({val_tok.start, val_tok.end, arg_color_for_depth(arg_depth)});
                }
                ++arg_depth;
                oidx = vidx + 1;
            }

            if (need_suggestions && !suggestions_collected && target.token_index == tokens.size()) {
                collect_option_suggestions(*cur, seen_opts, target.query,
                                           target.replace_start, target.replace_end,
                                           result.suggestions);
                suggestions_collected = true;
            }
            break;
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

        mark_error_tail(idx);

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
        if (need_context && !cur->options.empty()) {
            for (const auto& opt : cur->options) {
                if (opt.is_optional()) {
                    result.context.try_set(opt.name, *opt.default_value);
                } else if (!result.context.has(opt.name)) {
                    result.error_pos = input.size();
                    result.error_message = "Missing required option '--" + opt.name + "'";
                    return result;
                }
            }
        }
        result.ok = true;
        result.matched_node = cur;
    } else {
        result.error_pos = input.size();
        result.error_message = "Incomplete command";
    }

    return result;
}

ParseResult Command_Tree::analyze(std::string_view input,
                                  std::size_t cursor,
                                  bool need_context) const {
    return run_pipeline(input, cursor, true, true, need_context);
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
        std::string usage = prefix_buf;
        for (const auto& opt : node.options) {
            if (!usage.empty()) usage.push_back(' ');
            usage += format_arg_usage(opt);
        }
        out.push_back(CommandInfo{std::move(usage), node.description});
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
        // sort_suggestions places all insertable candidates first.
        auto first_non_insertable = std::partition_point(
            candidates_.begin(), candidates_.end(),
            [](const Suggestion& s) { return s.insertable; });
        candidates_.erase(first_non_insertable, candidates_.end());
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
