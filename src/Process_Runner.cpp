#include "crux/Process_Runner.hpp"

#include <cerrno>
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

    int get() const { return fd_; }

    void reset(int new_fd = -1) {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = new_fd;
    }

private:
    int fd_ = -1;
};

bool create_pipe(UniqueFd& read_end, UniqueFd& write_end, bool cloexec = false) {
    int fds[2]{-1, -1};
    int rc = cloexec ? ::pipe2(fds, O_CLOEXEC) : ::pipe(fds);
    if (rc != 0) {
        return false;
    }
    read_end.reset(fds[0]);
    write_end.reset(fds[1]);
    return true;
}

void emit_lines(std::string& buffer, const char* data, ssize_t len, const LineCallback& cb) {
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
}

} // namespace

ProcessResult run_process(const std::vector<std::string>& argv,
                          const LineCallback& on_stdout,
                          const LineCallback& on_stderr) {
    ProcessResult result;
    if (argv.empty() || argv[0].empty()) {
        result.error = "Empty command";
        return result;
    }

    UniqueFd out_r, out_w;
    UniqueFd err_r, err_w;
    UniqueFd exec_err_r, exec_err_w;

    if (!create_pipe(out_r, out_w) ||
        !create_pipe(err_r, err_w) ||
        !create_pipe(exec_err_r, exec_err_w, true)) {
        result.error = std::string("pipe failed: ") + std::strerror(errno);
        return result;
    }

    pid_t pid = ::fork();
    if (pid < 0) {
        result.error = std::string("fork failed: ") + std::strerror(errno);
        return result;
    }

    if (pid == 0) {
        out_r.reset();
        err_r.reset();
        exec_err_r.reset();

        ::dup2(out_w.get(), STDOUT_FILENO);
        ::dup2(err_w.get(), STDERR_FILENO);
        out_w.reset();
        err_w.reset();

        std::vector<char*> c_argv;
        c_argv.reserve(argv.size() + 1);
        for (const auto& s : argv) {
            c_argv.push_back(const_cast<char*>(s.c_str()));
        }
        c_argv.push_back(nullptr);

        ::execvp(c_argv[0], c_argv.data());

        int err = errno;
        ssize_t ignored = ::write(exec_err_w.get(), &err, sizeof(err));
        (void)ignored;
        ::_exit(127);
    }

    out_w.reset();
    err_w.reset();
    exec_err_w.reset();

    // If execvp failed in child, errno arrives before EOF on exec_err_r.
    int child_errno = 0;
    ssize_t n_err = 0;
    do {
        n_err = ::read(exec_err_r.get(), &child_errno, sizeof(child_errno));
    } while (n_err < 0 && errno == EINTR);
    exec_err_r.reset();

    if (n_err == static_cast<ssize_t>(sizeof(child_errno))) {
        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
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
    char chunk[4096];

    while (open_count > 0) {
        int ready = ::poll(pfds, 2, -1);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }

        for (int i = 0; i < 2; ++i) {
            if (pfds[i].fd < 0) continue;
            if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
                ssize_t n = ::read(pfds[i].fd, chunk, sizeof(chunk));
                if (n > 0) {
                    emit_lines(buffers[i], chunk, n, *callbacks[i]);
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

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

    if (WIFEXITED(status)) {
        result.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        result.exit_code = 128 + WTERMSIG(status);
    }

    return result;
}

} // namespace crux
