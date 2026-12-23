#include "child.hpp"

#include "lol/os/process.hpp"
#include "lol/tools/process.hpp"

#include "../../support/platform.hpp"
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <format>
#include <system_error>
#include <utility>

extern char** environ;

namespace lol::e2e {

namespace {

using Clock = std::chrono::steady_clock;

std::string errno_text(std::string_view what) {
    return std::format("{}: {}", what, std::generic_category().message(errno));
}

std::vector<char*> c_strings(std::vector<std::string>& strings) {
    std::vector<char*> out;
    out.reserve(strings.size() + 1);
    for (auto& s : strings) {
        out.push_back(s.data());
    }
    out.push_back(nullptr);
    return out;
}

void close_fd(int& fd) noexcept {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

// Reads what is available from `fd` into `sink`; false at EOF or on a hard error.
bool drain(int fd, std::string& sink) {
    std::array<char, 16384> buf{};
    const auto n = ::read(fd, buf.data(), buf.size());
    if (n > 0) {
        sink.append(buf.data(), static_cast<std::size_t>(n));
        return true;
    }
    // EIO on a pty master = the terminal's last holder is gone: same as EOF.
    return n < 0 && (errno == EAGAIN || errno == EINTR);
}

Exit exit_of(int status) {
    if (WIFEXITED(status)) {
        return Exit{.code = WEXITSTATUS(status), .signal = 0};
    }
    return Exit{.code = -1, .signal = WIFSIGNALED(status) ? WTERMSIG(status) : 0};
}

} // namespace

std::expected<Child, std::string> Child::spawn(const SpawnOptions& options) {
    if (options.argv.empty()) {
        return std::unexpected(std::string{"spawn: empty argv"});
    }
    auto argv_strings = options.argv;
    auto env_strings = options.env;
    const auto argv = c_strings(argv_strings);
    const auto envp = c_strings(env_strings);
    const std::string cwd = options.cwd.string();
    const std::string program = options.argv[0].contains('/')
                                    ? options.argv[0]
                                    : tools::find_program(options.argv[0]).string();

    Child child;
    int child_in = -1;
    int child_out = -1;
    int child_err = -1;
    int pty_slave = -1;
    if (options.pty) {
        int master = -1;
        winsize size{};
        size.ws_col = static_cast<unsigned short>(options.pty_cols);
        size.ws_row = static_cast<unsigned short>(options.pty_rows);
        if (::openpty(&master, &pty_slave, nullptr, nullptr, &size) != 0) {
            return std::unexpected(errno_text("openpty"));
        }
        ::fcntl(master, F_SETFD, FD_CLOEXEC);
        child.in_fd_ = master;
        child.out_fd_ = ::fcntl(master, F_DUPFD_CLOEXEC, 0);
    } else {
        std::array<int, 2> in{-1, -1};
        std::array<int, 2> out{-1, -1};
        std::array<int, 2> err{-1, -1};
        if (lol::os::pipe2(in.data(), O_CLOEXEC) != 0 ||
            lol::os::pipe2(out.data(), O_CLOEXEC) != 0 ||
            lol::os::pipe2(err.data(), O_CLOEXEC) != 0) {
            const auto text = errno_text("pipe2");
            for (int fd : {in[0], in[1], out[0], out[1], err[0], err[1]}) {
                close_fd(fd);
            }
            return std::unexpected(text);
        }
        child_in = in[0];
        child.in_fd_ = in[1];
        child.out_fd_ = out[0];
        child_out = out[1];
        child.err_fd_ = err[0];
        child_err = err[1];
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        const auto text = errno_text("fork");
        for (int fd : {child_in, child_out, child_err, pty_slave}) {
            close_fd(fd);
        }
        return std::unexpected(text);
    }
    if (pid == 0) {
        // Only async-signal-safe calls between fork and exec: the test process has threads.
        ::setsid();
        if (pty_slave >= 0) {
            ::ioctl(pty_slave, TIOCSCTTY, 0);
            ::dup2(pty_slave, STDIN_FILENO);
            ::dup2(pty_slave, STDOUT_FILENO);
            ::dup2(pty_slave, STDERR_FILENO);
        } else {
            ::dup2(child_in, STDIN_FILENO);
            ::dup2(child_out, STDOUT_FILENO);
            ::dup2(child_err, STDERR_FILENO);
        }
        sigset_t none;
        sigemptyset(&none);
        ::pthread_sigmask(SIG_SETMASK, &none, nullptr);
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) {
            ::_exit(126);
        }
        ::execve(program.c_str(), argv.data(), envp.data());
        ::_exit(127);
    }

