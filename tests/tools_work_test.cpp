// A command that prints nothing: at work or stuck (contracts § 3)? Real processes on a clock the
// test moves: half a silence window at a time, and for a command that works only once it has.

#include "lol/os/process.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/tasks.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_small_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

using namespace lol::tools;
using std::chrono::milliseconds;

namespace {

constexpr milliseconds kWindow(100);
constexpr milliseconds kSomeCpu(20); // of a group that works, many times what `worked` asks for

// Work that no single process shows for long: each child lives for some milliseconds.
constexpr std::string_view kShortLived =
    "while :; do bash -c 'i=0; while ((i<2000)); do ((i++)); done'; done";

// A zombie is dead: in a container nobody may reap it.
bool runs(pid_t pid) {
    return lol::os::start_time(pid).has_value();
}

// The pid a script said in the file `pid`, and whether that process ends soon; one a red run left
// is ended here.
bool gone_soon(const lol::test::TempDir& dir) {
    const auto pid = static_cast<pid_t>(std::stol(slurp(dir, "pid")));
    const bool gone = lol::test::poll_until([pid] { return !runs(pid); }, milliseconds(3000));
    if (!gone) {
        (void)::kill(pid, SIGKILL);
    }
    return gone;
}

struct Silent {
    lol::test::FakeSteadyClock clock;
    lol::test::ToolHarness h;
    std::shared_ptr<Job> job;

    explicit Silent(const std::string& script) {
        auto started = Job::start(h.io.get_executor(),
                                  JobSpec{.spawn = SpawnSpec{.argv = {"bash", "-c", script},
                                                             .cwd = h.dir.path(),
                                                             .env = child_environment({})},
                                          .command = script,
                                          .log = h.dir / "job.log",
                                          .silence = kWindow,
                                          .clock = clock.fn(),
                                          .grace = milliseconds(300)});
        REQUIRE(started);
        job = std::move(*started);
    }

    // Half a window later, and the watchdog has looked.
    void half_a_window() {
        clock.advance(kWindow / 2);
        const auto looks = clock.reads();
        REQUIRE(
            lol::test::run_until(h.io, [&] { return clock.reads() > looks || job->settled(); }));
        h.io.run_for(milliseconds(1)); // a kill it decided on is under way
        h.io.restart();
    }

    // Until the command has used some CPU from here on.
    void some_work() {
        const auto before = used_by(job->pgid()).cpu;
        REQUIRE(
            lol::test::poll_until([&] { return used_by(job->pgid()).cpu >= before + kSomeCpu; }));
    }

    void to_the_end() {
        REQUIRE(lol::test::run_until(h.io, [&] { return job->settled(); }));
    }
};

} // namespace

TEST_CASE("tests: what held once is not asked again", "[tools][bash]") {
    // A count that can fall, like the CPU of a command whose child is just ending, was enough at
    // one look and too little at the next: red on macOS, one run in three.
    int asked = 0;
    const auto once = [&asked] { return ++asked == 1; };
    CHECK(lol::test::poll_until(once, milliseconds(0)));
    asked = 0;
    boost::asio::io_context io;
    CHECK(lol::test::run_until(io, once, milliseconds(0)));
}

TEST_CASE("silence: a command at work is let live, up to a bound", "[tools][bash]") {
    // A user's own slow script, and 200 test runs that print at their end, were killed at 120 s.
    const auto script = GENERATE(std::string(kShortLived),
                                 // in a process group of its own
                                 std::string("timeout 600 bash -c 'while :; do :; done'; true"));
    CAPTURE(script);
    Silent s(script);
    int halves = 0;
    for (; halves < 2 * kWorkingSilences - 2; ++halves) {
        s.some_work();
        s.half_a_window();
        REQUIRE_FALSE(s.job->settled());
        REQUIRE(s.job->result().kill_reason.empty());
    }
    for (; halves < 2 * kWorkingSilences + 4 && s.job->result().kill_reason.empty(); ++halves) {
        s.some_work();
        s.half_a_window();
    }
    s.to_the_end();
    CHECK(s.job->result().killed_by_lol);
    CHECK(s.job->result().kill_reason.starts_with("silence 1.5 s without new output, at work"));
}

