#include "crux/Process_Runner.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <string_view>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace crux {

namespace {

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

void emit_lines(std::string& buffer,
                const char* data,
                ssize_t len,
                std::size_t max_line_bytes,
                const LineCallback& cb) {
    if (len <= 0) {
        return;
    }

    auto emit_chunked = [&](std::string_view line) {
        if (!cb) return;
        if (max_line_bytes == 0 || line.size() <= max_line_bytes) {
            cb(std::string(line));
            return;
        }
        std::size_t off = 0;
        while (off < line.size()) {
            const std::size_t take = std::min(max_line_bytes, line.size() - off);
            cb(std::string(line.substr(off, take)));
            off += take;
        }
    };

    auto flush_overlong_buffer = [&]() {
        if (max_line_bytes == 0 || buffer.size() < max_line_bytes) {
            return;
        }
        std::size_t off = 0;
        while (buffer.size() - off >= max_line_bytes) {
            if (cb) {
                cb(buffer.substr(off, max_line_bytes));
            }
            off += max_line_bytes;
        }
        if (off > 0) {
            buffer.erase(0, off);
        }
    };

    std::string_view sv(data, static_cast<std::size_t>(len));

    if (!buffer.empty()) {
        const std::size_t nl = sv.find('\n');
        if (nl == std::string_view::npos) {
            buffer.append(sv);
            flush_overlong_buffer();
            return;
        }
        buffer.append(sv.data(), nl);
        if (!buffer.empty() && buffer.back() == '\r') {
            buffer.pop_back();
        }
        emit_chunked(buffer);
        buffer.clear();
        sv.remove_prefix(nl + 1);
    }

    while (!sv.empty()) {
        const std::size_t nl = sv.find('\n');
        if (nl == std::string_view::npos) {
            break;
        }
        std::string_view line = sv.substr(0, nl);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        emit_chunked(line);
        sv.remove_prefix(nl + 1);
    }

    if (!sv.empty()) {
        if (max_line_bytes > 0 && sv.size() >= max_line_bytes) {
            std::size_t off = 0;
            while (sv.size() - off >= max_line_bytes) {
                if (cb) {
                    cb(std::string(sv.substr(off, max_line_bytes)));
                }
                off += max_line_bytes;
            }
            sv.remove_prefix(off);
        }
        if (!sv.empty()) {
            buffer.append(sv);
        }
    }
}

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
                    emit_lines(buffers[i], chunk, n, limits.max_line_bytes, *callbacks[i]);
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
}

} // namespace crux
