#include "child.hpp"

#include "lol/os/fd.hpp"
#include "lol/os/process.hpp"
#include "lol/tools/process.hpp"

#include "../../support/platform.hpp"
#include "stop_pipe.hpp"
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <condition_variable>
#include <csignal>
#include <cstring>
#include <format>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

extern char** environ;

namespace lol::e2e {

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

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

// Both ends of a pipe, closed on exec; false: errno says why there is none.
bool make_pipe(os::Fd& read, os::Fd& write) {
    std::array<int, 2> ends{-1, -1};
    if (os::pipe2(ends.data(), O_CLOEXEC) != 0) {
        return false;
    }
    read = os::Fd{ends[0]};
    write = os::Fd{ends[1]};
    return true;
}

Exit exit_of(int status) {
    if (WIFEXITED(status)) {
        return Exit{.code = WEXITSTATUS(status), .signal = 0};
    }
    return Exit{.code = -1, .signal = WIFSIGNALED(status) ? WTERMSIG(status) : 0};
}

// Reads the child's output on a thread of its own, from the start to its end.
class Reader {
public:
    // `err` is empty for a terminal: `out` has both streams then.
    Reader(os::Fd out, os::Fd err)
        : out_(std::move(out)), err_(std::move(err)), open_{.out = true, .err = bool{err_}} {
        for (const auto* fd : {&out_, &err_}) {
            if (*fd) {
                ::fcntl(fd->get(), F_SETFL, ::fcntl(fd->get(), F_GETFL) | O_NONBLOCK);
            }
        }
        thread_ = std::jthread([this] { read(); });
    }

    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;
    Reader(Reader&&) = delete;
    Reader& operator=(Reader&&) = delete;

    ~Reader() {
        stop_.stop();
        thread_.join(); // before the descriptors it polls close
    }

    struct Open {
        bool out = true;
        bool err = true;
    };

    // Moves what came since the last call to the end of `out` and `err`, after waiting up to
    // `limit` for the first of it. Which of the two may still bring more.
    Open take(std::string& out, std::string& err, std::chrono::milliseconds limit) {
        std::unique_lock lock(mutex_);
        came_.wait_for(lock, limit, [this] { return news_; });
        news_ = false;
        out += std::exchange(new_out_, {});
        err += std::exchange(new_err_, {});
        return open_;
    }

private:
    void read() {
        std::array<pollfd, 3> fds{pollfd{.fd = out_.get(), .events = POLLIN, .revents = 0},
                                  pollfd{.fd = err_.get(), .events = POLLIN, .revents = 0},
                                  pollfd{.fd = stop_.fd(), .events = POLLIN, .revents = 0}};
        while (fds[0].fd >= 0 || fds[1].fd >= 0) { // poll skips a negative one
            if (::poll(fds.data(), fds.size(), -1) < 0) {
                continue; // EINTR
            }
            if (fds[2].revents != 0) {
                break;
            }
            if (fds[0].revents != 0 && !drain(fds[0].fd, new_out_)) {
                fds[0].fd = -1;
            }
            if (fds[1].revents != 0 && !drain(fds[1].fd, new_err_)) {
                fds[1].fd = -1;
            }
            const std::scoped_lock lock(mutex_);
            open_ = {.out = fds[0].fd >= 0, .err = fds[1].fd >= 0};
            news_ = true;
            came_.notify_one();
        }
    }

    // Reads what is there; false at the end of the stream or on a hard error.
    bool drain(int fd, std::string& sink) {
        std::array<char, 16384> buf{};
        const auto n = ::read(fd, buf.data(), buf.size());
        if (n > 0) {
            const std::scoped_lock lock(mutex_);
            sink.append(buf.data(), static_cast<std::size_t>(n));
            return true;
        }
        // EIO on a terminal = its last holder is gone: same as the end.
        return n < 0 && (errno == EAGAIN || errno == EINTR);
    }

    os::Fd out_;
    os::Fd err_;
    StopPipe stop_;
    std::mutex mutex_; // the four below
    std::string new_out_;
    std::string new_err_;
    Open open_;
    bool news_ = false;
    std::condition_variable came_;
    std::jthread thread_;
};

} // namespace