TEST_CASE("silence: a command that only waits is killed at the window", "[tools][bash]") {
    const auto script = GENERATE(std::string("sleep 600; true"),
                                 std::string("while :; do sleep 1; done"),
                                 std::string("read -r _ < <(sleep 600)"));
    CAPTURE(script);
    Silent s(script);
    for (int i = 0; i < 5 && s.job->result().kill_reason.empty(); ++i) { // the start is work
        s.half_a_window();
    }
    s.to_the_end();
    CHECK(s.job->result().kill_reason.starts_with("silence 0.1 s without new output, and idle"));
}

TEST_CASE("silence: a client that waits for a server's answer is at work", "[tools][bash]") {
    // A build on a Docker daemon, a migration over ssh: killed after two silent minutes, half done.
    struct Row {
        std::string_view program;
        std::string_view parent; // empty: the shell
        bool lives;
        bool real = false; // the machine's own program, not a script of that name
    };

    const auto row = GENERATE(
        Row{.program = "docker", .parent = "", .lives = true},
        Row{.program = "ssh", .parent = "make", .lives = true},
        // Its other end is a `sleep`, which never says hello: no network, no file of the user's.
        Row{.program = "ssh", .parent = "", .lives = true, .real = true},
        // It moves data, or is stuck.
        Row{.program = "ssh", .parent = "git", .lives = false},
        Row{.program = "sshfoo", .parent = "", .lives = false});
    CAPTURE(row.program, row.parent, row.real);
#if defined(__APPLE__)
    if (row.lives && !row.real) {
        SKIP("a script goes by its interpreter's name here, and is no client");
    }
#endif
    if (row.real && find_program("ssh").empty()) {
        SKIP("no ssh on this machine");
    }
    std::string script =
        std::format("printf '#!/bin/sh\\nsleep 600\\n' > {0}; chmod +x {0}; ", row.program);
    if (!row.parent.empty()) {
        script += std::format("printf '#!/bin/sh\\n./{}; true\\n' > {}; chmod +x {}; ",
                              row.program,
                              row.parent,
                              row.parent);
    }
    script += std::format("./{}; true", row.parent.empty() ? row.program : row.parent);
    if (row.real) {
        script = "ssh -T -F /dev/null -o IdentityFile=none -o ProxyCommand='sleep 600' nowhere; "
                 "true";
    }
    Silent s(script);
    REQUIRE(lol::test::poll_until([&] { // the client runs
        const auto all = lol::os::session_of(s.job->pgid());
        return std::ranges::any_of(all, [&](const auto& p) { return p.second.name == "sleep"; });
    }));
    int halves = 0;
    for (; halves < 2 * kWorkingSilences + 4 && s.job->result().kill_reason.empty(); ++halves) {
        s.half_a_window();
    }
    s.to_the_end();
    const auto& reason = s.job->result().kill_reason;
    CAPTURE(reason);
    if (row.lives) {
        CHECK(halves >= 2 * kWorkingSilences - 2);
        CHECK(reason == std::format("silence 1.5 s without new output: {} waited for an answer all "
                                    "along",
                                    row.program));
    } else {
        CHECK(halves <= 5);
        CHECK(reason.starts_with("silence 0.1 s without new output, and idle"));
    }
}

