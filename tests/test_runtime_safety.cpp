#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "crux/App.hpp"
#include "crux/Command_History.hpp"
#include "crux/Logger.hpp"
#include "crux/Process_Runner.hpp"
#include "Text_Sanitize.hpp"
#include "test_harness.hpp"

namespace {

class TempDir {
public:
    TempDir() {
        const char* base = std::getenv("TMPDIR");
        std::string tmpl = (base && base[0] != '\0') ? std::string(base) : "/tmp";
        if (!tmpl.empty() && tmpl.back() != '/') {
            tmpl.push_back('/');
        }
        tmpl += "crux_test_XXXXXX";
        if (char* created = ::mkdtemp(tmpl.data())) {
            path_ = created;
        }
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
        const std::string sym = tmp.child("hist_sym.txt");

        CRUX_CHECK(hist.save(path));
        struct stat st{};
        CRUX_CHECK(::stat(path.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);

        CRUX_CHECK(::symlink(path.c_str(), sym.c_str()) == 0);
        crux::Command_History loaded(10);
        CRUX_CHECK(!loaded.load(sym));
        CRUX_CHECK(loaded.load(path));
        CRUX_CHECK(loaded.snapshot() == snap);
    }

    // 3. Process_Runner: incremental emit_lines & grandchild process group cleanup on timeout
    {
        std::vector<std::string> lines;
        crux::ProcessLimits lim;
        lim.timeout_ms = 5000;
        lim.max_line_bytes = 20;
        lim.max_total_bytes = 1024 * 1024;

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
    }

    // 4. Logger: 0600 permission, symlink rejection, and concurrent set_listener(nullptr) safety
    {
        const std::string real_log = tmp.child("real.log");
        const std::string sym_log = tmp.child("sym.log");

        crux::Logger logger(64);
        CRUX_CHECK(logger.set_log_file(real_log));
        struct stat st{};
        CRUX_CHECK(::stat(real_log.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);

        CRUX_CHECK(::symlink(real_log.c_str(), sym_log.c_str()) == 0);
        CRUX_CHECK(!logger.set_log_file(sym_log));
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
        int pfd[2]{-1, -1};
        CRUX_CHECK(::pipe(pfd) == 0);
        const int saved_stdin = ::dup(STDIN_FILENO);
        CRUX_CHECK(saved_stdin >= 0);
        if (pfd[0] != STDIN_FILENO) {
            CRUX_CHECK(::dup2(pfd[0], STDIN_FILENO) >= 0);
            ::close(pfd[0]);
        }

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

        ::dup2(saved_stdin, STDIN_FILENO);
        ::close(saved_stdin);
        ::close(pfd[1]);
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

    return crux::test::finish("test_runtime_safety");
}
