#include "lol/app/command.hpp"

#include "support/app_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

using lol::app::run_command;
using namespace std::chrono_literals;

namespace {

// Sets an environment variable for one scope and restores the previous value.
class ScopedEnv {
public:
    ScopedEnv(std::string name, const std::string& value) : name_(std::move(name)) {
        // NOLINTNEXTLINE(concurrency-mt-unsafe): ctest runs each case in its own process
        if (const char* old = std::getenv(name_.c_str()); old != nullptr) {
            old_ = old;
        }
        ::setenv(name_.c_str(), value.c_str(), 1); // NOLINT(concurrency-mt-unsafe): see above
    }

    ~ScopedEnv() {
        if (old_) {
            ::setenv(name_.c_str(), old_->c_str(), 1); // NOLINT(concurrency-mt-unsafe): see above
        } else {
            ::unsetenv(name_.c_str()); // NOLINT(concurrency-mt-unsafe): see above
        }
    }

    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;
    ScopedEnv(ScopedEnv&&) = delete;
    ScopedEnv& operator=(ScopedEnv&&) = delete;

private:
    std::string name_;
    std::optional<std::string> old_;
};

} // namespace

TEST_CASE("run_command: a child that closes its output and keeps running still times out",
          "[app]") {
    const std::vector<std::string> argv{"sh", "-c", "exec >/dev/null 2>&1; sleep 5"};
    const auto start = std::chrono::steady_clock::now();
    const auto ran = run_command(argv, {}, 300ms);
    const auto took = std::chrono::steady_clock::now() - start;
    REQUIRE_FALSE(ran.has_value());
    CHECK(ran.error().find("timed out") != std::string::npos);
    CHECK(took < 3s);
}

TEST_CASE("run_command: a child past the deadline is killed and the run is an error", "[app]") {
    const std::vector<std::string> argv{"sleep", "5"};
    const auto ran = run_command(argv, {}, 200ms);
    REQUIRE_FALSE(ran.has_value());
    CHECK(ran.error() == "sleep timed out after 200ms");
}

TEST_CASE("run_command: a stop request kills the child at once", "[app]") {
    const lol::app::test::TempDir dir;
    const auto up = dir.path() / "up";
    std::stop_source source;
    // Asks for the stop once the child runs, so it always hits a running one.
    const std::jthread stopper([&](const std::stop_token& over) {
        while (!std::filesystem::exists(up) && !over.stop_requested()) {
            std::this_thread::sleep_for(5ms);
        }
        source.request_stop();
    });
    const auto start = std::chrono::steady_clock::now();
    SECTION("while it holds its output open") {
        const std::vector<std::string> argv{"sh", "-c", "touch up; exec sleep 60"};
        const auto ran = run_command(argv, dir.path(), 30s, {.stop = source.get_token()});
        REQUIRE_FALSE(ran.has_value());
        CHECK(ran.error() == "sh stopped");
    }
    SECTION("after it closed its output") {
        const std::vector<std::string> argv{
            "sh", "-c", "exec >&- 2>&-; sleep 0.3; touch up; exec sleep 60"};
        const auto ran = run_command(argv, dir.path(), 30s, {.stop = source.get_token()});
        REQUIRE_FALSE(ran.has_value());
        CHECK(ran.error() == "sh stopped");
    }
    CHECK(std::chrono::steady_clock::now() - start < 15s);
}

TEST_CASE("run_command: nothing is started after a stop request", "[app]") {
    const lol::app::test::TempDir dir;
    std::stop_source source;
    source.request_stop();
    const std::vector<std::string> argv{"touch", "started"};
    CHECK_FALSE(run_command(argv, dir.path(), 30s, {.stop = source.get_token()}).has_value());
    CHECK_FALSE(std::filesystem::exists(dir.path() / "started"));
}

TEST_CASE("run_command: captured output is bounded; stderr keeps its tail", "[app]") {
    const std::vector<std::string> argv{
        "sh",
        "-c",
        "head -c 9000000 /dev/zero; head -c 3000000 /dev/zero | tr '\\0' x >&2; echo LAST >&2"};
    const auto ran = run_command(argv, {});
    REQUIRE(ran.has_value());
    CHECK(ran->exit == 0);
    CHECK(ran->out.size() == lol::app::kOutputCap);
    CHECK(ran->err.size() == lol::app::kErrorTail);
    CHECK(ran->err.ends_with("xxLAST\n"));
    CHECK(ran->truncated);
}

