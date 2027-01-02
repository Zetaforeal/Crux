#include "crux/App.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cerrno>
#include <exception>
#include <filesystem>
#include <iostream>
#include <thread>
#include <utility>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <poll.h>
#  include <termios.h>
#  include <unistd.h>
#endif

#include "crux/Registry.hpp"
#include "crux/Tui.hpp"
#include "Text_Sanitize.hpp"

namespace crux {

namespace {

constexpr std::size_t kMaxStatusItems = 32;
constexpr std::size_t kMaxStatusKeyBytes = 64;
constexpr std::size_t kMaxStatusValBytes = 128;
constexpr std::size_t kMaxProgressTextBytes = 128;

std::optional<std::string> normalize_key_spec(std::string_view raw, std::string* error_out) {
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front()))) raw.remove_prefix(1);
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) raw.remove_suffix(1);
    if (raw.empty()) {
        if (error_out) *error_out = "key specification cannot be empty";
        return std::nullopt;
    }

    std::string lower;
    lower.reserve(raw.size());
    for (char c : raw) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }

    if (lower == "esc" || lower == "escape") {
        return std::string("esc");
    }
    if (lower.starts_with("ctrl+") && lower.size() == 6) {
        const char ch = lower[5];
        if (ch == 'c') {
            if (error_out) *error_out = "use set_interrupt_handler / on_interrupt for ctrl+c";
            return std::nullopt;
        }
        if (ch >= 'a' && ch <= 'z') {
            return lower;
        }
    }
    if (lower.size() >= 2 && lower.size() <= 3 && lower[0] == 'f') {
        int num = 0;
        bool valid = true;
        for (std::size_t i = 1; i < lower.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(lower[i]))) {
                valid = false;
                break;
            }
            num = num * 10 + (lower[i] - '0');
        }
        if (valid && num >= 1 && num <= 12) {
            return "f" + std::to_string(num);
        }
    }
    if (error_out) {
        *error_out = "unsupported key specification: " + lower +
                     " (supported: esc, ctrl+a..ctrl+z except ctrl+c, f1..f12)";
    }
    return std::nullopt;
}

std::string join_segments(const std::vector<PatternSegment>& segments) {
    std::string out;
    for (const auto& seg : segments) {
        if (seg.is_argument()) break;
        if (!out.empty()) out.push_back(' ');
        out += seg.literal;
    }
    return out;
}

std::string format_log_entry(const LogEntry& e) {
    return "[" + e.timestamp + "] [" + log_level_name(e.level) + "] [" + e.source + "] " + e.message;
}

} // namespace

App::App(std::string name)
    : name_(std::move(name)),
      console_sink_([](const std::string& line, bool is_error) {
          std::string safe = detail::sanitize_text(line, /*newline_to_space=*/false, /*keep_tab=*/true);
          if (is_error) {
              std::cout << "\x1b[31m" << safe << "\x1b[0m\n";
          } else {
              std::cout << safe << "\n";
          }
      }),
      console_clear_sink_([]() {
          std::cout << "\x1b[2J\x1b[H" << std::flush;
      }) {
    register_builtins();
    plugins_.push_back(make_banner_plugin());
    plugins_.push_back(make_log_drawer_plugin());
}

App& App::set_log_file(const std::string& path) {
    if (!logger_.set_log_file(path)) {
        logger_.warn(name_, "Failed to open log file: " + path);
    }
    return *this;
}

App& App::set_history_file(const std::string& path) {
    if (is_running()) {
        return *this;
    }
    history_file_.clear();
    if (path.empty()) {
        return *this;
    }
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (exists && !history_.load(path)) {
        logger_.warn(name_, "Failed to load history file (auto-save disabled to avoid overwriting): " + path);
        return *this;
    }
    history_file_ = path;
    return *this;
}

App& App::set_console_sink(ConsoleSink sink) {
    if (sink) {
        std::lock_guard lock(sink_mu_);
        console_sink_ = std::move(sink);
    }
    return *this;
}

App& App::set_console_clear_sink(ConsoleClearSink sink) {
    if (sink) {
        std::lock_guard lock(sink_mu_);
        console_clear_sink_ = std::move(sink);
    }
    return *this;
}

void App::emit_console_lines(const std::string& text, bool is_error) const {
    std::lock_guard lock(sink_mu_);
    if (!console_sink_) {
        return;
    }
    const std::size_t first_nl = text.find('\n');
    if (first_nl == std::string::npos) {
        console_sink_(text, is_error);
        return;
    }

    std::string segment;
    std::size_t pos = 0;
    std::size_t nl = first_nl;
    while (true) {
        const std::size_t end = (nl == std::string::npos) ? text.size() : nl;
        std::size_t len = end - pos;
        if (len > 0 && text[pos + len - 1] == '\r') {
            --len;
        }
        segment.assign(text.data() + pos, len);
        console_sink_(segment, is_error);
        if (nl == std::string::npos) {
            break;
        }
        pos = nl + 1;
        // Omit spurious empty line after a single trailing '\n' (e.g. "a\nb\n").
        if (pos == text.size()) {
            break;
        }
        nl = text.find('\n', pos);
    }
}

