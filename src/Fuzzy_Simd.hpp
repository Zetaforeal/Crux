#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#  include <immintrin.h>
#  define CRUX_SIMD_X86_64 1
#elif defined(__aarch64__) || defined(_M_ARM64)
#  include <arm_neon.h>
#  define CRUX_SIMD_NEON 1
#endif

namespace crux::detail {

inline constexpr std::size_t kSimdMaxCandLen = 64;
inline constexpr std::size_t kSimdMaxQueryLen = 32;
inline constexpr std::int16_t kNegInf16 = -16000;
inline constexpr std::int16_t kHalfNegInf16 = -8000;

inline constexpr char to_lower_fast(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline constexpr bool is_ascii_lower_fast(char c) noexcept {
    return c >= 'a' && c <= 'z';
}

inline constexpr bool is_ascii_upper_fast(char c) noexcept {
    return c >= 'A' && c <= 'Z';
}

// 64-bit case-insensitive character presence bitmask (zero false negatives for subsequence matching).
inline constexpr std::uint64_t char_bit(char raw) noexcept {
    const unsigned char c = static_cast<unsigned char>(to_lower_fast(raw));
    if (c >= 'a' && c <= 'z') return std::uint64_t{1} << (c - 'a');
    if (c >= '0' && c <= '9') return std::uint64_t{1} << (26u + (c - '0'));
    switch (c) {
        case '-': return std::uint64_t{1} << 36u;
        case '_': return std::uint64_t{1} << 37u;
        case '.': return std::uint64_t{1} << 38u;
        case '/': return std::uint64_t{1} << 39u;
        case ':': return std::uint64_t{1} << 40u;
        case ' ': return std::uint64_t{1} << 41u;
        default:
            if (c < 0x80u) {
                return std::uint64_t{1} << (42u + (c % 21u));
            }
            return std::uint64_t{1} << 63u;
    }
}

inline std::uint64_t compute_char_mask(std::string_view s) noexcept {
    std::uint64_t mask = 0;
    for (char c : s) {
        mask |= char_bit(c);
    }
    return mask;
}

inline bool has_avx2_runtime() noexcept {
#if defined(CRUX_SIMD_X86_64) && (defined(__GNUC__) || defined(__clang__))
    static const bool supported = []() noexcept {
        __builtin_cpu_init();
        return __builtin_cpu_supports("avx2") != 0;
    }();
    return supported;
#else
    return false;
#endif
}

// ============================================================================
// 1. SIMD Bitmask Prefilter: filters contiguous uint64_t masks[] into out_indices
// ============================================================================

#if defined(CRUX_SIMD_X86_64) && (defined(__GNUC__) || defined(__clang__))
__attribute__((target("avx2")))
inline std::size_t prefilter_masks_avx2(const std::uint64_t* masks,
                                        std::size_t count,
                                        std::uint64_t qmask,
                                        std::uint32_t* out_indices) noexcept {
    std::size_t out_n = 0;
    const __m256i vq = _mm256_set1_epi64x(static_cast<long long>(qmask));
    std::size_t i = 0;
    // 4x unrolled (16 masks = 128 B = 2 cache lines per iteration) for minimal branch overhead.
    for (; i + 16 <= count; i += 16) {
        const __m256i eq0 = _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(masks + i)), vq), vq);
        const __m256i eq1 = _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(masks + i + 4)), vq), vq);
        const __m256i eq2 = _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(masks + i + 8)), vq), vq);
        const __m256i eq3 = _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(masks + i + 12)), vq), vq);
        unsigned bits =
            static_cast<unsigned>(_mm256_movemask_pd(_mm256_castsi256_pd(eq0))) |
            (static_cast<unsigned>(_mm256_movemask_pd(_mm256_castsi256_pd(eq1))) << 4u) |
            (static_cast<unsigned>(_mm256_movemask_pd(_mm256_castsi256_pd(eq2))) << 8u) |
            (static_cast<unsigned>(_mm256_movemask_pd(_mm256_castsi256_pd(eq3))) << 12u);
        while (bits != 0u) {
            const unsigned lane = static_cast<unsigned>(std::countr_zero(bits));
            out_indices[out_n++] = static_cast<std::uint32_t>(i + lane);
            bits &= bits - 1u;
        }
    }
    for (; i + 4 <= count; i += 4) {
        const __m256i vm = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(masks + i));
        const __m256i eq = _mm256_cmpeq_epi64(_mm256_and_si256(vm, vq), vq);
        unsigned bits = static_cast<unsigned>(_mm256_movemask_pd(_mm256_castsi256_pd(eq)));
        while (bits != 0u) {
            const unsigned lane = static_cast<unsigned>(std::countr_zero(bits));
            out_indices[out_n++] = static_cast<std::uint32_t>(i + lane);
            bits &= bits - 1u;
        }
    }
    for (; i < count; ++i) {
        if ((masks[i] & qmask) == qmask) {
            out_indices[out_n++] = static_cast<std::uint32_t>(i);
        }
    }
    return out_n;
}
#endif

