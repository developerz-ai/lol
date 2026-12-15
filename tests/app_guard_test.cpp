#include "lol/app/guard.hpp"

#include <fcntl.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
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

// Reaps `pid` (our child); true when it died within `limit`.
bool dies_within(pid_t pid, std::chrono::milliseconds limit) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        int status = 0;
        if (::waitpid(pid, &status, WNOHANG) == pid) {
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

TEST_CASE("guard: a kill -9 of its owner still kills the owner's groups", "[app][slow]") {
    // Orphans come to this process, so the test can reap what the owner left.
    REQUIRE(::prctl(PR_SET_CHILD_SUBREAPER, 1) == 0);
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
    REQUIRE(::prctl(PR_SET_CHILD_SUBREAPER, 0) == 0);
}

TEST_CASE("guard: started with stdin, stdout and stderr closed it still kills its groups",
          "[app][slow]") {
    REQUIRE(::prctl(PR_SET_CHILD_SUBREAPER, 1) == 0);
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
    REQUIRE(::prctl(PR_SET_CHILD_SUBREAPER, 0) == 0);
}
