#include "lol/app/guard.hpp"
#include "lol/config/fd.hpp"
#include "lol/os/fd.hpp"
#include "lol/os/process.hpp"
#include "lol/ui/terminal.hpp"

#include "support/children.hpp"
#include "support/mount_ids.hpp"
#include "support/process_state.hpp"
#include "support/temp_dir.hpp"
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif

#include <catch2/catch_test_macros.hpp>
#include <climits>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>

extern char**
    environ; // NOLINT(readability-redundant-declaration,cppcoreguidelines-avoid-non-const-global-variables)

using lol::app::ProcessGuard;
using namespace std::chrono_literals;

namespace {

// `sleep 1000` in a process group of its own, like a tool's command.
pid_t spawn_group() {
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attr, 0);
    std::array<char*, 3> argv{
        const_cast<char*>("sleep"), // NOLINT(cppcoreguidelines-pro-type-const-cast)
        const_cast<char*>("1000"),  // NOLINT(cppcoreguidelines-pro-type-const-cast)
        nullptr};
    pid_t pid = -1;
    const int rc = posix_spawnp(&pid, "sleep", nullptr, &attr, argv.data(), environ);
    posix_spawnattr_destroy(&attr);
    return rc == 0 ? pid : -1;
}

// Reaps `pid` when it is ours; true when it died within `limit`.
bool dies_within(pid_t pid, std::chrono::milliseconds limit) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (lol::test::ended(pid)) {
            return true;
        }
        std::this_thread::sleep_for(20ms);
    }
    return false;
}

lol::config::Fd open_dir(const std::filesystem::path& dir) {
    return lol::config::Fd{::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
}

// Whether `pid` has `dir` open within `limit`: the guard opens a scratchpad when it reads its line.
bool holds_open(pid_t pid, const std::filesystem::path& dir, std::chrono::milliseconds limit) {
    const auto real = std::filesystem::canonical(dir); // what the kernel names it by
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (std::ranges::contains(lol::test::open_files(pid), real)) {
            return true;
        }
        std::this_thread::sleep_for(20ms);
    }
    return false;
}

} // namespace

TEST_CASE("guard: refuses to guard pid 0, 1 or a negative group", "[app]") {
    auto guard = ProcessGuard::start(100ms);
    REQUIRE(guard.has_value());
    CHECK_FALSE(guard->watch(0).has_value());
    CHECK_FALSE(guard->watch(1).has_value());
    CHECK_FALSE(guard->watch(-5).has_value());
}

TEST_CASE("guard: a scratchpad path it could not take whole is refused", "[app]") {
    const lol::test::TempDir dir;
    const auto fd = open_dir(dir.path());
    auto guard = ProcessGuard::start(100ms);
    REQUIRE(guard.has_value());
    CHECK_FALSE(guard->remove_at_exit("/tmp/a\nb", fd.get()).has_value());
    CHECK_FALSE(guard->remove_at_exit(std::string(PIPE_BUF, 'a'), fd.get()).has_value());
    CHECK_FALSE(guard->remove_at_exit(dir.path()).has_value()); // no fd: no identity
}

