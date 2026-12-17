#include "lol/proc/spawn.hpp"

#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>

namespace lol::proc {

namespace {

// Blocks every signal in this thread for a scope: a forked child must not run lol's handlers,
// which would answer for lol (asio's write to a pipe the two share).
class SignalsBlocked {
public:
    SignalsBlocked() {
        sigset_t all;
        ::sigfillset(&all);
        (void)::pthread_sigmask(SIG_SETMASK, &all, &before_);
    }

    ~SignalsBlocked() { (void)::pthread_sigmask(SIG_SETMASK, &before_, nullptr); }

    SignalsBlocked(const SignalsBlocked&) = delete;
    SignalsBlocked& operator=(const SignalsBlocked&) = delete;
    SignalsBlocked(SignalsBlocked&&) = delete;
    SignalsBlocked& operator=(SignalsBlocked&&) = delete;

    [[nodiscard]] const sigset_t& before() const noexcept { return before_; }

private:
    sigset_t before_{};
};

// Both ends CLOEXEC, closed on scope exit.
class Pipe {
public:
    Pipe() : error_(::pipe2(fds_.data(), O_CLOEXEC) == 0 ? 0 : errno) {}

    ~Pipe() {
        close_write();
        if (fds_[0] >= 0) {
            ::close(fds_[0]);
        }
    }

    Pipe(const Pipe&) = delete;
    Pipe& operator=(const Pipe&) = delete;
    Pipe(Pipe&&) = delete;
    Pipe& operator=(Pipe&&) = delete;

    [[nodiscard]] int error() const noexcept { return error_; }

    [[nodiscard]] int read() const noexcept { return fds_[0]; }

    [[nodiscard]] int write() const noexcept { return fds_[1]; }

