#include "lol/app/command.hpp"
#include "lol/app/guard.hpp"
#include "lol/app/secret_env.hpp"
#include "lol/config/keys.hpp"
#include "lol/config/scrub.hpp"
#include "lol/os/process.hpp"

#include "support/app_fakes.hpp"
#include "support/children.hpp"
#include "support/fake_key.hpp"
#include "support/process_state.hpp"
#include <sys/wait.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

using lol::app::ProcessGuard;
using lol::app::run_command;
using namespace std::chrono_literals;

namespace {

using lol::test::ScopedEnv;

// A guard that hears nothing until let_go(): stopped, its pipe full. watch() waits meanwhile, so
// the moment between a command's fork and the guard knowing it lasts as long as a test needs.
class DeafGuard {
public:
    explicit DeafGuard(ProcessGuard& guard) : guard_(guard) {
        ::kill(guard_.pid(), SIGSTOP);
        filler_ = std::jthread([this](const std::stop_token& stop) {
            tid_ = lol::test::this_thread();
            while (!stop.stop_requested()) {
                std::ignore = guard_.unwatch(1'000'000'000); // nobody's: past the largest pid
            }
        });
        // Asleep, the filler sits in its write: it waits for nothing else.
        while (tid_ == 0 || !lol::test::asleep(tid_)) {
            std::this_thread::sleep_for(1ms);
        }
    }

    ~DeafGuard() { let_go(); }

    DeafGuard(const DeafGuard&) = delete;
    DeafGuard& operator=(const DeafGuard&) = delete;
    DeafGuard(DeafGuard&&) = delete;
    DeafGuard& operator=(DeafGuard&&) = delete;

    void let_go() {
        filler_.request_stop();
        ::kill(guard_.pid(), SIGCONT);
    }

private:
    ProcessGuard& guard_;
    std::atomic<lol::test::ThreadId> tid_{0};
    std::jthread filler_;
};

// The children of this process, but for those that are not the test's.
std::vector<pid_t> my_children(std::span<const pid_t> others = {}) {
    auto out = lol::test::children_of(::getpid());
    std::erase_if(out, [&](pid_t child) { return std::ranges::contains(others, child); });
    return out;
}

// True while `pid` still runs this test binary: forked, not yet exec'd.
bool before_exec(pid_t pid) {
    const auto exe = lol::test::program_of(pid);
    return !exe.empty() && exe == lol::test::program_of(::getpid());
}

// What a test that forks leaves behind on any exit, a failed REQUIRE included: each process
// group is woken, killed and reaped, and this process is no subreaper any more.
class Leftovers {
public:
    Leftovers() { subreaper_ = lol::test::adopt_orphans(true); }

    // In the order added: once the owner is reaped, what it left is this process's to reap. A
    // pid that is reaped, or no child of this process, is left alone: its number may be reused.
    ~Leftovers() {
        for (const pid_t pid : pids_) {
            if (::waitpid(pid, nullptr, WNOHANG) != 0) {
                continue;
            }
            ::kill(pid, SIGCONT);
            ::kill(pid, SIGKILL);
            ::kill(-pid, SIGKILL);
            (void)::waitpid(pid, nullptr, 0);
        }
        (void)lol::test::adopt_orphans(false);
    }

    Leftovers(const Leftovers&) = delete;
    Leftovers& operator=(const Leftovers&) = delete;
    Leftovers(Leftovers&&) = delete;
    Leftovers& operator=(Leftovers&&) = delete;

    [[nodiscard]] bool subreaper() const { return subreaper_; }