TEST_CASE("guard: at the EOF it deletes the scratchpad, never through a symlink", "[app]") {
    if (!lol::test::kernel_gives_mount_ids()) {
        SKIP("no mount id from statx before Linux 5.8: pads stay whole (config_scratchpad_test)");
    }
    namespace fs = std::filesystem;
    const lol::test::TempDir dir;
    const auto pad = dir / "pad";
    const auto kept = dir / "kept";
    fs::create_directories(pad / "a" / "b");
    fs::create_directories(dir / "outside");
    std::ofstream(pad / "x.py") << "print(1)";
    std::ofstream(pad / "a" / "b" / "y.txt") << "y";
    std::ofstream(dir / "outside" / "keep.txt") << "mine";
    fs::create_directory_symlink(dir / "outside", pad / "a" / "link");
    fs::create_symlink(dir / "outside" / "keep.txt", pad / "file-link");
    fs::create_directories(kept);
    fs::create_directory_symlink(dir / "outside", dir / "pad-link");
    {
        auto guard = ProcessGuard::start(100ms);
        REQUIRE(guard.has_value());
        REQUIRE(guard->remove_at_exit(pad, open_dir(pad).get()).has_value());
    }
    CHECK_FALSE(fs::exists(pad));
    CHECK(fs::exists(dir / "outside" / "keep.txt"));
    {
        auto guard = ProcessGuard::start(100ms);
        REQUIRE(guard.has_value());
        REQUIRE(guard->remove_at_exit(kept, open_dir(kept).get()).has_value());
        REQUIRE(guard->remove_at_exit({}).has_value()); // lol deleted it itself: none
    }
    CHECK(fs::exists(kept));
    {
        auto guard = ProcessGuard::start(100ms);
        REQUIRE(guard.has_value());
        REQUIRE(
            guard->remove_at_exit(dir / "pad-link", open_dir(dir / "outside").get()).has_value());
    }
    CHECK(fs::is_symlink(dir / "pad-link"));
    CHECK(fs::exists(dir / "outside" / "keep.txt"));
}

TEST_CASE("guard: a scratchpad moved and replaced: it empties the one it opened, not the new",
          "[app]") {
    if (!lol::test::kernel_gives_mount_ids()) {
        SKIP("no mount id from statx before Linux 5.8: pads stay whole (config_scratchpad_test)");
    }
    namespace fs = std::filesystem;
    const lol::test::TempDir dir;
    const auto pad = dir / "pad";
    fs::create_directories(pad);
    std::ofstream(pad / "x.py") << "print(1)";
    {
        auto guard = ProcessGuard::start(100ms);
        REQUIRE(guard.has_value());
        REQUIRE(guard->remove_at_exit(pad, open_dir(pad).get()).has_value());
        REQUIRE(holds_open(guard->pid(), pad, 5s));
        fs::rename(pad, dir / "moved");
        fs::create_directories(pad);
        std::ofstream(pad / "theirs.txt") << "keep";
    }
    CHECK(fs::exists(pad / "theirs.txt"));
    CHECK(fs::is_empty(dir / "moved"));
}

TEST_CASE("guard: a scratchpad replaced before the guard opens it: it touches neither", "[app]") {
    namespace fs = std::filesystem;
    const lol::test::TempDir dir;
    const auto pad = dir / "pad";
    fs::create_directories(pad);
    std::ofstream(pad / "x.py") << "print(1)";
    const auto made = open_dir(pad); // lol's fd from creation
    fs::rename(pad, dir / "moved");
    fs::create_directories(pad);
    std::ofstream(pad / "theirs.txt") << "keep";
    {
        auto guard = ProcessGuard::start(100ms);
        REQUIRE(guard.has_value());
        REQUIRE(guard->remove_at_exit(pad, made.get()).has_value());
    }
    CHECK(fs::exists(pad / "theirs.txt"));
    CHECK(fs::exists(dir / "moved" / "x.py")); // the guard forgot the line: no identity at pad
}

TEST_CASE("guard: closing it kills the groups still listed, not the unlisted ones", "[app]") {
    const pid_t listed = spawn_group();
    const pid_t released = spawn_group();
    REQUIRE(listed > 0);
    REQUIRE(released > 0);
    {
        auto guard = ProcessGuard::start(500ms);
        REQUIRE(guard.has_value());
        REQUIRE(guard->watch(listed));
        REQUIRE(guard->watch(released));
        REQUIRE(guard->unwatch(released));
    }
    CHECK(dies_within(listed, 3s));
    CHECK_FALSE(dies_within(released, 200ms));
    ::kill(-released, SIGKILL);
    CHECK(dies_within(released, 3s));
}

