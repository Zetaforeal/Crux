#include "crux/Process_Runner.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string_view>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <mutex>
#  include <thread>
#  include <windows.h>
#else
#  include <csignal>
#  include <fcntl.h>
#  include <poll.h>
#  include <sys/syscall.h>
#  include <sys/wait.h>
#  include <unistd.h>
#endif

namespace crux {

namespace {

void emit_lines(std::string& buffer,
                const char* data,
                std::size_t len,
                std::size_t max_line_bytes,
                const LineCallback& cb) {
    if (len == 0 || !cb) {
        return;
    }

    std::string scratch;
    auto emit_chunked = [&](std::string_view line) {
        if (max_line_bytes == 0 || line.size() <= max_line_bytes) {
            scratch.assign(line.data(), line.size());
            cb(scratch);
            return;
        }
        std::size_t off = 0;
        while (off < line.size()) {
            const std::size_t take = std::min(max_line_bytes, line.size() - off);
            scratch.assign(line.data() + off, take);
            cb(scratch);
            off += take;
        }
    };

    auto strip_cr = [](std::string_view sv) -> std::string_view {
        if (!sv.empty() && sv.back() == '\r') {
            sv.remove_suffix(1);
        }
        return sv;
    };

    auto append_bounded = [&](std::string_view chunk) {
        if (max_line_bytes == 0) {
            buffer.append(chunk);
            return;
        }
        while (!chunk.empty()) {
            const std::size_t room = (buffer.size() < max_line_bytes) ? (max_line_bytes - buffer.size()) : 0;
            if (room > 0) {
                const std::size_t take = std::min(room, chunk.size());
                buffer.append(chunk.data(), take);
                chunk.remove_prefix(take);
            }
            if (buffer.size() >= max_line_bytes) {
                cb(buffer);
                buffer.clear();
            }
        }
    };

    std::string_view incoming(data, len);
    std::size_t pos = 0;

    if (!buffer.empty()) {
        const std::size_t nl = incoming.find('\n');
        if (nl == std::string_view::npos) {
            append_bounded(incoming);
            return;
        }
        append_bounded(incoming.substr(0, nl));
        if (!buffer.empty() && buffer.back() == '\r') {
            buffer.pop_back();
        }
        if (max_line_bytes == 0 || buffer.size() <= max_line_bytes) {
            cb(buffer);
        } else {
            emit_chunked(buffer);
        }
        buffer.clear();
        pos = nl + 1;
    }

    while (pos < incoming.size()) {
        const std::size_t nl = incoming.find('\n', pos);
        if (nl == std::string_view::npos) {
            append_bounded(incoming.substr(pos));
            return;
        }
        emit_chunked(strip_cr(incoming.substr(pos, nl - pos)));
        pos = nl + 1;
    }
}

#ifdef _WIN32

std::string format_win32_error(DWORD err) {
    char* msg = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD n = ::FormatMessageA(flags, nullptr, err, 0, reinterpret_cast<LPSTR>(&msg), 0, nullptr);
    std::string out;
    if (n > 0 && msg != nullptr) {
        out.assign(msg, n);
        while (!out.empty() && (out.back() == '\r' || out.back() == '\n' || out.back() == ' ')) {
            out.pop_back();
        }
        ::LocalFree(msg);
    } else {
        out = "win32 error " + std::to_string(err);
    }
    return out;
}

class UniqueHandle {
public:
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE h) noexcept : h_(h) {}
    ~UniqueHandle() { reset(); }

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    HANDLE get() const noexcept { return h_; }
    explicit operator bool() const noexcept { return h_ != nullptr && h_ != INVALID_HANDLE_VALUE; }

    void reset(HANDLE h = nullptr) noexcept {
        if (h_ != nullptr && h_ != INVALID_HANDLE_VALUE) {
            ::CloseHandle(h_);
        }
        h_ = h;
    }

private:
    HANDLE h_ = nullptr;
};

bool utf8_to_wide_strict(std::string_view s, std::wstring& out) {
    out.clear();
    if (s.empty()) return true;
    const int n = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                        s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return false;
    out.resize(static_cast<std::size_t>(n));
    ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                          s.data(), static_cast<int>(s.size()), out.data(), n);
    return true;
}

