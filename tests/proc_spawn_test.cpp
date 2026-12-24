#include "lol/os/process.hpp"
#include "lol/proc/spawn.hpp"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cerrno>
#include <string>
#include <vector>

namespace {

// Both ends closed on scope exit; the read end is what the test drains.
struct TestPipe {
    std::array<int, 2> fds{-1, -1};

    TestPipe() { REQUIRE(lol::os::pipe2(fds.data(), O_CLOEXEC) == 0); }

    TestPipe(const TestPipe&) = delete;
    TestPipe& operator=(const TestPipe&) = delete;
    TestPipe(TestPipe&&) = delete;
    TestPipe& operator=(TestPipe&&) = delete;

    ~TestPipe() {
        close_write();
        ::close(fds[0]);
    }

    void close_write() {
        if (fds[1] >= 0) {
            ::close(fds[1]);
            fds[1] = -1;
        }
    }

    std::string drain() const {
        std::string out;
        std::array<char, 256> buf{};
        for (;;) {
            const auto n = ::read(fds[0], buf.data(), buf.size());
            if (n <= 0) {
                return out;
            }
            out.append(buf.data(), static_cast<std::size_t>(n));
        }
    }
};

int reap(pid_t pid) {
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

} // namespace

TEST_CASE("a missing program is its errno, and the watcher is told the group ended", "[proc]") {
    std::vector<pid_t> started;
    std::vector<pid_t> ended;
    const auto r = lol::proc::spawn(
        {.exe = "/nonexistent/lol-no-such-program", .argv = {"lol-no-such-program"}, .env = {}},
        {.started = [&](pid_t p) { started.push_back(p); },
         .ended = [&](pid_t p) { ended.push_back(p); }});
    REQUIRE_FALSE(r);
    CHECK(r.error() == ENOENT);
    REQUIRE(started.size() == 1);
    CHECK(ended == started); // reaped already: the id is never the caller's to signal
}

TEST_CASE("a program leads its own group, reads /dev/null and writes where it was told", "[proc]") {
    TestPipe out;
    std::vector<pid_t> started;
    const auto r =
        lol::proc::spawn({.exe = "/bin/sh",
                          .argv = {"sh", "-c", "ps -o pgid= -p $$ | tr -d ' '; read x || echo eof"},
                          .env = {"PATH=/usr/bin:/bin"},
                          .out = out.fds[1]},
                         {.started = [&](pid_t p) { started.push_back(p); }});
    REQUIRE(r);
    out.close_write();
    const auto text = out.drain();
    CHECK(reap(*r) == 0);
    CHECK(started == std::vector<pid_t>{*r}); // told before the program ran
    CHECK(text == std::to_string(*r) + "\neof\n");
}

TEST_CASE("a program runs in the directory it was given", "[proc]") {
    TestPipe out;
    const auto r = lol::proc::spawn(
        {.exe = "/bin/sh", .argv = {"sh", "-c", "pwd"}, .env = {}, .cwd = "/", .out = out.fds[1]},
        {});
    REQUIRE(r);
    out.close_write();
    CHECK(out.drain() == "/\n");
    CHECK(reap(*r) == 0);
}