void App::print(const std::string& line) const {
    emit_console_lines(line, false);
}

void App::print_error(const std::string& line) const {
    emit_console_lines(line, true);
}

void App::emit_styled_lines(const std::vector<StyledLine>& lines) const {
    if (lines.empty()) {
        return;
    }
    std::lock_guard lock(sink_mu_);
    if (styled_console_sink_) {
        for (const auto& line : lines) {
            styled_console_sink_(line);
        }
        return;
    }
    if (console_sink_) {
        for (const auto& line : lines) {
            console_sink_(line.text, false);
        }
    }
}

void App::print_styled(std::string_view markup) const {
    emit_styled_lines(parse_styled_markup(markup));
}

void App::print_table(const std::vector<std::string>& headers,
                      const std::vector<std::vector<std::string>>& rows) const {
    emit_styled_lines(format_styled_table(headers, rows));
}

void App::clear_console() const {
    std::lock_guard lock(sink_mu_);
    if (console_clear_sink_) {
        console_clear_sink_();
    }
}

void App::notify_status_changed() {
    status_revision_.fetch_add(1, std::memory_order_seq_cst);
    std::lock_guard lock(status_notify_mu_);
    if (status_notify_) {
        status_notify_();
    }
}

void App::set_status(std::string_view key, std::string_view value) {
    std::string safe_key = detail::sanitize_text(key, true, false, kMaxStatusKeyBytes);
    if (safe_key.empty()) {
        return;
    }
    std::string safe_val = detail::sanitize_text(value, true, false, kMaxStatusValBytes);

    bool changed = false;
    {
        std::lock_guard lock(status_mu_);
        bool found = false;
        for (auto& [k, v] : status_items_) {
            if (k == safe_key) {
                found = true;
                if (v != safe_val) {
                    v = std::move(safe_val);
                    changed = true;
                }
                break;
            }
        }
        if (!found && status_items_.size() < kMaxStatusItems) {
            status_items_.emplace_back(std::move(safe_key), std::move(safe_val));
            changed = true;
        }
    }
    if (changed) {
        notify_status_changed();
    }
}

void App::clear_status(std::string_view key) {
    const bool clear_all = key.empty();
    std::string safe_key = clear_all ? std::string{} : detail::sanitize_text(key, true, false, kMaxStatusKeyBytes);

    bool changed = false;
    {
        std::lock_guard lock(status_mu_);
        if (clear_all) {
            if (!status_items_.empty()) {
                status_items_.clear();
                changed = true;
            }
        } else {
            for (auto it = status_items_.begin(); it != status_items_.end(); ++it) {
                if (it->first == safe_key) {
                    status_items_.erase(it);
                    changed = true;
                    break;
                }
            }
        }
    }
    if (changed) {
        notify_status_changed();
    }
}

void App::set_progress(std::string_view label, double ratio, std::string_view detail_text) {
    const float clamped = std::isnan(ratio) ? 0.0f : static_cast<float>(std::clamp(ratio, 0.0, 1.0));
    std::string safe_label = detail::sanitize_text(label, true, false, kMaxProgressTextBytes);
    std::string safe_detail = detail::sanitize_text(detail_text, true, false, kMaxProgressTextBytes);

    bool changed = false;
    {
        std::lock_guard lock(status_mu_);
        if (!progress_.active || progress_.ratio != clamped ||
            progress_.label != safe_label || progress_.detail != safe_detail) {
            progress_.active = true;
            progress_.label = std::move(safe_label);
            progress_.ratio = clamped;
            progress_.detail = std::move(safe_detail);
            changed = true;
        }
    }
    if (changed) {
        notify_status_changed();
    }
}

void App::clear_progress() {
    bool changed = false;
    {
        std::lock_guard lock(status_mu_);
        if (progress_.active) {
            progress_ = ProgressState{};
            changed = true;
        }
    }
    if (changed) {
        notify_status_changed();
    }
}

StatusSnapshot App::status_snapshot() const {
    std::lock_guard lock(status_mu_);
    return StatusSnapshot{
        .revision = status_revision_.load(std::memory_order_seq_cst),
        .items = status_items_,
        .progress = progress_,
    };
}

std::optional<std::string> App::prompt(std::string_view title,
                                       std::string_view placeholder,
                                       bool secret) {
    PromptHandler handler;
    {
        std::lock_guard lock(interactive_mu_);
        handler = prompt_handler_;
    }
    if (!handler) {
        return std::nullopt;
    }
    return handler(title, placeholder, secret);
}