#if defined(CRUX_SIMD_X86_64)
inline std::size_t prefilter_masks_sse2(const std::uint64_t* masks,
                                        std::size_t count,
                                        std::uint64_t qmask,
                                        std::uint32_t* out_indices) noexcept {
    std::size_t out_n = 0;
    const __m128i vq = _mm_set1_epi64x(static_cast<long long>(qmask));
    std::size_t i = 0;
    for (; i + 2 <= count; i += 2) {
        const __m128i vm = _mm_loadu_si128(reinterpret_cast<const __m128i*>(masks + i));
        const __m128i eq32 = _mm_cmpeq_epi32(_mm_and_si128(vm, vq), vq);
        const unsigned m = static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(eq32)));
        if ((m & 0x3u) == 0x3u) out_indices[out_n++] = static_cast<std::uint32_t>(i);
        if ((m & 0xCu) == 0xCu) out_indices[out_n++] = static_cast<std::uint32_t>(i + 1);
    }
    for (; i < count; ++i) {
        if ((masks[i] & qmask) == qmask) {
            out_indices[out_n++] = static_cast<std::uint32_t>(i);
        }
    }
    return out_n;
}
#endif

#if defined(CRUX_SIMD_NEON)
inline std::size_t prefilter_masks_neon(const std::uint64_t* masks,
                                        std::size_t count,
                                        std::uint64_t qmask,
                                        std::uint32_t* out_indices) noexcept {
    std::size_t out_n = 0;
    const uint64x2_t vq = vdupq_n_u64(qmask);
    std::size_t i = 0;
    for (; i + 4 <= count; i += 4) {
        const uint64x2_t eq0 = vceqq_u64(vandq_u64(vld1q_u64(masks + i), vq), vq);
        const uint64x2_t eq1 = vceqq_u64(vandq_u64(vld1q_u64(masks + i + 2), vq), vq);
        if (vmaxvq_u32(vreinterpretq_u32_u64(vorrq_u64(eq0, eq1))) == 0) {
            continue;
        }
        if (vgetq_lane_u64(eq0, 0) != 0) out_indices[out_n++] = static_cast<std::uint32_t>(i);
        if (vgetq_lane_u64(eq0, 1) != 0) out_indices[out_n++] = static_cast<std::uint32_t>(i + 1);
        if (vgetq_lane_u64(eq1, 0) != 0) out_indices[out_n++] = static_cast<std::uint32_t>(i + 2);
        if (vgetq_lane_u64(eq1, 1) != 0) out_indices[out_n++] = static_cast<std::uint32_t>(i + 3);
    }
    for (; i < count; ++i) {
        if ((masks[i] & qmask) == qmask) {
            out_indices[out_n++] = static_cast<std::uint32_t>(i);
        }
    }
    return out_n;
}
#endif

inline std::size_t prefilter_masks(const std::uint64_t* masks,
                                   std::size_t count,
                                   std::uint64_t qmask,
                                   std::uint32_t* out_indices) noexcept {
    if (count == 0) return 0;
#if defined(CRUX_SIMD_X86_64) && (defined(__GNUC__) || defined(__clang__))
    if (has_avx2_runtime()) {
        return prefilter_masks_avx2(masks, count, qmask, out_indices);
    }
    return prefilter_masks_sse2(masks, count, qmask, out_indices);
#elif defined(CRUX_SIMD_X86_64)
    return prefilter_masks_sse2(masks, count, qmask, out_indices);
#elif defined(CRUX_SIMD_NEON)
    return prefilter_masks_neon(masks, count, qmask, out_indices);
#else
    std::size_t out_n = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if ((masks[i] & qmask) == qmask) {
            out_indices[out_n++] = static_cast<std::uint32_t>(i);
        }
    }
    return out_n;