// Implements Microsoft CommandLineToArgvW quoting rules to prevent argument injection.
bool build_windows_cmdline(const std::vector<std::string>& argv, std::wstring& out) {
    out.clear();
    std::wstring warg;
    for (std::size_t idx = 0; idx < argv.size(); ++idx) {
        const std::string& arg = argv[idx];
        if (arg.find('\0') != std::string::npos ||
            arg.find('\r') != std::string::npos ||
            arg.find('\n') != std::string::npos) {
            return false;
        }
        if (!utf8_to_wide_strict(arg, warg)) {
            return false;
        }
        if (idx > 0) {
            out.push_back(L' ');
        }
        const bool need_quote = warg.empty() ||
                                warg.find_first_of(L" \t\"") != std::wstring::npos;
        if (!need_quote) {
            out.append(warg);
            continue;
        }
        out.push_back(L'"');
        std::size_t backslashes = 0;
        for (wchar_t ch : warg) {
            if (ch == L'\\') {
                ++backslashes;
            } else if (ch == L'"') {
                out.append(backslashes * 2 + 1, L'\\');
                out.push_back(L'"');
                backslashes = 0;
            } else {
                if (backslashes > 0) {
                    out.append(backslashes, L'\\');
                    backslashes = 0;
                }
                out.push_back(ch);
            }
        }
        if (backslashes > 0) {
            out.append(backslashes * 2, L'\\');
        }
        out.push_back(L'"');
    }
    return true;
}

#else

std::string format_errno(int err) {
    char buf[128]{};
#if defined(_GNU_SOURCE) && defined(__GLIBC__)
    const char* msg = ::strerror_r(err, buf, sizeof(buf));
    return msg ? std::string(msg) : ("errno " + std::to_string(err));
#else
    if (::strerror_r(err, buf, sizeof(buf)) == 0) {
        return std::string(buf);
    }
    return "errno " + std::to_string(err);
#endif
}

class UniqueFd {
public:
    UniqueFd() = default;
    ~UniqueFd() { reset(); }

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    int get() const noexcept { return fd_; }

    void reset(int new_fd = -1) noexcept {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = new_fd;
    }

private:
    int fd_ = -1;
};

bool ensure_fd_above_stdio(UniqueFd& fd_holder) {
    const int cur = fd_holder.get();
    if (cur < 0 || cur >= 3) {
        return true;
    }
    const int duped = ::fcntl(cur, F_DUPFD_CLOEXEC, 3);
    if (duped < 0) {
        return false;
    }
    fd_holder.reset(duped);
    return true;
}

class ChildReaper {
public:
    explicit ChildReaper(pid_t pid) noexcept : pid_(pid) {}
    ~ChildReaper() {
        if (pid_ > 0) {
            if (::kill(-pid_, SIGKILL) != 0) {
                ::kill(pid_, SIGKILL);
            }
            int status = 0;
            while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {}
        }
    }

    ChildReaper(const ChildReaper&) = delete;
    ChildReaper& operator=(const ChildReaper&) = delete;

    int wait() noexcept {
        int status = 0;
        if (pid_ > 0) {
            while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {}
            pid_ = -1;
        }
        return status;
    }

    int terminate_and_wait() noexcept {
        if (pid_ <= 0) return 0;
        if (::kill(-pid_, SIGTERM) != 0) {
            ::kill(pid_, SIGTERM);
        }
        int status = 0;
        for (int i = 0; i < 10; ++i) {
            pid_t r = ::waitpid(pid_, &status, WNOHANG);
            if (r == pid_) {
                pid_ = -1;
                return status;
            }
            ::usleep(10000);
        }
        if (::kill(-pid_, SIGKILL) != 0) {
            ::kill(pid_, SIGKILL);
        }
        return wait();
    }

private:
    pid_t pid_ = -1;
};

bool create_pipe_cloexec(UniqueFd& read_end, UniqueFd& write_end) {
    int fds[2]{-1, -1};
#if defined(__linux__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    if (::pipe2(fds, O_CLOEXEC) != 0) {
        return false;
    }