std::optional<std::string> App::prompt_secret(std::string_view title,
                                              std::string_view placeholder) {
    return prompt(title, placeholder, true);
}

std::optional<std::size_t> App::pick(std::string_view title,
                                     const std::vector<std::string>& items) {
    if (items.empty()) {
        return std::nullopt;
    }
    PickHandler handler;
    {
        std::lock_guard lock(interactive_mu_);
        handler = pick_handler_;
    }
    if (!handler) {
        return std::nullopt;
    }
    return handler(title, items);
}

bool App::set_interrupt_handler(std::function<bool()> handler, std::string* error_out) {
    if (is_running()) {
        if (error_out) *error_out = "cannot set interrupt handler while app is running";
        return false;
    }
    interrupt_handler_ = std::move(handler);
    return true;
}

bool App::bind_key(std::string_view key_spec,
                   std::function<void()> handler,
                   std::string* error_out) {
    if (is_running()) {
        if (error_out) *error_out = "cannot bind keys while app is running";
        return false;
    }
    if (!handler) {
        if (error_out) *error_out = "key handler cannot be null";
        return false;
    }
    auto canonical = normalize_key_spec(key_spec, error_out);
    if (!canonical) {
        return false;
    }
    key_bindings_[std::move(*canonical)] = std::move(handler);
    return true;
}

App& App::command(std::string_view pattern,
                  std::string description,
                  CommandHandler handler) {
    std::string err;
    if (!register_command(pattern, std::move(description), std::move(handler), &err)) {
        logger_.warn(name_, "Failed to register command pattern '" + std::string(pattern) + "': " + err);
    }
    return *this;
}

bool App::register_command(std::string_view pattern,
                           std::string description,
                           CommandHandler handler,
                           std::string* error_out) {
    if (is_running()) {
        if (error_out) *error_out = "cannot register commands while app is running";
        return false;
    }
    return register_pattern(tree_, pattern, std::move(description), std::move(handler), error_out);
}

bool App::disable_builtin(std::string_view name, std::string* error_out) {
    if (is_running()) {
        if (error_out) *error_out = "cannot disable built-in commands while app is running";
        return false;
    }
    const bool known = (name == "clear" || name == "help" || name == "log" ||
                        name == "history" || name == "quit");
    if (!known) {
        if (error_out) {
            *error_out = "unknown built-in command: " + std::string(name) +
                         " (valid: clear, help, log, history, quit)";
        }
        return false;
    }
    tree_.remove_protected_top_level(name);
    return true;
}

App& App::bind(std::vector<std::string> path,
               std::vector<std::string> exec_argv,
               std::string description,
               bool allow_args,
               bool end_of_options) {
    if (is_running()) {
        return *this;
    }
    ExternalCommand cmd;
    cmd.segments.reserve(path.size());
    for (auto& word : path) {
        cmd.segments.push_back(PatternSegment{std::move(word), std::nullopt});
    }
    cmd.exec_argv = std::move(exec_argv);
    cmd.description = std::move(description);
    cmd.allow_args = allow_args;
    cmd.end_of_options = end_of_options;

    const std::string source = join_segments(cmd.segments);
    OutputSink sink{
        .on_stdout = [this](const std::string& line) {
            print(line);
        },
        .on_stderr = [this, source](const std::string& line) {
            print_error(line);
            logger_.error(source, line);
        },
    };
    register_external(tree_, cmd, sink);
    return *this;
}

App& App::bind_native(CommandBuilder builder) {
    if (!is_running()) {
        tree_.add(std::move(builder));
    }
    return *this;
}

App& App::set_banner(std::string banner_text) {
    if (is_running()) {
        return *this;
    }
    for (auto& plugin : plugins_) {
        if (plugin && plugin->name() == "banner") {
            plugin = make_banner_plugin(std::move(banner_text));
            return *this;
        }
    }
    plugins_.insert(plugins_.begin(), make_banner_plugin(std::move(banner_text)));
    return *this;
}

App& App::add_plugin(std::unique_ptr<UiPlugin> plugin) {
    if (!is_running() && plugin) {
        plugins_.push_back(std::move(plugin));
    }
    return *this;
}

App& App::clear_plugins() {
    if (!is_running()) {
        plugins_.clear();
    }
    return *this;
}