#endif
}

// ============================================================================
// 2. Inter-Sequence SIMD Smith-Waterman DP (frizbee architecture)
//    Processes 16 candidates simultaneously on AVX2, 8 on SSE2/NEON.
//    Produces bit-exact scores matching scalar fuzzy_score().
// ============================================================================

template <std::size_t Lanes>
struct SimdBatchInput {
    alignas(32) std::int16_t cand_lo[kSimdMaxCandLen][Lanes];
    alignas(32) std::int16_t cand_orig[kSimdMaxCandLen][Lanes];
    alignas(32) std::int16_t boundary[kSimdMaxCandLen][Lanes];
};

template <std::size_t Lanes>
inline std::size_t transpose_batch(const std::string_view* orig_cands,
                                   const std::string_view* lower_cands,
                                   std::size_t n_valid,
                                   SimdBatchInput<Lanes>& batch) noexcept {
    std::size_t max_len = 0;
    for (std::size_t lane = 0; lane < n_valid; ++lane) {
        max_len = std::max(max_len, orig_cands[lane].size());
    }
    if (max_len == 0) {
        return 0;
    }

    // Peel col 0: every non-empty candidate has word boundary bonus = 25 at index 0.
    for (std::size_t lane = 0; lane < n_valid; ++lane) {
        const std::string_view orig = orig_cands[lane];
        if (!orig.empty()) {
            const char ch = orig[0];
            batch.cand_orig[0][lane] = static_cast<std::int16_t>(static_cast<unsigned char>(ch));
            batch.cand_lo[0][lane] = static_cast<std::int16_t>(
                static_cast<unsigned char>(lower_cands ? lower_cands[lane][0] : to_lower_fast(ch)));
            batch.boundary[0][lane] = 25;
        } else {
            batch.cand_orig[0][lane] = -1;
            batch.cand_lo[0][lane] = -1;
            batch.boundary[0][lane] = 0;
        }
    }
    for (std::size_t lane = n_valid; lane < Lanes; ++lane) {
        batch.cand_orig[0][lane] = -1;
        batch.cand_lo[0][lane] = -1;
        batch.boundary[0][lane] = 0;
    }

    for (std::size_t col = 1; col < max_len; ++col) {
        for (std::size_t lane = 0; lane < n_valid; ++lane) {
            const std::string_view orig = orig_cands[lane];
            if (col < orig.size()) {
                const char ch = orig[col];
                const char prev = orig[col - 1];
                batch.cand_orig[col][lane] = static_cast<std::int16_t>(static_cast<unsigned char>(ch));
                batch.cand_lo[col][lane] = static_cast<std::int16_t>(
                    static_cast<unsigned char>(lower_cands ? lower_cands[lane][col] : to_lower_fast(ch)));
                const bool bnd = (prev == '_' || prev == '-' || prev == '/' || prev == '.') ||
                                 (is_ascii_lower_fast(prev) && is_ascii_upper_fast(ch));
                batch.boundary[col][lane] = bnd ? static_cast<std::int16_t>(25) : static_cast<std::int16_t>(0);
            } else {
                // Sentinel -1 cannot equal any valid byte [0..255].
                batch.cand_orig[col][lane] = -1;
                batch.cand_lo[col][lane] = -1;
                batch.boundary[col][lane] = 0;
            }
        }
        for (std::size_t lane = n_valid; lane < Lanes; ++lane) {
            batch.cand_orig[col][lane] = -1;
            batch.cand_lo[col][lane] = -1;
            batch.boundary[col][lane] = 0;
        }
    }
    return max_len;
}