TEST_CASE("run_command: a small run is captured whole and not marked truncated", "[app]") {
    const std::vector<std::string> argv{"sh", "-c", "echo out; echo err >&2; exit 3"};
    const auto ran = run_command(argv, {});
    REQUIRE(ran.has_value());
    CHECK(ran->exit == 3);
    CHECK(ran->out == "out\n");
    CHECK(ran->err == "err\n");
    CHECK_FALSE(ran->truncated);
}

TEST_CASE("fixture git ignores an inherited GIT_DIR and GIT_WORK_TREE", "[app]") {
    lol::app::test::TempDir dir;
    lol::app::test::GitRunner git{dir.path()};
    const auto victim = lol::app::test::make_repo(git, dir / "victim", false);
    std::string fixture_count;
    {
        const ScopedEnv git_dir{"GIT_DIR", (victim / ".git").string()};
        const ScopedEnv work_tree{"GIT_WORK_TREE", victim.string()};
        const auto fixture = lol::app::test::make_repo(git, dir / "fixture", false);
        fixture_count = git.git(fixture, {"rev-list", "--count", "HEAD"});
    }
    CHECK(git.git(victim, {"rev-list", "--count", "HEAD"}) == "1\n");
    CHECK(fixture_count == "1\n");
}

TEST_CASE("run_command: a background helper left by a successful child is killed", "[app]") {
    // Its streams are redirected, so nothing but the process group ties it to the call.
    const std::vector<std::string> argv{"sh", "-c", "sleep 1000 >/dev/null 2>&1 & echo $!"};
    const auto ran = run_command(argv, {}, 5s);
    REQUIRE(ran.has_value());
    CHECK(ran->exit == 0);
    const auto helper = static_cast<pid_t>(std::stol(ran->out));
    REQUIRE(helper > 1);
    // Killed, then reaped by init or a subreaper, or a zombie until then.
    const auto gone = [helper] {
        std::ifstream in("/proc/" + std::to_string(helper) + "/stat");
        // getline, not a stream iterator: reaped between the open and the read, the file answers
        // ESRCH, which an iterator throws; here the line just stays empty.
        std::string stat;
        std::getline(in, stat);
        return stat.empty() || stat.contains(") Z ");
    };
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (!gone() && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(10ms);
    }
    const bool dead = gone();
    CHECK(dead);
    if (!dead) {
        ::kill(helper, SIGKILL);
    }
}

TEST_CASE("run_command: a stop with a grace lets the command end, and keeps its output", "[app]") {
    const lol::app::test::TempDir dir;
    std::stop_source source;
    const std::jthread stopper([&](const std::stop_token& over) {
        while (!std::filesystem::exists(dir.path() / "up") && !over.stop_requested()) {
            std::this_thread::sleep_for(5ms);
        }
        source.request_stop();
    });
    const std::vector<std::string> argv{
        "sh", "-c", "trap 'echo asked; exit 0' TERM; echo before; touch up; sleep 1000 & wait"};
    const auto begun = std::chrono::steady_clock::now();
    const auto ran = run_command(argv, dir.path(), 60s, {.stop = source.get_token(), .grace = 20s});
    REQUIRE(ran.has_value());
    CHECK(ran->stopped);
    CHECK(ran->exit == -1);
    CHECK(ran->out == "before\nasked\n");
    CHECK(std::chrono::steady_clock::now() - begun < 15s);
}

TEST_CASE("run_command: a helper that keeps the output open does not keep the run", "[app]") {
    const std::vector<std::string> argv{"sh", "-c", "sleep 600 & echo started"};
    const auto t0 = std::chrono::steady_clock::now();
    const auto ran = run_command(argv, {}, 20s);
    REQUIRE(ran.has_value());
    CHECK(ran->exit == 0);
    CHECK(ran->out == "started\n");
    CHECK(std::chrono::steady_clock::now() - t0 < 10s);
}

TEST_CASE("run_command: what a stopped command's helper still writes is kept within the grace",
          "[app]") {
    const lol::app::test::TempDir dir;
    std::stop_source source;
    const std::jthread stopper([&](const std::stop_token& over) {
        while (!std::filesystem::exists(dir.path() / "up") && !over.stop_requested()) {
            std::this_thread::sleep_for(5ms);
        }
        source.request_stop();
    });
    const std::vector<std::string> argv{
        "sh", "-c", "(trap '' TERM; touch up; sleep 1; echo flushed) & wait"};
    const auto ran = run_command(argv, dir.path(), 60s, {.stop = source.get_token(), .grace = 20s});
    REQUIRE(ran.has_value());
    CHECK(ran->stopped);
    CHECK(ran->out == "flushed\n");
}