class Child::Process {
public:
    Process(pid_t pid, os::Fd in) : pid_(pid), in_(std::move(in)) {}

    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    Process(Process&&) = delete;
    Process& operator=(Process&&) = delete;

    ~Process() {
        // The child is a session leader, so its pid is its process group id.
        ::kill(-pid_, SIGKILL);
        // On macOS a process ends only once its terminal took what it wrote, or is gone.
        reader_.reset();
        in_.reset();
        if (!exit_) {
            while (::waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {
            }
        }
    }

    void read(os::Fd out, os::Fd err) {
        reader_ = std::make_unique<Reader>(std::move(out), std::move(err));
    }

    void close_in() { in_.reset(); }

    [[nodiscard]] pid_t pid() const { return pid_; }

    [[nodiscard]] int in() const { return in_.get(); }

    [[nodiscard]] const std::string& out() const { return out_; }

    [[nodiscard]] const std::string& err() const { return err_; }

    [[nodiscard]] bool out_open() const { return open_.out; }

    [[nodiscard]] bool open() const { return open_.out || open_.err; }

    [[nodiscard]] const std::optional<Exit>& exit() const { return exit_; }

    // Takes what it wrote, waiting up to `limit` for something new.
    void look(std::chrono::milliseconds limit) { open_ = reader_->take(out_, err_, limit); }

    bool reap() {
        int status = 0;
        if (!exit_ && ::waitpid(pid_, &status, WNOHANG) == pid_) {
            exit_ = exit_of(status);
        }
        return exit_.has_value();
    }

private:
    pid_t pid_;
    os::Fd in_; // stdin's pipe, or the terminal
    std::unique_ptr<Reader> reader_;
    Reader::Open open_;
    std::string out_;
    std::string err_;
    std::optional<Exit> exit_;
};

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

    // This side's ends, then the child's: a terminal is all three of its.
    os::Fd in;
    os::Fd out;
    os::Fd err;
    std::array<os::Fd, 3> theirs;
    if (options.pty) {
        int ours = -1;
        int other = -1;
        winsize size{};
        size.ws_col = static_cast<unsigned short>(options.pty_cols);
        size.ws_row = static_cast<unsigned short>(options.pty_rows);
        if (::openpty(&ours, &other, nullptr, nullptr, &size) != 0) {
            return std::unexpected(errno_text("openpty"));
        }
        in = os::Fd{ours};
        theirs[0] = os::Fd{other};
        ::fcntl(ours, F_SETFD, FD_CLOEXEC);
        ::fcntl(other, F_SETFD, FD_CLOEXEC);
        out = os::Fd{::fcntl(ours, F_DUPFD_CLOEXEC, 0)};
        if (!out) {
            return std::unexpected(errno_text("dup the terminal"));
        }
    } else if (!make_pipe(theirs[0], in) || !make_pipe(out, theirs[1]) ||
               !make_pipe(err, theirs[2])) {
        return std::unexpected(errno_text("pipe2"));
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        return std::unexpected(errno_text("fork"));
    }
    if (pid == 0) {
        // Only async-signal-safe calls between fork and exec: the test process has threads.
        // A test killed for its time runs no destructor: its child goes with it. macOS has this
        // only in a process that prepared for it; there the child is left to find its pipes gone.
        (void)os::tether();
        ::setsid();
        if (options.pty) {
            ::ioctl(theirs[0].get(), TIOCSCTTY, 0);
        }
        ::dup2(theirs[0].get(), STDIN_FILENO);
        ::dup2(theirs[options.pty ? 0 : 1].get(), STDOUT_FILENO);
        ::dup2(theirs[options.pty ? 0 : 2].get(), STDERR_FILENO);
        sigset_t none;
        sigemptyset(&none);
        ::pthread_sigmask(SIG_SETMASK, &none, nullptr);
        // What `nohup`, or the `&` of a script, has the tests ignore is not told to lol.
        for (const int sig : {SIGHUP, SIGINT, SIGQUIT}) {
            (void)::signal(sig, SIG_DFL);
        }
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) {
            ::_exit(126);
        }
        ::execve(program.c_str(), argv.data(), envp.data());
        ::_exit(127);
    }

    Child child{std::make_unique<Process>(pid, std::move(in))};
    for (auto& fd : theirs) {
        fd.reset(); // else the output never ends
    }
    child.process_->read(std::move(out), std::move(err));
    if (!options.stdin_data.empty() && !child.write(options.stdin_data)) {
        return std::unexpected(errno_text("write stdin"));
    }
    if (!options.pty) {
        child.process_->close_in();
    }
    return child;
}