    void add(pid_t pid) {
        if (pid > 1) {
            pids_.push_back(pid);
        }
    }

private:
    bool subreaper_ = false;
    std::vector<pid_t> pids_;
};

// Reaps `pid` when it is this process's; true when it ended within `limit`.
bool reaped_within(pid_t pid, std::chrono::milliseconds limit) {
    for (const auto end = std::chrono::steady_clock::now() + limit;
         std::chrono::steady_clock::now() < end;) {
        if (lol::test::ended(pid)) {
            return true;
        }
        std::this_thread::sleep_for(5ms);
    }
    return false;
}

} // namespace

TEST_CASE("run_command: the program starts only once the guard knows its group", "[app]") {
    const lol::app::test::TempDir dir;
    const auto started = dir.path() / "started";
    auto guard = ProcessGuard::start(100ms);
    REQUIRE(guard.has_value());
    DeafGuard deaf{*guard};
    const auto others = my_children(); // the guard
    std::atomic<int> exit = -1;
    std::jthread command([&] {
        const std::vector<std::string> argv{"sh", "-c", "echo > started"};
        const auto ran = run_command(argv, dir.path(), 30s, {.guard = &*guard});
        exit = ran ? ran->exit : -2;
    });
    // The command's child is forked; then it has the time to exec, were it not waiting.
    pid_t child = -1;
    for (const auto end = std::chrono::steady_clock::now() + 20s;
         child < 0 && std::chrono::steady_clock::now() < end;
         std::this_thread::sleep_for(1ms)) {
        for (const pid_t pid : my_children(others)) {
            child = pid;
        }
    }
    REQUIRE(child > 0);
    std::this_thread::sleep_for(200ms);
    CHECK(before_exec(child));
    CHECK_FALSE(std::filesystem::exists(started));
    deaf.let_go();
    command.join();
    CHECK(exit == 0);
    CHECK(std::filesystem::exists(started));
}

TEST_CASE("run_command: a kill -9 before the guard knows the command leaves nothing running",
          "[app][slow]") {
    // Orphans come to this process, so the test can see and reap what the owner left.
    Leftovers leftovers;
    REQUIRE(leftovers.subreaper());
    const lol::app::test::TempDir dir;
    std::array<int, 2> fds{};
    REQUIRE(::pipe(fds.data()) == 0);
    const pid_t owner = ::fork();
    REQUIRE(owner >= 0);
    if (owner == 0) {
        auto guard = ProcessGuard::start(100ms);
        if (!guard) {
            ::_exit(1);
        }
        const DeafGuard deaf{*guard};
        const pid_t pid = guard->pid();
        if (::write(fds[1], &pid, sizeof pid) != static_cast<ssize_t>(sizeof pid)) {
            ::_exit(1);
        }
        const std::vector<std::string> argv{"sh", "-c", "echo > started; exec sleep 1000"};
        std::ignore = run_command(argv, dir.path(), 60s, {.guard = &*guard});
        ::_exit(1); // not reached: the guard never answers
    }
    leftovers.add(owner);
    ::close(fds[1]);
    pid_t guard = -1;
    const auto got = ::read(fds[0], &guard, sizeof guard);
    ::close(fds[0]);
    REQUIRE(got == static_cast<ssize_t>(sizeof guard));
    leftovers.add(guard);
    pid_t command = -1;
    for (const auto end = std::chrono::steady_clock::now() + 20s;
         command < 0 && std::chrono::steady_clock::now() < end;
         std::this_thread::sleep_for(1ms)) {
        for (const pid_t child : lol::test::children_of(owner)) {
            command = child == guard ? command : child;
        }
    }
    REQUIRE(command > 0);
    leftovers.add(command);
    std::this_thread::sleep_for(200ms); // a program that does not wait for the guard runs by now
    CHECK(before_exec(command));

    ::kill(owner, SIGKILL);
    REQUIRE(reaped_within(owner, 5s));
    const bool gone = reaped_within(command, 5s); // the guard is still deaf: nobody else ends it
    if (!gone) {
        ::kill(-command, SIGKILL);
        (void)reaped_within(command, 5s);
    }
    CHECK(gone);
    CHECK_FALSE(std::filesystem::exists(dir.path() / "started"));
    ::kill(guard, SIGCONT);
    CHECK(reaped_within(guard, 5s));
}

TEST_CASE("key command: a kill -9 while it waits for input leaves nothing of it running",
          "[app][slow]") {
    Leftovers leftovers;
    REQUIRE(leftovers.subreaper());
    const lol::app::test::TempDir dir;
    const auto waiting = dir.path() / "waiting";
    const auto others = my_children();
    const pid_t owner = ::fork();
    REQUIRE(owner >= 0);
    if (owner == 0) {
        auto guard = ProcessGuard::start(100ms);
        if (!guard) {
            ::_exit(1);
        }
        const auto run = lol::config::shell_runner(lol::app::guard_watch(&*guard), 60s);
        // The shell stays, as it does for `pass` or `op`: the one that waits is its child.
        std::ignore = run(std::format("echo $$ > '{0}.new'; mv '{0}.new' '{0}'; sleep 1000; true",
                                      waiting.string()));
        ::_exit(1); // not reached: the command is still waiting
    }
    leftovers.add(owner);
    const auto end = std::chrono::steady_clock::now() + 20s;
    while (!std::filesystem::exists(waiting) && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(5ms);
    }
    pid_t group = 0;
    std::ifstream(waiting) >> group;
    REQUIRE(group > 1);
    leftovers.add(group);
    REQUIRE(::kill(-group, 0) == 0);

    ::kill(owner, SIGKILL);
    bool gone = false;
    for (const auto limit = std::chrono::steady_clock::now() + 5s;
         !gone && std::chrono::steady_clock::now() < limit;) {
        while (::waitpid(-1, nullptr, WNOHANG) > 0) { // a zombie still counts as the group's
        }
        gone = ::kill(-group, 0) != 0;
        std::this_thread::sleep_for(5ms);
    }
    if (!gone) {
        ::kill(-group, SIGKILL);
    }
    CHECK(gone);
    // The owner's guard ends by itself once the owner is gone; it came to us as an orphan.
    for (const pid_t orphan : my_children(others)) {
        CHECK(reaped_within(orphan, 5s));
    }
}

TEST_CASE("run_command: a provider key's env var stays out, also one added later", "[app]") {
    const ScopedEnv env{{"LOL_TEST_KEY_A", "key-a"}, {"LOL_TEST_KEY_B", "key-b"}};
    const std::vector<std::string> argv{
        "sh", "-c", "echo \"${LOL_TEST_KEY_A-none} ${LOL_TEST_KEY_B-none}\""};
    lol::app::SecretEnv secrets;
    secrets.add(std::vector<std::string>{"LOL_TEST_KEY_A"});
    const lol::app::CommandOwner owner{.secrets = &secrets};
    const auto one = run_command(argv, {}, 30s, owner);
    REQUIRE(one.has_value());
    CHECK(one->out == "none key-b\n");
    secrets.add(std::vector<std::string>{"LOL_TEST_KEY_B"}); // a config read again
    const auto both = run_command(argv, {}, 30s, owner);
    REQUIRE(both.has_value());
    CHECK(both->out == "none none\n");
}

TEST_CASE("run_command: git takes no lock it can do without", "[app]") {
    const ScopedEnv env{{"GIT_OPTIONAL_LOCKS", "1"}};
    const auto ran =
        run_command(std::vector<std::string>{"sh", "-c", "echo \"$GIT_OPTIONAL_LOCKS\""}, {});
    REQUIRE(ran.has_value());
    CHECK(ran->out == "0\n");
}

TEST_CASE("run_command: a git that is ended leaves no lock in the repository", "[app]") {
    // Failure first: it was killed at once, .git/index.lock stayed, and the user's next commit
    // failed with "Another git process seems to be running".
    const lol::app::test::TempDir dir;
    lol::app::test::GitRunner git{dir.path()};
    const auto repo = lol::app::test::make_repo(git, dir / "calc", false);
    const auto lock = repo / ".git" / "index.lock";
    const auto held = repo / ".git" / "held";
    const auto hook = repo / ".git" / "hooks" / "pre-commit";
    // `commit -a` holds the index until its hooks have run.
    lol::app::test::write_file(
        hook, "#!/bin/sh\n[ -e .git/index.lock ] && touch .git/held\nexec sleep 60\n");
    std::filesystem::permissions(hook, std::filesystem::perms::owner_all);
    lol::app::test::write_file(repo / "README.md", "# changed\n");
    const std::vector<std::string> argv{
        "git", "-c", "user.name=t", "-c", "user.email=t@localhost", "commit", "-aqm", "x"};
    SECTION("by a stop") {
        std::stop_source source;
        const std::jthread stopper([&](const std::stop_token& over) {
            while (!std::filesystem::exists(held) && !over.stop_requested()) {
                std::this_thread::sleep_for(5ms);
            }
            source.request_stop();
        });
        const auto ran = run_command(argv, repo, 60s, {.stop = source.get_token()});
        REQUIRE_FALSE(ran.has_value());
        CHECK(ran.error() == "git stopped");
    }
    SECTION("by its timeout") {
        // As long as this machine takes to get there.
        for (auto limit = 500ms; !std::filesystem::exists(held) && limit < 60s; limit *= 2) {
            const auto ran = run_command(argv, repo, limit);
            REQUIRE_FALSE(ran.has_value());
            CHECK(ran.error().contains("git timed out after"));
        }
    }
    REQUIRE(std::filesystem::exists(held));
    CHECK_FALSE(std::filesystem::exists(lock));
}

TEST_CASE("run_command: a missing program or directory is a spawn error", "[app]") {
    const lol::app::test::TempDir dir;
    const auto missing = run_command(std::vector<std::string>{"no-such-program-xyz"}, {});
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error() == "spawn no-such-program-xyz: No such file or directory");
    const auto nowhere = run_command(std::vector<std::string>{"true"}, dir.path() / "gone");
    REQUIRE_FALSE(nowhere.has_value());
    CHECK(nowhere.error() == "spawn true: No such file or directory");
}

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
    CHECK(ran->err.shown().size() == lol::app::kErrorTail);
    CHECK(ran->err.shown().ends_with("xxLAST\n"));
    CHECK(ran->truncated);

    // A caller that needs a long list whole says so.
    const std::vector<std::string> list{"head", "-c", "9000000", "/dev/zero"};
    const auto whole = run_command(list, {}, 30s, {.out_cap = 10'000'000});
    REQUIRE(whole.has_value());
    CHECK(whole->out.size() == 9'000'000);
    CHECK_FALSE(whole->truncated);
}