#if defined(CRUX_SIMD_X86_64) && (defined(__GNUC__) || defined(__clang__))
__attribute__((target("avx2")))
inline void score_batch_avx2_16(const SimdBatchInput<16>& batch,
                                std::size_t w,
                                std::string_view query,
                                std::int16_t out_scores[16]) noexcept {
    const std::size_t m = query.size();
    const __m256i v_neginf = _mm256_set1_epi16(kNegInf16);
    if (m == 0 || m > w) {
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out_scores), v_neginf);
        return;
    }

    const __m256i v_half_neginf = _mm256_set1_epi16(kHalfNegInf16);
    const __m256i v_consec = _mm256_set1_epi16(15);
    const __m256i v_case_bonus = _mm256_set1_epi16(2);
    const __m256i v_one = _mm256_set1_epi16(1);

    __m256i dp_a[kSimdMaxCandLen];
    __m256i dp_b[kSimdMaxCandLen];
    __m256i* prev_dp = dp_a;
    __m256i* curr_dp = dp_b;

    // Row 0
    const __m256i v_q0_lo = _mm256_set1_epi16(static_cast<std::int16_t>(static_cast<unsigned char>(to_lower_fast(query[0]))));
    const __m256i v_q0_orig = _mm256_set1_epi16(static_cast<std::int16_t>(static_cast<unsigned char>(query[0])));
    __m256i v_lead = _mm256_setzero_si256();
    for (std::size_t j = 0; j < w; ++j) {
        const __m256i c_lo = _mm256_load_si256(reinterpret_cast<const __m256i*>(batch.cand_lo[j]));
        const __m256i c_orig = _mm256_load_si256(reinterpret_cast<const __m256i*>(batch.cand_orig[j]));
        const __m256i bnd = _mm256_load_si256(reinterpret_cast<const __m256i*>(batch.boundary[j]));
        const __m256i eq_lo = _mm256_cmpeq_epi16(c_lo, v_q0_lo);
        const __m256i eq_case = _mm256_and_si256(_mm256_cmpeq_epi16(c_orig, v_q0_orig), v_case_bonus);
        const __m256i score = _mm256_sub_epi16(_mm256_add_epi16(bnd, eq_case), v_lead);
        prev_dp[j] = _mm256_blendv_epi8(v_neginf, score, eq_lo);
        v_lead = _mm256_add_epi16(v_lead, v_one);
    }

    // Rows 1 .. m - 1 (branchless: skip dead prefix j < i, peel j == i, pointer-swap rows).
    for (std::size_t i = 1; i < m; ++i) {
        const __m256i v_qi_lo = _mm256_set1_epi16(static_cast<std::int16_t>(static_cast<unsigned char>(to_lower_fast(query[i]))));
        const __m256i v_qi_orig = _mm256_set1_epi16(static_cast<std::int16_t>(static_cast<unsigned char>(query[i])));

        // Peel j = i: only consecutive transition from prev_dp[i - 1] is possible.
        {
            const __m256i c_lo = _mm256_load_si256(reinterpret_cast<const __m256i*>(batch.cand_lo[i]));
            const __m256i c_orig = _mm256_load_si256(reinterpret_cast<const __m256i*>(batch.cand_orig[i]));
            const __m256i bnd = _mm256_load_si256(reinterpret_cast<const __m256i*>(batch.boundary[i]));
            const __m256i best = _mm256_add_epi16(prev_dp[i - 1], v_consec);
            const __m256i ok_mask = _mm256_and_si256(_mm256_cmpeq_epi16(c_lo, v_qi_lo),
                                                     _mm256_cmpgt_epi16(best, v_half_neginf));
            const __m256i eq_case = _mm256_and_si256(_mm256_cmpeq_epi16(c_orig, v_qi_orig), v_case_bonus);
            curr_dp[i] = _mm256_blendv_epi8(v_neginf, _mm256_add_epi16(best, _mm256_add_epi16(bnd, eq_case)), ok_mask);
        }

        __m256i best_gap = v_neginf;
        __m256i v_jm2 = _mm256_set1_epi16(static_cast<std::int16_t>(i - 1));
        __m256i v_jm1 = _mm256_set1_epi16(static_cast<std::int16_t>(i));

        for (std::size_t j = i + 1; j < w; ++j) {
            // kNegInf16 (-16000) stays safely below kHalfNegInf16 (-8000) without extra blends.
            best_gap = _mm256_max_epi16(best_gap, _mm256_add_epi16(prev_dp[j - 2], v_jm2));
            const __m256i via_consec = _mm256_add_epi16(prev_dp[j - 1], v_consec);
            const __m256i via_gap = _mm256_sub_epi16(best_gap, v_jm1);
            const __m256i best = _mm256_max_epi16(via_consec, via_gap);

            const __m256i c_lo = _mm256_load_si256(reinterpret_cast<const __m256i*>(batch.cand_lo[j]));
            const __m256i ok_mask = _mm256_and_si256(_mm256_cmpeq_epi16(c_lo, v_qi_lo),
                                                     _mm256_cmpgt_epi16(best, v_half_neginf));
            const __m256i c_orig = _mm256_load_si256(reinterpret_cast<const __m256i*>(batch.cand_orig[j]));
            const __m256i bnd = _mm256_load_si256(reinterpret_cast<const __m256i*>(batch.boundary[j]));
            const __m256i eq_case = _mm256_and_si256(_mm256_cmpeq_epi16(c_orig, v_qi_orig), v_case_bonus);
            curr_dp[j] = _mm256_blendv_epi8(v_neginf, _mm256_add_epi16(best, _mm256_add_epi16(bnd, eq_case)), ok_mask);

            v_jm2 = _mm256_add_epi16(v_jm2, v_one);
            v_jm1 = _mm256_add_epi16(v_jm1, v_one);
        }
        std::swap(prev_dp, curr_dp);
    }

    __m256i best_total = v_neginf;
    for (std::size_t j = m - 1; j < w; ++j) {
        best_total = _mm256_max_epi16(best_total, prev_dp[j]);
    }
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(out_scores), best_total);
}
#endif