TEST_CASE("silence: a watch mode's kill names the way out", "[tools][bash]") {
    // Its result printed, it waits for an edit: two minutes gone, and the agent guessed why. Said
    // by the command, by a script a runner echoes, or by the program itself.
    const auto [script, watches] = GENERATE(table<std::string, bool>({
        {"sleep 600; : jest --watch", true},
        {"sleep 600; : jest --watchAll=true a.test.js", true},
        {"echo '> app@1.0.0 test'; echo '> react-scripts test'; sleep 600; true", true},
        {"echo '12:00:00 - Found 0 errors. Watching for file changes.'; sleep 600; true", true},
        {"sleep 600; : jest --watchAll=false", false},
        {"sleep 600; : jest --watchman", false},
        {"sleep 600; : ./watch-logs.sh", false},
    }));
    CAPTURE(script);
    Silent s(script);
    for (int i = 0; i < 5 && s.job->result().kill_reason.empty(); ++i) { // the start is work
        s.half_a_window();
    }
    s.to_the_end();
    const auto& reason = s.job->result().kill_reason;
    CAPTURE(reason);
    CHECK(reason.starts_with("silence 0.1 s without new output"));
    // Both ways: CI=1 ends no `jest --watch`, it only keeps react-scripts from adding the flag.
    CHECK(reason.contains("without its --watch flag") == watches);
    CHECK(reason.contains("`CI=1 <command>`") == watches);
}

TEST_CASE("silence: a flood of one repeated line is no work", "[tools][bash]") {
    Silent s("yes $(printf %01000d 0)"); // long lines: a debug build reads short ones slowly
    for (int i = 0; i < 5 && s.job->result().kill_reason.empty(); ++i) {
        const auto seen = s.job->output().raw_bytes();
        REQUIRE(lol::test::run_until(
            s.h.io, [&] { return s.job->output().raw_bytes() > seen + (4U << 20U); }));
        s.half_a_window();
    }
    s.to_the_end();
    CHECK(s.job->result().kill_reason.starts_with("silence 0.1 s without new output"));
}

namespace {

// A command in the background that holds a slot of the heavy queue, on a clock that the test moves
// a quarter of slot_idle at a time.
struct Held {
    lol::test::FakeSteadyClock clock;
    bool held = true;
    lol::test::ToolHarness h;
    std::shared_ptr<Job> job;

    struct Slot final : HeavyLease {
        bool& is_held;

        explicit Slot(bool& flag) : is_held(flag) {}

        Slot(const Slot&) = delete;
        Slot& operator=(const Slot&) = delete;
        Slot(Slot&&) = delete;
        Slot& operator=(Slot&&) = delete;

        ~Slot() override { is_held = false; }
    };

    // `ready`: a line of `until`; empty: none was given.
    Held(const std::string& script, std::string ready) {
        JobSpec spec{.spawn = SpawnSpec{.argv = {"bash", "-c", script},
                                        .cwd = h.dir.path(),
                                        .env = child_environment({})},
                     .command = script,
                     .log = h.dir / "job.log",
                     .silence = milliseconds(0),
                     .clock = clock.fn(),
                     .grace = milliseconds(300),
                     .heavy = std::make_unique<Slot>(held),
                     .slot_idle = kWindow};
        if (!ready.empty()) {
            spec.until = [ready = std::move(ready)](std::string_view line) {
                return line == ready;
            };
        }
        auto started = Job::start(h.io.get_executor(), std::move(spec));
        REQUIRE(started);
        job = std::move(*started);
        job->share_slot();
    }

    // The job has read what the script says first.
    void said(std::string_view what) {
        REQUIRE(lol::test::run_until(h.io, [&] { return job->output().render().contains(what); }));
    }

    // A quarter later, and whoever watches the slot has looked.
    void look() {
        clock.advance(kWindow / 4);
        const auto looks = clock.reads();
        REQUIRE(lol::test::run_until(h.io, [&] { return clock.reads() > looks || !held; }));
    }

    void some_work() {
        const auto before = used_by(job->pgid()).cpu;
        REQUIRE(
            lol::test::poll_until([&] { return used_by(job->pgid()).cpu >= before + kSomeCpu; }));
    }

    // Whether the slot is free after so many looks at most, the command still running.
    bool gives_back(int looks) {
        for (; looks > 0 && held; --looks) {
            look();
        }
        REQUIRE_FALSE(job->settled());
        return !held;
    }
};

constexpr int kSoon = 200; // a start is work, and on a loaded machine a long one
constexpr int kLong = 40;  // ten times what an idle server takes

} // namespace

