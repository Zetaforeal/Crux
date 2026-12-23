#include <algorithm>
#include <array>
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
            g_blackhole += acc;
        });
        std::cout << "| " << label << " (" << last_hits << " hits) | "
                  << std::fixed << std::setprecision(2) << (ns_op / 1000.0) << " us/op |\n";
    };

    bench_analyze("`analyze()` root fuzzy DP (1,000-cmd tree)", "sv1");
    bench_analyze("`analyze()` subcommand fuzzy DP (1,000-cmd tree)", "svc12 ac_24");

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
            g_blackhole += static_cast<std::uint64_t>(sink);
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
            g_blackhole += logger.revision();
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
            g_blackhole += checksum;
        });
        const double gb_s = static_cast<double>(line.size()) / ns_op;
        std::cout << "| `sanitize_text()` clean fast path (1 KiB) | "
                  << std::fixed << std::setprecision(2) << gb_s << " GB/s |\n";
    }

    return 0;
}