#if defined(CRUX_SIMD_X86_64)
inline __m128i sse2_blend(__m128i a, __m128i b, __m128i mask) noexcept {
    return _mm_or_si128(_mm_and_si128(mask, b), _mm_andnot_si128(mask, a));
}

inline void score_batch_sse2_8(const SimdBatchInput<8>& batch,
                               std::size_t w,
                               std::string_view query,
                               std::int16_t out_scores[8]) noexcept {
    const std::size_t m = query.size();
    const __m128i v_neginf = _mm_set1_epi16(kNegInf16);
    if (m == 0 || m > w) {
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out_scores), v_neginf);
        return;
    }

    const __m128i v_half_neginf = _mm_set1_epi16(kHalfNegInf16);
    const __m128i v_consec = _mm_set1_epi16(15);
    const __m128i v_case_bonus = _mm_set1_epi16(2);
    const __m128i v_one = _mm_set1_epi16(1);

    __m128i dp_a[kSimdMaxCandLen];
    __m128i dp_b[kSimdMaxCandLen];
    __m128i* prev_dp = dp_a;
    __m128i* curr_dp = dp_b;

    const __m128i v_q0_lo = _mm_set1_epi16(static_cast<std::int16_t>(static_cast<unsigned char>(to_lower_fast(query[0]))));
    const __m128i v_q0_orig = _mm_set1_epi16(static_cast<std::int16_t>(static_cast<unsigned char>(query[0])));
    __m128i v_lead = _mm_setzero_si128();
    for (std::size_t j = 0; j < w; ++j) {
        const __m128i c_lo = _mm_loadu_si128(reinterpret_cast<const __m128i*>(batch.cand_lo[j]));
        const __m128i c_orig = _mm_loadu_si128(reinterpret_cast<const __m128i*>(batch.cand_orig[j]));
        const __m128i bnd = _mm_loadu_si128(reinterpret_cast<const __m128i*>(batch.boundary[j]));
        const __m128i eq_lo = _mm_cmpeq_epi16(c_lo, v_q0_lo);
        const __m128i eq_case = _mm_and_si128(_mm_cmpeq_epi16(c_orig, v_q0_orig), v_case_bonus);
        const __m128i score = _mm_sub_epi16(_mm_add_epi16(bnd, eq_case), v_lead);
        prev_dp[j] = sse2_blend(v_neginf, score, eq_lo);
        v_lead = _mm_add_epi16(v_lead, v_one);
    }

    for (std::size_t i = 1; i < m; ++i) {
        const __m128i v_qi_lo = _mm_set1_epi16(static_cast<std::int16_t>(static_cast<unsigned char>(to_lower_fast(query[i]))));
        const __m128i v_qi_orig = _mm_set1_epi16(static_cast<std::int16_t>(static_cast<unsigned char>(query[i])));

        {
            const __m128i c_lo = _mm_loadu_si128(reinterpret_cast<const __m128i*>(batch.cand_lo[i]));
            const __m128i c_orig = _mm_loadu_si128(reinterpret_cast<const __m128i*>(batch.cand_orig[i]));
            const __m128i bnd = _mm_loadu_si128(reinterpret_cast<const __m128i*>(batch.boundary[i]));
            const __m128i best = _mm_add_epi16(prev_dp[i - 1], v_consec);
            const __m128i ok_mask = _mm_and_si128(_mm_cmpeq_epi16(c_lo, v_qi_lo),
                                                  _mm_cmpgt_epi16(best, v_half_neginf));
            const __m128i eq_case = _mm_and_si128(_mm_cmpeq_epi16(c_orig, v_qi_orig), v_case_bonus);
            curr_dp[i] = sse2_blend(v_neginf, _mm_add_epi16(best, _mm_add_epi16(bnd, eq_case)), ok_mask);
        }

        __m128i best_gap = v_neginf;
        __m128i v_jm2 = _mm_set1_epi16(static_cast<std::int16_t>(i - 1));
        __m128i v_jm1 = _mm_set1_epi16(static_cast<std::int16_t>(i));

        for (std::size_t j = i + 1; j < w; ++j) {
            best_gap = _mm_max_epi16(best_gap, _mm_add_epi16(prev_dp[j - 2], v_jm2));
            const __m128i via_consec = _mm_add_epi16(prev_dp[j - 1], v_consec);
            const __m128i via_gap = _mm_sub_epi16(best_gap, v_jm1);
            const __m128i best = _mm_max_epi16(via_consec, via_gap);

            const __m128i c_lo = _mm_loadu_si128(reinterpret_cast<const __m128i*>(batch.cand_lo[j]));
            const __m128i ok_mask = _mm_and_si128(_mm_cmpeq_epi16(c_lo, v_qi_lo),
                                                  _mm_cmpgt_epi16(best, v_half_neginf));
            const __m128i c_orig = _mm_loadu_si128(reinterpret_cast<const __m128i*>(batch.cand_orig[j]));
            const __m128i bnd = _mm_loadu_si128(reinterpret_cast<const __m128i*>(batch.boundary[j]));
            const __m128i eq_case = _mm_and_si128(_mm_cmpeq_epi16(c_orig, v_qi_orig), v_case_bonus);
            curr_dp[j] = sse2_blend(v_neginf, _mm_add_epi16(best, _mm_add_epi16(bnd, eq_case)), ok_mask);

            v_jm2 = _mm_add_epi16(v_jm2, v_one);
            v_jm1 = _mm_add_epi16(v_jm1, v_one);
        }
        std::swap(prev_dp, curr_dp);
    }

    __m128i best_total = v_neginf;
    for (std::size_t j = m - 1; j < w; ++j) {
        best_total = _mm_max_epi16(best_total, prev_dp[j]);
    }
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out_scores), best_total);
}
#endif