TEST_CASE("guard: it ends what a listed command runs in a group of its own", "[app]") {
    // `timeout 600 npm test`: after a kill -9 of lol the tests ran on, and no later start ended
    // them.
    std::array<int, 2> ends{-1, -1};
    REQUIRE(lol::os::pipe2(ends.data(), O_CLOEXEC) == 0);
    const lol::os::Fd told{ends[0]};
    lol::os::Fd tell{ends[1]}; // held by the member as long as it runs
    const pid_t leader = ::fork();
    REQUIRE(leader >= 0);
    if (leader == 0) {
        ::setsid();
        (void)::signal(SIGTERM, SIG_DFL); // Catch2's would tell of a red test
        const pid_t member = ::fork();
        ::setpgid(member, member); // in both, whichever runs first
        if (member == 0) {
            (void)!::write(tell.get(), "x", 1);
            ::alarm(60); // should nobody end it
        }
        ::pause();
        ::_exit(0);
    }
    tell.reset();
    char word = 0;
    REQUIRE(::read(told.get(), &word, 1) == 1);
    {
        auto guard = ProcessGuard::start(500ms);
        REQUIRE(guard.has_value());
        REQUIRE(guard->watch(leader));
    }
    CHECK(dies_within(leader, 3s));
    pollfd ended{.fd = told.get(), .events = POLLIN, .revents = 0};
    CHECK(::poll(&ended, 1, 3000) == 1);
    (void)::kill(-leader, SIGKILL);
}

TEST_CASE("guard: a lol inside a command of lol keeps its guard until that is done", "[app]") {
    // Failure first: the outer guard's SIGKILL reached the inner guard, a member of the command's
    // session, while that one still waited for its own tool to end: the tool ran on.
    std::array<int, 2> ends{-1, -1};
    REQUIRE(lol::os::pipe2(ends.data(), O_CLOEXEC) == 0);
    const lol::os::Fd told{ends[0]};
    lol::os::Fd tell{ends[1]}; // held by the inner lol's tool as long as it runs
    REQUIRE(lol::os::pipe2(ends.data(), O_CLOEXEC) == 0);
    const lol::os::Fd is_ready{ends[0]};
    lol::os::Fd ready{ends[1]};
    const pid_t inner = ::fork();
    REQUIRE(inner >= 0);
    if (inner == 0) {
        ::setsid();
        (void)::signal(SIGTERM, SIG_DFL); // Catch2's would tell of a red test
        const pid_t tool = ::fork();      // before the guard, whose pipe it would hold
        if (tool == 0) {
            ::setsid();
            (void)::signal(SIGTERM, SIG_IGN);
            ::alarm(60); // should nobody end it
            for (;;) {
                ::pause();
            }
        }
        tell.reset();
        auto guard = ProcessGuard::start(1s);
        if (!guard || !guard->watch(tool) || ::write(ready.get(), "x", 1) != 1) {
            ::kill(tool, SIGKILL);
            ::_exit(1);
        }
        ::pause();
        ::_exit(0);
    }
    tell.reset();
    ready.reset();
    char word = 0;
    REQUIRE(::read(is_ready.get(), &word, 1) == 1);
    {
        auto guard = ProcessGuard::start(200ms);
        REQUIRE(guard.has_value());
        REQUIRE(guard->watch(inner));
    }
    CHECK(dies_within(inner, 3s));
    pollfd ended{.fd = told.get(), .events = POLLIN, .revents = 0};
    CHECK(::poll(&ended, 1, 10'000) == 1);
}

TEST_CASE("guard: a kill -9 of its owner still kills the owner's groups", "[app][slow]") {
    // Orphans come to this process, so the test can reap what the owner left. The flag goes back
    // on every exit: a shard runs many cases in this process.
    const lol::test::ScopedSubreaper subreaper;
    REQUIRE(subreaper.ok());
    std::array<int, 2> fds{};
    REQUIRE(::pipe(fds.data()) == 0);
    const pid_t owner = ::fork();
    REQUIRE(owner >= 0);
    if (owner == 0) {
        ::close(fds[0]);
        auto guard = ProcessGuard::start(500ms);
        const pid_t group = spawn_group();
        if (!guard || group <= 0 || !guard->watch(group)) {
            ::_exit(1);
        }
        if (::write(fds[1], &group, sizeof group) != static_cast<ssize_t>(sizeof group)) {
            ::_exit(1);
        }
        for (;;) {
            ::pause();
        }
    }
    ::close(fds[1]);
    pid_t group = -1;
    REQUIRE(::read(fds[0], &group, sizeof group) == static_cast<ssize_t>(sizeof group));
    ::close(fds[0]);
    ::kill(owner, SIGKILL);
    REQUIRE(dies_within(owner, 3s));

    CHECK(dies_within(group, 3s)); // reparented to us, killed by the guard
    // The guard itself exits after the cleanup; reap it.
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < end && ::waitpid(-1, nullptr, WNOHANG) >= 0) {
        std::this_thread::sleep_for(20ms);
    }
    CHECK(::kill(-group, 0) == -1);
}

TEST_CASE("guard: started with stdin, stdout and stderr closed it still kills its groups",
          "[app][slow]") {
    const lol::test::ScopedSubreaper subreaper;
    REQUIRE(subreaper.ok());
    std::array<int, 2> fds{};
    REQUIRE(::pipe(fds.data()) == 0);
    const pid_t owner = ::fork();
    REQUIRE(owner >= 0);
    if (owner == 0) {
        ::close(fds[0]);
        // Keep the report pipe above 2 so closing 0..2 frees exactly those slots.
        const int report = ::fcntl(fds[1], F_DUPFD_CLOEXEC, 10);
        if (report < 0) {
            ::_exit(1);
        }
        ::close(fds[1]);
        ::close(STDIN_FILENO);
        ::close(STDOUT_FILENO);
        ::close(STDERR_FILENO);
        auto guard = ProcessGuard::start(500ms); // its pipe now takes the lowest free fds
        const pid_t group = spawn_group();
        if (!guard || group <= 0 || !guard->watch(group)) {
            ::_exit(1);
        }
        if (::write(report, &group, sizeof group) != static_cast<ssize_t>(sizeof group)) {
            ::_exit(1);
        }
        for (;;) {
            ::pause();
        }
    }
    ::close(fds[1]);
    pid_t group = -1;
    REQUIRE(::read(fds[0], &group, sizeof group) == static_cast<ssize_t>(sizeof group));
    ::close(fds[0]);
    ::kill(owner, SIGKILL);
    REQUIRE(dies_within(owner, 3s));

    const bool killed = dies_within(group, 3s);
    if (!killed) {
        ::kill(-group, SIGKILL);
        (void)dies_within(group, 3s);
    }
    CHECK(killed);
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < end && ::waitpid(-1, nullptr, WNOHANG) >= 0) {
        std::this_thread::sleep_for(20ms);
    }
}