#else
    if (::pipe(fds) != 0) {
        return false;
    }
    if (::fcntl(fds[0], F_SETFD, FD_CLOEXEC) != 0 ||
        ::fcntl(fds[1], F_SETFD, FD_CLOEXEC) != 0) {
        const int saved_errno = errno;
        ::close(fds[0]);
        ::close(fds[1]);
        errno = saved_errno;
        return false;
    }
#endif
    read_end.reset(fds[0]);
    write_end.reset(fds[1]);
    return true;
}

#endif // _WIN32

} // namespace

ProcessResult run_process(const std::vector<std::string>& argv,
                          const LineCallback& on_stdout,
                          const LineCallback& on_stderr,
                          ProcessLimits limits) {
    ProcessResult result;
    if (argv.empty() || argv[0].empty()) {
        result.error = "Empty command";
        return result;
    }

#ifdef _WIN32
    std::wstring cmdline;
    if (!build_windows_cmdline(argv, cmdline)) {
        result.error = "Invalid UTF-8 or control character in process arguments";
        return result;
    }

    // Create a Job Object with KILL_ON_JOB_CLOSE so child + all grandchildren are
    // terminated atomically on timeout, error, or parent crash.
    UniqueHandle job(::CreateJobObjectW(nullptr, nullptr));
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        (void)::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }

    // Create pipes non-inheritable by default, then mark ONLY the child write ends inheritable
    // so read ends never have a transient inheritance window.
    constexpr DWORD kPipeBufferBytes = 65536;
    HANDLE raw_out_r = nullptr, raw_out_w = nullptr;
    HANDLE raw_err_r = nullptr, raw_err_w = nullptr;
    if (!::CreatePipe(&raw_out_r, &raw_out_w, nullptr, kPipeBufferBytes) ||
        !::CreatePipe(&raw_err_r, &raw_err_w, nullptr, kPipeBufferBytes)) {
        if (raw_out_r) ::CloseHandle(raw_out_r);
        if (raw_out_w) ::CloseHandle(raw_out_w);
        if (raw_err_r) ::CloseHandle(raw_err_r);
        if (raw_err_w) ::CloseHandle(raw_err_w);
        result.error = "Failed to create process pipes: " + format_win32_error(::GetLastError());
        return result;
    }
    UniqueHandle out_r(raw_out_r), out_w(raw_out_w);
    UniqueHandle err_r(raw_err_r), err_w(raw_err_w);
    if (!::SetHandleInformation(out_w.get(), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) ||
        !::SetHandleInformation(err_w.get(), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
        result.error = "Failed to configure pipe handle inheritance: " + format_win32_error(::GetLastError());
        return result;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    UniqueHandle null_in(::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!null_in) {
        result.error = "Failed to open NUL device: " + format_win32_error(::GetLastError());
        return result;
    }

    // Restrict inherited handles strictly to {null_in, out_w, err_w} via PROC_THREAD_ATTRIBUTE_HANDLE_LIST
    // so unrelated parent handles (log files, sockets, other concurrent pipes) never leak into the child.
    HANDLE inherit_list[3] = {null_in.get(), out_w.get(), err_w.get()};
    SIZE_T attr_size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<char> attr_buf(attr_size);
    auto* attr_list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
    bool attr_initialized = false;
    struct AttrGuard {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        bool& active;
        ~AttrGuard() {
            if (active) ::DeleteProcThreadAttributeList(list);
        }
    } attr_guard{attr_list, attr_initialized};

    if (!::InitializeProcThreadAttributeList(attr_list, 1, 0, &attr_size)) {
        result.error = "Failed to initialize process attribute list: " + format_win32_error(::GetLastError());
        return result;
    }
    attr_initialized = true;
    if (!::UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                     inherit_list, sizeof(inherit_list), nullptr, nullptr)) {
        result.error = "Failed to update process attribute list: " + format_win32_error(::GetLastError());
        return result;
    }

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = null_in.get();
    si.StartupInfo.hStdOutput = out_w.get();
    si.StartupInfo.hStdError = err_w.get();
    si.lpAttributeList = attr_list;

    PROCESS_INFORMATION pi{};
    const DWORD flags = CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT;
    if (!::CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, TRUE,
                          flags, nullptr, nullptr, &si.StartupInfo, &pi)) {
        result.error = "Failed to exec '" + argv[0] + "': " + format_win32_error(::GetLastError());
        return result;
    }

    UniqueHandle proc_h(pi.hProcess);
    UniqueHandle thread_h(pi.hThread);

    bool in_job = false;
    if (job && ::AssignProcessToJobObject(job.get(), proc_h.get())) {
        in_job = true;
    }
    ::ResumeThread(thread_h.get());
    thread_h.reset();

    // Parent MUST close child-side write handles so reader threads observe EOF when child exits.
    out_w.reset();
    err_w.reset();
    null_in.reset();

    result.launched = true;

    UniqueHandle limit_ev(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    std::atomic<std::size_t> total_bytes{0};
    std::atomic<bool> truncated{false};
    std::mutex cb_mu;
    std::string out_buf;
    std::string err_buf;

    auto read_pipe = [&](HANDLE pipe_h, std::string& buf, const LineCallback& cb) {
        LineCallback locked_cb;
        if (cb) {
            locked_cb = [&](const std::string& line) {
                std::lock_guard lock(cb_mu);
                cb(line);
            };
        }
        char chunk[16384];
        while (true) {
            DWORD n = 0;
            if (!::ReadFile(pipe_h, chunk, sizeof(chunk), &n, nullptr) || n == 0) {
                break;
            }
            if (truncated.load(std::memory_order_relaxed)) {
                break;
            }
            std::size_t emit_len = static_cast<std::size_t>(n);
            if (limits.max_total_bytes > 0) {
                const std::size_t prev = total_bytes.fetch_add(emit_len, std::memory_order_relaxed);
                if (prev >= limits.max_total_bytes) {
                    truncated.store(true, std::memory_order_relaxed);
                    if (limit_ev) ::SetEvent(limit_ev.get());
                    break;
                }
                if (prev + emit_len > limits.max_total_bytes) {
                    emit_len = limits.max_total_bytes - prev;
                    truncated.store(true, std::memory_order_relaxed);
                    if (limit_ev) ::SetEvent(limit_ev.get());
                }
            }
            if (emit_len > 0 && locked_cb) {
                emit_lines(buf, chunk, emit_len, limits.max_line_bytes, locked_cb);
            }
            if (truncated.load(std::memory_order_relaxed)) {
                break;
            }
        }
    };

    std::thread out_reader;
    std::thread err_reader;
    struct ThreadJoiner {
        std::thread& t1;
        std::thread& t2;
        ~ThreadJoiner() {
            if (t1.joinable()) t1.join();
            if (t2.joinable()) t2.join();
        }
    } joiner{out_reader, err_reader};

    out_reader = std::thread(read_pipe, out_r.get(), std::ref(out_buf), std::cref(on_stdout));
    err_reader = std::thread(read_pipe, err_r.get(), std::ref(err_buf), std::cref(on_stderr));

    DWORD wait_ms = INFINITE;
    if (limits.timeout_ms > 0) {
        const auto clamped = std::min<std::uint64_t>(
            static_cast<std::uint64_t>(limits.timeout_ms),
            static_cast<std::uint64_t>(INFINITE - 1));
        wait_ms = static_cast<DWORD>(clamped);
    }

    DWORD wait_rc = WAIT_FAILED;
    if (limit_ev) {
        HANDLE wait_handles[2] = {proc_h.get(), limit_ev.get()};
        wait_rc = ::WaitForMultipleObjects(2, wait_handles, FALSE, wait_ms);
    } else {
        wait_rc = ::WaitForSingleObject(proc_h.get(), wait_ms);
    }

    bool terminated_early = false;
    if (wait_rc == WAIT_TIMEOUT) {
        result.timed_out = true;
        terminated_early = true;
    } else if (limit_ev && wait_rc == WAIT_OBJECT_0 + 1) {
        result.output_truncated = true;
        result.error = "Process output exceeded limit";
        terminated_early = true;
    } else if (wait_rc == WAIT_FAILED) {
        result.error = "Failed to wait for process: " + format_win32_error(::GetLastError());
        terminated_early = true;
    }

    if (terminated_early) {
        if (in_job) {
            ::TerminateJobObject(job.get(), 1);
        } else {
            ::TerminateProcess(proc_h.get(), 1);
        }
        ::WaitForSingleObject(proc_h.get(), 5000);
        if (!in_job) {
            if (out_reader.joinable()) {
                (void)::CancelSynchronousIo(static_cast<HANDLE>(out_reader.native_handle()));
            }
            if (err_reader.joinable()) {
                (void)::CancelSynchronousIo(static_cast<HANDLE>(err_reader.native_handle()));
            }
        }
    } else if (in_job) {
        // Ensure no detached grandchild holds the stdout/stderr write handles open indefinitely.
        ::TerminateJobObject(job.get(), 0);
    }

    if (out_reader.joinable()) out_reader.join();
    if (err_reader.joinable()) err_reader.join();

    if (!out_buf.empty() && on_stdout) {
        if (out_buf.back() == '\r') out_buf.pop_back();
        on_stdout(out_buf);
    }
    if (!err_buf.empty() && on_stderr) {
        if (err_buf.back() == '\r') err_buf.pop_back();
        on_stderr(err_buf);
    }

    result.output_truncated = result.output_truncated || truncated.load(std::memory_order_relaxed);
    DWORD exit_code = 0;
    if (::GetExitCodeProcess(proc_h.get(), &exit_code)) {
        result.exit_code = static_cast<int>(exit_code);
    } else {
        result.exit_code = -1;
    }
    if (result.timed_out) {
        result.exit_code = -1;
        result.error = "Process timed out after " + std::to_string(limits.timeout_ms) + " ms";
    } else if (result.output_truncated && result.error.empty()) {
        result.error = "Process output exceeded limit";
    }
    return result;
#else

    // Prepare execvp arguments and FD upper bound BEFORE fork() (async-signal-safe).
    std::vector<char*> c_argv;
    c_argv.reserve(argv.size() + 1);
    for (const auto& s : argv) {
        c_argv.push_back(const_cast<char*>(s.c_str()));
    }
    c_argv.push_back(nullptr);

    long sys_max_fd = ::sysconf(_SC_OPEN_MAX);
    const int max_fd = (sys_max_fd > 3 && sys_max_fd <= 4096)
                           ? static_cast<int>(sys_max_fd)
                           : 4096;

    UniqueFd out_r, out_w;
    UniqueFd err_r, err_w;
    UniqueFd exec_err_r, exec_err_w;

    if (!create_pipe_cloexec(out_r, out_w) ||
        !create_pipe_cloexec(err_r, err_w) ||
        !create_pipe_cloexec(exec_err_r, exec_err_w) ||
        !ensure_fd_above_stdio(out_w) ||
        !ensure_fd_above_stdio(err_w) ||
        !ensure_fd_above_stdio(exec_err_w)) {
        result.error = "pipe failed: " + format_errno(errno);
        return result;
    }

    pid_t pid = ::fork();
    if (pid < 0) {
        result.error = "fork failed: " + format_errno(errno);
        return result;
    }

    if (pid == 0) {
        // Child: strictly async-signal-safe calls only.
        ::setpgid(0, 0);

        int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            if (devnull != STDIN_FILENO) {
                ::dup2(devnull, STDIN_FILENO);
                ::close(devnull);
            }
        }

        if (out_w.get() != STDOUT_FILENO) {
            ::dup2(out_w.get(), STDOUT_FILENO);
        }
        if (err_w.get() != STDERR_FILENO) {
            ::dup2(err_w.get(), STDERR_FILENO);
        }

        // Close all inherited FDs except stdin/stdout/stderr and exec_err_w (which is O_CLOEXEC).
        const int keep_err_fd = exec_err_w.get();
        bool closed_via_range = false;
#if defined(__linux__) && defined(SYS_close_range)
        bool ok_lo = (keep_err_fd <= 3) ||
                     (::syscall(SYS_close_range, 3U, static_cast<unsigned int>(keep_err_fd - 1), 0U) == 0);
        bool ok_hi = (::syscall(SYS_close_range, static_cast<unsigned int>(keep_err_fd + 1), ~0U, 0U) == 0);
        closed_via_range = ok_lo && ok_hi;
#endif
        if (!closed_via_range) {
            for (int fd = 3; fd < max_fd; ++fd) {
                if (fd != keep_err_fd) {
                    ::close(fd);
                }
            }
        }

        ::execvp(c_argv[0], c_argv.data());

        int err = errno;
        ssize_t ignored = ::write(keep_err_fd, &err, sizeof(err));
        (void)ignored;
        ::_exit(127);
    }

    ::setpgid(pid, pid);
    ChildReaper reaper(pid);
    out_w.reset();
    err_w.reset();
    exec_err_w.reset();

    int child_errno = 0;
    ssize_t n_err = 0;
    do {
        n_err = ::read(exec_err_r.get(), &child_errno, sizeof(child_errno));
    } while (n_err < 0 && errno == EINTR);
    exec_err_r.reset();

    if (n_err == static_cast<ssize_t>(sizeof(child_errno))) {
        reaper.wait();
        result.error = "Failed to execute '" + argv[0] + "': " + format_errno(child_errno);
        return result;
    }

    result.launched = true;

    struct pollfd pfds[2]{};
    pfds[0].fd = out_r.get();
    pfds[0].events = POLLIN;
    pfds[1].fd = err_r.get();
    pfds[1].events = POLLIN;

    std::string buffers[2];
    const LineCallback* callbacks[2] = {&on_stdout, &on_stderr};
    int open_count = 2;
    std::size_t total_bytes = 0;
    char chunk[16384];

    const auto start_time = std::chrono::steady_clock::now();
    bool need_terminate = false;

    auto mark_timeout = [&]() {
        result.timed_out = true;
        result.error = "Process timed out after " + std::to_string(limits.timeout_ms) + " ms";
        need_terminate = true;
    };

    while (open_count > 0) {
        int poll_timeout = -1;
        if (limits.timeout_ms > 0) {
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - start_time)
                               .count();
            if (elapsed >= limits.timeout_ms) {
                mark_timeout();
                break;
            }
            poll_timeout = static_cast<int>(limits.timeout_ms - elapsed);
        }

        int ready = ::poll(pfds, 2, poll_timeout);
        if (ready < 0) {
            if (errno == EINTR) continue;
            need_terminate = true;
            break;
        }
        if (ready == 0) {
            mark_timeout();
            break;
        }

        for (int i = 0; i < 2; ++i) {
            if (pfds[i].fd < 0) continue;
            if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
                ssize_t n = ::read(pfds[i].fd, chunk, sizeof(chunk));
                if (n > 0) {
                    total_bytes += static_cast<std::size_t>(n);
                    if (limits.max_total_bytes > 0 && total_bytes > limits.max_total_bytes) {
                        result.output_truncated = true;
                        result.error = "Process output exceeded limit";
                        need_terminate = true;
                        open_count = 0;
                        break;
                    }
                    emit_lines(buffers[i], chunk, static_cast<std::size_t>(n), limits.max_line_bytes, *callbacks[i]);
                } else if (n == 0 || (n < 0 && errno != EINTR)) {
                    if (!buffers[i].empty() && *callbacks[i]) {
                        (*callbacks[i])(buffers[i]);
                        buffers[i].clear();
                    }
                    pfds[i].fd = -1;
                    --open_count;
                }
            }
        }
    }

    // Close read ends before waiting so child cannot block on a full pipe.
    out_r.reset();
    err_r.reset();

    const int status = need_terminate ? reaper.terminate_and_wait() : reaper.wait();

    if (WIFEXITED(status)) {
        result.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        result.exit_code = 128 + WTERMSIG(status);
    }

    return result;
#endif
}

} // namespace crux