TEST_CASE("heavy slot: a server gives it back once its build is over", "[tools][bash]") {
    // `make dev`, `mvn spring-boot:run`, `tsc --watch` in the background held it until somebody
    // stopped them.
    struct Row {
        std::string_view script;
        std::string_view ready{};
        std::string_view program{};
    };

    const auto row = GENERATE(
        Row{.script = "echo ready; sleep 600; true", .ready = "ready"},
        Row{.script = "sleep 600; : tsc --watch"},
        Row{.script = "echo 'Found 0 errors. Watching for file changes.'; sleep 600; true"},
        Row{.script = "timeout 600 python3 -m http.server 0 --bind 127.0.0.1; true",
            .program = "python3"},
        // The client of a server that is ready builds nothing.
        Row{.script = "printf '#!/bin/sh\\nsleep 600\\n' > docker; chmod +x docker; echo ready; "
                      "./docker; true",
            .ready = "ready"});
    CAPTURE(row.script);
    if (!row.program.empty() && find_program(row.program).empty()) {
        SKIP(row.program << " is not on PATH");
    }
    Held s(std::string(row.script), std::string(row.ready));
    CHECK(s.gives_back(kSoon));
}

TEST_CASE("heavy slot: a compiler that says nothing keeps it, whatever it said before",
          "[tools][bash]") {
    const auto [script, ready] = GENERATE(table<std::string, std::string>({
        // `until` matched in the middle of a build.
        {"echo ready; while [ ! -e built ]; do :; done; sleep 600; true", "ready"},
        {"while [ ! -e built ]; do :; done; sleep 600; : tsc --watch", ""},
    }));
    CAPTURE(script);
    Held s(script, ready);
    if (!ready.empty()) {
        s.said("ready");
    }
    for (int i = 0; i < 12; ++i) {
        s.some_work();
        s.look();
        REQUIRE(s.held);
    }
    put(s.h.dir, "built", "");
    CHECK(s.gives_back(kSoon));
}

TEST_CASE("heavy slot: one that only waits keeps it, as a build does for a lock or a daemon",
          "[tools][bash]") {
    const auto [script, client] = GENERATE(table<std::string, bool>({
        {"echo 'Blocking waiting for file lock on build directory'; sleep 600; true", false},
        // Its daemon builds, whatever else the line says.
        {"printf '#!/bin/sh\\nsleep 600\\n' > docker; chmod +x docker; ./docker; : npm --watch",
         true},
    }));
    CAPTURE(script);
#if defined(__APPLE__)
    if (client) {
        SKIP("a script goes by its interpreter's name here, and is no client");
    }
#endif
    Held s(script, "");
    if (client) {
        REQUIRE(lol::test::poll_until([&] { return !used_by(s.job->pgid()).client.empty(); }));
    }
    CHECK_FALSE(s.gives_back(kLong));
}

TEST_CASE("used_by says whether it saw the command at all", "[tools][process]") {
    // With no /proc nothing seems to work, and a build would lose its slot.
    lol::test::ToolHarness h;
    const auto child = Child::spawn(
        h.io.get_executor(),
        SpawnSpec{.argv = {"sleep", "600"}, .cwd = h.dir.path(), .env = child_environment({})});
    REQUIRE(child);
    CHECK(used_by((*child)->pid()).seen);
    CHECK_FALSE(used_by(std::numeric_limits<pid_t>::max()).seen);
}

TEST_CASE("a killed command leaves nothing of the groups its session made", "[tools][process]") {
    // `timeout` runs its command in a process group of its own: a signal to the command's never
    // got there, and it ran on after the kill.
    lol::test::ToolHarness h;
    const auto child = Child::spawn(
        h.io.get_executor(),
        SpawnSpec{.argv = {"bash",
                           "-c",
                           "timeout 600 bash -c 'trap \"\" TERM; echo $$ > pid.new; mv "
                           "pid.new pid; while :; do sleep 0.05; done'; true"},
                  .cwd = h.dir.path(),
                  .env = child_environment({})});
    REQUIRE(child);
    REQUIRE(lol::test::poll_until([&] { return std::filesystem::exists(h.dir / "pid"); }));
    CHECK(lol::test::run(h.io, (*child)->kill_tree(milliseconds(200))) == KillOutcome::killed);
    CHECK(gone_soon(h.dir));
}

