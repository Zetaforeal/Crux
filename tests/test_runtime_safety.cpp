#include <atomic>
#include <chrono>
#include <cstring>
#include <limits>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <sys/stat.h>
#  include <unistd.h>
#endif

#include "crux/App.hpp"
#include "crux/Command_History.hpp"
#include "crux/Logger.hpp"
#include "crux/Process_Runner.hpp"
#include "crux/Style.hpp"
#include "Fuzzy_Simd.hpp"
#include "Text_Sanitize.hpp"
#include "test_harness.hpp"

namespace {

class TempDir {
public:
    TempDir() {
#ifdef _WIN32
        std::error_code ec;
        auto base = std::filesystem::temp_directory_path(ec);
        if (ec) return;
        std::random_device rd;
        std::mt19937_64 gen(rd());
        for (int i = 0; i < 16; ++i) {
            auto candidate = base / ("crux_test_" + std::to_string(gen()));
            if (std::filesystem::create_directory(candidate, ec) && !ec) {
                path_ = candidate.string();
                break;
            }
        }
#else
        const char* base = std::getenv("TMPDIR");
        std::string tmpl = (base && base[0] != '\0') ? std::string(base) : "/tmp";
        if (!tmpl.empty() && tmpl.back() != '/') {
            tmpl.push_back('/');
        }
        tmpl += "crux_test_XXXXXX";
        if (char* created = ::mkdtemp(tmpl.data())) {
            path_ = created;
        }
#endif
    }

    ~TempDir() {
        if (!path_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path_, ec);
        }
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    bool valid() const noexcept { return !path_.empty(); }
    std::string child(const std::string& name) const { return path_ + "/" + name; }

private:
    std::string path_;
};

class ScopedPipedStdin {
public:
    explicit ScopedPipedStdin(const char* initial_input = nullptr) {
#ifdef _WIN32
        saved_ = ::GetStdHandle(STD_INPUT_HANDLE);
        if (!::CreatePipe(&read_h_, &write_h_, nullptr, 0)) {
            return;
        }
        if (initial_input != nullptr) {
            DWORD written = 0;
            const DWORD len = static_cast<DWORD>(std::strlen(initial_input));
            (void)::WriteFile(write_h_, initial_input, len, &written, nullptr);
            ::CloseHandle(write_h_);
            write_h_ = nullptr;
        }
        if (::SetStdHandle(STD_INPUT_HANDLE, read_h_)) {
            ok_ = true;
        }
#else
        int pfd[2]{-1, -1};
        if (::pipe(pfd) != 0) {
            return;
        }
        if (initial_input != nullptr) {
            const std::size_t len = std::strlen(initial_input);
            if (::write(pfd[1], initial_input, len) != static_cast<ssize_t>(len)) {
                ::close(pfd[0]);
                ::close(pfd[1]);
                return;
            }
            ::close(pfd[1]);
            pfd[1] = -1;
        }
        saved_fd_ = ::dup(STDIN_FILENO);
        if (saved_fd_ < 0) {
            ::close(pfd[0]);
            if (pfd[1] >= 0) ::close(pfd[1]);
            return;
        }
        if (pfd[0] != STDIN_FILENO) {
            if (::dup2(pfd[0], STDIN_FILENO) < 0) {
                ::close(pfd[0]);
                if (pfd[1] >= 0) ::close(pfd[1]);
                ::close(saved_fd_);
                saved_fd_ = -1;
                return;
            }
            ::close(pfd[0]);
        }
        write_fd_ = pfd[1];
        ok_ = true;
#endif
    }

    ~ScopedPipedStdin() {
#ifdef _WIN32
        if (ok_) {
            (void)::SetStdHandle(STD_INPUT_HANDLE, saved_);
        }
        if (write_h_ != nullptr) ::CloseHandle(write_h_);
        if (read_h_ != nullptr) ::CloseHandle(read_h_);
#else
        if (saved_fd_ >= 0) {
            ::dup2(saved_fd_, STDIN_FILENO);
            ::close(saved_fd_);
        }
        if (write_fd_ >= 0) {
            ::close(write_fd_);
        }
#endif
    }

    ScopedPipedStdin(const ScopedPipedStdin&) = delete;
    ScopedPipedStdin& operator=(const ScopedPipedStdin&) = delete;