TEST_CASE("run_command: no cut goes through a key, and stderr has none", "[app]") {
    // Failure first: 4 MB of stdout and the last 64 KB of stderr were cut wherever they ended, and
    // what a cut left of a key was one to nobody any more.
    const lol::config::Scrubber known{std::vector<std::string>{std::string(lol::test::kWideKey)}};
    lol::app::CommandOwner owner;
    owner.scrubber = [&known] { return &known; };
    for (const std::string_view key :
         {lol::test::kWideKey, std::string_view("sk-ABCD1234efgh5678IJKL9012")}) {
        CAPTURE(key);
        const auto half = key.size() / 2;
        const auto fill = [](std::size_t n) {
            return std::format("head -c {} /dev/zero | tr '\\0' '\\n'", n);
        };
        const std::vector<std::string> argv{
            "sh",
            "-c",
            std::format("{0}; printf '{1}\\nmore\\n'; {{ printf '{1}'; {2}; }} >&2",
                        fill(lol::app::kOutputCap - half),
                        key,
                        fill(lol::app::kErrorTail - half))};
        const auto ran = run_command(argv, {}, 30s, owner);
        REQUIRE(ran.has_value());
        CHECK(ran->truncated);
        CHECK(ran->out == std::string(lol::app::kOutputCap - half, '\n'));
        CHECK(ran->err.shown() == std::string(lol::app::kErrorTail - half, '\n'));

        const std::vector<std::string> brief{
            "sh", "-c", std::format("printf 'a {0} b'; printf 'a {0} b' >&2", key)};
        const auto all = run_command(brief, {}, 30s, owner);
        REQUIRE(all.has_value());
        CHECK_FALSE(all->truncated);
        CHECK(all->out == std::format("a {} b", key)); // data, for whoever asked
        CHECK(all->err.shown() == std::format("a {} b", lol::config::kRedacted));
    }
}