#if defined(CRUX_SIMD_NEON)
inline void score_batch_neon_8(const SimdBatchInput<8>& batch,
                               std::size_t w,
                               std::string_view query,
                               std::int16_t out_scores[8]) noexcept {
    const std::size_t m = query.size();
    const int16x8_t v_neginf = vdupq_n_s16(kNegInf16);
    if (m == 0 || m > w) {
        vst1q_s16(out_scores, v_neginf);
        return;
    }

    const int16x8_t v_half_neginf = vdupq_n_s16(kHalfNegInf16);
    const int16x8_t v_consec = vdupq_n_s16(15);
    const int16x8_t v_case_bonus = vdupq_n_s16(2);
    const int16x8_t v_one = vdupq_n_s16(1);

    int16x8_t dp_a[kSimdMaxCandLen];
    int16x8_t dp_b[kSimdMaxCandLen];
    int16x8_t* prev_dp = dp_a;
    int16x8_t* curr_dp = dp_b;

    const int16x8_t v_q0_lo = vdupq_n_s16(static_cast<std::int16_t>(static_cast<unsigned char>(to_lower_fast(query[0]))));
    const int16x8_t v_q0_orig = vdupq_n_s16(static_cast<std::int16_t>(static_cast<unsigned char>(query[0])));
    int16x8_t v_lead = vdupq_n_s16(0);
    for (std::size_t j = 0; j < w; ++j) {
        const int16x8_t c_lo = vld1q_s16(batch.cand_lo[j]);
        const int16x8_t c_orig = vld1q_s16(batch.cand_orig[j]);
        const int16x8_t bnd = vld1q_s16(batch.boundary[j]);
        const uint16x8_t eq_lo = vceqq_s16(c_lo, v_q0_lo);
        const int16x8_t eq_case = vandq_s16(vreinterpretq_s16_u16(vceqq_s16(c_orig, v_q0_orig)), v_case_bonus);
        const int16x8_t score = vsubq_s16(vaddq_s16(bnd, eq_case), v_lead);
        prev_dp[j] = vbslq_s16(eq_lo, score, v_neginf);
        v_lead = vaddq_s16(v_lead, v_one);
    }

    for (std::size_t i = 1; i < m; ++i) {
        const int16x8_t v_qi_lo = vdupq_n_s16(static_cast<std::int16_t>(static_cast<unsigned char>(to_lower_fast(query[i]))));
        const int16x8_t v_qi_orig = vdupq_n_s16(static_cast<std::int16_t>(static_cast<unsigned char>(query[i])));

        {
            const int16x8_t c_lo = vld1q_s16(batch.cand_lo[i]);
            const int16x8_t c_orig = vld1q_s16(batch.cand_orig[i]);
            const int16x8_t bnd = vld1q_s16(batch.boundary[i]);
            const int16x8_t best = vaddq_s16(prev_dp[i - 1], v_consec);
            const uint16x8_t ok_mask = vandq_u16(vceqq_s16(c_lo, v_qi_lo),
                                                 vcgtq_s16(best, v_half_neginf));
            const int16x8_t eq_case = vandq_s16(vreinterpretq_s16_u16(vceqq_s16(c_orig, v_qi_orig)), v_case_bonus);
            curr_dp[i] = vbslq_s16(ok_mask, vaddq_s16(best, vaddq_s16(bnd, eq_case)), v_neginf);
        }

        int16x8_t best_gap = v_neginf;
        int16x8_t v_jm2 = vdupq_n_s16(static_cast<std::int16_t>(i - 1));
        int16x8_t v_jm1 = vdupq_n_s16(static_cast<std::int16_t>(i));

        for (std::size_t j = i + 1; j < w; ++j) {
            best_gap = vmaxq_s16(best_gap, vaddq_s16(prev_dp[j - 2], v_jm2));
            const int16x8_t via_consec = vaddq_s16(prev_dp[j - 1], v_consec);
            const int16x8_t via_gap = vsubq_s16(best_gap, v_jm1);
            const int16x8_t best = vmaxq_s16(via_consec, via_gap);

            const int16x8_t c_lo = vld1q_s16(batch.cand_lo[j]);
            const uint16x8_t ok_mask = vandq_u16(vceqq_s16(c_lo, v_qi_lo),
                                                 vcgtq_s16(best, v_half_neginf));
            const int16x8_t c_orig = vld1q_s16(batch.cand_orig[j]);
            const int16x8_t bnd = vld1q_s16(batch.boundary[j]);
            const int16x8_t eq_case = vandq_s16(vreinterpretq_s16_u16(vceqq_s16(c_orig, v_qi_orig)), v_case_bonus);
            curr_dp[j] = vbslq_s16(ok_mask, vaddq_s16(best, vaddq_s16(bnd, eq_case)), v_neginf);

            v_jm2 = vaddq_s16(v_jm2, v_one);
            v_jm1 = vaddq_s16(v_jm1, v_one);
        }
        std::swap(prev_dp, curr_dp);
    }

    int16x8_t best_total = v_neginf;
    for (std::size_t j = m - 1; j < w; ++j) {
        best_total = vmaxq_s16(best_total, prev_dp[j]);
    }
    vst1q_s16(out_scores, best_total);
}
#endif