Child::Child(std::unique_ptr<Process> process) : process_(std::move(process)) {
}

Child::~Child() = default;
Child::Child(Child&&) noexcept = default;
Child& Child::operator=(Child&&) noexcept = default;

pid_t Child::pid() const {
    return process_->pid();
}

const std::string& Child::out() const {
    return process_->out();
}

const std::string& Child::err() const {
    return process_->err();
}

bool Child::read_until(std::chrono::milliseconds limit, const std::function<bool()>& done) {
    const auto deadline = Clock::now() + limit;
    while (!done()) {
        if (Clock::now() >= deadline) {
            return false;
        }
        process_->look(20ms);
    }
    return true;
}

bool Child::wait_for_output(std::string_view needle,
                            std::chrono::milliseconds timeout,
                            std::size_t times) {
    const auto deadline = Clock::now() + timeout;
    const auto& out = process_->out();
    std::size_t seen = 0;
    std::size_t from = 0;
    for (;;) {
        for (auto at = out.find(needle, from); at != std::string::npos && seen < times;
             at = out.find(needle, from)) {
            ++seen;
            from = at + 1;
        }
        if (seen >= times) {
            return true;
        }
        if (out.size() >= needle.size()) { // its first part may be there
            from = std::max(from, out.size() - needle.size() + 1);
        }
        if (!process_->out_open() || Clock::now() >= deadline) {
            return false;
        }
        process_->look(50ms);
    }
}

std::optional<Exit> Child::wait(std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + timeout;
    while (!process_->reap()) {
        if (Clock::now() >= deadline) {
            return std::nullopt;
        }
        process_->look(process_->open() ? 50ms : 1ms); // its output ends a moment before it does
    }
    // Exited: read what is left, but a leaked grandchild holding the pipe open must not hang
    // the test, so the tail gets a short grace period, not "until EOF".
    const auto grace = Clock::now() + 500ms;
    while (process_->open() && Clock::now() < grace) {
        process_->look(50ms);
    }
    return process_->exit();
}

bool Child::write(std::string_view bytes) {
    const auto deadline = Clock::now() + 60s;
    while (!bytes.empty()) {
        const auto n = ::write(process_->in(), bytes.data(), bytes.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN && Clock::now() < deadline) { // a full terminal: lol reads on
                process_->look(1ms);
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
    return ::tcgetattr(process_->in(), &t) == 0 && (t.c_lflag & IEXTEN) == 0;
}

bool Child::input_read() const {
    // The child's side of the terminal, opened for this question only: held open, it would hide
    // that the child is gone.
    const os::Fd keys{test::open_other_side(process_->in())};
    if (!keys) {
        return false;
    }
    // poll(2), not FIONREAD: a write returns before the kernel has handed its bytes to the other
    // side, and poll waits for that before it says that there is nothing to read.
    pollfd unread{.fd = keys.get(), .events = POLLIN, .revents = 0};
    return ::poll(&unread, 1, 0) == 0;
}

bool Child::cooked_terminal() const {
    constexpr tcflag_t kCooked = ECHO | ICANON | ISIG | IEXTEN;
    termios t{};
    return ::tcgetattr(process_->in(), &t) == 0 && (t.c_lflag & kCooked) == kCooked &&
           (t.c_iflag & ICRNL) != 0;
}

void Child::signal(int sig) const {
    if (!process_->exit()) {
        ::kill(process_->pid(), sig);
    }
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
    return Captured{.exit = *exit, .out = child->out(), .err = child->err(), .log = {}};
}

std::vector<std::string> inherited_env() {
    std::vector<std::string> out;
    for (char** e = environ; *e != nullptr; ++e) {
        out.emplace_back(*e);
    }
    return out;
}

} // namespace lol::e2e
