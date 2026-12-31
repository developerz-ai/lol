#include "lol/tools/process.hpp"

#include "lol/config/scrub.hpp"
#include "lol/os/process.hpp"
#include "lol/proc/spawn.hpp"
#include "lol/tools/fs.hpp"

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/write.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <format>
#include <map>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <utility>

extern char**
    environ; // NOLINT(readability-redundant-declaration): POSIX, not in <unistd.h> on all libcs

namespace lol::tools {

namespace asio = boost::asio;

namespace {

constexpr auto kPoll = std::chrono::milliseconds(50);
constexpr auto kAfterKill = std::chrono::milliseconds(2000);

// Everything the child needs, built before fork. lol is multithreaded: after fork the child may
// run only async-signal-safe calls, since another thread may have held the allocator's (or
// ASan's, or a logger's) lock at the moment of fork and nobody will ever release it in the
// child. So no allocation, no std::string, no library hook: plain syscalls, then execve.
struct ChildPlan {
    const char* exe = nullptr;
    char* const* argv = nullptr;
    char* const* envp = nullptr;
    const char* cwd = nullptr; // nullptr: inherit
    pid_t parent = 0;
    int nice = 0;
    int stdin_fd = -1; // -1: /dev/null
    int stdout_fd = -1;
    int stderr_fd = -1;
    int cwd_fd = -1;    // becomes fd 3
    int report_fd = -1; // CLOEXEC: the child writes errno here when it fails before exec
    int go_fd = -1;     // CLOEXEC: a byte here lets the child exec, its end does not; -1: at once
};

// Child side of fork. Never returns.
[[noreturn]] void run_child(const ChildPlan& plan) noexcept {
    // The report pipe moves above the stdio targets first: its number may be one of 0-3. `go`
    // above it, so that the closing below goes around both in order.
    const int report = ::fcntl(plan.report_fd, F_DUPFD_CLOEXEC, 10);
    if (report < 0) {
        // No room above 10 (a tiny RLIMIT_NOFILE): say so through the pipe as it is.
        const int e = errno;
        (void)!::write(plan.report_fd, &e, sizeof e);
        ::_exit(127);
    }
    const auto fail = [report]() noexcept {
        const int e = errno;
        (void)!::write(report, &e, sizeof e);
        ::_exit(127);
    };
    const int go = plan.go_fd < 0 ? -1 : ::fcntl(plan.go_fd, F_DUPFD_CLOEXEC, report + 1);
    if (plan.go_fd >= 0 && go < 0) {
        fail();
    }
    // Own session, so its own process group (a tree kill is kill(-pgid)) and no controlling
    // terminal: a prompt on /dev/tty (sudo, ssh-keygen, pinentry) fails at once instead of painting
    // over lol's screen and taking the line the user types next.
    if (::setsid() < 0) {
        fail();
    }
    // lol dying (even kill -9) takes the child with it. Re-check the parent after that: it may
    // have died between fork and here.
    if (!os::tether()) {
        fail();
    }
    if (::getppid() != plan.parent) {
        ::_exit(127);
    }
    // Signals: exec keeps ignored dispositions (lol ignores SIGPIPE) and the blocked mask.
    for (int sig = 1; sig < NSIG; ++sig) {
        if (sig != SIGKILL && sig != SIGSTOP) {
            (void)::signal(sig, SIG_DFL);
        }
    }
    sigset_t none;
    sigemptyset(&none);
    // NOLINTNEXTLINE(concurrency-mt-unsafe): the forked child has one thread
    (void)::sigprocmask(SIG_SETMASK, &none, nullptr);
    if (plan.nice != 0) {
        (void)::setpriority(PRIO_PROCESS, 0, plan.nice); // best effort: a capped nice still runs
    }
    if (plan.cwd != nullptr && ::chdir(plan.cwd) != 0) {
        fail();
    }
    int in = plan.stdin_fd;
    if (in < 0) {
        in = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (in < 0) {
            fail();
        }
    }
    // Copy every source above the targets first: a source may sit on a target number (a pipe
    // end that got fd 3), and the copies are CLOEXEC so the originals never leak.
    const std::array<int, 4> from{in, plan.stdout_fd, plan.stderr_fd, plan.cwd_fd};
    std::array<int, 4> high{-1, -1, -1, -1};
    for (std::size_t k = 0; k < from.size(); ++k) {
        if (from[k] >= 0) {
            high[k] = ::fcntl(from[k], F_DUPFD_CLOEXEC, 10);
            if (high[k] < 0) {
                fail();
            }
        }
    }
    for (std::size_t k = 0; k < high.size(); ++k) {
        if (high[k] >= 0 && ::dup2(high[k], static_cast<int>(k)) < 0) { // dup2 clears CLOEXEC
            fail();
        }
    }
    // Nothing else crosses exec: a descriptor some library opened without CLOEXEC included.
    const unsigned first = plan.cwd_fd >= 0 ? 4U : 3U;
    // The report pipe (CLOEXEC, >= 10 > first) and `go` stay open until exec closes them.
    const auto keep = static_cast<unsigned>(report);
    const auto last = go < 0 ? keep : static_cast<unsigned>(go);
    if (os::close_range(first, keep - 1U) != 0 ||
        (last > keep + 1U && os::close_range(keep + 1U, last - 1U) != 0) ||
        os::close_range(last + 1U, ~0U) != 0) {
        // A kernel before 5.9 has no close_range: close one by one up to the descriptor limit.
        rlimit lim{};
        if (::getrlimit(RLIMIT_NOFILE, &lim) != 0) {
            fail();
        }
        const auto top = lim.rlim_cur == RLIM_INFINITY ? 1UL << 20U : lim.rlim_cur;
        for (auto fd = static_cast<rlim_t>(first); fd < top; ++fd) {
            if (fd != keep && fd != last) {
                (void)::close(static_cast<int>(fd));
            }
        }
    }
    // Only once whoever stops this group should lol die knows of it. Nothing but its own pipes is
    // open here any more, so no other spawn waits for this one.
    if (go >= 0) {
        char byte = 0;
        ssize_t got = 0;
        do {
            got = ::read(go, &byte, 1);
        } while (got < 0 && errno == EINTR);
        if (got != 1) {
            ::_exit(127); // lol is gone
        }
    }
    proc::limit_open_files(); // after the closing above, which goes by lol's own limit
    ::execve(plan.exe, plan.argv, plan.envp);
    fail();
    ::_exit(127); // not reached: fail() exits, but the compiler cannot see through the lambda
}

struct Pipe {
    UniqueFd read;
    UniqueFd write;
};

std::expected<Pipe, std::string> make_pipe() {
    std::array<int, 2> fds{-1, -1};
    if (os::pipe2(fds.data(), O_CLOEXEC) != 0) {
        return std::unexpected(std::format("pipe: {}", std::generic_category().message(errno)));
    }
    return Pipe{.read = UniqueFd(fds[0]), .write = UniqueFd(fds[1])};
}

// Whether a member still runs. kill(0) answers for nothing left at once; the scan that tells the
// living from zombies only when `scan` and something answered.
bool group_alive(pid_t pgid, bool scan = true) noexcept {
    if (::kill(-pgid, 0) != 0 && errno != EPERM) {
        return false;
    }
    return !scan || os::group_runs(pgid);
}

// The kill ladders poll every kPoll / 5; a scan every kScanEvery polls is enough to tell a
// group of zombies from a live one.
constexpr int kScanEvery = 10;

// The other process groups of the session `leader` leads: `timeout` and a shell with job control
// make them, and a signal to the leader's never gets there.
std::vector<pid_t> other_groups(pid_t leader);

bool any_alive(std::span<const pid_t> groups, bool scan) noexcept {
    return std::ranges::any_of(groups, [scan](pid_t g) { return group_alive(g, scan); });
}

void signal_all(std::span<const pid_t> groups, int sig) noexcept {
    for (const auto g : groups) {
        (void)::kill(-g, sig);
    }
}

void signal_group(pid_t pid, int sig) noexcept {
    (void)::kill(-pid, sig); // ESRCH: already gone, which is the goal
    (void)::kill(pid, sig);  // the leader, in case it had not yet moved into its group
}

} // namespace

std::string_view to_string(KillOutcome k) noexcept {
    switch (k) {
    case KillOutcome::gone:
        return "gone";
    case KillOutcome::killed:
        return "killed";
    case KillOutcome::survived:
        return "survived";
    }
    return "survived";
}

Child::Child(const asio::any_io_executor& executor, pid_t pid)
    : executor_(executor), pid_(pid), out_(executor) {
}

std::expected<std::unique_ptr<Child>, std::string>
Child::spawn(const asio::any_io_executor& executor, const SpawnSpec& spec) {
    if (spec.argv.empty()) {
        return std::unexpected(std::string("spawn: empty command"));
    }
    auto exe = spec.argv.front().find('/') == std::string::npos
                   ? find_program(spec.argv.front())
                   : std::filesystem::path(spec.argv.front());
    if (exe.empty()) {
        return std::unexpected(std::format("{}: command not found on PATH", spec.argv.front()));
    }
    auto out = make_pipe();
    if (!out) {
        return std::unexpected(out.error());
    }
    std::optional<Pipe> err;
    std::optional<Pipe> in;
    std::optional<Pipe> cwd;
    if (spec.separate_stderr) {
        auto p = make_pipe();
        if (!p) {
            return std::unexpected(p.error());
        }
        err = std::move(*p);
    }
    if (spec.stdin_pipe) {
        auto p = make_pipe();
        if (!p) {
            return std::unexpected(p.error());
        }
        in = std::move(*p);
    }
    if (spec.report_cwd) {
        auto p = make_pipe();
        if (!p) {
            return std::unexpected(p.error());
        }
        cwd = std::move(*p);
    }
    // Every byte the child touches is laid out here, before fork (see ChildPlan).
    const std::string exe_path = exe.string();
    const std::string cwd_path = spec.cwd.string();
    std::vector<char*> argv;
    argv.reserve(spec.argv.size() + 1);
    // NOLINTBEGIN(cppcoreguidelines-pro-type-const-cast): execve's historical char* const*
    for (const auto& a : spec.argv) {
        argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);
    std::vector<char*> envp;
    envp.reserve(spec.env.size() + 1);
    for (const auto& e : spec.env) {
        envp.push_back(const_cast<char*>(e.c_str()));
    }
    // NOLINTEND(cppcoreguidelines-pro-type-const-cast)
    envp.push_back(nullptr);
    auto report = make_pipe();
    if (!report) {
        return std::unexpected(report.error());
    }
    std::optional<Pipe> go;
    if (spec.hooks.on_spawn) {
        auto p = make_pipe();
        if (!p) {
            return std::unexpected(p.error());
        }
        go = std::move(*p);
    }
    const ChildPlan plan{
        .exe = exe_path.c_str(),
        .argv = argv.data(),
        .envp = envp.data(),
        .cwd = cwd_path.empty() ? nullptr : cwd_path.c_str(),
        .parent = ::getpid(),
        .nice = spec.nice,
        .stdin_fd = in ? in->read.get() : -1,
        .stdout_fd = out->write.get(),
        .stderr_fd = err ? err->write.get() : out->write.get(),
        .cwd_fd = cwd ? cwd->write.get() : -1,
        .report_fd = report->write.get(),
        .go_fd = go ? go->read.get() : -1,
    };
    if (!os::prepare_tether()) {
        return std::unexpected(std::format(
            "{}: tether: {}", spec.argv.front(), std::generic_category().message(errno)));
    }
    // Every signal blocked across fork: until the child resets its handlers, one of lol's (asio's
    // signal pipe, shared with the child) must not run in it and answer for lol. The child clears
    // the mask before exec.
    pid_t pid = -1;
    int fork_errno = 0;
    {
        const proc::SignalsBlocked blocked;
        pid = ::fork();
        if (pid == 0) {
            run_child(plan);
        }
        fork_errno = errno;
    }
    if (pid < 0) {
        return std::unexpected(std::format(
            "{}: fork: {}", spec.argv.front(), std::generic_category().message(fork_errno)));
    }
    std::unique_ptr<Child> child(new Child(executor, pid)); // ends it, whatever fails below
    if (go) {
        child->token_ = spec.hooks.on_spawn(pid, exe.filename().string());
        child->on_exit_ = spec.hooks.on_exit;
        // Fits: the pipe is empty, and its read end open here.
        (void)!::write(go->write.get(), "", 1);
    }
    // The report pipe closes on exec (CLOEXEC); an errno arrives only when the child failed first.
    report->write = UniqueFd();
    int child_errno = 0;
    ssize_t got = 0;
    do {
        got = ::read(report->read.get(), &child_errno, sizeof child_errno);
    } while (got < 0 && errno == EINTR);
    if (got == static_cast<ssize_t>(sizeof child_errno)) {
        int status = 0; // it ends by itself
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        child->record_status(status);
        return std::unexpected(
            std::format("{}: {}", spec.argv.front(), std::generic_category().message(child_errno)));
    }
    child->out_.assign(out->read.release());
    if (err) {
        child->err_.emplace(executor).assign(err->read.release());
    }
    if (in) {
        child->in_.emplace(executor).assign(in->write.release());
    }
    if (cwd) {
        child->cwd_ = os::Fd(cwd->read.release());
    }
    return child;
}

Child::~Child() {
    // unreaped, or the leader exited and stragglers of its group are still alive
    (void)try_reap();
    if (!exit_code_ || !group_gone()) {
        (void)kill_tree_sync(grace_); // a group that survives SIGKILL stays reported as alive
    }
}

void Child::record_status(int status) noexcept {
    if (WIFEXITED(status)) {
        exit_code_ = WEXITSTATUS(status);
        term_signal_ = 0;
    } else if (WIFSIGNALED(status)) {
        term_signal_ = WTERMSIG(status);
        exit_code_ = 128 + term_signal_;
    } else {
        exit_code_ = 128;
    }
}

bool Child::try_reap() noexcept {
    if (exit_code_) {
        return true;
    }
    siginfo_t info{};
    if (::waitid(P_PID, static_cast<id_t>(pid_), &info, WEXITED | WNOHANG | WNOWAIT) == 0) {
        if (info.si_signo == 0) {
            return false; // it runs
        }
        others_ = other_groups(pid_); // until the leader is reaped, its number is nobody else's
    }
    int status = 0;
    const pid_t r = ::waitpid(pid_, &status, WNOHANG);
    if (r == pid_) {
        record_status(status);
        return true;
    }
    if (r < 0 && errno == ECHILD) {
        exit_code_ = 128; // someone else reaped it; the status is lost, never invented as 0
        return true;
    }
    return false;
}

bool Child::group_gone(bool scan) noexcept {
    if (group_done_) {
        return true;
    }
    if (group_alive(pid_, scan)) {
        return false;
    }
    // No live member left: the leader is a zombie (or already reaped), so reaping it is immediate.
    // Bounded anyway, since this also runs in the destructor.
    for (int i = 0; i < 100 && !try_reap(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (any_alive(others_, scan)) { // known since the leader was found to have exited
        return false;
    }
    group_done_ = exit_code_.has_value();
    if (exit_code_ && token_) {
        const auto token = *token_;
        token_.reset();
        if (on_exit_) {
            on_exit_(token);
        }
    }
    return true;
}

std::chrono::milliseconds next_look(std::chrono::steady_clock::duration waited) {
    constexpr std::chrono::milliseconds kMost{1000};
    return std::clamp(std::chrono::duration_cast<std::chrono::milliseconds>(waited / 20),
                      std::chrono::milliseconds(kPoll),
                      kMost);
}

asio::awaitable<int> Child::wait() {
    if (exit_code_) {
        (void)group_gone();
        co_return exit_code_.value_or(128); // try_reap() set it (128: status lost)
    }
    const int ended = os::exit_fd(pid_);
    if (ended >= 0) {
        asio::posix::stream_descriptor d(executor_, ended);
        auto awaited = co_await d.async_wait(asio::posix::stream_descriptor::wait_read,
                                             asio::as_tuple(asio::use_awaitable));
        auto& [ec] = awaited;
        if (ec) {
            throw boost::system::system_error(ec); // cancelled: the owner's destructor kills
        }
    }
    // Polled without such a descriptor, and when the wait above ended before the child did: on a
    // busy machine the reactor can hand a new descriptor an event of the one that had its slot
    // before.
    asio::steady_timer t(executor_);
    const auto since = std::chrono::steady_clock::now();
    while (!try_reap()) {
        t.expires_after(next_look(std::chrono::steady_clock::now() - since));
        co_await t.async_wait(asio::use_awaitable);
    }
    (void)group_gone();
    co_return exit_code_.value_or(128); // try_reap() set it (128: status lost)
}

std::optional<std::filesystem::path> Child::reported_cwd() {
    const auto fd = std::move(cwd_);
    if (!fd) {
        return std::nullopt;
    }
    std::string text;
    std::array<char, 4096> buf{};
    // A holder that never closes cannot hang us.
    (void)::fcntl(fd.get(), F_SETFL, ::fcntl(fd.get(), F_GETFL) | O_NONBLOCK);
    for (;;) {
        const auto n = ::read(fd.get(), buf.data(), buf.size());
        if (n <= 0) {
            break;
        }
        text.append(buf.data(), static_cast<std::size_t>(n));
    }
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back();
    }
    if (text.empty() || text.front() != '/') {
        return std::nullopt;
    }
    return std::filesystem::path(text);
}

asio::awaitable<KillOutcome> Child::kill_tree(std::chrono::milliseconds grace) {
    try_reap();
    if (group_gone()) {
        co_return KillOutcome::gone;
    }
    killed_by_us_ = true;
    others_ = other_groups(pid_); // not gone: the number is the session's own
    signal_group(pid_, SIGTERM);
    signal_all(others_, SIGTERM);
    asio::steady_timer t(executor_);
    const auto deadline = std::chrono::steady_clock::now() + grace;
    while (std::chrono::steady_clock::now() < deadline) {
        t.expires_after(kPoll);
        co_await t.async_wait(asio::as_tuple(asio::use_awaitable));
        try_reap();
        if (group_gone()) {
            co_return KillOutcome::killed;
        }
    }
    others_ = other_groups(pid_); // anew: it may have made more
    signal_group(pid_, SIGKILL);
    signal_all(others_, SIGKILL);
    const auto hard = std::chrono::steady_clock::now() + kAfterKill;
    for (int n = 0; std::chrono::steady_clock::now() < hard; ++n) {
        try_reap();
        if (group_gone(n % kScanEvery == 0)) {
            co_return KillOutcome::killed;
        }
        t.expires_after(kPoll / 5);
        co_await t.async_wait(asio::as_tuple(asio::use_awaitable));
    }
    co_return KillOutcome::survived;
}

KillOutcome Child::kill_tree_sync(std::chrono::milliseconds grace) noexcept {
    try_reap();
    if (group_gone()) {
        return KillOutcome::gone;
    }
    killed_by_us_ = true;
    others_ = other_groups(pid_); // not gone: the number is the session's own
    signal_group(pid_, SIGTERM);
    signal_all(others_, SIGTERM);
    const auto deadline = std::chrono::steady_clock::now() + grace;
    for (int n = 1; std::chrono::steady_clock::now() < deadline; ++n) {
        std::this_thread::sleep_for(kPoll / 5);
        try_reap();
        if (group_gone(n % kScanEvery == 0)) {
            return KillOutcome::killed;
        }
    }
    others_ = other_groups(pid_); // anew: it may have made more
    signal_group(pid_, SIGKILL);
    signal_all(others_, SIGKILL);
    const auto hard = std::chrono::steady_clock::now() + kAfterKill;
    for (int n = 0; std::chrono::steady_clock::now() < hard; ++n) {
        try_reap();
        if (group_gone(n % kScanEvery == 0)) {
            return KillOutcome::killed;
        }
        std::this_thread::sleep_for(kPoll / 5);
    }
    return KillOutcome::survived;
}

KillOutcome Child::signal_tree_sync(std::chrono::milliseconds grace) const noexcept {
    auto others = other_groups(pid_);
    if (!group_alive(pid_) && others.empty()) {
        return KillOutcome::gone;
    }
    signal_group(pid_, SIGTERM);
    signal_all(others, SIGTERM);
    const auto deadline = std::chrono::steady_clock::now() + grace;
    for (int n = 1; std::chrono::steady_clock::now() < deadline; ++n) {
        std::this_thread::sleep_for(kPoll / 5);
        if (!group_alive(pid_, n % kScanEvery == 0) && !any_alive(others, n % kScanEvery == 0)) {
            return KillOutcome::killed;
        }
    }
    others = other_groups(pid_); // looked up anew: a number may be another's by now
    signal_group(pid_, SIGKILL);
    signal_all(others, SIGKILL);
    const auto hard = std::chrono::steady_clock::now() + kAfterKill;
    for (int n = 0; std::chrono::steady_clock::now() < hard; ++n) {
        if (!group_alive(pid_, n % kScanEvery == 0) && !any_alive(others, n % kScanEvery == 0)) {
            return KillOutcome::killed;
        }
        std::this_thread::sleep_for(kPoll / 5);
    }
    return KillOutcome::survived;
}

namespace {

constexpr std::size_t kErrTail = 8UZ * 1024;
constexpr std::chrono::milliseconds kErrDrain{500}; // after exit, for stderr to reach EOF

// Kills and reaps on every exit path of run_command (return, deadline, cancellation).
struct RunGuard {
    std::shared_ptr<Child> child;
    std::shared_ptr<asio::steady_timer> deadline;
    std::shared_ptr<bool> done = std::make_shared<bool>(false);

    RunGuard(std::shared_ptr<Child> c, std::shared_ptr<asio::steady_timer> d)
        : child(std::move(c)), deadline(std::move(d)) {}

    RunGuard(const RunGuard&) = delete;
    RunGuard& operator=(const RunGuard&) = delete;
    RunGuard(RunGuard&&) = delete;
    RunGuard& operator=(RunGuard&&) = delete;

    ~RunGuard() {
        *done = true;
        deadline->cancel();
        boost::system::error_code ignored; // closing our read ends; nothing to report
        child->out().close(ignored);
        if (auto* e = child->err()) {
            e->close(ignored);
        }
        if (auto* in = child->in()) {
            in->close(ignored);
        }
        if (!child->reaped()) {
            (void)child->kill_tree_sync(std::chrono::milliseconds(500));
        }
    }
};

// The stderr reader of run_command: keeps the last kErrTail bytes, and before them what a key that
// a cut there goes through is known by; `signal` wakes the joiner.
struct ErrTail {
    ErrTail(const asio::any_io_executor& ex, const config::Scrubber* known)
        : kept(kErrTail + config::longest_secret(known)), signal(ex) {}

    std::size_t kept;
    std::string text;
    bool done = false;
    asio::steady_timer signal;
};

// Keeps the tail of stderr. `silence`, when given, is the silence window's timer: output on
// stderr is output too, and pushes it back by `limit` like stdout does.
asio::awaitable<void> drain_tail(std::shared_ptr<Child> child,
                                 std::shared_ptr<ErrTail> tail,
                                 std::shared_ptr<asio::steady_timer> silence,
                                 std::chrono::milliseconds limit) {
    std::array<char, 4096> buf{};
    for (;;) {
        auto awaited = co_await child->err()->async_read_some(asio::buffer(buf),
                                                              asio::as_tuple(asio::use_awaitable));
        auto& [ec, n] = awaited;
        if (n > 0 && silence) {
            silence->expires_after(limit);
        }
        keep_end(tail->text, std::string_view(buf.data(), n), tail->kept);
        if (ec) {
            break;
        }
    }
    tail->done = true;
    tail->signal.cancel();
}

// stdin for the helper (a path list for `git check-attr --stdin`), then EOF. A child that exits
// without reading it gives EPIPE here, which ends the write and nothing else.
asio::awaitable<void> feed(std::shared_ptr<Child> child, std::shared_ptr<std::string> input) {
    auto* in = child->in();
    if (in == nullptr) {
        co_return;
    }
    (void)co_await asio::async_write(
        *in, asio::buffer(*input), asio::as_tuple(asio::use_awaitable));
    boost::system::error_code ignored;
    in->close(ignored);
}

// Past the timer: the ladder, then both read ends closed, so a reader blocked on a pipe that a
// process outside the group still holds returns too. A silence timer is pushed back by every read
// (which cancels this wait): it only fires once its expiry has really passed, and `silence` (zero:
// a deadline) starts again for a command that worked meanwhile. Every coroutine of one run_command
// runs on the same executor, so closing here does not race the reads.
asio::awaitable<void> deadline_kill(std::weak_ptr<Child> weak,
                                    std::shared_ptr<asio::steady_timer> timer,
                                    std::shared_ptr<bool> done,
                                    std::chrono::milliseconds silence) {
    Used before;
    for (int windows = 1;;) {
        (void)co_await timer->async_wait(asio::as_tuple(asio::use_awaitable));
        if (*done) {
            co_return; // the command finished first
        }
        if (std::chrono::steady_clock::now() < timer->expiry()) {
            windows = 1; // it said something
            continue;
        }
        const auto live = weak.lock();
        if (silence.count() == 0 || !live || live->reaped() || windows++ == kWorkingSilences) {
            break;
        }
        const auto now = used_by(live->pid());
        if (!worked(before, now, silence) && now.client.empty()) {
            break;
        }
        before = now;
        timer->expires_after(silence);
    }
    auto child = weak.lock();
    if (!child) {
        co_return;
    }
    if (!child->reaped()) {
        (void)co_await child->kill_tree(std::chrono::milliseconds(500));
    }
    boost::system::error_code ignored; // closing our own read ends to end the reads
    child->out().close(ignored);
    if (auto* e = child->err()) {
        e->close(ignored);
    }
}

// What run_on_strand hands each chunk of stdout to; false = enough, kill the command.
using Sink = std::function<bool(std::string_view)>;

struct Ran {
    int exit_code = 0;
    config::Said err;
    bool stopped = false; // the sink asked to stop: killed on purpose, not a failure
};

// The body of run_command and stream_command, on one strand: its readers, timer and cleanup never
// run in parallel, on a multithreaded executor too. `idle`: the timer is a silence window, pushed
// back by every chunk of output; else a deadline.
asio::awaitable<std::expected<Ran, std::string>> run_on_strand(SpawnSpec spec,
                                                               const config::Scrubber* known,
                                                               Sink sink,
                                                               std::chrono::milliseconds limit,
                                                               bool idle,
                                                               std::string input) {
    spec.separate_stderr = true;
    spec.stdin_pipe = spec.stdin_pipe || !input.empty();
    auto ex = co_await asio::this_coro::executor;
    auto spawned = Child::spawn(ex, spec);
    if (!spawned) {
        co_return std::unexpected(spawned.error());
    }
    const RunGuard guard(std::shared_ptr<Child>(std::move(*spawned)),
                         std::make_shared<asio::steady_timer>(ex, limit));
    auto err = std::make_shared<ErrTail>(ex, known);
    asio::co_spawn(
        ex, drain_tail(guard.child, err, idle ? guard.deadline : nullptr, limit), asio::detached);
    asio::co_spawn(
        ex,
        deadline_kill(
            guard.child, guard.deadline, guard.done, idle ? limit : std::chrono::milliseconds(0)),
        asio::detached);
    if (spec.stdin_pipe) {
        asio::co_spawn(
            ex, feed(guard.child, std::make_shared<std::string>(std::move(input))), asio::detached);
    }
    Ran ran;
    std::array<char, 16UZ * 1024> buf{};
    for (;;) {
        auto awaited = co_await guard.child->out().async_read_some(
            asio::buffer(buf), asio::as_tuple(asio::use_awaitable));
        auto& [ec, n] = awaited;
        if (n > 0 && idle) {
            guard.deadline->expires_after(limit);
        }
        if (n > 0 && !sink(std::string_view(buf.data(), n))) {
            ran.stopped = true;
            break;
        }
        if (ec) {
            break;
        }
    }
    if (ran.stopped) {
        *guard.done = true;
        guard.deadline->cancel();
        (void)co_await guard.child->kill_tree(std::chrono::milliseconds(500));
        co_return ran;
    }
    const auto timed_out = [&] {
        return idle ? std::format("{}: killed after {} ms without output or work (silence)",
                                  spec.argv.front(),
                                  limit.count())
                    : std::format(
                          "{}: killed after {} ms (deadline)", spec.argv.front(), limit.count());
    };
    // The deadline also closes the pipes when the child already exited but something outside its
    // group still holds stdout: the output is cut then, whatever the exit code says.
    if (guard.child->killed_by_us() ||
        std::chrono::steady_clock::now() >= guard.deadline->expiry()) {
        co_return std::unexpected(timed_out());
    }
    ran.exit_code = co_await guard.child->wait();
    if (guard.child->killed_by_us()) {
        co_return std::unexpected(timed_out());
    }
    // stderr may still hold the diagnostic: join its reader, bounded (a holder outside the group
    // may keep the pipe open; the deadline closes it then)
    if (!err->done) {
        err->signal.expires_after(kErrDrain);
        (void)co_await err->signal.async_wait(asio::as_tuple(asio::use_awaitable));
    }
    ran.err = config::Said(std::move(err->text), kErrTail, known);
    co_return ran;
}

} // namespace

void keep_end(std::string& end, std::string_view more, std::size_t kept) {
    end.append(more);
    if (end.size() > 2 * kept) { // not at every read
        end.erase(0, end.size() - kept);
    }
}

asio::awaitable<std::expected<CommandOutput, std::string>>
run_command(SpawnSpec spec,
            const config::Scrubber* known,
            std::size_t max_out,
            std::chrono::milliseconds deadline,
            std::string input) {
    auto ex = co_await asio::this_coro::executor;
    CommandOutput out;
    // Past the cap, and what a key that the cut goes through is known by, the rest is read and
    // dropped, so the child is never killed for talking. By reference: the run ends before this
    // frame does.
    Sink sink = [&out, kept = max_out + config::longest_secret(known)](std::string_view chunk) {
        out.out.append(chunk.substr(0, kept - std::min(kept, out.out.size())));
        return true;
    };
    auto ran = co_await asio::co_spawn(
        asio::make_strand(ex),
        run_on_strand(std::move(spec), known, std::move(sink), deadline, false, std::move(input)),
        asio::use_awaitable);
    if (!ran) {
        co_return std::unexpected(std::move(ran.error()));
    }
    out.exit_code = ran->exit_code;
    out.err = std::move(ran->err);
    out.truncated = out.out.size() > max_out;
    out.out.resize(config::first_bytes(out.out, max_out, known).size());
    co_return out;
}

asio::awaitable<std::expected<StreamEnd, std::string>>
stream_command(SpawnSpec spec,
               const config::Scrubber* known,
               std::function<bool(std::string_view)> on_out,
               std::chrono::milliseconds silence) {
    auto ex = co_await asio::this_coro::executor;
    auto ran = co_await asio::co_spawn(
        asio::make_strand(ex),
        run_on_strand(std::move(spec), known, std::move(on_out), silence, true, {}),
        asio::use_awaitable);
    if (!ran) {
        co_return std::unexpected(std::move(ran.error()));
    }
    co_return StreamEnd{
        .exit_code = ran->exit_code, .err = std::move(ran->err), .stopped = ran->stopped};
}

namespace {

std::vector<pid_t> other_groups(pid_t leader) {
    std::set<pid_t> out;
    for (const auto& [pid, process] : os::session_of(leader)) {
        if (process.pgrp != leader) {
            out.insert(process.pgrp);
        }
    }
    return {out.begin(), out.end()};
}

// Programs that wait while a server or another machine does their work: a container's build, a
// migration, a command over ssh. Not the ssh of git, which moves data or is stuck.
constexpr std::array<std::string_view, 12> kClients{"docker",
                                                    "docker-buildx",
                                                    "docker-compose",
                                                    "kubectl",
                                                    "mariadb",
                                                    "mongosh",
                                                    "mysql",
                                                    "nerdctl",
                                                    "podman",
                                                    "psql",
                                                    "sqlcmd",
                                                    "ssh"};

bool is_client(const os::Process& process, const std::map<pid_t, os::Process>& all) {
    if (process.zombie || !std::ranges::contains(kClients, process.name)) {
        return false;
    }
    const auto parent = all.find(process.ppid);
    return process.name != "ssh" || parent == all.end() || parent->second.name != "git";
}

std::set<pid_t> led_by(pid_t leader, const std::map<pid_t, os::Process>& all) {
    std::set<pid_t> ours;
    for (std::size_t before = 1; before != ours.size();) {
        before = ours.size();
        for (const auto& [pid, process] : all) {
            if (process.session == leader || ours.contains(process.ppid)) {
                ours.insert(pid);
            }
        }
    }
    return ours;
}

} // namespace

std::vector<pid_t> processes_of(pid_t leader) {
    const auto ours = led_by(leader, os::processes());
    return {ours.begin(), ours.end()};
}

Used used_by(pid_t leader) {
    const auto all = os::processes();
    const auto ours = led_by(leader, all);
    std::chrono::nanoseconds cpu{};
    Used out{.seen = ours.contains(leader)};
    for (const auto pid : ours) {
        if (out.client.empty() && is_client(all.at(pid), all)) {
            out.client = all.at(pid).name;
        }
        if (const auto used = os::usage_of(pid, all.at(pid).started)) {
            cpu += used->cpu;
            out.written += used->written;
        }
    }
    out.cpu = std::chrono::duration_cast<std::chrono::milliseconds>(cpu);
    return out;
}

bool worked(const Used& before, const Used& now, std::chrono::milliseconds apart) noexcept {
    // Less than before is work too: a process nobody waited for has ended and took its numbers
    // along. A group that only waits changes neither way.
    const auto cpu = std::max(now.cpu, before.cpu) - std::min(now.cpu, before.cpu);
    const auto written =
        std::max(now.written, before.written) - std::min(now.written, before.written);
    // A twentieth of a core (a loop that asks `curl` every second takes a fiftieth), or 16 KB
    // written a second (a slow download).
    return cpu * 20 >= apart || written >= 16 * static_cast<std::uint64_t>(apart.count());
}

std::vector<pid_t> group_members(pid_t pgid) {
    // zombies are dead: whoever parents them reaps them (zombie_children() checks ours)
    std::vector<pid_t> out;
    for (const auto& [pid, process] : os::group_of(pgid)) {
        if (!process.zombie) {
            out.push_back(pid);
        }
    }
    return out;
}

std::vector<pid_t> zombie_children() {
    const pid_t self = ::getpid();
    std::vector<pid_t> out;
    for (const auto& [pid, process] : os::processes()) {
        if (process.ppid == self && process.zombie) {
            out.push_back(pid);
        }
    }
    return out;
}

namespace {

constexpr std::array<std::string_view, 10> kAlwaysStripped{
    "ANTHROPIC_API_KEY",
    "ANTHROPIC_AUTH_TOKEN",
    "OPENAI_API_KEY",
    "OPENROUTER_API_KEY",
    "DISPLAY",
    "WAYLAND_DISPLAY",
    "DBUS_SESSION_BUS_ADDRESS",
    "SSH_ASKPASS",
    "GIT_ASKPASS",
    "GPG_TTY", // pinentry opens it even when the command has no terminal
};

// Applied last, so neither the user's env nor lol's turns prompts or pagers back on. Not NO_COLOR
// or CI: a project's own tests read them, and a green suite was red under lol alone (its colour
// tests; new snapshots, which Bun, Jest and Vitest do not write in CI). Output loses its colours in
// OutputCapture instead.
constexpr std::array<std::string_view, 18> kForced{
    "GIT_TERMINAL_PROMPT=0",
    "GIT_PAGER=cat",
    "GH_PAGER=cat",
    "PAGER=cat",
    "MANPAGER=cat",
    "LESS=-FRX",
    "GIT_EDITOR=true",
    "EDITOR=true",
    "VISUAL=true",
    "GCM_INTERACTIVE=never",
    "GH_PROMPT_DISABLED=1",
    "DEBIAN_FRONTEND=noninteractive",
    "TERM=dumb",
    "PIP_NO_INPUT=1",
    // Into a pipe Python holds its lines back until 8 KiB: a server's ready line never came, and
    // the silence window killed it.
    "PYTHONUNBUFFERED=1",
    "npm_config_yes=true",
    "HOMEBREW_NO_AUTO_UPDATE=1",
    "LOL_AGENT=1",
};

// Added after the user's own GIT_CONFIG_* entries (git reads them in order: lol's win).
constexpr std::array<std::pair<std::string_view, std::string_view>, 3> kGitConfig{{
    {"core.pager", "cat"},
    {"core.editor", "true"},
    // The first `git push` of a new branch sets its upstream instead of failing for want of one.
    {"push.autoSetupRemote", "true"},
}};

std::string_view key_of(std::string_view kv) {
    return kv.substr(0, kv.find('='));
}

// The user's GIT_CONFIG_COUNT when it is a number and each of its entries has a key and a value,
// else 0: git refuses to run on a count with an entry missing, so such entries are dropped and
// lol's take their place.
std::size_t user_git_config_count() {
    const char* v = std::getenv("GIT_CONFIG_COUNT"); // NOLINT(concurrency-mt-unsafe): read-only
    std::size_t n = 0;
    if (v == nullptr) {
        return 0;
    }
    const std::string_view text(v);
    const auto r = std::from_chars(text.data(), text.data() + text.size(), n);
    if (r.ec != std::errc{} || r.ptr != text.data() + text.size()) {
        return 0;
    }
    std::size_t vars = 0; // a count past what the environment could hold is not looked up
    for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
        ++vars;
    }
    if (n > vars / 2) {
        return 0;
    }
    for (std::size_t i = 0; i < n; ++i) {
        // NOLINTBEGIN(concurrency-mt-unsafe): read-only after start
        if (std::getenv(std::format("GIT_CONFIG_KEY_{}", i).c_str()) == nullptr ||
            std::getenv(std::format("GIT_CONFIG_VALUE_{}", i).c_str()) == nullptr) {
            return 0;
        }
        // NOLINTEND(concurrency-mt-unsafe)
    }
    return n;
}

} // namespace

std::vector<std::string> child_environment(const ChildEnv& spec) {
    const auto user_count = user_git_config_count();
    auto stripped = [&](std::string_view key) {
        return std::ranges::find(kAlwaysStripped, key) != kAlwaysStripped.end() ||
               std::ranges::find(spec.strip, key) != spec.strip.end() || key.starts_with("LOL_") ||
               key == "GIT_CONFIG_COUNT" ||
               // Numbered entries without a valid count are stale; GIT_CONFIG_GLOBAL and
               // GIT_CONFIG_NOSYSTEM are the user's choice of files and always pass.
               (user_count == 0 &&
                (key.starts_with("GIT_CONFIG_KEY_") || key.starts_with("GIT_CONFIG_VALUE_")));
    };
    std::vector<std::string> env;
    for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
        const std::string_view kv(*e);
        if (!stripped(key_of(kv))) {
            env.emplace_back(kv);
        }
    }
    auto set = [&env](std::string_view kv) {
        const auto key = key_of(kv);
        std::erase_if(env, [key](const std::string& have) { return key_of(have) == key; });
        env.emplace_back(kv);
    };
    for (const auto kv : kForced) {
        set(kv);
    }
    for (std::size_t i = 0; i < kGitConfig.size(); ++i) {
        set(std::format("GIT_CONFIG_KEY_{}={}", user_count + i, kGitConfig[i].first));
        set(std::format("GIT_CONFIG_VALUE_{}={}", user_count + i, kGitConfig[i].second));
    }
    set(std::format("GIT_CONFIG_COUNT={}", user_count + kGitConfig.size()));
    for (const auto& kv : spec.set) {
        set(kv);
    }
    return env;
}

std::filesystem::path find_program(std::string_view name) {
    const char* path = std::getenv("PATH"); // NOLINT(concurrency-mt-unsafe): read-only after start
    std::string_view dirs = path != nullptr ? path : "/usr/bin:/bin";
    while (!dirs.empty()) {
        const auto colon = dirs.find(':');
        const auto dir = dirs.substr(0, colon);
        dirs = colon == std::string_view::npos ? std::string_view{} : dirs.substr(colon + 1);
        if (dir.empty()) {
            continue;
        }
        auto candidate = std::filesystem::path(dir) / name;
        if (::access(candidate.c_str(), X_OK) == 0 && !std::filesystem::is_directory(candidate)) {
            // absolute: a relative PATH entry was checked against lol's cwd, and the child runs
            // in another one
            std::error_code ec;
            auto absolute = std::filesystem::absolute(candidate, ec);
            return ec ? std::filesystem::path() : absolute;
        }
    }
    return {};
}

} // namespace lol::tools