// Prefix check helper (exact same scoring as scalar fuzzy_score prefix fast path).
inline std::optional<int> try_prefix_score(std::string_view orig,
                                           std::string_view lower,
                                           std::string_view query,
                                           std::string_view query_lo) noexcept {
    if (query.size() > orig.size()) return std::nullopt;
    bool exact_case = true;
    for (std::size_t i = 0; i < query.size(); ++i) {
        if (lower[i] != query_lo[i]) {
            return std::nullopt;
        }
        if (orig[i] != query[i]) {
            exact_case = false;
        }
    }
    int score = 1000 + (exact_case ? 50 : 0);
    if (orig.size() == query.size()) {
        score += 100;
    }
    return score;
}

// Dispatches a batch of up to 16 (AVX2) or 8 (SSE2/NEON) non-prefix short candidates
// (each with orig.size() <= kSimdMaxCandLen and query.size() <= kSimdMaxQueryLen).
inline std::size_t simd_lane_width() noexcept {
#if defined(CRUX_SIMD_X86_64) && (defined(__GNUC__) || defined(__clang__))
    return has_avx2_runtime() ? 16 : 8;
#elif defined(CRUX_SIMD_X86_64) || defined(CRUX_SIMD_NEON)
    return 8;
#else
    return 0;
#endif
}

