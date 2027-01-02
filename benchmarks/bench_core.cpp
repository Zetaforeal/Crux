#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

#include "crux/Command_Tree.hpp"
#include "crux/Logger.hpp"
#include "crux/Registry.hpp"
#include "Fuzzy_Simd.hpp"
#include "Text_Sanitize.hpp"

using Clock = std::chrono::steady_clock;

namespace {

volatile std::uint64_t g_blackhole = 0;

template <typename Fn>
double median_ns_per_op(int iters, int trials, Fn&& fn) {
    // Warmup
    fn(std::max(iters / 10, 1));

    std::vector<double> samples;
    samples.reserve(static_cast<std::size_t>(trials));
    for (int t = 0; t < trials; ++t) {
        auto t0 = Clock::now();
        fn(iters);
        const auto ns = std::max<long long>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count(), 1);
        samples.push_back(static_cast<double>(ns) / static_cast<double>(iters));
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

} // namespace

int main() {
    crux::Command_Tree tree;
    std::int64_t sink = 0;

    for (int i = 0; i < 999; ++i) {
        std::string pat = "svc" + std::to_string(i / 20) + " action_" + std::to_string(i) +
                          " [--count: int(1..1000)=1] [--tag: string=default]";
        crux::register_pattern(tree, pat, "Auto command", [&](const crux::CommandContext& ctx) {
            sink += ctx.get_int("count");
        });
    }
    crux::register_pattern(
        tree,
        "ping [--content: string=pong] [--count: int(1..1000)=1] [--interval: double(0..60)=0.0]",
        "Send pings",
        [&](const crux::CommandContext& ctx) {
            sink += ctx.get_int("count");
        });

    constexpr int kTrials = 5;
    std::cout << "| Benchmark (median of " << kTrials << " runs) | Result |\n";
    std::cout << "| :--- | :--- |\n";

    auto bench_analyze = [&](const char* label, const std::string& input) {
        std::size_t last_hits = 0;
        const double ns_op = median_ns_per_op(10000, kTrials, [&](int n) {
            std::size_t acc = 0;
            for (int i = 0; i < n; ++i) {
                auto res = tree.analyze(input, input.size(), false);
                acc += res.suggestions.size();
                last_hits = res.suggestions.size();
            }
            g_blackhole = g_blackhole + acc;
        });
        std::cout << "| " << label << " (" << last_hits << " hits) | "
                  << std::fixed << std::setprecision(2) << (ns_op / 1000.0) << " us/op |\n";
    };

    bench_analyze("`analyze()` root fuzzy DP (1,000-cmd tree)", "sv1");
    bench_analyze("`analyze()` subcommand fuzzy DP (1,000-cmd tree)", "svc12 ac_24");

    // 100,000-candidate SoA + SIMD bitmask prefilter + inter-sequence SIMD Smith-Waterman DP stress bench.
    {
        constexpr std::size_t kBulkCount = 100000;
        crux::detail::SoACandidatePool pool;
        pool.reserve(kBulkCount, 24);
        const char* prefixes[] = {"svc", "net", "db", "auth", "cache", "worker", "proxy", "metrics"};
        const char* verbs[] = {"get", "set", "list", "delete", "deploy", "inspect", "restart", "flush"};
        for (std::size_t i = 0; i < kBulkCount; ++i) {
            std::string s = std::string(prefixes[i % 8]) + "_" + verbs[(i / 8) % 8] +
                            "_target_" + std::to_string(i);
            pool.push_back(s);
        }

        const std::string query = "dptg99";
        const std::uint64_t qmask = crux::detail::compute_char_mask(query);
        std::vector<std::uint32_t> surv(kBulkCount);
        const std::size_t lanes = std::max<std::size_t>(crux::detail::simd_lane_width(), 1);
        std::size_t last_surv = 0;
        std::size_t last_hits = 0;

        const double ns_op = median_ns_per_op(200, kTrials, [&](int n) {
            std::size_t acc = 0;
            for (int iter = 0; iter < n; ++iter) {
                const std::size_t sn = crux::detail::prefilter_masks(
                    pool.masks.data(), pool.size(), qmask, surv.data());
                last_surv = sn;
                std::size_t hits = 0;
                std::string_view orig_b[16];
                std::string_view low_b[16];
                std::int16_t sc_b[16];
                for (std::size_t pos = 0; pos < sn; pos += lanes) {
                    const std::size_t take = std::min(lanes, sn - pos);
                    for (std::size_t b = 0; b < take; ++b) {
                        orig_b[b] = pool.orig_at(surv[pos + b]);
                        low_b[b] = pool.lower_at(surv[pos + b]);
                    }
                    crux::detail::score_simd_chunk(orig_b, low_b, take, query, sc_b);
                    for (std::size_t b = 0; b < take; ++b) {
                        if (sc_b[b] > crux::detail::kHalfNegInf16) {
                            ++hits;
                            acc += static_cast<std::size_t>(sc_b[b] & 0xFF);
                        }
                    }
                }
                last_hits = hits;
            }
            g_blackhole = g_blackhole + acc;
        });

        std::cout << "| SIMD SoA fuzzy DP (100,000 cands, " << last_surv << " prefilter -> "
                  << last_hits << " hits, " << lanes << "-wide) | "
                  << std::fixed << std::setprecision(2) << (ns_op / 1000.0) << " us/op ("
                  << std::setprecision(1) << (ns_op / static_cast<double>(kBulkCount)) << " ns/cand) |\n";
    }

    {
        const std::string input = "ping --interval 0.5 --content hello --count 3";
        const double ns_op = median_ns_per_op(50000, kTrials, [&](int n) {
            const std::int64_t before = sink;
            for (int i = 0; i < n; ++i) {
                tree.execute_command(input);
            }
            if (sink - before != static_cast<std::int64_t>(n) * 3) {
                std::cerr << "Unexpected execute_command benchmark sink mismatch\n";
                std::exit(1);
            }
            g_blackhole = g_blackhole + static_cast<std::uint64_t>(sink);
        });
        std::cout << "| `execute_command()` named options | "
                  << std::fixed << std::setprecision(1) << ns_op << " ns/op ("
                  << std::setprecision(2) << (1e3 / ns_op) << " M ops/s) |\n";
    }

    {
        crux::Logger logger(4096);
        for (int i = 0; i < 5000; ++i) {
            logger.info("warmup", "filling ring buffer to steady state");
        }
        const double ns_op = median_ns_per_op(100000, kTrials, [&](int n) {
            for (int i = 0; i < n; ++i) {
                logger.info("bench", "request processed successfully in 0.42ms");
            }
            g_blackhole = g_blackhole + logger.revision();
        });
        std::cout << "| `Logger::info()` in-memory + sanitize | "
                  << std::fixed << std::setprecision(1) << ns_op << " ns/op ("
                  << std::setprecision(2) << (1e3 / ns_op) << " M ops/s) |\n";
    }

    {
        std::string line(1024, 'a');
        const double ns_op = median_ns_per_op(100000, kTrials, [&](int n) {
            std::uint64_t checksum = 0;
            for (int i = 0; i < n; ++i) {
                line[0] = static_cast<char>('a' + (i & 15));
                auto out = crux::detail::sanitize_text(line, false, true);
                checksum += static_cast<unsigned char>(out.front()) ^ static_cast<unsigned char>(out.back());
            }
            g_blackhole = g_blackhole + checksum;
        });
        const double gb_s = static_cast<double>(line.size()) / ns_op;
        std::cout << "| `sanitize_text()` clean fast path (1 KiB) | "
                  << std::fixed << std::setprecision(2) << gb_s << " GB/s |\n";
    }

    return 0;
}