namespace {

// `timeout 600 <cmd> &`, then the shell ends: <cmd> is left in a process group that is not the
// shell's. It says its pid once it runs.
constexpr std::string_view kLeftBehind =
    "timeout 600 bash -c 'echo $$ > pid.new; mv pid.new pid; exec sleep 600' > dev.log 2>&1 & "
    "while [ ! -e pid ]; do sleep 0.01; done";

} // namespace

TEST_CASE("what a command left behind in a group of its own ends with it", "[tools][bash]") {
    // `timeout 600 npm run dev > dev.log 2>&1 &` outlived the call, and lol.
    Silent s{std::string(kLeftBehind)};
    s.to_the_end();
    CHECK(gone_soon(s.h.dir));
    CHECK(s.job->result().exit_code == 0);
    CHECK(s.job->result().output_note.contains("lol stopped processes this command left running"));
}

TEST_CASE("every way to end a child ends what it left in a group of its own, its shell gone too",
          "[tools][process]") {
    const std::string way =
        GENERATE("kill_tree", "kill_tree_sync", "signal_tree_sync", "destructor");
    CAPTURE(way);
    lol::test::ToolHarness h;
    auto spawned = Child::spawn(h.io.get_executor(),
                                SpawnSpec{.argv = {"bash", "-c", std::string(kLeftBehind)},
                                          .cwd = h.dir.path(),
                                          .env = child_environment({})});
    REQUIRE(spawned);
    auto child = std::move(*spawned);
    REQUIRE(lol::test::run(h.io, child->wait()) == 0);
    CHECK_FALSE(child->gone());
    constexpr milliseconds kGrace(300);
    if (way == "kill_tree") {
        CHECK(lol::test::run(h.io, child->kill_tree(kGrace)) == KillOutcome::killed);
    } else if (way == "kill_tree_sync") {
        CHECK(child->kill_tree_sync(kGrace) == KillOutcome::killed);
    } else if (way == "signal_tree_sync") {
        CHECK(child->signal_tree_sync(kGrace) == KillOutcome::killed);
    } else {
        child.reset();
    }
    CHECK(gone_soon(h.dir));
    if (child) {
        CHECK(child->gone());
    }
}

TEST_CASE("used_by counts what a command's processes wrote, those that have ended included",
          "[tools][process]") {
    if (!std::filesystem::exists("/proc/self/io")) {
        SKIP("macOS counts what a child wrote until it ends; or a kernel without /proc/<pid>/io");
    }
    lol::test::ToolHarness h;
    const lol::test::TalkPipe talk(h.dir);
    const auto child =
        Child::spawn(h.io.get_executor(),
                     SpawnSpec{.argv = {"bash",
                                        "-c",
                                        "head -c 3000000 /dev/zero > f; touch up; read -r _ < '" +
                                            talk.path() + "'"},
                               .cwd = h.dir.path(),
                               .env = child_environment({})});
    REQUIRE(child);
    REQUIRE(lol::test::poll_until([&] { return std::filesystem::exists(h.dir / "up"); }));
    CHECK(used_by((*child)->pid()).written >= 3'000'000);
}

TEST_CASE("worked: a twentieth of a core or 16 KB a second, a lost process, nothing less",
          "[tools][process]") {
    constexpr milliseconds kMinute(60'000);
    const Used before{.cpu = milliseconds(50'000), .written = 5'000'000};
    const auto after = [&](std::int64_t cpu_ms, std::int64_t bytes) {
        return Used{.cpu = before.cpu + milliseconds(cpu_ms),
                    .written = before.written + static_cast<std::uint64_t>(bytes)};
    };
    CHECK_FALSE(worked(before, before, kMinute));
    CHECK_FALSE(worked(before, after(1'200, 20'000), kMinute)); // curl once a second
    CHECK(worked(before, after(3'000, 0), kMinute));
    CHECK(worked(before, after(0, 1'000'000), kMinute));
    CHECK(worked(before, after(-40'000, 0), kMinute)); // it ended, and nobody had waited for it
}
