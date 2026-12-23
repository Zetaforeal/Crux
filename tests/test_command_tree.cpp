#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>

#include "crux/Command_Tree.hpp"
#include "crux/Registry.hpp"
#include "test_harness.hpp"

int main() {
    // 1. Named options (arbitrary order, defaults, range constraints, errors)
    {
        crux::Command_Tree tree;
        std::string got_content;
        std::int64_t got_count = 0;
        double got_interval = -1.0;

        CRUX_CHECK(crux::register_pattern(
            tree,
            "ping [--content: string=pong] [--count: int(1..1000)=1] [--interval: double(0..60)=0.0]",
            "Send pings",
            [&](const crux::CommandContext& ctx) {
                got_content = ctx.get_string("content");
                got_count = ctx.get_int("count");
                got_interval = ctx.get_double("interval");
            }));

        CRUX_CHECK(tree.execute_command("ping").ok);
        CRUX_CHECK(got_content == "pong" && got_count == 1 && got_interval == 0.0);

        CRUX_CHECK(tree.execute_command("ping --interval 0.25 --count 5 --content \"hello crux\"").ok);
        CRUX_CHECK(got_content == "hello crux" && got_count == 5 && std::fabs(got_interval - 0.25) < 1e-9);

        CRUX_CHECK(!tree.execute_command("ping --unknown 1").ok);
        CRUX_CHECK(!tree.execute_command("ping --count 2 --count 3").ok);
        CRUX_CHECK(!tree.execute_command("ping --count").ok);
        CRUX_CHECK(!tree.execute_command("ping --count 0").ok);
        CRUX_CHECK(!tree.execute_command("ping --interval nan").ok);
        CRUX_CHECK(!tree.execute_command("ping --interval inf").ok);
        CRUX_CHECK(!tree.execute_command("ping --content \"unclosed").ok);

        // Autocomplete hides already-used --flags.
        auto sugs = tree.suggest("ping --count 2 --", 17);
        bool saw_count = false;
        bool saw_content = false;
        for (const auto& s : sugs) {
            if (s.text == "--count") saw_count = true;
            if (s.text == "--content") saw_content = true;
        }
        CRUX_CHECK(!saw_count && saw_content);
    }

    // 2. Mixed optional positional string + named options & quoted "--flag"
    {
        crux::Command_Tree tree;
        std::string env;
        bool dry = false;
        CRUX_CHECK(crux::register_pattern(
            tree,
            "deploy [env: string=dev] [--dry-run: bool=false]",
            "Deploy",
            [&](const crux::CommandContext& ctx) {
                env = ctx.get_string("env");
                dry = ctx.get_bool("dry-run");
            }));

        CRUX_CHECK(tree.execute_command("deploy --dry-run true").ok);
        CRUX_CHECK(env == "dev" && dry == true);

        CRUX_CHECK(tree.execute_command("deploy \"--dry-run\"").ok);
        CRUX_CHECK(env == "--dry-run" && dry == false);
    }

    // 3. Exact DP fuzzy_score optimality ("get_target" vs "tar" picks word boundary)
    {
        crux::Command_Tree tree;
        CRUX_CHECK(tree.add(crux::literal("get_target").executes([](const crux::CommandContext&) {})));
        CRUX_CHECK(tree.add(crux::literal("get_txar").executes([](const crux::CommandContext&) {})));
        auto sugs = tree.suggest("tar", 3);
        CRUX_CHECK(sugs.size() == 2);
        if (!sugs.empty()) {
            CRUX_CHECK(sugs[0].text == "get_target");
            CRUX_CHECK(sugs[0].score == 57);
        }
    }

    // 4. CompletionSession cycling & auto-reset
    {
        crux::Command_Tree tree;
        CRUX_CHECK(tree.add(crux::literal("alpha").executes([](const crux::CommandContext&) {})));
        CRUX_CHECK(tree.add(crux::literal("alpine").executes([](const crux::CommandContext&) {})));
        CRUX_CHECK(tree.add(crux::literal("beta").executes([](const crux::CommandContext&) {})));

        crux::CompletionSession sess;
        std::string input = "al";
        std::size_t cursor = input.size();
        CRUX_CHECK(sess.tab_next(tree, input, cursor));
        CRUX_CHECK(input == "alpha" && cursor == 5);
        CRUX_CHECK(sess.tab_next(tree, input, cursor));
        CRUX_CHECK(input == "alpine" && cursor == 6);
        CRUX_CHECK(sess.tab_prev(tree, input, cursor));
        CRUX_CHECK(input == "alpha");

        // Mutating input outside CompletionSession triggers auto-reset on next tab.
        input = "be";
        cursor = input.size();
        CRUX_CHECK(sess.tab_next(tree, input, cursor));
        CRUX_CHECK(input == "beta" && cursor == 4);
    }

    // 5. Protected built-in cannot be overwritten; action overwrite clears stale options
    {
        crux::Command_Tree tree;
        CRUX_CHECK(tree.add(crux::literal("help").protect().executes([](const crux::CommandContext&) {})));
        CRUX_CHECK(!crux::register_pattern(tree, "help", "hijack", [](const crux::CommandContext&) {}));

        CRUX_CHECK(crux::register_pattern(tree, "demo [--x: int=1]", "v1", [](const crux::CommandContext&) {}));
        CRUX_CHECK(tree.execute_command("demo --x 5").ok);
        CRUX_CHECK(crux::register_pattern(tree, "demo", "v2", [](const crux::CommandContext&) {}));
        CRUX_CHECK(!tree.execute_command("demo --x 5").ok);
    }

    // 6. Malformed patterns, null CommandBuilder safety, and linear template compilation
    {
        CRUX_CHECK(!crux::parse_pattern("bad [---foo: int=1]").has_value());
        CRUX_CHECK(!crux::parse_pattern("bad [---: int=1]").has_value());
        CRUX_CHECK(!crux::parse_pattern("bad [--msg...=hi]").has_value());
        CRUX_CHECK(!crux::parse_pattern("bad <--foo: int>").has_value());
        CRUX_CHECK(crux::parse_pattern("ok [--dry-run: bool=false]").has_value());

        crux::CommandBuilder empty(nullptr);
        empty.desc("x").protect().hide_in_help().executes([](const crux::CommandContext&) {});
        CRUX_CHECK(empty.build() == nullptr);

        crux::Command_Tree tree;
        crux::ExternalCommand ext;
        auto segs = crux::parse_pattern("p <x: string>");
        CRUX_CHECK(segs.has_value());
        if (segs.has_value()) {
            ext.segments = *segs;
            std::string nasty(20000, '{');
            nasty.push_back('}');
            ext.exec_argv = {"echo", nasty};
            auto t0 = std::chrono::steady_clock::now();
            crux::register_external(tree, ext, {});
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
            CRUX_CHECK(ms < 2000);
        }
    }

    // 7. CommandContext flat storage semantics
    {
        crux::CommandContext ctx;
        ctx.set("a", std::int64_t{10});
        CRUX_CHECK(!ctx.try_set("a", std::int64_t{20}));
        CRUX_CHECK(ctx.get_int("a") == 10);
        ctx.set("a", std::int64_t{30});
        CRUX_CHECK(ctx.get_int("a") == 30);
        CRUX_CHECK(ctx.try_set("s", std::string("ok")));
        const std::string* sp = ctx.try_get_string("s");
        CRUX_CHECK(sp != nullptr && *sp == "ok");
    }

    return crux::test::finish("test_command_tree");
}