void App::register_builtins() {
    tree_.add(literal("clear")
        .protect()
        .desc("Clear console output")
        .executes([this](const CommandContext&) {
            clear_console();
        }));

    tree_.add(literal("help")
        .protect()
        .desc("List available commands")
        .executes([this](const CommandContext&) {
            auto cmds = tree_.list_commands();
            std::size_t max_len = 0;
            for (const auto& cmd : cmds) {
                max_len = std::max(max_len, cmd.usage.size());
            }
            for (const auto& cmd : cmds) {
                if (cmd.description.empty()) {
                    print("  " + cmd.usage);
                } else {
                    std::string pad(max_len - cmd.usage.size() + 2, ' ');
                    print("  " + cmd.usage + pad + "- " + cmd.description);
                }
            }
        }));

    tree_.add(literal("log")
        .protect()
        .then(literal("show")
            .protect()
            .desc("Show recent log entries")
            .executes([this](const CommandContext&) {
                auto entries = logger_.snapshot();
                if (entries.empty()) {
                    print("(no log entries)");
                    return;
                }
                for (const auto& e : entries) {
                    print(format_log_entry(e));
                }
            }))
        .then(literal("clear")
            .protect()
            .desc("Clear in-memory log buffer")
            .executes([this](const CommandContext&) {
                logger_.clear();
                print("Log buffer cleared.");
            }))
        .then(literal("level")
            .protect()
            .then(arg_enum("lvl", {"debug", "info", "warn", "error"})
                .protect()
                .desc("Set minimum log level")
                .executes([this](const CommandContext& ctx) {
                    const std::string& lvl = ctx.get_string("lvl");
                    if (lvl == "debug")      logger_.set_min_level(LogLevel::Debug);
                    else if (lvl == "info")  logger_.set_min_level(LogLevel::Info);
                    else if (lvl == "warn")  logger_.set_min_level(LogLevel::Warn);
                    else if (lvl == "error") logger_.set_min_level(LogLevel::Error);
                    logger_.info(name_, "Log level set to " + lvl);
                    print("Log level set to " + lvl);
                }))));

    tree_.add(literal("history")
        .protect()
        .desc("Show recent command history")
        .executes([this](const CommandContext&) {
            auto entries = history_.snapshot();
            if (entries.empty()) {
                print("(no command history)");
                return;
            }
            for (std::size_t i = 0; i < entries.size(); ++i) {
                print("  " + std::to_string(i + 1) + "  " + entries[i]);
            }
        })
        .then(literal("clear")
            .protect()
            .desc("Clear command history")
            .executes([this](const CommandContext&) {
                history_.clear();
                print("Command history cleared.");
            })));

    tree_.add(literal("quit")
        .protect()
        .desc("Exit application")
        .executes([this](const CommandContext&) {
            stop();
        }));
}

void App::stop() {
    stop_requested_.store(true, std::memory_order_seq_cst);
    std::lock_guard lock(stop_mu_);
    if (stop_callback_) {
        stop_callback_();
    }
}

int App::run() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return -1;
    }
    stop_requested_.store(false, std::memory_order_release);

    struct RunGuard {
        std::atomic<bool>& flag;
        std::atomic<bool>& stop_flag;
        ~RunGuard() {
            stop_flag.store(false, std::memory_order_release);
            flag.store(false, std::memory_order_release);
        }
    } run_guard{running_, stop_requested_};

    logger_.info(name_, "Application started");

    constexpr std::size_t kMaxNonTtyLineBytes = 16 * 1024;

    auto execute_line = [this](const std::string& line) -> bool {
        constexpr std::size_t kMaxCaretIndent = 256;
        history_.push(line);

        // Redact leading-space (ignorespace) commands from logs just like history.
        const bool is_sensitive =
            (!line.empty() && std::isspace(static_cast<unsigned char>(line[0]))) ||
            [&] {
                const std::string clean = detail::sanitize_text(line, false, true);
                return !clean.empty() && std::isspace(static_cast<unsigned char>(clean[0]));
            }();
        logger_.info(name_, is_sensitive ? "exec: <redacted>" : ("exec: " + line));

        try {
            auto res = tree_.execute_command(line);
            if (!res.ok) {
                print_error("Error: " + res.error_message);
                print_error("  " + line);
                const std::size_t indent = std::min(res.error_pos, kMaxCaretIndent);
                print_error("  " + std::string(indent, ' ') + "^");
            }
        } catch (const std::exception& ex) {
            print_error(std::string("Command failed: ") + ex.what());
            logger_.error(name_, std::string("Unhandled exception: ") + ex.what());
        } catch (...) {
            print_error("Command failed: unknown error");
            logger_.error(name_, "Unhandled non-standard exception");
        }
        return !stop_requested_.load(std::memory_order_acquire);
    };

    auto set_stop_cb = [this](std::function<void()> cb) {
        std::lock_guard lock(stop_mu_);
        stop_callback_ = std::move(cb);
    };

    auto set_status_notify_cb = [this](std::function<void()> cb) {
        std::lock_guard lock(status_notify_mu_);
        status_notify_ = std::move(cb);
    };

    auto set_interactive_cb = [this](PromptHandler ph, PickHandler pkh) {
        std::lock_guard lock(interactive_mu_);
        prompt_handler_ = std::move(ph);
        pick_handler_ = std::move(pkh);
    };

    int rc = 0;
