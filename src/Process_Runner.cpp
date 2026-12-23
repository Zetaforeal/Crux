#include "crux/Process_Runner.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

namespace crux {

namespace {

class UniqueFd {
public:
    UniqueFd() = default;
    explicit UniqueFd(int fd) : fd_(fd) {}
    ~UniqueFd() { reset(); }

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    UniqueFd(UniqueFd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other) {
            reset(other.fd_);
            other.fd_ = -1;
        }
        return *this;
    }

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

class ChildReaper {
public:
    explicit ChildReaper(pid_t pid) noexcept : pid_(pid) {}
    ~ChildReaper() {
        if (pid_ > 0) {
            ::kill(pid_, SIGKILL);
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
        ::kill(pid_, SIGTERM);
        int status = 0;
        for (int i = 0; i < 10; ++i) {
            pid_t r = ::waitpid(pid_, &status, WNOHANG);
            if (r == pid_) {
                pid_ = -1;
                return status;
            }
            ::usleep(10000);
        }
        ::kill(pid_, SIGKILL);
        return wait();
    }

private:
    pid_t pid_ = -1;
};

bool create_pipe_cloexec(UniqueFd& read_end, UniqueFd& write_end) {
    int fds[2]{-1, -1};
    if (::pipe2(fds, O_CLOEXEC) != 0) {
        return false;
    }
    read_end.reset(fds[0]);
    write_end.reset(fds[1]);
    return true;
}

void emit_lines(std::string& buffer,
                const char* data,
                ssize_t len,
                std::size_t max_line_bytes,
                const LineCallback& cb) {
    buffer.append(data, static_cast<std::size_t>(len));
    std::size_t pos = 0;
    while (true) {
        std::size_t nl = buffer.find('\n', pos);
        if (nl == std::string::npos) {
            break;
        }
        std::size_t line_end = nl;
        if (line_end > pos && buffer[line_end - 1] == '\r') {
            --line_end;
        }
        if (cb) {
            cb(buffer.substr(pos, line_end - pos));
        }
        pos = nl + 1;
    }
    if (pos > 0) {
        buffer.erase(0, pos);
    }

    // Flush overlong lines without '\n' to bound memory usage.
    while (max_line_bytes > 0 && buffer.size() >= max_line_bytes) {
        if (cb) {
            cb(buffer.substr(0, max_line_bytes));
        }
        buffer.erase(0, max_line_bytes);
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
        !create_pipe_cloexec(exec_err_r, exec_err_w)) {
        result.error = std::string("pipe2 failed: ") + std::strerror(errno);
        return result;
    }

    pid_t pid = ::fork();
    if (pid < 0) {
        result.error = std::string("fork failed: ") + std::strerror(errno);
        return result;
    }

    if (pid == 0) {
        // Child: strictly async-signal-safe calls only.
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
        for (int fd = 3; fd < max_fd; ++fd) {
            if (fd != keep_err_fd) {
                ::close(fd);
            }
        }

        ::execvp(c_argv[0], c_argv.data());

        int err = errno;
        ssize_t ignored = ::write(keep_err_fd, &err, sizeof(err));
        (void)ignored;
        ::_exit(127);
    }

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
        result.launched = false;
        result.error = "Failed to execute '" + argv[0] + "': " + std::strerror(child_errno);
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
    char chunk[4096];

    const auto start_time = std::chrono::steady_clock::now();
    bool need_terminate = false;

    while (open_count > 0) {
        int poll_timeout = -1;
        if (limits.timeout_ms > 0) {
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - start_time)
                               .count();
            if (elapsed >= limits.timeout_ms) {
                result.timed_out = true;
                result.error = "Process timed out after " + std::to_string(limits.timeout_ms) + " ms";
                need_terminate = true;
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
            result.timed_out = true;
            result.error = "Process timed out after " + std::to_string(limits.timeout_ms) + " ms";
            need_terminate = true;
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