    void close_write() noexcept {
        if (fds_[1] >= 0) {
            ::close(fds_[1]);
            fds_[1] = -1;
        }
    }

private:
    std::array<int, 2> fds_{-1, -1};
    int error_;
};

// Everything the child needs, laid out before the fork: lol has many threads, so between fork and
// exec only async-signal-safe calls are allowed, and no allocation.
struct ChildPlan {
    const char* exe = nullptr;
    char* const* argv = nullptr;
    char* const* envp = nullptr;
    const char* cwd = nullptr; // nullptr: inherit
    pid_t parent = 0;
    const sigset_t* mask = nullptr;
    int out = -1;
    int err = -1;
    int go = -1;     // a byte comes once `watch` knows the child
    int report = -1; // CLOEXEC: errno, when the child fails before its exec
};

// Closes every descriptor from 3 up but `keep` (-1 for none). Async-signal-safe: no allocation.
void close_all_but(std::array<int, 4> keep) noexcept {
    std::ranges::sort(keep);
    unsigned from = 3;
    bool ok = true;
    for (const int fd : keep) {
        if (fd < static_cast<int>(from)) {
            continue;
        }
        const auto kept = static_cast<unsigned>(fd);
        ok = ok && (kept == from || ::syscall(SYS_close_range, from, kept - 1U, 0U) == 0);
        from = kept + 1U;
    }
    if (ok && ::syscall(SYS_close_range, from, ~0U, 0U) == 0) {
        return;
    }
    // A kernel before 5.9 has no close_range: one by one up to the descriptor limit.
    rlimit lim{};
    const auto top = ::getrlimit(RLIMIT_NOFILE, &lim) != 0 || lim.rlim_cur == RLIM_INFINITY
                         ? rlim_t{1} << 20U
                         : lim.rlim_cur;
    for (rlim_t fd = 3; fd < top; ++fd) {
        if (std::ranges::find(keep, static_cast<int>(fd)) == keep.end()) {
            (void)::close(static_cast<int>(fd));
        }
    }
}

[[noreturn]] void run_child(const ChildPlan& plan) noexcept {
    (void)::setpgid(0, 0);
    // Until the exec, lol dying takes the child with it. EOF on `go` alone would not do: children
    // forked side by side hold copies of each other's pipes.
    if (::prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || ::getppid() != plan.parent) {
        ::_exit(127); // lol was gone before the call
    }
    for (int sig = 1; sig < NSIG; ++sig) { // what lol ignores stays ignored, as after any exec
        struct sigaction now{};
        if (::sigaction(sig, nullptr, &now) == 0 && now.sa_handler != SIG_IGN) {
            (void)::signal(sig, SIG_DFL);
        }
    }
    (void)::pthread_sigmask(SIG_SETMASK, plan.mask, nullptr);
    // Before any wait: a copy of another spawn's pipe here would hold its parent until this one
    // execs, and a descriptor some library opened without CLOEXEC must not reach the program.
    close_all_but({plan.go, plan.report, plan.out, plan.err});
    char go = 0;
    ssize_t got = 0;
    do {
        got = ::read(plan.go, &go, 1);
    } while (got < 0 && errno == EINTR);
    if (got != 1) {
        ::_exit(127);
    }
    // Above the standard descriptors first: with one of those closed in lol, a pipe may have
    // its number.
    const auto high = [](int fd) noexcept { return ::fcntl(fd, F_DUPFD_CLOEXEC, 3); };
    const int report = high(plan.report);
    const int null = high(::open("/dev/null", O_RDWR | O_CLOEXEC));
    const int out = plan.out < 0 ? null : high(plan.out);
    const int err = plan.err < 0 ? null : high(plan.err);
    if (report >= 0 && null >= 0 && out >= 0 && err >= 0 && ::dup2(null, STDIN_FILENO) >= 0 &&
        ::dup2(out, STDOUT_FILENO) >= 0 && ::dup2(err, STDERR_FILENO) >= 0 &&
        (plan.cwd == nullptr || ::chdir(plan.cwd) == 0) &&
        // From here on it is the watcher's, which may ask with TERM before it kills.
        ::prctl(PR_SET_PDEATHSIG, 0) == 0) {
        ::execve(plan.exe, plan.argv, plan.envp);
    }
    const int why = errno;
    (void)!::write(report >= 0 ? report : plan.report, &why, sizeof why);
    ::_exit(127);
}

// execve's view of `words`, which must stay as they are while it is used.
std::vector<char*> pointers(std::vector<std::string>& words) {
    std::vector<char*> out;
    out.reserve(words.size() + 1);
    for (auto& word : words) {
        out.push_back(word.data());
    }
    out.push_back(nullptr);
    return out;
}

} // namespace

std::expected<pid_t, int> spawn(Program program, const GroupWatch& watch) {
    const Pipe go;
    Pipe report;
    if (go.error() != 0 || report.error() != 0) {
        return std::unexpected(go.error() != 0 ? go.error() : report.error());
    }
    const auto argv = pointers(program.argv);
    const auto envp = pointers(program.env);
    pid_t pid = -1;
    int fork_errno = 0;
    {
        const SignalsBlocked blocked;
        const ChildPlan plan{.exe = program.exe.c_str(),
                             .argv = argv.data(),
                             .envp = envp.data(),
                             .cwd = program.cwd.empty() ? nullptr : program.cwd.c_str(),
                             .parent = ::getpid(),
                             .mask = &blocked.before(),
                             .out = program.out,
                             .err = program.err,
                             .go = go.read(),
                             .report = report.write()};
        pid = ::fork();
        if (pid == 0) {
            run_child(plan);
        }
        fork_errno = errno;
    }
    if (pid < 0) {
        return std::unexpected(fork_errno);
    }
    (void)::setpgid(pid, pid); // the child does it too: the group is there for whoever comes first
    if (watch.started) {
        watch.started(pid);
    }
    (void)!::write(go.write(), "", 1); // fits: the pipe is empty, and its read end open here
    report.close_write();
    int child_errno = 0;
    ssize_t got = 0;
    do { // EOF at the exec
        got = ::read(report.read(), &child_errno, sizeof child_errno);
    } while (got < 0 && errno == EINTR);
    if (got != static_cast<ssize_t>(sizeof child_errno)) {
        return pid;
    }
    if (watch.ended) {
        watch.ended(pid);
    }
    while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
    }
    return std::unexpected(child_errno);
}

} // namespace lol::proc