    child.pid_ = pid;
    for (int fd : {child_in, child_out, child_err, pty_slave}) {
        close_fd(fd);
    }
    for (int fd : {child.out_fd_, child.err_fd_}) {
        if (fd >= 0) {
            ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
        }
    }
    if (!options.stdin_data.empty() && !child.write(options.stdin_data)) {
        return std::unexpected(errno_text("write stdin"));
    }
    if (!options.pty) {
        close_fd(child.in_fd_);
    }
    return child;
}

Child::~Child() {
    kill_and_reap();
    close_fds();
}

Child::Child(Child&& other) noexcept
    : pid_(std::exchange(other.pid_, -1))
    , in_fd_(std::exchange(other.in_fd_, -1))
    , out_fd_(std::exchange(other.out_fd_, -1))
    , err_fd_(std::exchange(other.err_fd_, -1))
    , out_(std::move(other.out_))
    , err_(std::move(other.err_))
    , exit_(std::exchange(other.exit_, std::nullopt)) {
}

Child& Child::operator=(Child&& other) noexcept {
    if (this != &other) {
        kill_and_reap();
        close_fds();
        pid_ = std::exchange(other.pid_, -1);
        in_fd_ = std::exchange(other.in_fd_, -1);
        out_fd_ = std::exchange(other.out_fd_, -1);
        err_fd_ = std::exchange(other.err_fd_, -1);
        out_ = std::move(other.out_);
        err_ = std::move(other.err_);
        exit_ = std::exchange(other.exit_, std::nullopt);
    }
    return *this;
}

void Child::pump(std::chrono::milliseconds budget) {
    std::array<pollfd, 2> fds{};
    nfds_t n = 0;
    if (out_fd_ >= 0) {
        fds[n++] = pollfd{.fd = out_fd_, .events = POLLIN, .revents = 0};
    }
    if (err_fd_ >= 0) {
        fds[n++] = pollfd{.fd = err_fd_, .events = POLLIN, .revents = 0};
    }
    if (n == 0) {
        return;
    }
    if (::poll(fds.data(), n, static_cast<int>(budget.count())) <= 0) {
        return;
    }
    for (nfds_t i = 0; i < n; ++i) {
        if ((fds[i].revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
            continue;
        }
        const bool is_out = fds[i].fd == out_fd_;
        if (!drain(fds[i].fd, is_out ? out_ : err_)) {
            close_fd(is_out ? out_fd_ : err_fd_);
        }
    }
}

bool Child::read_until(std::chrono::milliseconds limit, const std::function<bool()>& done) {
    constexpr std::chrono::milliseconds kLook{20};
    const auto deadline = Clock::now() + limit;
    while (!done()) {
        if (Clock::now() >= deadline) {
            return false;
        }
        if (out_fd_ < 0 && err_fd_ < 0) { // its output has ended: only the wait is left
            (void)::poll(nullptr, 0, static_cast<int>(kLook.count()));
        } else {
            pump(kLook); // back at once when it wrote something
        }
    }
    return true;
}

bool Child::try_reap(int options) {
    if (exit_ || pid_ < 0) {
        return exit_.has_value();
    }
    int status = 0;
    const pid_t r = ::waitpid(pid_, &status, options);
    if (r == pid_) {
        exit_ = exit_of(status);
        return true;
    }
    return false;
}

bool Child::wait_for_output(std::string_view needle,
                            std::chrono::milliseconds timeout,
                            std::size_t times) {
    const auto deadline = Clock::now() + timeout;
    const auto seen = [&] {
        std::size_t n = 0;
        for (auto at = out_.find(needle); at != std::string::npos; at = out_.find(needle, at + 1)) {
            ++n;
        }
        return n;
    };
    while (seen() < times) {
        if (out_fd_ < 0 || Clock::now() >= deadline) {
            return false;
        }
        pump(std::chrono::milliseconds{50});
    }
    return true;
}

std::optional<Exit> Child::wait(std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + timeout;
    while (!try_reap(WNOHANG)) {
        if (Clock::now() >= deadline) {
            return std::nullopt;
        }
        pump(std::chrono::milliseconds{50});
    }
    // Exited: read what is left, but a leaked grandchild holding the pipe open must not hang
    // the test, so the tail gets a short grace period, not "until EOF".
    const auto grace = Clock::now() + std::chrono::milliseconds{500};
    while ((out_fd_ >= 0 || err_fd_ >= 0) && Clock::now() < grace) {
        pump(std::chrono::milliseconds{50});
    }
    return exit_;
}

bool Child::write(std::string_view bytes) {
    const auto deadline = Clock::now() + std::chrono::seconds{60};
    while (!bytes.empty()) {
        if (in_fd_ < 0) {
            return false;
        }
        const auto n = ::write(in_fd_, bytes.data(), bytes.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN && Clock::now() < deadline) { // a full terminal: lol reads on
                pump(std::chrono::milliseconds{1});
                continue;
            }
            return false;
        }
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
    return true;
}

bool Child::raw_terminal() const {
    termios t{};
    return in_fd_ >= 0 && ::tcgetattr(in_fd_, &t) == 0 && (t.c_lflag & IEXTEN) == 0;
}

bool Child::input_read() const {
    // The child's side of the terminal, opened for this question only: held open, it would hide
    // that the child is gone.
    int keys = lol::test::open_other_side(in_fd_);
    if (keys < 0) {
        return false;
    }
    // poll(2), not FIONREAD: a write returns before the kernel has handed its bytes to the other
    // side, and poll waits for that before it says that there is nothing to read.
    pollfd unread{.fd = keys, .events = POLLIN, .revents = 0};
    const bool none = ::poll(&unread, 1, 0) == 0;
    close_fd(keys);
    return none;
}

bool Child::cooked_terminal() const {
    constexpr tcflag_t kCooked = ECHO | ICANON | ISIG | IEXTEN;
    termios t{};
    return in_fd_ >= 0 && ::tcgetattr(in_fd_, &t) == 0 && (t.c_lflag & kCooked) == kCooked &&
           (t.c_iflag & ICRNL) != 0;
}

void Child::signal(int sig) const {
    if (pid_ > 0 && !exit_) {
        ::kill(pid_, sig);
    }
}

void Child::close_fds() noexcept {
    close_fd(in_fd_);
    close_fd(out_fd_);
    close_fd(err_fd_);
}

void Child::kill_and_reap() noexcept {
    if (pid_ <= 0) {
        return;
    }
    // The child is a session leader, so its pid is its process group id.
    ::kill(-pid_, SIGKILL);
    close_fds(); // on macOS a process ends only once its terminal took what it wrote, or is gone
    if (!exit_) {
        int status = 0;
        while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
        }
    }
    pid_ = -1;
}

std::expected<Captured, std::string> run_capture(std::vector<std::string> argv,
                                                 const std::filesystem::path& cwd,
                                                 std::vector<std::string> env,
                                                 std::chrono::milliseconds timeout) {
    auto child = Child::spawn(
        SpawnOptions{.argv = std::move(argv), .cwd = cwd, .env = std::move(env), .stdin_data = {}});
    if (!child) {
        return std::unexpected(child.error());
    }
    const auto exit = child->wait(timeout);
    if (!exit) {
        return std::unexpected(std::format("timed out after {} ms", timeout.count()));
    }
    return Captured{.exit = *exit, .out = child->out(), .err = child->err()};
}

std::vector<std::string> inherited_env() {
    std::vector<std::string> out;
    for (char** e = environ; *e != nullptr; ++e) {
        out.emplace_back(*e);
    }
    return out;
}

} // namespace lol::e2e