#ifdef _WIN32
    DWORD in_mode = 0;
    DWORD out_mode = 0;
    const bool is_tty = (::GetConsoleMode(::GetStdHandle(STD_INPUT_HANDLE), &in_mode) != 0) &&
                        (::GetConsoleMode(::GetStdHandle(STD_OUTPUT_HANDLE), &out_mode) != 0);
#else
    const bool is_tty = (::isatty(STDIN_FILENO) != 0) && (::isatty(STDOUT_FILENO) != 0);
#endif
    if (is_tty) {
#ifdef _WIN32
        ::SetConsoleOutputCP(CP_UTF8);
        ::SetConsoleCP(CP_UTF8);
#endif
        ConsoleSink saved_sink;
        ConsoleClearSink saved_clear;
        {
            std::lock_guard lock(sink_mu_);
            saved_sink = console_sink_;
            saved_clear = console_clear_sink_;
        }
        auto restore_sinks = [this, saved_sink, saved_clear]() {
            {
                std::lock_guard lock(sink_mu_);
                styled_console_sink_ = nullptr;
            }
            set_console_sink(saved_sink);
            set_console_clear_sink(saved_clear);
        };
        struct SinkGuard {
            decltype(set_stop_cb)& clear_stop;
            decltype(set_status_notify_cb)& clear_status_notify;
            decltype(set_interactive_cb)& clear_interactive;
            decltype(restore_sinks)& fn;
            ~SinkGuard() {
                clear_stop(nullptr);
                clear_status_notify(nullptr);
                clear_interactive(nullptr, nullptr);
                fn();
            }
        } guard{set_stop_cb, set_status_notify_cb, set_interactive_cb, restore_sinks};

        TuiHooks hooks{
            .app_name = name_,
            .tree = &tree_,
            .history = &history_,
            .logger = &logger_,
            .plugins = &plugins_,
            .on_execute = execute_line,
            .set_console_sink = [this](ConsoleSink sink) { set_console_sink(std::move(sink)); },
            .set_styled_console_sink = [this](std::function<void(const StyledLine&)> sink) {
                std::lock_guard lock(sink_mu_);
                styled_console_sink_ = std::move(sink);
            },
            .set_console_clear_sink = [this](ConsoleClearSink sink) { set_console_clear_sink(std::move(sink)); },
            .restore_console_sinks = restore_sinks,
            .set_stop_callback = set_stop_cb,
            .should_stop = [this]() { return stop_requested_.load(std::memory_order_acquire); },
            .status_revision = [this]() { return status_revision_.load(std::memory_order_seq_cst); },
            .status_snapshot = [this]() { return status_snapshot(); },
            .set_status_notify = set_status_notify_cb,
            .set_interactive_handlers = set_interactive_cb,
            .on_interrupt = interrupt_handler_,
            .key_bindings = &key_bindings_,
        };
        rc = run_tui(hooks);
    } else {
        print(name_ + " ready. Type 'help' for available commands.");

#ifdef _WIN32
        struct NonTtyState {
            std::mutex mu;
            std::thread::id run_thread_id;
            std::atomic<bool>* stop_requested = nullptr;
            bool closed = false;
            HANDLE run_thread_handle = nullptr;
            HANDLE h_stdin = ::GetStdHandle(STD_INPUT_HANDLE);
            std::atomic<bool> in_read{false};
            std::string read_buf;
            std::size_t buf_pos = 0;
            bool eof_reached = false;

            bool next_char(int& out_ch, bool wipe_tmp) {
                while (true) {
                    if (buf_pos < read_buf.size()) {
                        out_ch = static_cast<unsigned char>(read_buf[buf_pos++]);
                        return true;
                    }
                    if (eof_reached || closed || stop_requested->load(std::memory_order_acquire)) {
                        return false;
                    }
                    if (h_stdin == INVALID_HANDLE_VALUE || h_stdin == nullptr) {
                        eof_reached = true;
                        return false;
                    }
                    char tmp[1024];
                    DWORD n = 0;
                    in_read.store(true, std::memory_order_seq_cst);
                    if (stop_requested->load(std::memory_order_seq_cst)) {
                        in_read.store(false, std::memory_order_relaxed);
                        return false;
                    }
                    const BOOL ok = ::ReadFile(h_stdin, tmp, sizeof(tmp), &n, nullptr);
                    in_read.store(false, std::memory_order_release);
                    if (!ok) {
                        eof_reached = true;
                        return false;
                    }
                    if (n == 0) {
                        eof_reached = true;
                        return false;
                    }
                    read_buf.assign(tmp, static_cast<std::size_t>(n));
                    if (wipe_tmp) {
                        volatile char* p = tmp;
                        for (DWORD i = 0; i < n; ++i) p[i] = '\0';
                    }
                    buf_pos = 0;
                }
            }

            bool read_line(std::string& out, bool& overlong, bool secret) {
                out.clear();
                overlong = false;
                int ch = 0;
                bool got_any = false;
                while (next_char(ch, secret)) {
                    got_any = true;
                    if (ch == '\n') {
                        break;
                    }
                    if (out.size() < kMaxNonTtyLineBytes) {
                        out.push_back(static_cast<char>(ch));
                    } else {
                        overlong = true;
                    }
                }
                if (secret && buf_pos == read_buf.size()) {
                    detail::wipe_string(read_buf);
                    buf_pos = 0;
                }
                if (!got_any || stop_requested->load(std::memory_order_acquire)) {
                    if (secret) detail::wipe_string(out);
                    return false;
                }
                if (!out.empty() && out.back() == '\r') {
                    out.pop_back();
                }
                return true;
            }

            ~NonTtyState() {
                if (run_thread_handle != nullptr) {
                    ::CloseHandle(run_thread_handle);
                }
            }
        };

        auto ntty = std::make_shared<NonTtyState>();
        ntty->run_thread_id = std::this_thread::get_id();
        ntty->stop_requested = &stop_requested_;
        ntty->run_thread_handle = ::OpenThread(THREAD_TERMINATE, FALSE, ::GetCurrentThreadId());
        if (ntty->run_thread_handle != nullptr) {
            HANDLE th = ntty->run_thread_handle;
            set_stop_cb([ntty, th]() {
                // CancelSynchronousIo is edge-triggered: retry briefly if run_thread
                // is between checking stop_requested and entering kernel ReadFile.
                for (int attempt = 0; attempt < 20; ++attempt) {
                    if (::CancelSynchronousIo(th) != 0) {
                        break;
                    }
                    if (::GetLastError() != ERROR_NOT_FOUND ||
                        !ntty->in_read.load(std::memory_order_seq_cst)) {
                        break;
                    }
                    ::Sleep(1);
                }
            });
        }

        struct PipeGuard {
            decltype(set_stop_cb)& clear_stop;
            decltype(set_interactive_cb)& clear_interactive;
            std::shared_ptr<NonTtyState> state;
            ~PipeGuard() {
                clear_stop(nullptr);
                clear_interactive(nullptr, nullptr);
                std::lock_guard lock(state->mu);
                state->closed = true;
                detail::wipe_string(state->read_buf);
            }
        } pipe_guard{set_stop_cb, set_interactive_cb, ntty};

        set_interactive_cb(
            [ntty](std::string_view title, std::string_view /*placeholder*/, bool secret)
                -> std::optional<std::string> {
                if (std::this_thread::get_id() != ntty->run_thread_id) {
                    return std::nullopt;
                }
                std::lock_guard lock(ntty->mu);
                if (ntty->closed) {
                    return std::nullopt;
                }
                std::string safe_title = detail::sanitize_text(title, true, false, 128);
                std::cout << (safe_title.empty() ? "Input" : safe_title) << "> " << std::flush;

                struct EchoGuard {
                    HANDLE h = nullptr;
                    DWORD saved = 0;
                    bool active = false;
                    EchoGuard(HANDLE hin, bool disable) : h(hin) {
                        if (disable && h != nullptr && h != INVALID_HANDLE_VALUE &&
                            ::GetConsoleMode(h, &saved) != 0) {
                            if (::SetConsoleMode(h, saved & ~static_cast<DWORD>(ENABLE_ECHO_INPUT)) != 0) {
                                active = true;
                            }
                        }
                    }
                    ~EchoGuard() {
                        if (active) {
                            (void)::SetConsoleMode(h, saved);
                            std::cout << "\n" << std::flush;
                        }
                    }
                } echo_guard(ntty->h_stdin, secret);

                std::string answer;
                bool overlong = false;
                if (!ntty->read_line(answer, overlong, secret) || overlong) {
                    if (secret) detail::wipe_string(answer);
                    return std::nullopt;
                }
                return answer;
            },
            [ntty](std::string_view title, const std::vector<std::string>& items)
                -> std::optional<std::size_t> {
                if (items.empty() || std::this_thread::get_id() != ntty->run_thread_id) {
                    return std::nullopt;
                }
                std::lock_guard lock(ntty->mu);
                if (ntty->closed) {
                    return std::nullopt;
                }
                std::string safe_title = detail::sanitize_text(title, true, false, 128);
                if (!safe_title.empty()) {
                    std::cout << safe_title << "\n";
                }
                for (std::size_t i = 0; i < items.size(); ++i) {
                    std::cout << "  " << (i + 1) << ". "
                              << detail::sanitize_text(items[i], true, false, 128) << "\n";
                }
                std::cout << "Select (1-" << items.size() << ")> " << std::flush;
                std::string answer;
                bool overlong = false;
                if (!ntty->read_line(answer, overlong, false) || overlong) {
                    return std::nullopt;
                }
                std::size_t s = 0;
                while (s < answer.size() && std::isspace(static_cast<unsigned char>(answer[s]))) ++s;
                std::size_t e = answer.size();
                while (e > s && std::isspace(static_cast<unsigned char>(answer[e - 1]))) --e;
                if (s == e) {
                    return std::nullopt;
                }
                std::size_t val = 0;
                for (std::size_t i = s; i < e; ++i) {
                    if (!std::isdigit(static_cast<unsigned char>(answer[i]))) {
                        return std::nullopt;
                    }
                    val = val * 10 + static_cast<std::size_t>(answer[i] - '0');
                    if (val > items.size()) {
                        return std::nullopt;
                    }
                }
                if (val == 0) {
                    return std::nullopt;
                }
                return val - 1;
            });

        std::string line;
        while (!stop_requested_.load(std::memory_order_acquire)) {
            std::cout << name_ << "> " << std::flush;
            bool overlong = false;
            bool got = false;
            {
                std::lock_guard lock(ntty->mu);
                got = ntty->read_line(line, overlong, false);
            }
            if (!got) {
                break;
            }
            if (overlong) {
                print_error("Error: Input line exceeds maximum length");
                continue;
            }
            if (line.empty()) {
                continue;
            }
            execute_line(line);
        }
#else
        struct NonTtyState {
            std::mutex mu;
            std::thread::id run_thread_id;
            std::atomic<bool>* stop_requested = nullptr;
            bool closed = false;
            int stop_pipe[2]{-1, -1};
            std::string read_buf;
            std::size_t buf_pos = 0;
            bool eof_reached = false;

            bool next_char(int& out_ch, bool wipe_tmp) {
                while (true) {
                    if (buf_pos < read_buf.size()) {
                        out_ch = static_cast<unsigned char>(read_buf[buf_pos++]);
                        return true;
                    }
                    if (eof_reached || closed || stop_requested->load(std::memory_order_acquire)) {
                        return false;
                    }
                    if (stop_pipe[0] >= 0) {
                        struct pollfd pfds[2]{};
                        pfds[0].fd = STDIN_FILENO;
                        pfds[0].events = POLLIN;
                        pfds[1].fd = stop_pipe[0];
                        pfds[1].events = POLLIN;
                        int ready = ::poll(pfds, 2, -1);
                        if (ready < 0) {
                            if (errno == EINTR) continue;
                            return false;
                        }
                        if (stop_requested->load(std::memory_order_acquire) ||
                            (pfds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
                            return false;
                        }
                        if (!(pfds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
                            continue;
                        }
                    }
                    char tmp[1024];
                    ssize_t n = ::read(STDIN_FILENO, tmp, sizeof(tmp));
                    if (n < 0) {
                        if (errno == EINTR) continue;
                        return false;
                    }
                    if (n == 0) {
                        eof_reached = true;
                        return false;
                    }
                    read_buf.assign(tmp, static_cast<std::size_t>(n));
                    if (wipe_tmp) {
                        volatile char* p = tmp;
                        for (ssize_t i = 0; i < n; ++i) p[i] = '\0';
                    }
                    buf_pos = 0;
                }
            }

            bool read_line(std::string& out, bool& overlong, bool secret) {
                out.clear();
                overlong = false;
                int ch = 0;
                bool got_any = false;
                while (next_char(ch, secret)) {
                    got_any = true;
                    if (ch == '\n') {
                        break;
                    }
                    if (out.size() < kMaxNonTtyLineBytes) {
                        out.push_back(static_cast<char>(ch));
                    } else {
                        overlong = true;
                    }
                }
                if (secret && buf_pos == read_buf.size()) {
                    detail::wipe_string(read_buf);
                    buf_pos = 0;
                }
                if (!got_any || stop_requested->load(std::memory_order_acquire)) {
                    if (secret) detail::wipe_string(out);
                    return false;
                }
                if (!out.empty() && out.back() == '\r') {
                    out.pop_back();
                }
                return true;
            }

            ~NonTtyState() {
                if (stop_pipe[0] >= 0) ::close(stop_pipe[0]);
                if (stop_pipe[1] >= 0) ::close(stop_pipe[1]);
            }
        };

        auto ntty = std::make_shared<NonTtyState>();
        ntty->run_thread_id = std::this_thread::get_id();
        ntty->stop_requested = &stop_requested_;

        if (::pipe(ntty->stop_pipe) == 0) {
            (void)::fcntl(ntty->stop_pipe[0], F_SETFD, FD_CLOEXEC);
            (void)::fcntl(ntty->stop_pipe[1], F_SETFD, FD_CLOEXEC);
            (void)::fcntl(ntty->stop_pipe[0], F_SETFL, O_NONBLOCK);
            (void)::fcntl(ntty->stop_pipe[1], F_SETFL, O_NONBLOCK);
            const int write_fd = ntty->stop_pipe[1];
            set_stop_cb([ntty, write_fd]() {
                const char byte = 1;
                const ssize_t ignored = ::write(write_fd, &byte, 1);
                (void)ignored;
            });
        }

        struct PipeGuard {
            decltype(set_stop_cb)& clear_stop;
            decltype(set_interactive_cb)& clear_interactive;
            std::shared_ptr<NonTtyState> state;
            ~PipeGuard() {
                clear_stop(nullptr);
                clear_interactive(nullptr, nullptr);
                std::lock_guard lock(state->mu);
                state->closed = true;
                detail::wipe_string(state->read_buf);
            }
        } pipe_guard{set_stop_cb, set_interactive_cb, ntty};

        set_interactive_cb(
            [ntty](std::string_view title, std::string_view /*placeholder*/, bool secret)
                -> std::optional<std::string> {
                if (std::this_thread::get_id() != ntty->run_thread_id) {
                    return std::nullopt;
                }
                std::lock_guard lock(ntty->mu);
                if (ntty->closed) {
                    return std::nullopt;
                }
                std::string safe_title = detail::sanitize_text(title, true, false, 128);
                std::cout << (safe_title.empty() ? "Input" : safe_title) << "> " << std::flush;

                struct EchoGuard {
                    bool active = false;
                    termios saved{};
                    explicit EchoGuard(bool disable) {
                        if (disable && ::isatty(STDIN_FILENO) && ::tcgetattr(STDIN_FILENO, &saved) == 0) {
                            termios raw = saved;
                            raw.c_lflag &= ~static_cast<tcflag_t>(ECHO);
                            if (::tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0) {
                                active = true;
                            }
                        }
                    }
                    ~EchoGuard() {
                        if (active) {
                            (void)::tcsetattr(STDIN_FILENO, TCSANOW, &saved);
                            std::cout << "\n" << std::flush;
                        }
                    }
                } echo_guard(secret);

                std::string answer;
                bool overlong = false;
                if (!ntty->read_line(answer, overlong, secret) || overlong) {
                    if (secret) detail::wipe_string(answer);
                    return std::nullopt;
                }
                return answer;
            },
            [ntty](std::string_view title, const std::vector<std::string>& items)
                -> std::optional<std::size_t> {
                if (items.empty() || std::this_thread::get_id() != ntty->run_thread_id) {
                    return std::nullopt;
                }
                std::lock_guard lock(ntty->mu);
                if (ntty->closed) {
                    return std::nullopt;
                }
                std::string safe_title = detail::sanitize_text(title, true, false, 128);
                if (!safe_title.empty()) {
                    std::cout << safe_title << "\n";
                }
                for (std::size_t i = 0; i < items.size(); ++i) {
                    std::cout << "  " << (i + 1) << ". "
                              << detail::sanitize_text(items[i], true, false, 128) << "\n";
                }
                std::cout << "Select (1-" << items.size() << ")> " << std::flush;
                std::string answer;
                bool overlong = false;
                if (!ntty->read_line(answer, overlong, false) || overlong) {
                    return std::nullopt;
                }
                std::size_t s = 0;
                while (s < answer.size() && std::isspace(static_cast<unsigned char>(answer[s]))) ++s;
                std::size_t e = answer.size();
                while (e > s && std::isspace(static_cast<unsigned char>(answer[e - 1]))) --e;
                if (s == e) {
                    return std::nullopt;
                }
                std::size_t val = 0;
                for (std::size_t i = s; i < e; ++i) {
                    if (!std::isdigit(static_cast<unsigned char>(answer[i]))) {
                        return std::nullopt;
                    }
                    val = val * 10 + static_cast<std::size_t>(answer[i] - '0');
                    if (val > items.size()) {
                        return std::nullopt;
                    }
                }
                if (val == 0) {
                    return std::nullopt;
                }
                return val - 1;
            });

        std::string line;
        while (!stop_requested_.load(std::memory_order_acquire)) {
            std::cout << name_ << "> " << std::flush;
            bool overlong = false;
            bool got = false;
            {
                std::lock_guard lock(ntty->mu);
                got = ntty->read_line(line, overlong, false);
            }
            if (!got) {
                break;
            }
            if (overlong) {
                print_error("Error: Input line exceeds maximum length");
                continue;
            }
            if (line.empty()) {
                continue;
            }
            execute_line(line);
        }
#endif
    }

    if (!history_file_.empty() && !history_.save(history_file_)) {
        logger_.warn(name_, "Failed to save history file: " + history_file_);
    }

    logger_.info(name_, "Application exiting");
    logger_.flush();
    return rc;
}

} // namespace crux