TEST_CASE("guard: without close_range a second guard does not keep the first one waiting",
          "[app][linux]") {
#if !defined(__linux__)
    SKIP("macOS has no seccomp: nothing makes the call fail");
#else
    // In a child: the filter cannot be taken off again.
    const pid_t child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        std::array<sock_filter, 4> code{{
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_close_range, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        }};
        const sock_fprog program{.len = code.size(), .filter = code.data()};
        if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 ||
            ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) != 0) {
            ::_exit(2);
        }
        auto first =
            std::make_unique<std::expected<ProcessGuard, std::string>>(ProcessGuard::start(100ms));
        const auto second = ProcessGuard::start(100ms);
        if (!*first || !second) {
            ::_exit(3);
        }
        first.reset(); // waits for the first guard, which waits for EOF on its pipe
        ::_exit(0);
    }
    int status = 0;
    pid_t got = 0;
    for (const auto end = std::chrono::steady_clock::now() + 10s;
         got == 0 && std::chrono::steady_clock::now() < end;) {
        got = ::waitpid(child, &status, WNOHANG);
        std::this_thread::sleep_for(10ms);
    }
    if (got == 0) {
        ::kill(child, SIGKILL);
        ::waitpid(child, &status, 0);
    }
    REQUIRE(got == child);
    CHECK(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
#endif
}