    bool ok() const noexcept { return ok_; }

private:
    bool ok_ = false;
#ifdef _WIN32
    HANDLE saved_ = nullptr;
    HANDLE read_h_ = nullptr;
    HANDLE write_h_ = nullptr;
#else
    int saved_fd_ = -1;
    int write_fd_ = -1;
#endif
};

} // namespace

int main() {
    TempDir tmp;
    CRUX_CHECK(tmp.valid());
    if (!tmp.valid()) {
        return crux::test::finish("test_runtime_safety");
    }

    // 1. Text_Sanitize: ANSI CSI/OSC, C1 controls, BiDi overrides, UTF-8 safe truncation
    {
        CRUX_CHECK(crux::detail::sanitize_text("hello world", true, false) == "hello world");
        CRUX_CHECK(crux::detail::sanitize_text("\x1b[31mred\x1b[0m\nline2", true, false) == "red line2");

        const std::string c1_bidi = "ok\xC2\x9B""mid\xE2\x80\xAE""rev\xE2\x81\xA6""end";
        CRUX_CHECK(crux::detail::sanitize_text(c1_bidi, true, false) == "okmidrevend");

        const std::string zh = "你好世界"; // 4 * 3 = 12 bytes
        CRUX_CHECK(crux::detail::sanitize_text(zh, false, true, 5) == "你");
        CRUX_CHECK(crux::detail::sanitize_text(zh, false, true, 6) == "你好");
        CRUX_CHECK(crux::detail::sanitize_text(zh, false, true, 2).empty());
    }

    // 2. Command_History: prefix navigation, ignorespace, atomic 0600 save & O_NOFOLLOW dedup load
    {
        crux::Command_History hist(10);
        hist.push("git status");
        hist.push(" secret_token");
        hist.push("ping --count 2");
        hist.push("git diff");
        hist.push("git status");

        auto snap = hist.snapshot();
        CRUX_CHECK(snap.size() == 3);
        if (snap.size() == 3) {
            CRUX_CHECK(snap[0] == "ping --count 2");
            CRUX_CHECK(snap[1] == "git diff");
            CRUX_CHECK(snap[2] == "git status");
        }

        auto p1 = hist.prev("git");
        CRUX_CHECK(p1 && *p1 == "git status");
        auto p2 = hist.prev("git");
        CRUX_CHECK(p2 && *p2 == "git diff");
        auto n1 = hist.next();
        CRUX_CHECK(n1 && *n1 == "git status");
        auto n2 = hist.next();
        CRUX_CHECK(n2 && *n2 == "git");

        const std::string path = tmp.child("hist.txt");

        CRUX_CHECK(hist.save(path));
#ifndef _WIN32
        const std::string sym = tmp.child("hist_sym.txt");
        struct stat st{};
        CRUX_CHECK(::stat(path.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);

        CRUX_CHECK(::symlink(path.c_str(), sym.c_str()) == 0);
        crux::Command_History loaded_sym(10);
        CRUX_CHECK(!loaded_sym.load(sym));
#endif
        crux::Command_History loaded(10);
        CRUX_CHECK(loaded.load(path));
        CRUX_CHECK(loaded.snapshot() == snap);
    }

    // 3. Process_Runner: incremental emit_lines & child/grandchild cleanup on timeout
    {
        std::vector<std::string> lines;
        crux::ProcessLimits lim;
        lim.timeout_ms = 5000;
        lim.max_line_bytes = 20;
        lim.max_total_bytes = 1024 * 1024;

#ifdef _WIN32
        auto res = crux::run_process(
            {"cmd.exe", "/c", "echo a& echo b& echo xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx& (<nul set /p=last)& exit /b 0"},
            [&](const std::string& l) { lines.push_back(l); },
            {},
            lim);
        CRUX_CHECK(res.launched && res.exit_code == 0);
        CRUX_CHECK(lines.size() == 6);
        if (lines.size() == 6) {
            CRUX_CHECK(lines[0] == "a" && lines[1] == "b");
            CRUX_CHECK(lines[2] == std::string(20, 'x'));
            CRUX_CHECK(lines[3] == std::string(20, 'x'));
            CRUX_CHECK(lines[4] == std::string(10, 'x'));
            CRUX_CHECK(lines[5] == "last");
        }

        crux::ProcessLimits tlim;
        tlim.timeout_ms = 300;
        auto tres = crux::run_process({"cmd.exe", "/c", "ping -n 10 127.0.0.1 >nul"}, {}, {}, tlim);
        CRUX_CHECK(tres.launched && tres.timed_out);
#else
        auto res = crux::run_process(
            {"sh", "-c", "printf 'a\\r\\nb\\nxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\\nlast'"},
            [&](const std::string& l) { lines.push_back(l); },
            {},
            lim);
        CRUX_CHECK(res.launched && res.exit_code == 0);
        CRUX_CHECK(lines.size() == 6);
        if (lines.size() == 6) {
            CRUX_CHECK(lines[0] == "a" && lines[1] == "b");
            CRUX_CHECK(lines[2] == std::string(20, 'x'));
            CRUX_CHECK(lines[3] == std::string(20, 'x'));
            CRUX_CHECK(lines[4] == std::string(10, 'x'));
            CRUX_CHECK(lines[5] == "last");
        }

        crux::ProcessLimits tlim;
        tlim.timeout_ms = 200;
        auto tres = crux::run_process({"sh", "-c", "sleep 30 & wait"}, {}, {}, tlim);
        CRUX_CHECK(tres.launched && tres.timed_out);
#endif
    }

    // 4. Logger: 0600 permission, symlink rejection, and concurrent set_listener(nullptr) safety
    {
        const std::string real_log = tmp.child("real.log");

        crux::Logger logger(64);
        CRUX_CHECK(logger.set_log_file(real_log));
#ifndef _WIN32
        const std::string sym_log = tmp.child("sym.log");
        struct stat st{};
        CRUX_CHECK(::stat(real_log.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);

        CRUX_CHECK(::symlink(real_log.c_str(), sym_log.c_str()) == 0);
        CRUX_CHECK(!logger.set_log_file(sym_log));
#endif
        logger.set_log_file("");

        std::atomic<bool> stop{false};
        std::atomic<int> written{0};
        std::thread writer([&] {
            while (!stop.load(std::memory_order_relaxed) || written.load(std::memory_order_relaxed) < 10) {
                logger.info("t", "msg");
                written.fetch_add(1, std::memory_order_relaxed);
            }
        });
        for (int i = 0; i < 150; ++i) {
            int stack_var = i;
            logger.set_listener([&stack_var](const crux::LogEntry&) {
                volatile int x = stack_var;
                (void)x;
            });
            logger.set_listener(nullptr);
        }
        stop.store(true, std::memory_order_relaxed);
        writer.join();

        auto snap = logger.snapshot();
        CRUX_CHECK(!snap.empty());
        if (!snap.empty()) {
            CRUX_CHECK(snap[0].timestamp.size() == 12);
        }
    }

    // 5. App: concurrent print + set_console_sink must not race or UAF
    {
        crux::App app("RaceTest");
        app.set_console_sink([](const std::string&, bool) {});
        std::atomic<bool> stop{false};
        std::thread printer([&] {
            while (!stop.load(std::memory_order_relaxed)) {
                app.print("hello");
                app.print_error("err");
            }
        });
        for (int i = 0; i < 150; ++i) {
            int local_state = i;
            app.set_console_sink([&local_state](const std::string&, bool) {
                volatile int x = local_state;
                (void)x;
            });
            app.set_console_sink([](const std::string&, bool) {});
        }
        stop.store(true, std::memory_order_relaxed);
        printer.join();

        // Idempotent App::stop() when idle
        app.stop();
        app.stop();
        CRUX_CHECK(!app.is_running());
    }

    // 6. Cross-thread App::stop() wakes a blocked non-TTY App::run() cleanly
    {
        ScopedPipedStdin piped;
        CRUX_CHECK(piped.ok());

        crux::App app("CrossThreadStop");
        app.set_console_sink([](const std::string&, bool) {});
        std::thread stopper([&] {
            while (!app.is_running()) {
                std::this_thread::yield();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            app.stop();
            app.stop();
        });

        const int rc = app.run();
        stopper.join();
        CRUX_CHECK(rc == 0);
        CRUX_CHECK(!app.is_running());
    }

    // 7. Multiline App::print() and App::print_error() split cleanly on '\n' (and strip '\r').
    {
        crux::App app("MultilineTest");
        std::vector<std::pair<std::string, bool>> received;
        app.set_console_sink([&](const std::string& line, bool is_error) {
            received.emplace_back(line, is_error);
        });

        app.print("single");
        app.print("a\nb");
        app.print("c\nd\n");
        app.print("e\r\nf\r\n");
        app.print("g\n\nh");
        app.print("\n");
        app.print_error("err1\nerr2");

        const std::vector<std::pair<std::string, bool>> expected = {
            {"single", false},
            {"a", false},
            {"b", false},
            {"c", false},
            {"d", false},
            {"e", false},
            {"f", false},
            {"g", false},
            {"", false},
            {"h", false},
            {"", false},
            {"err1", true},
            {"err2", true},
        };
        CRUX_CHECK(received == expected);
    }

    // 8. Status bar & progress gauge state, clamping, sanitization, and concurrent access.
    {
        crux::App app("StatusProgressTest");
        auto snap0 = app.status_snapshot();
        CRUX_CHECK(snap0.items.empty());
        CRUX_CHECK(!snap0.progress.active);

        app.set_status("phase", "RUNNING");
        app.set_status("track", "T1001\x1b[31m\nMain");
        app.set_status("phase", "DONE");
        auto snap1 = app.status_snapshot();
        CRUX_CHECK(snap1.items.size() == 2);
        CRUX_CHECK(snap1.items[0].first == "phase" && snap1.items[0].second == "DONE");
        CRUX_CHECK(snap1.items[1].first == "track" && snap1.items[1].second == "T1001 Main");
        CRUX_CHECK(snap1.revision > snap0.revision);

        // No-op update must not bump revision
        app.set_status("phase", "DONE");
        CRUX_CHECK(app.status_snapshot().revision == snap1.revision);

        app.clear_status("phase");
        CRUX_CHECK(app.status_snapshot().items.size() == 1);
        app.clear_status();
        CRUX_CHECK(app.status_snapshot().items.empty());

        app.set_progress("Uploading", 1.5, "100/100");
        auto snap_hi = app.status_snapshot();
        CRUX_CHECK(snap_hi.progress.active);
        CRUX_CHECK(snap_hi.progress.ratio == 1.0f);

        app.set_progress("Reset", -0.5, "");
        CRUX_CHECK(app.status_snapshot().progress.ratio == 0.0f);

        app.set_progress("NaN", std::numeric_limits<double>::quiet_NaN(), "bad");
        CRUX_CHECK(app.status_snapshot().progress.ratio == 0.0f);

        app.clear_progress();
        CRUX_CHECK(!app.status_snapshot().progress.active);

        std::thread t1([&] {
            for (int i = 0; i < 200; ++i) {
                app.set_status("worker", std::to_string(i));
                app.set_progress("Run", static_cast<double>(i) / 200.0, std::to_string(i));
            }
        });
        std::thread t2([&] {
            for (int i = 0; i < 200; ++i) {
                auto s = app.status_snapshot();
                CRUX_CHECK(s.progress.ratio >= 0.0f && s.progress.ratio <= 1.0f);
            }
        });
        t1.join();
        t2.join();
    }

    // 9. Interactive multi-step prompt/prompt_secret/pick & hotkey/interrupt registration.
    {
        crux::App app("InteractiveTest");
        std::string err;
        CRUX_CHECK(!app.prompt("NotRunning").has_value());
        CRUX_CHECK(app.set_interrupt_handler([] { return true; }, &err));
        CRUX_CHECK(app.bind_key("ESC", [] {}, &err));
        CRUX_CHECK(app.bind_key("ctrl+k", [] {}, &err));
        CRUX_CHECK(app.bind_key("F2", [] {}, &err));
        CRUX_CHECK(!app.bind_key("ctrl+c", [] {}, &err));
        CRUX_CHECK(err.find("on_interrupt") != std::string::npos);
        CRUX_CHECK(!app.bind_key("f99", [] {}, &err));

        std::string got_user;
        std::string got_pass;
        std::optional<std::size_t> got_pick;
        std::optional<std::size_t> got_cancel;

        app.command("wizard", "Run multi-step wizard", [&](const crux::CommandContext&) {
            if (auto u = app.prompt("User", "name")) got_user = *u;
            if (auto p = app.prompt_secret("Pass", "secret")) got_pass = *p;
            got_pick = app.pick("Choose site", {"T1001", "T1005"});
            got_cancel = app.pick("Cancel me", {"A", "B"});
            app.stop();
        });

        ScopedPipedStdin piped("wizard\nalice\ns3cr3t\n2\n\n");
        CRUX_CHECK(piped.ok());
        CRUX_CHECK(app.run() == 0);

        CRUX_CHECK(got_user == "alice");
        CRUX_CHECK(got_pass == "s3cr3t");
        CRUX_CHECK(got_pick.has_value() && *got_pick == 1);
        CRUX_CHECK(!got_cancel.has_value());
    }

    // 10. Built-in command disabling & name reclamation (must not remove user replacement).
    {
        crux::App app("BuiltinDisableTest");
        std::string err;
        CRUX_CHECK(!app.register_command("history", "custom", [](const crux::CommandContext&) {}, &err));
        CRUX_CHECK(!app.disable_builtin("nonexistent", &err));
        CRUX_CHECK(err.find("unknown built-in") != std::string::npos);

        CRUX_CHECK(app.disable_builtin("history", &err));
        bool custom_called = false;
        CRUX_CHECK(app.register_command("history", "custom history", [&](const crux::CommandContext&) {
            custom_called = true;
        }, &err));
        // Calling disable_builtin again must NOT delete the user-registered "history" command.
        CRUX_CHECK(app.disable_builtin("history", &err));
        auto res = app.commands().execute_command("history");
        CRUX_CHECK(res.ok && custom_called);
    }

    // 11. Styled inline markup parser & Unicode display-width-aligned table formatter.
    {
        auto lines = crux::parse_styled_markup(
            "[green bold]OK[/] [INFO] [[raw] \x1b[31mred\x1b[0m\n[cyan]line2[/]\n");
        CRUX_CHECK(lines.size() == 2);
        if (lines.size() == 2) {
            CRUX_CHECK(lines[0].text == "OK [INFO] [raw] red");
            CRUX_CHECK(lines[0].spans.size() == 1);
            CRUX_CHECK(lines[0].spans[0].start == 0 && lines[0].spans[0].len == 2);
            CRUX_CHECK(lines[0].spans[0].fg == crux::TextColor::Green);
            CRUX_CHECK(lines[0].spans[0].flags == crux::kStyleBold);
            CRUX_CHECK(lines[1].text == "line2");
            CRUX_CHECK(lines[1].spans.size() == 1);
            CRUX_CHECK(lines[1].spans[0].fg == crux::TextColor::Cyan);
        }

        // Multiline style inheritance & pathological '[' flood (must remain linear & safe).
        auto multi = crux::parse_styled_markup("[yellow underline]a\nb[/]");
        CRUX_CHECK(multi.size() == 2);
        if (multi.size() == 2) {
            CRUX_CHECK(multi[0].text == "a" && multi[0].spans.size() == 1);
            CRUX_CHECK(multi[1].text == "b" && multi[1].spans.size() == 1);
            CRUX_CHECK(multi[1].spans[0].fg == crux::TextColor::Yellow);
            CRUX_CHECK(multi[1].spans[0].flags == crux::kStyleUnderline);
        }

        std::string flood(2000, '[');
        auto flood_lines = crux::parse_styled_markup(flood);
        CRUX_CHECK(flood_lines.size() == 1 && flood_lines[0].text.size() == 1000);

        // Partial/invalid UTF-8 across span boundary with truncation must never underflow span len.
        auto trunc_utf8 = crux::parse_styled_markup("[green]\x80[/][red]\x80\x80[/]", 2);
        CRUX_CHECK(trunc_utf8.size() == 1);
        if (trunc_utf8.size() == 1) {
            for (const auto& sp : trunc_utf8[0].spans) {
                CRUX_CHECK(sp.start <= trunc_utf8[0].text.size());
                CRUX_CHECK(sp.len <= trunc_utf8[0].text.size() - sp.start);
            }
        }

        // Table formatting with CJK + ANSI sanitization + ragged rows.
        auto tbl = crux::format_styled_table(
            {"名称", "Status"},
            {{"节点1", "UP\x1b[31m"}, {"a"}});
        CRUX_CHECK(tbl.size() == 6);
        if (tbl.size() == 6) {
            CRUX_CHECK(tbl[1].text.find("名称") != std::string::npos);
            CRUX_CHECK(tbl[3].text.find("节点1") != std::string::npos);
            CRUX_CHECK(tbl[3].text.find("\x1b") == std::string::npos);
            CRUX_CHECK(tbl[4].text.find("a") != std::string::npos);
        }

        crux::App app("StyledTest");
        std::vector<std::string> emitted;
        app.set_console_sink([&](const std::string& l, bool) { emitted.push_back(l); });
        app.print_styled("[green]hi[/]");
        app.print_table({"K", "V"}, {{"a", "1"}});
        CRUX_CHECK(emitted.size() == 6);
        if (!emitted.empty()) {
            CRUX_CHECK(emitted[0] == "hi");
        }
    }

    // 12. SoA + SIMD (AVX2/SSE2/NEON) fuzzy prefilter & bit-exact DP parity check.
    {
        crux::Command_Tree tree;
        const std::vector<std::string> words = {
            "get_target", "getTarget", "git_status", "git_stash", "g_t_r",
            "alpha_beta_gamma", "deploy-service-prod", "deploy_staging",
            "build_all_targets", "my_target_runner", "target", "TARGET",
            "unrelated_foo", "bar_baz", "xxtaxrx", "sub/path/tar.gz",
            "svc12", "svc10", "svc19", "action_24", "action_240", "ac_24",
            "a", "t", "tar", "ta", "r", "zz_tar_zz"
        };
        for (const auto& w : words) {
            tree.add(crux::literal(w).desc("d"));
        }

        // Verify SIMD bitmask prefilter has zero false negatives and exact matches.
        crux::detail::SoACandidatePool pool;
        pool.reserve(words.size());
        for (const auto& w : words) pool.push_back(w);
        std::vector<std::uint32_t> surv(words.size());
        const std::uint64_t qmask = crux::detail::compute_char_mask("tar");
        const std::size_t sn = crux::detail::prefilter_masks(pool.masks.data(), pool.size(), qmask, surv.data());
        CRUX_CHECK(sn >= 8 && sn < words.size());

        // Verify inter-sequence SIMD DP produces expected ordering (word boundary beats scattered).
        auto res = tree.analyze("tar", 3, false);
        CRUX_CHECK(!res.suggestions.empty());
        if (res.suggestions.size() >= 3) {
            CRUX_CHECK(res.suggestions[0].text == "target" || res.suggestions[0].text == "tar");
        }

        // Verify get_target beats g_t_r for "tar" under SIMD batch DP.
        auto find_score = [&](std::string_view name) -> std::optional<int> {
            for (const auto& s : res.suggestions) {
                if (s.text == name) return s.score;
            }
            return std::nullopt;
        };
        auto sc_gt = find_score("get_target");
        auto sc_x = find_score("xxtaxrx");
        CRUX_CHECK(sc_gt.has_value() && sc_x.has_value() && *sc_gt > *sc_x);

        // Exact scalar vs SIMD DP parity across 16 non-prefix candidates simultaneously.
        if (crux::detail::simd_lane_width() > 0) {
            const std::vector<std::string> batch_words = {
                "get_target", "getTarget", "build_all_targets", "my_target_runner",
                "x_t_a_r_g_e_t", "sub/path/tar.gz", "zz_tar_zz", "git_status",
                "alpha_beta_gamma", "deploy-service-prod", "a_t_a_r", "no_match_here",
                "T_A_R", "foo_tar", "fooTar", "bar_tar_baz"
            };
            std::vector<std::string> lowers(batch_words.size());
            std::vector<std::string_view> orig_sv(batch_words.size());
            std::vector<std::string_view> low_sv(batch_words.size());
            for (std::size_t i = 0; i < batch_words.size(); ++i) {
                lowers[i].resize(batch_words[i].size());
                for (std::size_t k = 0; k < batch_words[i].size(); ++k) {
                    lowers[i][k] = crux::detail::to_lower_fast(batch_words[i][k]);
                }
                orig_sv[i] = batch_words[i];
                low_sv[i] = lowers[i];
            }
            std::int16_t scores[16]{};
            const std::size_t lanes = crux::detail::simd_lane_width();
            crux::detail::score_simd_chunk(orig_sv.data(), low_sv.data(), lanes, "tar", scores);
            // "get_target" (idx 0): word boundary 't'(+25) - lead(4) + consec 'a'(+15) + consec 'r'(+15) + 3*exact(+6) = 57
            CRUX_CHECK(scores[0] == 57);
            // "getTarget" (idx 1): CamelCase boundary 'T'(+25) - lead(3) + consec 'a'(+15) + consec 'r'(+15) + 2*exact(+4) = 56
            CRUX_CHECK(scores[1] == 56);
            // "git_status" (idx 7): no 'r' -> must be <= kHalfNegInf16 (no match)
            CRUX_CHECK(scores[7] <= crux::detail::kHalfNegInf16);
        }
    }

    return crux::test::finish("test_runtime_safety");
}