inline void score_simd_chunk(const std::string_view* orig_cands,
                             const std::string_view* lower_cands,
                             std::size_t count,
                             std::string_view query,
                             std::int16_t* out_scores) noexcept {
    if (count == 0 || query.empty()) return;
#if defined(CRUX_SIMD_X86_64) && (defined(__GNUC__) || defined(__clang__))
    if (has_avx2_runtime()) {
        SimdBatchInput<16> batch;
        const std::size_t w = transpose_batch<16>(orig_cands, lower_cands, count, batch);
        std::int16_t tmp[16];
        score_batch_avx2_16(batch, w, query, tmp);
        std::copy_n(tmp, count, out_scores);
        return;
    }
#endif
#if defined(CRUX_SIMD_X86_64)
    {
        SimdBatchInput<8> batch;
        const std::size_t w = transpose_batch<8>(orig_cands, lower_cands, count, batch);
        std::int16_t tmp[8];
        score_batch_sse2_8(batch, w, query, tmp);
        std::copy_n(tmp, count, out_scores);
        return;
    }
#elif defined(CRUX_SIMD_NEON)
    {
        SimdBatchInput<8> batch;
        const std::size_t w = transpose_batch<8>(orig_cands, lower_cands, count, batch);
        std::int16_t tmp[8];
        score_batch_neon_8(batch, w, query, tmp);
        std::copy_n(tmp, count, out_scores);
        return;
    }
#else
    (void)orig_cands;
    (void)lower_cands;
    (void)query;
    for (std::size_t i = 0; i < count; ++i) {
        out_scores[i] = kNegInf16;
    }
#endif
}

// ============================================================================
// 3. Contiguous SoA Arena for Literal / Bulk Candidate Fuzzy Matching
// ============================================================================

struct SoACandidatePool {
    std::vector<std::uint64_t> masks;
    std::vector<std::uint32_t> offsets;
    std::vector<std::uint32_t> lengths;
    std::vector<char> orig_arena;
    std::vector<char> lower_arena;

    void clear() noexcept {
        masks.clear();
        offsets.clear();
        lengths.clear();
        orig_arena.clear();
        lower_arena.clear();
    }

    std::size_t size() const noexcept { return masks.size(); }

    void reserve(std::size_t n, std::size_t avg_len = 16) {
        masks.reserve(n);
        offsets.reserve(n);
        lengths.reserve(n);
        orig_arena.reserve(n * avg_len);
        lower_arena.reserve(n * avg_len);
    }

    void push_back(std::string_view name) {
        constexpr std::size_t kU32Max = std::numeric_limits<std::uint32_t>::max();
        if (name.size() > kU32Max || orig_arena.size() > kU32Max - name.size() || masks.size() >= kU32Max) {
            throw std::length_error("SoACandidatePool capacity exceeded");
        }
        const std::uint32_t off = static_cast<std::uint32_t>(orig_arena.size());
        const std::uint32_t len = static_cast<std::uint32_t>(name.size());
        masks.push_back(compute_char_mask(name));
        offsets.push_back(off);
        lengths.push_back(len);
        orig_arena.insert(orig_arena.end(), name.begin(), name.end());
        const std::size_t old_sz = lower_arena.size();
        lower_arena.resize(old_sz + len);
        char* dst = lower_arena.data() + old_sz;
        for (std::size_t i = 0; i < len; ++i) {
            dst[i] = to_lower_fast(name[i]);
        }
    }

    std::string_view orig_at(std::size_t idx) const noexcept {
        return std::string_view(orig_arena.data() + offsets[idx], lengths[idx]);
    }

    std::string_view lower_at(std::size_t idx) const noexcept {
        return std::string_view(lower_arena.data() + offsets[idx], lengths[idx]);
    }
};

} // namespace crux::detail