TEST_CASE("guard: a TERM meant for lol leaves the guard to clean up", "[app][slow]") {
    // UI6: `pkill -x lol` reached the guard too, and a tool's `sleep` lived on with ppid 1.
    const pid_t group = spawn_group();
    REQUIRE(group > 0);
    {
        auto guard = ProcessGuard::start(500ms);
        REQUIRE(guard.has_value());
        REQUIRE(guard->watch(group));
        for (const int sig : {SIGTERM, SIGUSR1, SIGUSR2, SIGALRM}) {
            REQUIRE(::kill(guard->pid(), sig) == 0);
        }
        CHECK(::kill(guard->pid(), 0) == 0);
        int status = 0;
        CHECK(::waitpid(guard->pid(), &status, WNOHANG) == 0); // signalled, not gone
    }
    const bool died = dies_within(group, 3s);
    CHECK(died);
    if (!died) {
        ::kill(-group, SIGKILL);
        (void)dies_within(group, 3s);
    }
}

TEST_CASE("guard: the terminal is left as lol found it", "[app]") {
    // A kill -9 of a REPL left the terminal without echo: the guard puts its settings back.
    const int master = ::posix_openpt(O_RDWR | O_NOCTTY);
    REQUIRE(master >= 0);
    REQUIRE(::grantpt(master) == 0);
    REQUIRE(::unlockpt(master) == 0);
    const int tty = ::open(::ptsname(master), O_RDWR | O_NOCTTY); // NOLINT(concurrency-mt-unsafe)
    REQUIRE(tty >= 0);
    const int stdin_was = ::dup(0);
    REQUIRE(::dup2(tty, 0) == 0);
    termios before{};
    REQUIRE(::tcgetattr(0, &before) == 0);
    const auto mode_now = [] {
        termios now{};
        REQUIRE(::tcgetattr(0, &now) == 0);
        return now;
    };
    for (const bool quiet : {false, true}) {
        for (const bool given : {false, true}) {
            CAPTURE(quiet, given);
            // The REPL is raw before the guard starts: it hands over what it saved first.
            auto guard = given ? std::optional<std::expected<ProcessGuard, std::string>>{}
                               : ProcessGuard::start(100ms);
            auto raw = quiet ? lol::ui::RawMode::quiet(0) : lol::ui::RawMode::enter(0);
            REQUIRE(raw.has_value());
            REQUIRE((mode_now().c_lflag & ECHO) == 0);
            if (given) {
                guard.emplace(ProcessGuard::start(100ms, before));
            }
            REQUIRE(guard->has_value());
            guard.reset(); // the pipe closes: the guard restores, then exits and is reaped
            CHECK((mode_now().c_lflag & ECHO) == (before.c_lflag & ECHO));
            CHECK((mode_now().c_lflag & ICANON) == (before.c_lflag & ICANON));
        }
    }
    for (const bool fish : {false, true}) {
        CAPTURE(fish);
        // The shell was there first: with its mode taken away, its prompt showed each key twice.
        REQUIRE(::tcsetattr(0, TCSANOW, &before) == 0);
        auto guard = ProcessGuard::start(100ms);
        REQUIRE(guard.has_value());
        termios shell = before; // as bash's line editor sets it
        shell.c_lflag &= ~static_cast<tcflag_t>(ECHO | ICANON);
        shell.c_iflag &= ~static_cast<tcflag_t>(ICRNL | INLCR);
        if (fish) {
            shell.c_lflag &= ~static_cast<tcflag_t>(IEXTEN);
            shell.c_iflag &= ~static_cast<tcflag_t>(IXON | IXOFF);
            shell.c_cc[VSUSP] = _POSIX_VDISABLE;
        }
        REQUIRE(::tcsetattr(0, TCSANOW, &shell) == 0);
        guard = std::unexpected(std::string{}); // closed and reaped
        CHECK((mode_now().c_lflag & (ECHO | ICANON)) == 0);
    }
    ::dup2(stdin_was, 0);
    ::close(stdin_was);
    ::close(tty);
    ::close(master);
}