TEST_CASE("run_command: a small run is captured whole and not marked truncated", "[app]") {
    const std::vector<std::string> argv{"sh", "-c", "echo out; echo err >&2; exit 3"};
    const auto ran = run_command(argv, {});
    REQUIRE(ran.has_value());
    CHECK(ran->exit == 3);
    CHECK(ran->out == "out\n");
    CHECK(ran->err.shown() == "err\n");
    CHECK_FALSE(ran->truncated);
}

TEST_CASE("fixture git ignores an inherited GIT_DIR and GIT_WORK_TREE", "[app]") {
    const lol::app::test::TempDir dir;
    lol::app::test::GitRunner git{dir.path()};
    const auto victim = lol::app::test::make_repo(git, dir / "victim", false);
    std::string fixture_count;
    {
        const auto git_dir = (victim / ".git").string();
        const auto work_tree = victim.string();
        const ScopedEnv env({{"GIT_DIR", git_dir.c_str()}, {"GIT_WORK_TREE", work_tree.c_str()}});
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
    const auto gone = [helper] { return !lol::os::start_time(helper); };
    // The SIGKILL is sent before run_command returns; a loaded box (a sanitizer leg) may take a
    // while to run the exit. The bound only matters when the kill never came.
    const auto end = std::chrono::steady_clock::now() + 30s;
    while (!gone() && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(10ms);
    }
    const bool dead = gone();
    CHECK(dead);
    if (!dead) {
        ::kill(helper, SIGKILL);
    }
}

TEST_CASE("run_command: what a command runs in a group of its own ends with it", "[app]") {
    // Failure first: `timeout 600 npm run dev >log 2>&1 &` and what it ran lived on, and where the
    // group did end, it was killed without being asked: a git leaves its .lock then. Bash's `set
    // -m` makes the group here, as macOS has no `timeout`.
    const lol::app::test::TempDir dir;
    const auto pid_file = dir.path() / "up";
    const auto away = dir.path() / "away";
    const std::string helper = "set -m; sh -c 'trap \"touch away; exit\" TERM; echo $$ >up.new; mv "
                               "up.new up; while :; do sleep 0.05; done' >/dev/null 2>&1 & ";
    const auto line = [&helper](std::string_view then) {
        return std::vector<std::string>{"bash", "-c", helper + std::string{then}};
    };
    const auto up = [&pid_file] { return std::filesystem::exists(pid_file); };
    std::stop_source source;
    std::jthread stopper;
    const auto stop_when_up = [&] {
        stopper = std::jthread([&](const std::stop_token& over) {
            while (!up() && !over.stop_requested()) {
                std::this_thread::sleep_for(5ms);
            }
            source.request_stop();
        });
    };
    bool asked = true;
    SECTION("when the shell is done") {
        const auto ran = run_command(line("while [ ! -e up ]; do sleep 0.01; done"), dir.path());
        REQUIRE(ran.has_value());
        CHECK(ran->exit == 0);
        asked = false; // as any other helper it leaves behind
    }
    SECTION("at a stop, with a grace") {
        stop_when_up();
        const auto ran =
            run_command(line("wait"), dir.path(), 60s, {.stop = source.get_token(), .grace = 20s});
        REQUIRE(ran.has_value());
        CHECK(ran->stopped);
    }
    SECTION("at a stop") {
        stop_when_up();
        CHECK_FALSE(run_command(line("wait"), dir.path(), 60s, {.stop = source.get_token()}));
    }
    SECTION("at its timeout") {
        for (auto limit = 500ms; !up() && limit < 60s; limit *= 2) { // as long as it takes
            CHECK_FALSE(run_command(line("wait"), dir.path(), limit));
        }
    }
    pid_t left = 0;
    REQUIRE((std::ifstream{pid_file} >> left));
    REQUIRE(left > 1);
    const auto end = std::chrono::steady_clock::now() + 10s;
    while (lol::os::start_time(left) && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(10ms);
    }
    const bool dead = !lol::os::start_time(left);
    CHECK(dead);
    if (!dead) {
        ::kill(-left, SIGKILL);
    }
    CHECK((!asked || std::filesystem::exists(away)));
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
        // The helper starts before "up": a stop that came first would miss it, and it would hold
        // the output for the whole grace (helpers may write within it).
        "sh",
        "-c",
        "trap 'echo asked; exit 0' TERM; sleep 1000 & echo before; touch up; wait"};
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
