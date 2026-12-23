#include "lol/tools/builtin.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/tasks.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_small_fakes.hpp"
#include <unistd.h>

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace lol::tools;
namespace asio = boost::asio;
using std::chrono::milliseconds;

namespace {

boost::json::object cmd(std::string c) {
    return boost::json::object{{"command", std::move(c)}};
}

// Pids a command printed as "pid=<n>" lines.
std::vector<pid_t> pids_in(std::string_view text) {
    std::vector<pid_t> out;
    for (std::size_t at = text.find("pid="); at != std::string_view::npos;
         at = text.find("pid=", at + 4)) {
        pid_t p = 0;
        std::from_chars(text.data() + at + 4, text.data() + text.size(), p);
        out.push_back(p);
    }
    return out;
}

bool alive(pid_t pid) {
    // a zombie still answers kill(0): count it as dead only once /proc says it is not running
    std::ifstream f(std::format("/proc/{}/stat", pid));
    std::string line;
    if (!std::getline(f, line)) {
        return false;
    }
    const auto close = line.rfind(')');
    return close != std::string::npos && line.at(close + 2) != 'Z';
}

bool all_dead(const std::vector<pid_t>& pids) {
    for (int i = 0; i < 200; ++i) {
        if (std::ranges::none_of(pids, alive)) {
            return true;
        }
        std::this_thread::sleep_for(milliseconds(10));
    }
    return false;
}

// The silence window of the cases on a fake clock: the shortest a call may ask for, so the job's
// watchdog looks every 25 ms. The clock is declared before the harness, whose jobs read it.
constexpr milliseconds kQuiet(100);

// A silence of many windows, over several looks of the job's watchdog, for a job that must outlive
// it: a kill that was due came at the first look, and the job was gone after the kill's first poll.
// The clock moves on at every step: output read after one step alone would start the silence anew.
void long_silence(lol::test::ToolHarness& h, lol::test::FakeSteadyClock& clock) {
    (void)lol::test::run_until(
        h.io,
        [&clock] {
            clock.advance(kQuiet);
            return false;
        },
        3 * kQuiet);
}

// Starts a call whose command prints, then does `touch up`. The io_context rests from the spawn
// until then, with the output in the pipe: however slowly the shell starts, the job reads it before
// it can see one of its windows end.
std::unique_ptr<lol::test::ToolHarness::Running> start_printed(lol::test::ToolHarness& h,
                                                               boost::json::object args) {
    bool spawned = false;
    h.services.on_spawn = [&spawned](pid_t, std::string_view) {
        spawned = true;
        return std::uint64_t{1};
    };
    auto call = h.start(bash_tool(), std::move(args));
    REQUIRE(lol::test::run_until(h.io, [&] { return spawned; }));
    h.services.on_spawn = nullptr;
    REQUIRE(lol::test::poll_until([&] { return std::filesystem::exists(h.dir / "up"); }));
    return call;
}

} // namespace

TEST_CASE("bash refuses an empty command", "[tools][bash]") {
    lol::test::ToolHarness h;
    auto r = h.call(bash_tool(), cmd("  "));
    CHECK(r.is_error);
}

TEST_CASE("bash reports exit code, duration and output", "[tools][bash]") {
    lol::test::ToolHarness h;
    auto r = h.call(bash_tool(), cmd("echo hi; exit 3"));
    CHECK(r.is_error);
    CHECK(r.content.starts_with("exit=3 ("));
    CHECK(r.content.find(" ms)\nhi") != std::string::npos);
    auto okr = h.call(bash_tool(), cmd("echo fine"));
    CHECK_FALSE(okr.is_error);
}

TEST_CASE("bash reports its process group on spawn, then the same token once it is gone",
          "[tools][bash]") {
    lol::test::ToolHarness h;
    std::vector<std::pair<pid_t, std::string>> spawned;
    std::vector<std::uint64_t> exited;
    h.services.on_spawn = [&](pid_t pgid, std::string_view command) {
        spawned.emplace_back(pgid, std::string(command));
        return std::uint64_t{41} + spawned.size();
    };
    h.services.on_exit = [&](std::uint64_t token) { exited.push_back(token); };
    // field 5 of /proc/<pid>/stat is the process group
    auto r = h.call(bash_tool(), cmd("echo pid=$(cut -d' ' -f5 /proc/$$/stat)"));
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    REQUIRE(spawned.size() == 1);
    CHECK(spawned.front().second == "bash"); // the executable only: arguments may hold secrets
    const auto pgids = pids_in(r.content);
    REQUIRE(pgids.size() == 1);
    CHECK(pgids.front() == spawned.front().first);
    h.io.run_for(milliseconds(50));
    REQUIRE(exited.size() == 1);
    CHECK(exited.front() == 42);
}

TEST_CASE("a prompting command fails fast because stdin is /dev/null", "[tools][bash]") {
    lol::test::ToolHarness h;
    auto r = h.call(bash_tool(), cmd("read -r answer && echo got || echo no-input"));
    CHECK(r.content.find("no-input") != std::string::npos);
}

TEST_CASE("children get the non-interactive env and lol's ids, not provider keys",
          "[tools][bash]") {
    lol::test::ToolHarness h;
    h.services.secret_env = {"LOL_TEST_PROVIDER_KEY"};
    const lol::test::ScopedEnv vars{{"LOL_TEST_PROVIDER_KEY", "secret-value"},
                                    {"ANTHROPIC_API_KEY", "sk-ant-not-real"}};
    auto r = h.call(bash_tool(),
                    cmd("echo ci=$CI prompt=$GIT_TERMINAL_PROMPT key=${ANTHROPIC_API_KEY:-none} "
                        "mine=${LOL_TEST_PROVIDER_KEY:-none} call=$LOL_TOOL_CALL_ID"));
    CHECK(r.content.find("ci=1 prompt=0 key=none mine=none call=call_") != std::string::npos);
}

TEST_CASE("bash: a check piped into another command says how the check itself ended",
          "[tools][bash]") {
    // `make test 2>&1 | tail -20` read as green when the tests failed: the exit code is tail's.
    lol::test::ToolHarness h;
    h.services.bash.gate_commands = {"./check.sh"};
    std::filesystem::permissions(put(h.dir, "check.sh", "#!/bin/sh\necho one\necho two\nexit 3\n"),
                                 std::filesystem::perms::owner_all);
    const auto output_of = [&h](std::string c) {
        const auto r = h.call(bash_tool(), cmd(std::move(c)));
        return r.content.substr(0, r.content.find(' ')) + r.content.substr(r.content.find('\n'));
    };
    CHECK(output_of("./check.sh 2>&1 | tail -1") == "exit=0\ntwo\n[exit codes of the pipe: 3 0]");
    CHECK(output_of("cd . && IFS=, && ./check.sh | tail -1 | cat") ==
          "exit=0\ntwo\n[exit codes of the pipe: 3 0 0]");
    CHECK(output_of("./check.sh") == "exit=3\none\ntwo"); // no pipe: its own code says it
    CHECK(output_of("./check.sh | tail -1; true") == "exit=0\ntwo"); // the pipe is not the last
    CHECK(output_of("false | echo hi") == "exit=0\nhi");             // no check: no word about it
}

TEST_CASE("bash: a pkill -f that ended its own shell is said to have", "[tools][bash]") {
    // `pkill -f "notes.web --port 876"; …` ended with exit 143 after 29 ms, and the run went
    // looking for the reason in its server.
    lol::test::ToolHarness h;
    const auto r =
        h.call(bash_tool(), cmd(std::format("pkill -f 'lol-test-{} --port'; echo on", ::getpid())));
    CHECK(r.is_error);
    CHECK(r.content.contains("`pkill -f` matches the command line it stands in"));
    CHECK_FALSE(r.content.contains("\non"));
}

TEST_CASE("cd persists across calls", "[tools][bash]") {
    lol::test::ToolHarness h;
    std::filesystem::create_directories(h.dir / "sub");
    (void)h.call(bash_tool(), cmd("cd sub"));
    CHECK(h.cwd == h.dir / "sub");
    auto r = h.call(bash_tool(), cmd("pwd"));
    CHECK(r.content.find((h.dir / "sub").string()) != std::string::npos);
}

TEST_CASE("bash: a cd out of the repo lasts one command, and is said", "[tools][bash]") {
    // Five commands began with `cd <scratchpad>`; the `write README.md` after them went there, not
    // to the repo, and no result had said that the cwd had moved.
    lol::test::ToolHarness h;
    const lol::test::TempDir elsewhere;
    h.repo_root = h.dir.path();
    std::filesystem::create_directories(h.dir / "sub");
    const auto away = h.call(bash_tool(), cmd("cd " + elsewhere.path().string() + " && pwd"));
    CHECK(away.content.contains(elsewhere.path().filename().string()));
    CHECK(away.content.ends_with("[cwd is back at " + h.dir.path().string() +
                                 ": a cd out of the repo lasts one command]"));
    REQUIRE_FALSE(
        h.call(write_tool(), {{"path", "README.md"}, {"content", "in the repo\n"}}).is_error);
    CHECK(slurp(h.dir, "README.md") == "in the repo\n");
    CHECK_FALSE(std::filesystem::exists(elsewhere / "README.md"));
    // Inside the repo a cd stays, and costs no word.
    const auto moved = h.call(bash_tool(), cmd("cd sub"));
    CHECK_FALSE(moved.content.contains("cwd"));
    CHECK(h.cwd.filename() == "sub");
    (void)h.call(bash_tool(), cmd("cd /"));
    CHECK(h.cwd.filename() == "sub"); // back where it was, not at the root
}

TEST_CASE("silence kills the command and its grandchildren", "[tools][bash]") {
    // Proves process hygiene on real processes. The clock stands still until both pids are printed
    // (300 ms, 2 s and 5 s of real silence each killed the shells first on a loaded runner).
    lol::test::FakeSteadyClock clock;
    lol::test::ToolHarness h;
    h.services.bash.clock = clock.fn();
    auto args = cmd("sleep 30 & echo pid=$!; sh -c 'echo pid=$$; touch up; sleep 30'");
    args["silence_ms"] = 100;
    const auto call = h.start(bash_tool(), args);
    REQUIRE(lol::test::run_until(h.io, [&] { return std::filesystem::exists(h.dir / "up"); }));
    REQUIRE_FALSE(call->done());
    // Again at each look: output read after one step starts the silence anew.
    REQUIRE(lol::test::run_until(h.io, [&] {
        clock.advance(milliseconds(100));
        return call->done();
    }));
    const auto r = call->result.get();
    CHECK(r.is_error);
    CHECK(r.content.find("[killed by lol: silence") != std::string::npos);
    const auto pids = pids_in(r.content);
    REQUIRE(pids.size() == 2);
    CHECK(all_dead(pids));
    CHECK(zombie_children().empty());
}

TEST_CASE("a command printing the same line forever counts as silent", "[tools][bash]") {
    lol::test::ToolHarness h;
    // A script file: the poll guard refuses a sleep loop typed on the command line.
    put(h.dir, "same.sh", "while true; do echo waiting; sleep 0.02; done\n");
    auto args = cmd("bash same.sh");
    args["silence_ms"] = 300;
    auto r = h.call(bash_tool(), args);
    INFO(r.content);
    CHECK(r.content.find("silence") != std::string::npos);
}

TEST_CASE("only new output ends a silence: progress does, a spinner or a repeated line does not",
          "[tools][bash]") {
    // Proves what the watchdog of a job counts as output, piece by piece through a real pipe. The
    // clock moves 0.9 of the window after each piece, and the watchdog looks before the next one:
    // two pieces in a row that are not progress are a kill, six that are never add up to one.
    struct Row {
        std::string_view name;
        std::function<std::string(int)> piece;
        bool killed;
    };

    const auto row = GENERATE(
        Row{.name = "progress dots without a newline",
            .piece = [](int) { return std::string("."); },
            .killed = false},
        Row{.name = "steady new lines",
            .piece = [](int i) { return std::format("step {}\n", i); },
            .killed = false},
        Row{.name = "a backspace spinner",
            .piece = [](int i) { return std::string(1, "|/-\\"[i % 4]) + "\b"; },
            .killed = true},
        Row{.name = "the same line", .piece = [](int) { return "waiting\n"; }, .killed = true});
    CAPTURE(row.name);
    constexpr milliseconds kWindow(100);
    lol::test::FakeSteadyClock clock;
    lol::test::ToolHarness h;
    lol::test::TalkPipe talk(h.dir);
    const auto started = Job::start(
        h.io.get_executor(),
        JobSpec{.spawn = SpawnSpec{.argv = {"cat", talk.path()}, .env = child_environment({})},
                .log = h.dir / "job.log",
                .silence = kWindow,
                .clock = clock.fn()});
    REQUIRE(started);
    const auto& job = *started;
    std::string said;
    for (int i = 0; i < 6 && !job->settled(); ++i) {
        const auto piece = row.piece(i);
        said += piece;
        REQUIRE(talk.say(piece));
        REQUIRE(lol::test::run_until(
            h.io, [&] { return job->output().raw_bytes() == said.size() || job->settled(); }));
        clock.advance(kWindow * 9 / 10);
        const auto looks = clock.reads();
        REQUIRE(
            lol::test::run_until(h.io, [&] { return clock.reads() > looks || job->settled(); }));
        h.io.run_for(milliseconds(1)); // a kill it decided on is under way
        h.io.restart();
    }
    talk.close();
    REQUIRE(lol::test::run_until(h.io, [&] { return job->settled(); }));
    INFO(render_job(*job));
    CHECK(job->result().killed_by_lol == row.killed);
    CHECK(job->result().kill_reason.starts_with("silence") == row.killed);
    if (!row.killed) {
        CHECK(job->result().exit_code == 0);
        CHECK(job->output().raw_bytes() == said.size());
    }
}

TEST_CASE("output is truncated to the tail with the full log saved", "[tools][bash]") {
    lol::test::ToolHarness h;
    auto r = h.call(bash_tool(), cmd("seq 1 5000"));
    CHECK_FALSE(r.is_error);
    CHECK(r.content.find("lines elided") != std::string::npos);
    CHECK(r.content.find("\n5000\nfull output: ") != std::string::npos);
    const auto log_at = r.content.rfind("full output: ");
    const auto log = std::filesystem::path(r.content.substr(log_at + 13));
    CHECK(log.string().starts_with((h.dir / "tmp" / "lol" / "bash").string()));
    auto full = read_file(log);
    REQUIRE(full);
    CHECK(full->ends_with("4999\n5000\n"));
}

TEST_CASE("leftover processes in the command's group are stopped when it exits", "[tools][bash]") {
    lol::test::ToolHarness h;
    auto r = h.call(bash_tool(), cmd("sleep 30 & echo pid=$!"));
    CHECK(r.content.find("background:true") != std::string::npos);
    CHECK(all_dead(pids_in(r.content)));
}

TEST_CASE("cancelling a foreground call leaves no process of it alive",
          "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    pid_t pgid = 0;
    h.services.on_spawn = [&](pid_t g, std::string_view) {
        pgid = g;
        return std::uint64_t{1};
    };
    const auto tool = bash_tool();
    auto ctx = h.ctx();
    // Searched for in all of /proc below: the harness's "call_1" also names the calls of every
    // other test process running now.
    ctx.call_id = std::format("cancelled_{}", ::getpid());
    auto args = cmd("echo pid=$$; sleep 30 & echo pid=$!; sleep 30");
    asio::cancellation_signal cancel;
    bool done = false;
    asio::co_spawn(h.io,
                   tool.run(args, ctx),
                   asio::bind_cancellation_slot(
                       cancel.slot(), [&](std::exception_ptr, ToolResult) { done = true; }));
    // the leader and both sleeps are running before the cancel, so the check below is not vacuous
    REQUIRE(lol::test::run_until(
        h.io, [&] { return pgid != 0 && group_members(pgid).size() >= 3; }, milliseconds(5000)));
    cancel.emit(asio::cancellation_type::terminal);
    REQUIRE(lol::test::run_until(h.io, [&] { return done; }));
    // The kill ladder runs on the io_context after the cancelled call returns: run it (no other
    // action) and every process of the call must be gone and reaped within the grace.
    const auto leftovers = [&] {
        std::vector<pid_t> out;
        for (const auto& e : std::filesystem::directory_iterator("/proc")) {
            std::ifstream env(e.path() / "environ");
            std::string all((std::istreambuf_iterator<char>(env)), {});
            if (all.find("LOL_TOOL_CALL_ID=" + ctx.call_id + std::string(1, '\0')) !=
                std::string::npos) {
                pid_t p = 0;
                const auto name = e.path().filename().string();
                std::from_chars(name.data(), name.data() + name.size(), p);
                if (alive(p)) {
                    out.push_back(p);
                }
            }
        }
        return out;
    };
    lol::test::run_until(
        h.io, [&] { return leftovers().empty() && zombie_children().empty(); }, milliseconds(5000));
    CHECK(leftovers().empty());
    CHECK(group_members(pgid).empty());
    // The last of them may have become this process's child, to be reaped, only just now.
    CHECK(lol::test::run_until(h.io, [] { return zombie_children().empty(); }));
}

TEST_CASE("background returns a task id and a reminder wakes the agent on exit",
          "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    h.services.bash.fast_fail_window = milliseconds(1);
    int wakes = 0;
    h.agent.reminders->on_push([&] { ++wakes; });
    lol::test::TalkPipe gate(h.dir); // it ends when told, long after the window
    auto args = cmd(std::format("read -r _ < '{}'; echo finished-ok", gate.path()));
    args["background"] = true;
    args["description"] = "short job";
    auto r = h.call(bash_tool(), args);
    CHECK_FALSE(r.is_error);
    CHECK(r.content.starts_with("task bg_1 started"));
    CHECK(wakes == 0);
    REQUIRE(gate.say("\n"));
    REQUIRE(lol::test::run_until(h.io, [&] { return wakes > 0; }));
    const auto notes = h.agent.reminders->drain();
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].find("task bg_1 (short job) exited=0") != std::string::npos);
    CHECK(notes[0].find("finished-ok") != std::string::npos);
}

TEST_CASE("a background command that dies at once returns its exit, not a task", "[tools][bash]") {
    lol::test::ToolHarness h;
    // The window ends when the command exits; a long one keeps a loaded machine from
    // seeing a slow start as a running task (1 s flaked under the full gate).
    h.services.bash.fast_fail_window = std::chrono::seconds(60);
    auto args = cmd("echo bad flag; exit 2");
    args["background"] = true;
    auto r = h.call(bash_tool(), args);
    CHECK(r.is_error);
    CHECK(r.content.starts_with("exit=2"));
    CHECK(h.tasks.list().empty());
}

TEST_CASE("a background command without a description goes by how it starts", "[tools][bash]") {
    lol::test::ToolHarness h;
    h.services.bash.fast_fail_window = milliseconds(50);
    auto args = cmd("\n  sleep 30; echo one two " + std::string(60, 'k') + "\necho second");
    args["background"] = true;
    REQUIRE_FALSE(h.call(bash_tool(), args).is_error);
    args = cmd("sleep 30 # serve\necho second");
    args["background"] = true;
    REQUIRE_FALSE(h.call(bash_tool(), args).is_error);
    const auto list = h.tasks.list();
    REQUIRE(list.size() == 2);
    CHECK(list.front().description == "sleep 30; echo one two …"); // no half word: it may be a key
    CHECK(list.back().description == "sleep 30 # serve");
}

TEST_CASE("background tasks are listed in the order they were started", "[tools][bash]") {
    lol::test::ToolHarness h;
    h.services.bash.fast_fail_window = milliseconds(1);
    for (int i = 0; i < 11; ++i) {
        auto args = cmd("sleep 30");
        args["background"] = true;
        REQUIRE_FALSE(h.call(bash_tool(), args).is_error);
    }
    const auto list = h.tasks.list();
    h.tasks.kill_all();
    REQUIRE(list.size() == 11);
    CHECK(list.front().id == "bg_1");
    CHECK(list.back().id == "bg_11");
}

TEST_CASE("bash: a quiet command that listens on a port is a server, left running",
          "[tools][bash]") {
    // D25: a server started in the foreground was waited for until the silence killed it: 120 s,
    // four times in three real runs.
    if (find_program("python3").empty()) {
        SKIP("python3 is not on PATH");
    }
    lol::test::ToolHarness h;
    h.services.bash.server_check = milliseconds(50);
    const auto r = h.call(bash_tool(), cmd("python3 -m http.server 0 --bind 127.0.0.1 2>&1"));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(r.content.starts_with("listening on 127.0.0.1:"));
    CHECK(r.content.contains("a server, left running as bg_1"));
    CHECK(h.tasks.running() == 1);
    // Quiet and no server: waited for, as ever.
    CHECK(h.call(bash_tool(), cmd("sleep 0.3")).content.starts_with("exit=0"));
}

TEST_CASE("a job told it may be quiet is not killed for silence", "[tools][bash]") {
    lol::test::ToolHarness h;
    auto job = Job::start(h.io.get_executor(),
                          JobSpec{.spawn = {.argv = {"sleep", "30"}, .cwd = h.dir.path()},
                                  .log = h.dir / "x.log",
                                  .silence = milliseconds(200)});
    REQUIRE(job);
    (*job)->allow_silence();
    CHECK_FALSE(lol::test::run_until(h.io, [&] { return (*job)->settled(); }, milliseconds(700)));
    (*job)->kill_sync("test over");
}

TEST_CASE("a foreground command past the window moves to the background, not killed",
          "[tools][bash][concurrency]") {
    // Proves the move leaves the command as it was: it goes on when told, and its reminder has what
    // it printed before and after. What the reply itself shows is the next case's to prove: here
    // the window may end before the shell has printed.
    lol::test::ToolHarness h;
    h.services.bash.foreground_window = milliseconds(20);
    lol::test::TalkPipe gate(h.dir);
    const auto r = h.call(
        bash_tool(), cmd(std::format("echo started; read -r _ < '{}'; echo late", gate.path())));
    CHECK(r.content.find("moved to the background as bg_1") != std::string::npos);
    REQUIRE(h.tasks.running() == 1);
    REQUIRE(gate.say("\n"));
    REQUIRE(lol::test::run_until(h.io, [&] { return h.tasks.running() == 0; }));
    const auto notes = h.agent.reminders->drain();
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].find("exited=0") != std::string::npos);
    CHECK(notes[0].find("started\nlate") != std::string::npos);
}

TEST_CASE("the reply for a command moved to the background shows its output so far",
          "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    h.services.bash.foreground_window = milliseconds(200);
    lol::test::TalkPipe gate(h.dir); // never told to go on: it still runs when the window ends
    const auto call =
        start_printed(h, cmd(std::format("echo started; touch up; read -r _ < '{}'", gate.path())));
    REQUIRE(lol::test::run_until(h.io, [&] { return call->done(); }));
    const auto r = call->result.get();
    INFO(r.content);
    CHECK(r.content.contains("moved to the background as bg_1"));
    CHECK(r.content.ends_with("\noutput so far:\nstarted"));
    CHECK(h.tasks.running() == 1);
}

TEST_CASE("a job moved to the background names a log only when it has one",
          "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    h.services.bash.foreground_window = milliseconds(200);
    h.services.bash.fast_fail_window = milliseconds(200);
    lol::test::TalkPipe gate(h.dir); // the command ends after the move
    const auto then = [&gate](std::string_view script) {
        return cmd(std::format("{}; touch up; read -r _ < '{}'; echo late", script, gate.path()));
    };
    const auto note_of = [&](boost::json::object args) {
        const auto call = start_printed(h, std::move(args));
        REQUIRE(lol::test::run_until(h.io, [&] { return call->done(); }));
        const auto r = call->result.get();
        REQUIRE_FALSE(r.is_error);
        REQUIRE(h.tasks.running() == 1);
        REQUIRE(gate.say("\n"));
        REQUIRE(lol::test::run_until(h.io, [&] { return h.tasks.running() == 0; }));
        const auto notes = h.agent.reminders->drain();
        REQUIRE(notes.size() == 1);
        return std::pair{r.content, notes[0]};
    };
    SECTION("text: the log holds what came before the move too") {
        const auto note = note_of(then("echo early")).second;
        const auto at = note.find("full output: ");
        REQUIRE(at != std::string::npos);
        const auto log = read_file(note.substr(at + std::string_view("full output: ").size()));
        REQUIRE(log);
        CHECK(*log == "early\nlate\n");
    }
    SECTION("binary: no log is named") {
        const auto note = note_of(then("printf 'a\\0b'")).second;
        CHECK(note.contains("no log: the output is binary"));
        CHECK_FALSE(note.contains(".log"));
    }
    SECTION("binary, started in the background") {
        auto args = then("printf 'a\\0b'");
        args["background"] = true;
        const auto [reply, note] = note_of(std::move(args));
        CHECK(reply.contains("no log: the output is binary"));
        CHECK(note.contains("no log: the output is binary"));
    }
}

TEST_CASE("a quiet background server outlives the silence window", "[tools][bash][concurrency]") {
    // A dev server logs nothing between requests: in the background that is not a hang.
    lol::test::FakeSteadyClock clock;
    lol::test::ToolHarness h;
    h.services.bash.clock = clock.fn();
    h.services.bash.default_silence = kQuiet;
    h.services.bash.fast_fail_window = milliseconds(1);
    auto args = cmd("echo up; sleep 30");
    args["background"] = true;
    auto r = h.call(bash_tool(), args);
    REQUIRE(r.content.starts_with("task bg_1 started"));
    long_silence(h, clock);
    CHECK(h.tasks.running() == 1);
    CHECK(h.agent.reminders->drain().empty());
}

TEST_CASE("a background command given silence_ms is still killed for silence",
          "[tools][bash][concurrency]") {
    lol::test::FakeSteadyClock clock;
    lol::test::ToolHarness h;
    h.services.bash.clock = clock.fn();
    h.services.bash.fast_fail_window = milliseconds(1);
    auto args = cmd("echo up; sleep 30");
    args["background"] = true;
    args["silence_ms"] = kQuiet.count();
    auto r = h.call(bash_tool(), args);
    REQUIRE(r.content.starts_with("task bg_1 started"));
    REQUIRE(lol::test::run_until(h.io, [&] {
        clock.advance(kQuiet); // again: output read after one step starts the silence anew
        return h.tasks.running() == 0;
    }));
    const auto notes = h.agent.reminders->drain();
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].find("[killed by lol: silence") != std::string::npos);
}

TEST_CASE("a silence_ms too short to mean a silence is raised, and the result says so",
          "[tools][bash]") {
    // 1000, meant as a poll interval, killed a background `pip install` before it had printed.
    lol::test::FakeSteadyClock clock;
    lol::test::ToolHarness h;
    h.services.bash.clock = clock.fn();
    h.services.bash.min_silence = 4 * kQuiet;
    h.services.bash.fast_fail_window = milliseconds(1);
    auto args = cmd("sleep 30");
    args["background"] = true;
    args["silence_ms"] = kQuiet.count();
    const auto r = h.call(bash_tool(), args);
    REQUIRE(r.content.starts_with("task bg_1 started"));
    CHECK(r.content.contains("[silence_ms 100 raised to 400: "));
    for (int looks = 0; looks < 3; ++looks) {
        clock.advance(kQuiet);
        const auto seen = clock.reads();
        REQUIRE(lol::test::run_until(h.io, [&] { return clock.reads() > seen; }));
    }
    CHECK(h.tasks.running() == 1);

    CHECK_FALSE(
        h.call(bash_tool(), {{"command", "true"}, {"silence_ms", 400}}).content.contains("raised"));
    // 0 is "none given": the default, not a kill at once.
    CHECK(h.call(bash_tool(), {{"command", "true"}, {"silence_ms", 0}})
              .content.starts_with("exit=0"));
    CHECK(BashOptions{}.min_silence == std::chrono::seconds(10));
}

TEST_CASE("each session's background tasks log to their own files", "[tools][bash][concurrency]") {
    // Two lols (or one resumed) both number their first task bg_1: never one shared log.
    lol::test::ToolHarness a;
    lol::test::ToolHarness b;
    a.services.bash.fast_fail_window = milliseconds(50);
    b.services.bash.fast_fail_window = milliseconds(50);
    const auto start = [](lol::test::ToolHarness& h,
                          std::string_view session,
                          const std::filesystem::path& scratch,
                          std::string_view word) {
        auto args = cmd(std::format("echo {}; sleep 30", word));
        args["background"] = true;
        auto c = h.ctx();
        c.session_id = std::string(session);
        c.scratch_dir = scratch;
        return lol::test::run(h.io, bash_tool().run(args, c)).content;
    };
    const auto scratch = a.dir / "tmp" / "lol";
    const auto log_of = [](const std::string& started) {
        const auto at = started.find("full output: ");
        return std::filesystem::path(started.substr(at + 13, started.find('\n', at) - at - 13));
    };
    const auto first = log_of(start(a, "s1", scratch, "from-s1"));
    const auto second = log_of(start(b, "s2", scratch, "from-s2"));
    lol::test::ToolHarness c;
    c.services.bash.fast_fail_window = milliseconds(50);
    const auto resumed = log_of(start(c, "s1", scratch, "from-s1-again"));
    CHECK(first != second);
    CHECK(resumed != first);
    CHECK(first.parent_path().filename() == "s1");
    CHECK(second.parent_path().filename() == "s2");
    REQUIRE(lol::test::run_until(a.io, [&] {
        b.io.poll(); // each harness's jobs read on its own io
        c.io.poll();
        return read_file(first).value_or("").contains("from-s1") &&
               read_file(second).value_or("").contains("from-s2") &&
               read_file(resumed).value_or("").contains("from-s1-again");
    }));
    CHECK(read_file(first).value_or("") == "from-s1\n");
    CHECK(read_file(second).value_or("") == "from-s2\n");
}

TEST_CASE("until returns at the ready line and leaves the command running",
          "[tools][bash][concurrency]") {
    lol::test::FakeSteadyClock clock; // still until the match, however slowly the shell starts
    lol::test::ToolHarness h;
    h.services.bash.clock = clock.fn();
    h.services.bash.default_silence = kQuiet;
    auto args = cmd("echo booting; echo 'Listening on 8080'; sleep 30");
    args["until"] = R"(Listening on \d+)";
    auto r = h.call(bash_tool(), args);
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(r.content.starts_with("matched: Listening on 8080\nstill running as bg_1"));
    CHECK(r.content.find("booting") != std::string::npos);
    // a ready server that goes quiet is not killed for silence
    long_silence(h, clock);
    CHECK(h.tasks.running() == 1);
}

TEST_CASE("until sees the ready line of a Python server when it is printed",
          "[tools][bash][concurrency]") {
    // Python buffers what it prints into a pipe: the line stayed in the server, the call waited
    // out 120 s of silence and killed it.
    if (find_program("python3").empty()) {
        SKIP("python3 is not installed");
    }
    lol::test::ToolHarness h;
    put(h.dir, "serve.py", "import time\nprint('Serving on 8000')\ntime.sleep(60)\n");
    auto args = cmd("python3 serve.py");
    args["until"] = "Serving on";
    const auto call = h.start(bash_tool(), args);
    REQUIRE(lol::test::run_until(h.io, [&] { return call->done(); }, std::chrono::seconds(30)));
    const auto r = call->result.get();
    INFO(r.content);
    CHECK(r.content.starts_with("matched: Serving on 8000\nstill running as bg_1"));
}

TEST_CASE("until that never matches says so when the command ends", "[tools][bash]") {
    lol::test::ToolHarness h;
    auto args = cmd("echo starting; echo crashed");
    args["until"] = "ready";
    auto r = h.call(bash_tool(), args);
    CHECK(r.content.ends_with("[until never matched]"));
    CHECK(r.content.find("crashed") != std::string::npos);
}

TEST_CASE("until on a background task wakes the agent with the line",
          "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    h.services.bash.fast_fail_window = milliseconds(1);
    lol::test::TalkPipe gate(h.dir); // ready only after the call returned
    auto args =
        cmd(std::format("read -r _ < '{}'; echo 'compiled: ready now'; sleep 30", gate.path()));
    args["background"] = true;
    args["until"] = "ready";
    auto r = h.call(bash_tool(), args);
    REQUIRE(r.content.starts_with("task bg_1 started"));
    CHECK(r.content.find("when a line matches `until`") != std::string::npos);
    REQUIRE(gate.say("\n"));
    std::vector<std::string> notes;
    REQUIRE(lol::test::run_until(h.io, [&] {
        for (auto& n : h.agent.reminders->drain()) {
            notes.push_back(std::move(n));
        }
        return !notes.empty();
    }));
    CHECK(notes == std::vector<std::string>{"task bg_1 matched: compiled: ready now"});
    CHECK(h.tasks.running() == 1);
}

TEST_CASE("until that matches after the call moved to the background still wakes the agent",
          "[tools][bash][concurrency]") {
    // The ready line came after the foreground window: only the exit was ever reported.
    lol::test::ToolHarness h;
    h.services.bash.foreground_window = milliseconds(20);
    lol::test::TalkPipe gate(h.dir);
    auto args =
        cmd(std::format("read -r _ < '{}'; echo 'Listening on 8080'; sleep 30", gate.path()));
    args["until"] = R"(Listening on \d+)";
    auto r = h.call(bash_tool(), args);
    INFO(r.content);
    REQUIRE(r.content.find("moved to the background as bg_1") != std::string::npos);
    CHECK(r.content.find("when a line matches `until`") != std::string::npos);
    REQUIRE(gate.say("\n"));
    std::vector<std::string> notes;
    REQUIRE(lol::test::run_until(h.io, [&] {
        for (auto& n : h.agent.reminders->drain()) {
            notes.push_back(std::move(n));
        }
        return !notes.empty();
    }));
    CHECK(notes == std::vector<std::string>{"task bg_1 matched: Listening on 8080"});
    CHECK(h.tasks.running() == 1);
}

TEST_CASE("until keeps an explicit silence_ms after the match", "[tools][bash][concurrency]") {
    // Decision 019: a background task is killed for silence only when silence_ms is given, and
    // `until` does not change that; the match used to lift the given limit.
    lol::test::FakeSteadyClock clock;
    lol::test::ToolHarness h;
    h.services.bash.clock = clock.fn();
    h.services.bash.fast_fail_window = milliseconds(1);
    auto args = cmd("echo ready; sleep 30");
    args["background"] = true;
    args["until"] = "ready";
    args["silence_ms"] = kQuiet.count();
    auto r = h.call(bash_tool(), args);
    REQUIRE(r.content.starts_with("task bg_1 started"));
    std::string notes;
    const auto noted = [&](std::string_view what) {
        for (const auto& n : h.agent.reminders->drain()) {
            notes += n;
        }
        return notes.contains(what);
    };
    REQUIRE(lol::test::run_until(h.io, [&] { return noted("matched: ready"); }));
    CHECK(lol::test::run_until(h.io, [&] {
        clock.advance(kQuiet); // two looks tell that it is idle too
        return noted("[killed by lol: silence");
    }));
}

TEST_CASE("until never matches a line over 64 KiB, at a piece's end or anywhere", "[tools][bash]") {
    // A 64 KiB piece ending in READY matched `READY$`, then `READY\z`, though the line went on.
    // The pause makes the piece's end the end of what was read; the three run side by side.
    lol::test::ToolHarness h;
    std::vector<std::unique_ptr<lol::test::ToolHarness::Running>> calls;
    for (const auto* until : {"READY$", "READY\\z", "READY"}) {
        auto args = cmd("printf '%065531d' 0; printf 'READY'; sleep 0.2; echo ' later'");
        args["until"] = until;
        calls.push_back(h.start(bash_tool(), args));
    }
    for (const auto& call : calls) {
        REQUIRE(lol::test::run_until(h.io, [&] { return call->done(); }));
        const auto r = call->result.get();
        INFO(call->args.at("until") << ": " << r.content.substr(0, 200));
        CHECK(r.content.ends_with("[until never matched]"));
    }
}

TEST_CASE("until refuses a broken or runaway regex before running anything", "[tools][bash]") {
    lol::test::ToolHarness h;
    auto broken = cmd("touch ran");
    broken["until"] = "[ready";
    auto r = h.call(bash_tool(), broken);
    CHECK(r.is_error);
    CHECK(r.content.find("until is not a valid regex") != std::string::npos);
    auto runaway = cmd("touch ran");
    runaway["until"] = "(a+)+$";
    r = h.call(bash_tool(), runaway);
    CHECK(r.is_error);
    CHECK(r.content.starts_with("until: "));
    CHECK_FALSE(std::filesystem::exists(h.dir / "ran"));
}

TEST_CASE("a foreground command moved to the background at the task cap keeps running",
          "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    h.services.bash.fast_fail_window = milliseconds(1);
    for (int i = 0; i < 16; ++i) {
        auto args = cmd("sleep 30");
        args["background"] = true;
        REQUIRE(h.call(bash_tool(), args).content.starts_with("task bg_"));
    }
    auto refused = cmd("sleep 30");
    refused["background"] = true;
    CHECK(h.call(bash_tool(), refused).content.find("(the cap)") != std::string::npos);
    h.services.bash.foreground_window = milliseconds(20);
    const auto r = h.call(bash_tool(), cmd("sleep 30"));
    INFO(r.content);
    CHECK(r.content.find("moved to the background as") != std::string::npos);
    CHECK(h.tasks.running() == 17);
}

TEST_CASE("session exit stops its background tasks side by side, not one after the other",
          "[tools][bash][concurrency]") {
    // Three servers that each take their grace to end made the exit wait for the sum. No
    // stopwatch: on SIGTERM each waits for the other two to have got theirs, so one that is
    // stopped alone never ends by itself and dies of SIGKILL after its grace.
    const lol::test::TempDir seen;
    {
        lol::test::ToolHarness h;
        h.services.bash.fast_fail_window = milliseconds(1);
        h.services.bash.kill_grace = std::chrono::seconds(10); // waited out only when red
        put(h.dir,
            "serve.sh",
            std::format("cd '{}'\n"
                        "trap 'touch \"term.$1\"\n"
                        "until [ -e term.1 ] && [ -e term.2 ] && [ -e term.3 ]; do sleep 0.01; "
                        "done\n"
                        "touch \"clean.$1\"; exit 0' TERM\n"
                        "touch \"up.$1\"\n"
                        "while :; do sleep 0.01; done\n",
                        seen.path().string()));
        for (int i = 1; i <= 3; ++i) {
            auto args = cmd(std::format("exec bash serve.sh {}", i));
            args["background"] = true;
            const auto r = h.call(bash_tool(), args);
            INFO(r.content);
            REQUIRE(r.content.starts_with("task bg_"));
        }
        REQUIRE(lol::test::run_until(h.io, [&] {
            return std::filesystem::exists(seen / "up.1") &&
                   std::filesystem::exists(seen / "up.2") && std::filesystem::exists(seen / "up.3");
        }));
    }
    CHECK(std::filesystem::exists(seen / "clean.1"));
    CHECK(std::filesystem::exists(seen / "clean.2"));
    CHECK(std::filesystem::exists(seen / "clean.3"));
    CHECK(zombie_children().empty());
}

TEST_CASE("session exit kills every background task", "[tools][bash][concurrency]") {
    std::vector<pid_t> pids;
    {
        lol::test::ToolHarness h;
        h.services.bash.fast_fail_window = milliseconds(50);
        auto args = cmd("echo pid=$$; sleep 30");
        args["background"] = true;
        auto r = h.call(bash_tool(), args);
        REQUIRE(r.content.starts_with("task bg_1"));
        lol::test::run_until(h.io, [] { return false; }, milliseconds(100));
        const auto list = h.tasks.list();
        REQUIRE(list.size() == 1);
        pids.push_back(list[0].pgid);
    }
    CHECK(all_dead(pids));
    CHECK(zombie_children().empty());
}

TEST_CASE("session exit while the executor is busy takes the group down by signals alone",
          "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    h.services.bash.fast_fail_window = milliseconds(50);
    auto args = cmd("sleep 30 & sleep 30; wait");
    args["background"] = true;
    REQUIRE(h.call(bash_tool(), args).content.starts_with("task bg_1"));
    lol::test::run_until(h.io, [] { return false; }, milliseconds(100));
    const auto list = h.tasks.list();
    REQUIRE(list.size() == 1);
    const pid_t pgid = list[0].pgid;
    REQUIRE_FALSE(group_members(pgid).empty());
    // the only executor thread is busy past kClaimWait while the job's supervisor is live on it
    asio::post(h.io, [] { std::this_thread::sleep_for(milliseconds(300)); });
    std::thread runner([&h] { h.io.run_for(milliseconds(1500)); });
    h.tasks.kill_all();
    CHECK(group_members(pgid).empty());
    runner.join();
    CHECK(lol::test::run_until(h.io, [] { return zombie_children().empty(); }, milliseconds(3000)));
}

TEST_CASE("cd then exit still carries the cwd to the next call", "[tools][bash]") {
    lol::test::ToolHarness h;
    std::filesystem::create_directories(h.dir / "sub");
    const auto r = h.call(bash_tool(), cmd("cd sub; exit 0"));
    CHECK_FALSE(r.is_error);
    CHECK(h.cwd == h.dir / "sub");
    CHECK(h.call(bash_tool(), cmd("cd ..; exit 4")).content.starts_with("exit=4"));
    CHECK(h.cwd == h.dir.path());
}

TEST_CASE("`git add` and the commit of it run in one call", "[tools][bash]") {
    // D23: refused in 8 of 25 real runs, a turn each.
    lol::test::ToolHarness h;
    REQUIRE_FALSE(
        h.call(bash_tool(), cmd("git init -q && mkdir -p sub && echo hi > sub/a.txt")).is_error);
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    const auto r = h.call(bash_tool(), cmd("cd sub && git add a.txt && " + id + " commit -qm one"));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(h.call(bash_tool(), cmd("git show --stat HEAD")).content.contains("sub/a.txt"));
}

TEST_CASE("a condition ahead of `git add` still holds when the call itself runs", "[tools][bash]") {
    // Staged for the scan in the index itself, the call found a clean tree and committed nothing.
    lol::test::ToolHarness h;
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    const auto run = [&h](const std::string& line) { return h.call(bash_tool(), cmd(line)); };
    REQUIRE_FALSE(run("git init -q && echo a > a.txt").is_error);
    REQUIRE_FALSE(run("git add a.txt && " + id + " commit -qm base").is_error);
    REQUIRE_FALSE(run("echo b >> a.txt").is_error);
    const auto r = run("! git diff --quiet && git add -A && " + id + " commit -qm fix");
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(run("git log --format=%s").content.contains("fix"));
    CHECK(run("git status --porcelain").content.starts_with("exit=0"));
    CHECK(run("ls .git").content.find(".lol-") == std::string::npos); // the copy is gone
}

TEST_CASE("a commit message the call wrote itself is checked once it is recorded",
          "[tools][bash]") {
    // `-F msg.txt` is read before the call runs: what a program then writes there was never seen.
    lol::test::ToolHarness h;
    const std::string key = std::string("sk-or-v1-") + "a83b5c71d9e24f6a8b0c2d4e6f80a1b3";
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    const auto run = [&h](const std::string& line) { return h.call(bash_tool(), cmd(line)); };
    REQUIRE_FALSE(
        run("mkdir app && cd app && git init -q && echo a > a.txt && echo ok > ../msg.txt")
            .is_error);
    REQUIRE_FALSE(run("git add a.txt && " + id + " commit -qm base").is_error);
    const auto r = run("echo b >> a.txt && echo 'use " + key + "' | tr -s ' ' > ../msg.txt && " +
                       id + " commit -qa -F ../msg.txt");
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.contains("the message of a commit this call made"));
    CHECK(r.content.contains("git commit --amend"));
    CHECK_FALSE(r.content.contains(key));
    REQUIRE_FALSE(run("echo ok > ../msg.txt").is_error);
    const auto good = run("echo c >> a.txt && echo 'fix: c' | tr -s ' ' > ../msg.txt && " + id +
                          " commit -qa -F ../msg.txt");
    INFO(good.content);
    CHECK_FALSE(good.is_error);
}

TEST_CASE("the way back from a key committed in another checkout names that checkout",
          "[tools][bash]") {
    lol::test::ToolHarness h;
    const std::string key = std::string("sk-or-v1-") + "a83b5c71d9e24f6a8b0c2d4e6f80a1b3";
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    REQUIRE_FALSE(h.call(bash_tool(),
                         cmd("mkdir mine theirs && cd theirs && git init -q && echo a > c.txt && "
                             "git add c.txt && " +
                             id + " commit -qm base; cd .."))
                      .is_error);
    h.repo_root = h.cwd = h.dir / "mine";
    const auto r = h.call(
        bash_tool(),
        cmd("cd ../theirs && echo 'K=" + key + "' >> c.txt && " + id + " commit -qam keyed"));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(h.cwd == h.dir / "mine"); // where a bare `git reset` would run
    CHECK(r.content.contains("take it back with `git -C '" + (h.dir / "theirs").string() +
                             "' reset --soft HEAD~1`"));
}

TEST_CASE("a commit whose staging was cut or failed is refused, not scanned without it",
          "[tools][bash]") {
    // A slow clean filter (LFS, a big tree): cut, the index lacks the key the commit would take.
    lol::test::ToolHarness h;
    const std::string key = std::string("sk-or-v1-") + "a83b5c71d9e24f6a8b0c2d4e6f80a1b3";
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    for (const auto& step :
         {std::string("git init -q && git config filter.slow.clean 'sleep 30; cat' && echo '*.bin "
                      "filter=slow' > .gitattributes"),
          "git add . && " + id + " commit -qm base",
          "echo 'k = \"" + key + "\"' > conf.py && echo x > asset.bin"}) {
        const auto made = h.call(bash_tool(), cmd(step));
        INFO(made.content);
        REQUIRE_FALSE(made.is_error);
    }
    h.services.bash.default_silence = milliseconds(400);
    const auto cut = h.call(bash_tool(), cmd("git add -A && " + id + " commit -qm config"));
    INFO(cut.content);
    CHECK(cut.is_error);
    CHECK(cut.content.contains("not run: `git add -A` goes ahead of the commit"));
    CHECK(cut.content.contains("in a bash call of its own"));
    h.services.bash.default_silence = milliseconds(120'000);
    CHECK(h.call(bash_tool(), cmd("git log --format=%s")).content.contains("base"));
    CHECK_FALSE(h.call(bash_tool(), cmd("git log --format=%s")).content.contains("config"));
    CHECK_FALSE(h.call(bash_tool(), cmd("git add conf.py")).is_error); // it left no lock behind
    // A step that fails is told with git's own words.
    const auto failed = h.call(bash_tool(), cmd("git add none.py; " + id + " commit -qm config"));
    INFO(failed.content);
    CHECK(failed.is_error);
    CHECK(failed.content.contains("`git add none.py` failed before the commit"));
    CHECK(failed.content.contains("did not match any files"));
}

TEST_CASE("a commit after a `git add` that may not run takes what the shell staged, no more",
          "[tools][bash]") {
    lol::test::ToolHarness h;
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    for (const auto& step :
         {std::string("git init -q && echo base > base"),
          "git add base && " + id + " commit -qm base",
          std::string("echo mine > mine.txt && echo user > notes.txt && git add mine.txt")}) {
        REQUIRE_FALSE(h.call(bash_tool(), cmd(step)).is_error);
    }
    // Run ahead for the scan, the `git add -A` committed a file of the user's own.
    const auto r = h.call(
        bash_tool(), cmd("git diff --cached --quiet && git add -A; " + id + " commit -qm mine"));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(h.call(bash_tool(), cmd("git status --porcelain")).content.contains("?? notes.txt"));
    const auto took = h.call(bash_tool(), cmd("git show --stat --format=%s")).content;
    CHECK(took.contains("mine.txt"));
    CHECK_FALSE(took.contains("notes.txt"));
}

namespace {

// What a git command printed, without the first line: it holds the time it took.
std::string revs(lol::test::ToolHarness& h, std::string_view names) {
    const auto r = h.call(bash_tool(), cmd(std::format("git rev-parse {}", names)));
    return r.content.substr(std::min(r.content.find('\n'), r.content.size()));
}

// The command a refusal gives in backticks after `before`, which ends with the first of them.
std::string quoted(std::string_view text, std::string_view before) {
    const auto from = std::min(text.find(before), text.size() - before.size()) + before.size();
    return std::string(text.substr(from, text.find('`', from) - from));
}

} // namespace

TEST_CASE("an edit and its commit in one call run, and a key it committed is told at once",
          "[tools][bash]") {
    lol::test::ToolHarness h;
    const std::string key = std::string("sk-or-v1-") + "a83b5c71d9e24f6a8b0c2d4e6f80a1b3";
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    const auto run = [&h](const std::string& line) { return h.call(bash_tool(), cmd(line)); };
    const auto log = [&run] { return run("git log --format=%s").content; };
    // The very first commit, in a directory the call makes itself.
    const auto first = run("mkdir app && cd app && git init -q && echo 'K=" + key +
                           "' > c.txt && git add c.txt && " + id + " commit -qm first");
    INFO(first.content);
    CHECK(first.is_error);
    CHECK(first.content.contains("this call committed secrets:\n- c.txt:1: "));
    CHECK(first.content.contains("take it back with `git update-ref -d HEAD`"));
    REQUIRE_FALSE(run("git update-ref -d HEAD && echo safe > c.txt").is_error);
    const auto base = run("echo more >> c.txt && git add c.txt && " + id + " commit -qm base");
    INFO(base.content);
    CHECK_FALSE(base.is_error); // no extra round trip
    const auto tip = revs(h, "HEAD");
    const auto keyed = run("echo 'K=" + key + "' >> c.txt; " + id + " commit -qam keyed | cat");
    INFO(keyed.content);
    CHECK(keyed.is_error);
    CHECK(keyed.content.contains("c.txt:3"));
    CHECK_FALSE(keyed.content.contains(key));
    REQUIRE_FALSE(run(quoted(keyed.content, "take it back with `")).is_error);
    CHECK(revs(h, "HEAD") == tip);
    // On another branch by then: a reset there would leave the commit on the first one.
    const auto moved = run("echo x >> c.txt; " + id + " commit -qam keyed && git switch -c topic");
    INFO(moved.content);
    CHECK(moved.is_error);
    CHECK(moved.content.contains("take that commit back"));
    CHECK(revs(h, "topic") == revs(h, "@{-1}")); // it is on both
    CHECK_FALSE(revs(h, "topic") == tip);
    REQUIRE_FALSE(run("git switch -q -").is_error);
    REQUIRE_FALSE(run("git reset -q --soft HEAD~1 && git branch -f topic HEAD").is_error);
    CHECK(revs(h, "HEAD") == tip);
    CHECK(revs(h, "topic") == tip);
    REQUIRE_FALSE(run("git restore --staged --worktree c.txt").is_error);
    CHECK_FALSE(log().contains("keyed"));
    // What could have pushed it by then does not run at all.
    const auto pushed =
        run("echo 'K=" + key + "' >> c.txt; " + id + " commit -qam gone && git push");
    INFO(pushed.content);
    CHECK(pushed.is_error);
    CHECK(pushed.content.contains("\n  2. git push"));
    CHECK_FALSE(slurp(h.dir, "app/c.txt").contains(key));
    CHECK(log().contains("base"));
    CHECK_FALSE(log().contains("gone"));
    // Nobody would see it in the background.
    const auto later = h.call(
        bash_tool(),
        {{"command", "echo x >> c.txt && " + id + " commit -qam later"}, {"background", true}});
    CHECK(later.is_error);
    CHECK_FALSE(log().contains("later"));
}

TEST_CASE("a commit that a stopped rebase set aside is scanned all the same", "[tools][bash]") {
    lol::test::ToolHarness h;
    const std::string key = std::string("sk-or-v1-") + "a83b5c71d9e24f6a8b0c2d4e6f80a1b3";
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    const auto run = [&h](const std::string& line) { return h.call(bash_tool(), cmd(line)); };
    for (const auto& step :
         {std::string("mkdir theirs && cd theirs && git init -q && echo a > a && git add a"),
          id + " commit -qm base",
          std::string("git clone -q . ../mine && git -C ../mine config pull.rebase true && "
                      "echo b > a"),
          id + " commit -qam theirs"}) {
        const auto made = run(step);
        INFO(made.content);
        REQUIRE_FALSE(made.is_error);
    }
    const auto r =
        run("cd ../mine && echo 'K=" + key + "' > a && " + id + " commit -qam mine; git pull -q");
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.contains("this call committed secrets:\n- a:1: "));
    CHECK(r.content.contains("it is on ORIG_HEAD"));
    CHECK_FALSE(r.content.contains("reset --soft"));
    const auto aside = revs(h, "ORIG_HEAD");
    // What it says brings the branch back to that commit does.
    const auto way = quoted(r.content, "and `");
    CHECK(way == "git rebase --abort");
    REQUIRE_FALSE(run(way).is_error);
    CHECK(revs(h, "HEAD") == aside);
    // The same for a message nobody should read; `--amend` would hit another commit.
    const auto said = run("git reset -q --hard HEAD~1; echo c > a; echo 'use " + key +
                          "' | tr -s ' ' > ../m; " + id + " commit -qa -F ../m; git pull -q");
    INFO(said.content);
    CHECK(said.is_error);
    CHECK(said.content.contains("the message of a commit this call made"));
    CHECK(said.content.contains("it is on ORIG_HEAD"));
    CHECK_FALSE(said.content.contains("--amend"));
}

TEST_CASE("a commit made after the call moved to the background is scanned before a push",
          "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    const std::string key = std::string("sk-or-v1-") + "a83b5c71d9e24f6a8b0c2d4e6f80a1b3";
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    const auto bash = bash_tool(); // the session's one: it keeps what is still to be looked at
    const auto run = [&](const std::string& line) { return h.call(bash, cmd(line)); };
    REQUIRE_FALSE(run("git init -q -b main && echo a > a && git add a").is_error);
    REQUIRE_FALSE(run(id + " commit -qm base && git switch -qc topic").is_error);
    lol::test::TalkPipe gate(h.dir);
    h.services.bash.foreground_window = milliseconds(20);
    const auto moved = run(std::format("read -r _ < '{0}'; echo 'K={1}' > a; {2} commit -qam "
                                       "keyed; echo > made; head -n1 '{0}'",
                                       gate.path(),
                                       key,
                                       id));
    INFO(moved.content);
    CHECK(moved.content.contains("moved to the background as bg_1"));
    CHECK(moved.content.contains("a `git push` waits for it"));
    h.services.bash.foreground_window = std::chrono::minutes(10);
    const auto early = run("git push");
    INFO(early.content);
    CHECK(early.is_error);
    CHECK(early.content.contains("bg_1"));
    REQUIRE(gate.say("\n"));
    REQUIRE(lol::test::run_until(h.io, [&] { return std::filesystem::exists(h.dir / "made"); }));
    // Nothing else waits, and HEAD is where it was before the call again: nobody finds it there.
    REQUIRE_FALSE(run("git switch -q main").is_error);
    REQUIRE(gate.say("\n"));
    REQUIRE(lol::test::run_until(h.io, [&] { return h.tasks.running() == 0; }));
    const auto told = run("echo next");
    INFO(told.content);
    CHECK(told.is_error);
    CHECK(told.content.contains("bg_1"));
    CHECK(told.content.contains("- a:1: "));
    CHECK_FALSE(told.content.contains(key));
    CHECK_FALSE(told.content.contains("\nnext"));
    CHECK_FALSE(run("echo next").is_error); // told once
}

TEST_CASE("a commit with a key is held back from a push for as long as a branch has it",
          "[tools][bash]") {
    lol::test::ToolHarness h;
    const std::string key = std::string("sk-or-v1-") + "a83b5c71d9e24f6a8b0c2d4e6f80a1b3";
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    const auto bash = bash_tool();
    const auto run = [&](const std::string& line) { return h.call(bash, cmd(line)); };
    const auto held = [&run](const std::string& push) {
        const auto r = run(push);
        INFO(r.content);
        CHECK(r.is_error);
        return r.content.starts_with("not run") && r.content.contains("- a:1: ");
    };
    REQUIRE_FALSE(run("git init -q --bare r.git && git init -q -b main w && cd w && echo a > a && "
                      "git add a && git remote add origin ../r.git")
                      .is_error);
    REQUIRE_FALSE(run(id + " commit -qm base").is_error);
    const std::string keyed = "echo 'K=" + key + "' > a; " + id + " commit -qam keyed";
    const auto told = run(keyed);
    REQUIRE(told.is_error);
    CHECK(held("git push -q origin main"));
    CHECK(held("git -C . push -q origin main"));
    CHECK_FALSE(run("git log --oneline --grep push").is_error); // everything else runs
    // Taken out by a later commit, it is still in what a push sends.
    REQUIRE_FALSE(run("echo a > a && git add a && " + id + " commit -qm fixed").is_error);
    CHECK(held("git push -q origin main"));
    // On another branch alone, too.
    REQUIRE_FALSE(run("git branch keep && git reset -q --hard HEAD~2").is_error);
    CHECK(held("git push -q origin keep"));
    REQUIRE_FALSE(run("git branch -qD keep").is_error);
    const auto pushed = run("git push -q origin main");
    INFO(pushed.content);
    CHECK_FALSE(pushed.is_error);
    // Nor does one that is purged.
    REQUIRE(run(keyed).is_error);
    REQUIRE_FALSE(run("git reset -q --hard HEAD~1 && git reflog expire --expire=now --all && git "
                      "gc -q --prune=now")
                      .is_error);
    CHECK_FALSE(run("git push -q origin main").is_error);
    // What is on the remote already holds nothing back.
    REQUIRE(run(keyed).is_error);
    REQUIRE_FALSE(run("echo 'git push -q origin main' > ../p.sh; sh ../p.sh").is_error);
    CHECK_FALSE(run("git push -q origin main").is_error);
}

TEST_CASE("a push waits for a call beside it that commits", "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    const std::string key = std::string("sk-or-v1-") + "a83b5c71d9e24f6a8b0c2d4e6f80a1b3";
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    const auto bash = bash_tool();
    REQUIRE_FALSE(h.call(bash, cmd("git init -q -b main && echo a > a && git add a")).is_error);
    REQUIRE_FALSE(h.call(bash, cmd(id + " commit -qm base")).is_error);
    lol::test::TalkPipe gate(h.dir);
    const auto commits = h.start(bash,
                                 cmd(std::format("echo > up; read -r _ < '{}'; echo 'K={}' > a; "
                                                 "{} commit -qam keyed",
                                                 gate.path(),
                                                 key,
                                                 id)));
    REQUIRE(lol::test::run_until(h.io, [&] { return std::filesystem::exists(h.dir / "up"); }));
    const auto pushes = h.start(bash, cmd("git push"));
    CHECK_FALSE(h.call(bash, cmd("echo beside")).is_error);
    CHECK_FALSE(pushes->done());
    REQUIRE(gate.say("\n"));
    REQUIRE(lol::test::run_until(h.io, [&] { return commits->done() && pushes->done(); }));
    const auto told = commits->result.get();
    INFO(told.content);
    CHECK(told.content.contains("- a:1: "));
    const auto refused = pushes->result.get();
    INFO(refused.content);
    CHECK(refused.content.starts_with("not run"));
    CHECK(refused.content.contains("- a:1: "));
}

TEST_CASE("what a call commits unread does not get beside a push that still runs",
          "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    const auto bash = bash_tool();
    REQUIRE_FALSE(h.call(bash, cmd("git init -q -b main && echo a > a && git add a")).is_error);
    REQUIRE_FALSE(h.call(bash, cmd(id + " commit -qm base && mkdir sub")).is_error);
    REQUIRE_FALSE(h.call(bash, cmd("git worktree add -q wt && git init -q other")).is_error);
    lol::test::TalkPipe gate(h.dir);
    const auto pushes = h.start(
        bash, cmd(std::format("echo > up; read -r _ < '{}'; git push -q . main:out", gate.path())));
    REQUIRE(lol::test::run_until(h.io, [&] { return std::filesystem::exists(h.dir / "up"); }));
    const auto unread = cmd("printf b > a; " + id + " commit -qam made");
    for (const auto& elsewhere : {std::string(),
                                  std::string("cd sub && "),
                                  std::string("cd wt && "), // its branches are the same ones
                                  std::string("cd other && ")}) {
        const auto refused =
            h.call(bash, cmd(elsewhere + "printf b > b; git add b; " + id + " commit -qam made"));
        INFO(refused.content);
        CHECK(refused.content.contains("still runs with a `git push` in it") ==
              (elsewhere != "cd other && ")); // a repository of its own
    }
    CHECK_FALSE(h.call(bash, cmd("cd .. && printf c > a")).is_error);
    CHECK_FALSE(h.call(bash, cmd(id + " commit -qam own")).is_error); // read before it is made
    REQUIRE(gate.say("\n"));
    REQUIRE(lol::test::run_until(h.io, [&] { return pushes->done(); }));
    CHECK_FALSE(h.call(bash, unread).is_error);
    // Where a push goes from may be known to the shell alone: then it may be any repository.
    const auto somewhere = h.start(
        bash,
        cmd(std::format("d=.; cd \"$d\"; echo > up2; read -r _ < '{}'; git push -q . main:out",
                        gate.path())));
    REQUIRE(lol::test::run_until(h.io, [&] { return std::filesystem::exists(h.dir / "up2"); }));
    const auto other = h.call(bash, cmd("cd other && printf d > b; " + id + " commit -qam made"));
    INFO(other.content);
    CHECK(other.content.contains("still runs with a `git push` in it"));
    REQUIRE(gate.say("\n"));
    REQUIRE(lol::test::run_until(h.io, [&] { return somewhere->done(); }));
}

TEST_CASE("a commit of a call that was cancelled is scanned at the next one",
          "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    const std::string key = std::string("sk-or-v1-") + "a83b5c71d9e24f6a8b0c2d4e6f80a1b3";
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    const auto bash = bash_tool();
    REQUIRE_FALSE(h.call(bash, cmd("git init -q -b main && echo a > a && git add a")).is_error);
    REQUIRE_FALSE(h.call(bash, cmd(id + " commit -qm base")).is_error);
    auto ctx = h.ctx();
    const auto args =
        cmd("echo 'K=" + key + "' > a; " + id + " commit -qam keyed; echo > made; sleep 300");
    asio::cancellation_signal cancel;
    bool done = false;
    asio::co_spawn(
        h.io,
        bash.run(args, ctx),
        asio::bind_cancellation_slot(
            cancel.slot(), [&](const std::exception_ptr&, const ToolResult&) { done = true; }));
    REQUIRE(lol::test::run_until(h.io, [&] { return std::filesystem::exists(h.dir / "made"); }));
    cancel.emit(asio::cancellation_type::terminal);
    REQUIRE(lol::test::run_until(h.io, [&] { return done; }));
    bool told = false; // once
    lol::test::run_until(h.io, [&] {
        told = told || h.call(bash, cmd("echo next")).content.contains("- a:1: ");
        return told;
    });
    CHECK(told);
}

TEST_CASE("a commit that a stopped rebase set aside is found without a reflog", "[tools][bash]") {
    lol::test::ToolHarness h;
    const std::string key = std::string("sk-or-v1-") + "a83b5c71d9e24f6a8b0c2d4e6f80a1b3";
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    const auto run = [&h](const std::string& line) { return h.call(bash_tool(), cmd(line)); };
    for (const auto& step :
         {std::string("mkdir theirs && cd theirs && git init -q && echo a > a && git add a"),
          id + " commit -qm base",
          std::string("git clone -q -c core.logAllRefUpdates=false -c pull.rebase=true . ../mine "
                      "&& echo b > a"),
          id + " commit -qam theirs"}) {
        REQUIRE_FALSE(run(step).is_error);
    }
    REQUIRE_FALSE(std::filesystem::exists(h.dir / "mine/.git/logs"));
    const auto r =
        run("cd ../mine && echo 'K=" + key + "' > a && " + id + " commit -qam mine; git pull -q");
    INFO(r.content);
    CHECK(r.content.contains("this call committed secrets:\n- a:1: "));
    CHECK(r.content.contains("it is on ORIG_HEAD"));
}

TEST_CASE("a commit after a reset is read against where the reset went", "[tools][bash]") {
    lol::test::ToolHarness h;
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    const auto run = [&h](const std::string& line) { return h.call(bash_tool(), cmd(line)); };
    for (const auto& step :
         {std::string("git init -q -b main && echo a > a && git add a"),
          id + " commit -qm base",
          std::string("git switch -qc feature && echo b > a"),
          id + " commit -qam ahead",
          std::string("echo 'K=sk-or-v1-") + "a83b5c71d9e24f6a8b0c2d4e6f80a1b3' > k.txt"}) {
        REQUIRE_FALSE(run(step).is_error);
    }
    const auto before = revs(h, "HEAD main");
    const std::string squash = "git reset -q --soft main && " + id + " commit -qm squashed";
    const auto r = run(squash + " && git push");
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.contains("\n  2. git push"));
    CHECK(revs(h, "HEAD main") == before);
    // Without the push it runs, and the commit is read against main: a key of an earlier commit
    // of the branch is in it.
    REQUIRE_FALSE(
        run("echo 'git add k.txt && " + id + " commit -qm keyed' > ../c.sh; sh ../c.sh").is_error);
    const auto made = run(squash);
    INFO(made.content);
    CHECK(made.is_error);
    CHECK(made.content.contains("k.txt:1"));
    // It does not stand on what HEAD was: no command is offered that could go one too far.
    CHECK(made.content.contains("take that commit back"));
    CHECK_FALSE(made.content.contains("reset --soft"));
}

TEST_CASE("a message too long to read whole is said to be unread", "[tools][bash]") {
    lol::test::ToolHarness h;
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git init -q && echo a > a && git add a")).is_error);
    std::ofstream(h.dir / "big.txt") << "x\n\n" << std::string((1UZ << 20U) + 100, 'x') << "\n";
    const auto r =
        h.call(bash_tool(), cmd("cp big.txt m.txt && " + id + " commit -qF m.txt && echo made"));
    INFO(r.content.substr(0, 400));
    CHECK(r.is_error);
    CHECK(r.content.contains("could not check what this call committed (its message: "));
    CHECK(r.content.contains("`git push` waits"));
}

TEST_CASE("a commit after a `cd` that failed is scanned where it ran", "[tools][bash]") {
    lol::test::ToolHarness h;
    const std::string key = std::string("sk-or-v1-") + "a83b5c71d9e24f6a8b0c2d4e6f80a1b3";
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git init -q && echo safe > c.txt")).is_error);
    const auto r = h.call(bash_tool(),
                          cmd("cd missing; echo 'K=" + key +
                              "' > c.txt; git add c.txt; git -c user.name=t -c "
                              "user.email=t@example.com commit -qm x"));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.contains("c.txt:1"));
    CHECK(r.content.contains("git update-ref -d HEAD"));
}

TEST_CASE("commits a call pulls in are not told as its own", "[tools][bash]") {
    lol::test::ToolHarness h;
    const std::string key = std::string("sk-or-v1-") + "a83b5c71d9e24f6a8b0c2d4e6f80a1b3";
    const std::string id = "git -c user.name=t -c user.email=t@example.com";
    const auto run = [&h](const std::string& line) { return h.call(bash_tool(), cmd(line)); };
    const std::array<std::string, 4> steps{"mkdir theirs && cd theirs && git init -q && echo a > a",
                                           "git add a && " + id + " commit -qm base",
                                           "git clone -q . ../mine && echo 'K=" + key +
                                               "' > old.txt",
                                           "git add old.txt"};
    for (const auto& step : steps) {
        const auto made = run(step);
        INFO(made.content);
        REQUIRE_FALSE(made.is_error);
    }
    // Theirs, made last week with another tool.
    const std::string old = "cd '" + (h.dir / "theirs").string() +
                            "' && GIT_COMMITTER_DATE='2026-01-02T03:04:05Z' " + id +
                            " commit -qm old";
    REQUIRE(std::system(old.c_str()) == 0); // NOLINT(concurrency-mt-unsafe)
    const auto r =
        run("cd ../mine && git pull -q --ff-only && echo b >> a && " + id + " commit -qam mine");
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(run("git log --format=%s").content.contains("old"));
    CHECK(run("git log --format=%s").content.contains("mine"));
}

TEST_CASE("a key staged in the same call as its commit is refused, no commit made",
          "[tools][bash]") {
    lol::test::ToolHarness h;
    REQUIRE_FALSE(h.call(bash_tool(),
                         cmd(std::string("git init -q && echo 'K=sk-or-v1-") +
                             "a83b5c71d9e24f6a8b0c2d4e6f80a1b3' > key.txt"))
                      .is_error);
    const auto r = h.call(bash_tool(), cmd("git add key.txt && git commit -m 'first one'"));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.contains("key.txt:1"));
    CHECK(h.call(bash_tool(), cmd("git rev-parse -q --verify HEAD")).is_error);
    CHECK(h.call(bash_tool(), cmd("git status --porcelain")).content.contains("?? key.txt"));
}

TEST_CASE("a commit after a `cd` to a missing directory is refused, not run where it is",
          "[tools][bash]") {
    lol::test::ToolHarness h;
    REQUIRE_FALSE(
        h.call(bash_tool(), cmd("git init -q && printf 'A=1\\n' > .env && git add -f .env"))
            .is_error);
    const auto r = h.call(bash_tool(), cmd("cd missing; git commit -m update"));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.find("is not a directory") != std::string::npos);
    CHECK(h.call(bash_tool(), cmd("git rev-parse -q --verify HEAD")).is_error);
}

TEST_CASE("`git commit --include` with a credential staged in another file is refused",
          "[tools][bash]") {
    lol::test::ToolHarness h;
    const std::string id = "-c user.name=t -c user.email=t@example.com";
    REQUIRE_FALSE(
        h.call(bash_tool(), cmd("git init -q && echo safe > a.txt && echo b > b.txt && git add ."))
            .is_error);
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git " + id + " commit -qm base")).is_error);
    // the key is staged in a.txt, then gone from its working copy; b.txt is the named path
    REQUIRE_FALSE(h.call(bash_tool(),
                         cmd(std::string("echo 'K=sk-or-v1-") +
                             "a83b5c71d9e24f6a8b0c2d4e6f80a1b3' > a.txt && git add a.txt && "
                             "echo safe > a.txt && echo b2 > b.txt"))
                      .is_error);
    const auto r = h.call(bash_tool(), cmd("git " + id + " commit -q --include b.txt -m x"));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.find("a.txt") != std::string::npos);
    CHECK(h.call(bash_tool(), cmd("git show HEAD:a.txt")).content.find("sk-or") ==
          std::string::npos); // nothing was committed
}

TEST_CASE("`git commit -a` refuses a credential still in the index; re-staging the fix clears it",
          "[tools][bash]") {
    lol::test::ToolHarness h;
    const std::string id = "-c user.name=t -c user.email=t@example.com";
    REQUIRE_FALSE(
        h.call(bash_tool(), cmd("git init -q && echo safe > c.txt && git add c.txt")).is_error);
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git " + id + " commit -qm base")).is_error);
    REQUIRE_FALSE(h.call(bash_tool(),
                         cmd(std::string("echo 'K=sk-or-v1-") +
                             "a83b5c71d9e24f6a8b0c2d4e6f80a1b3' > c.txt && git add c.txt && "
                             "echo fixed > c.txt"))
                      .is_error);
    // the index and the working tree are both scanned: the staged key counts
    CHECK(h.call(bash_tool(), cmd("git " + id + " commit -qam fix")).is_error);
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git add c.txt")).is_error);
    const auto r = h.call(bash_tool(), cmd("git " + id + " commit -qam fix"));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(h.call(bash_tool(), cmd("git show HEAD:c.txt")).content.find("fixed") !=
          std::string::npos);
}

TEST_CASE("a staged .env on an unborn branch stops `git commit -am`", "[tools][bash]") {
    lol::test::ToolHarness h;
    REQUIRE_FALSE(
        h.call(bash_tool(), cmd("git init -q && printf 'A=1\\n' > .env && git add -f .env"))
            .is_error);
    const auto r = h.call(bash_tool(), cmd("git commit -am init"));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.find(".env") != std::string::npos);
    CHECK(h.call(bash_tool(), cmd("git rev-parse -q --verify HEAD")).is_error);
}

TEST_CASE("the first commit of a SHA-256 repository is checked and runs", "[tools][bash]") {
    lol::test::ToolHarness h;
    REQUIRE_FALSE(h.call(bash_tool(),
                         cmd("git init -q --object-format=sha256 && git config user.name t && "
                             "git config user.email t@t.test && echo one > a.txt && git add a.txt"))
                      .is_error);
    const auto r = h.call(bash_tool(), cmd("git commit -qam first"));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK_FALSE(h.call(bash_tool(), cmd("git rev-parse -q --verify HEAD")).is_error);
}

TEST_CASE("`git -C other commit` scans the other repository's index", "[tools][bash]") {
    lol::test::ToolHarness h;
    REQUIRE_FALSE(h.call(bash_tool(),
                         cmd("mkdir other && cd other && git init -q && printf 'A=1\\n' > .env && "
                             "git add -f .env"))
                      .is_error);
    h.cwd = h.dir.path();
    const auto r = h.call(bash_tool(), cmd("git -C other commit -m init"));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.find(".env") != std::string::npos);
}

TEST_CASE("the hygiene guards run before the command", "[tools][bash]") {
    lol::test::ToolHarness h;
    auto r = h.call(bash_tool(), cmd("git stash"));
    CHECK(r.is_error);
    CHECK(r.content.find("stash") != std::string::npos);
}

TEST_CASE("heavy classification", "[tools][bash]") {
    const std::vector<std::string> gates{"bin/check"};
    CHECK(is_heavy("ctest --preset debug", {}));
    CHECK(is_heavy("npm test", {}));
    CHECK(is_heavy("cargo build --release", {}));
    CHECK(is_heavy("heavy bin/check", gates));
    CHECK_FALSE(is_heavy("ls -la", gates));
    CHECK_FALSE(is_heavy("git status", {}));
}

TEST_CASE("heavy: words in arguments never make a command heavy", "[tools][bash]") {
    for (const auto* light : {"grep -r test src",
                              "rg -n 'build' .",
                              "cat test/a.txt",
                              "echo make check",
                              "test -f build/x && echo yes",
                              "git log --grep test",
                              "find . -name '*test*'",
                              "cmake -S . -B build",
                              "cargo fmt",
                              "npm install"}) {
        INFO(light);
        CHECK(weigh(light, {}) == Weight::light);
    }
}

TEST_CASE("heavy: the program after launchers and read-only commands decides", "[tools][bash]") {
    struct Row {
        const char* command;
        Weight want;
    };

    for (const auto& r : std::vector<Row>{
             {.command = "make -j8", .want = Weight::heavy},
             {.command = "cd build && ninja", .want = Weight::heavy},
             {.command = "CI=1 timeout 10m pytest", .want = Weight::heavy},
             {.command = "uv run pytest tests/test_api.py", .want = Weight::small},
             {.command = "python -m pytest -k login", .want = Weight::small},
             {.command = "pytest tests/a.py tests/b.py", .want = Weight::heavy},
             {.command = "go test ./...", .want = Weight::heavy},
             {.command = "go test ./pkg/auth -run TestLogin", .want = Weight::small},
             {.command = "cargo test parser::tests::empty", .want = Weight::small},
             {.command = "npx jest src/a.test.ts", .want = Weight::small},
             {.command = "npm run typecheck", .want = Weight::heavy},
             {.command = "bun run dev", .want = Weight::light},
             {.command = "ctest --test-dir build -R walk", .want = Weight::small},
             // whole suites: a directory, a preset or an exclusion selects no single test
             {.command = "ctest --test-dir build", .want = Weight::heavy},
             {.command = "ctest --preset debug", .want = Weight::heavy},
             {.command = "ctest -E flaky", .want = Weight::heavy},
             {.command = "ctest --test-dir build -j 8 -E flaky", .want = Weight::heavy},
             {.command = "pytest -n 4 tests/test_api.py", .want = Weight::small},
             {.command = "bin/test -R grep", .want = Weight::small},
             {.command = "./scripts/build.sh", .want = Weight::heavy},
             {.command = "cmake --build build", .want = Weight::heavy},
             {.command = "ls && cargo build", .want = Weight::heavy},
         }) {
        INFO(r.command);
        CHECK(weigh(r.command, {}) == r.want);
    }
}

TEST_CASE("`grep -r test` runs at once, a single-file test takes the small pool", "[tools][bash]") {
    // A gate that records which pool each call asked for and never blocks.
    struct Recorder final : HeavyGate {
        std::vector<std::string> asked;

        boost::asio::awaitable<std::expected<std::unique_ptr<HeavyLease>, std::string>>
        acquire(std::string) override {
            asked.emplace_back("heavy");
            co_return std::make_unique<HeavyLease>();
        }

        boost::asio::awaitable<std::expected<std::unique_ptr<HeavyLease>, std::string>>
        acquire_small(std::string) override {
            asked.emplace_back("small");
            co_return std::make_unique<HeavyLease>();
        }
    } gate;

    lol::test::ToolHarness h;
    h.services.heavy = &gate;
    CHECK_FALSE(h.call(bash_tool(), cmd("grep -r test . || true")).is_error);
    CHECK(gate.asked.empty());
    CHECK_FALSE(h.call(bash_tool(), cmd("true pytest; echo x > t.py; true")).is_error);
    CHECK(gate.asked.empty());
    (void)h.call(bash_tool(), cmd("pytest t.py >/dev/null 2>&1 || true"));
    (void)h.call(bash_tool(), cmd("make -q nothing >/dev/null 2>&1 || true"));
    CHECK(gate.asked == std::vector<std::string>{"small", "heavy"});
}

TEST_CASE("bash: the time in the heavy queue is told apart from the command's", "[tools][bash]") {
    // AL9: the run's watchdog took a wait for a heavy slot for work that went nowhere.
    struct Queue final : HeavyGate {
        boost::asio::awaitable<std::expected<std::unique_ptr<HeavyLease>, std::string>>
        acquire(std::string) override {
            asio::steady_timer turn(co_await asio::this_coro::executor, milliseconds(20));
            co_await turn.async_wait(asio::use_awaitable);
            co_return std::make_unique<HeavyLease>();
        }

        boost::asio::awaitable<std::expected<std::unique_ptr<HeavyLease>, std::string>>
        acquire_small(std::string label) override {
            return acquire(std::move(label));
        }
    } gate;

    lol::test::ToolHarness h;
    h.services.heavy = &gate;
    CHECK(h.call(bash_tool(), cmd("make -q nothing >/dev/null 2>&1 || true")).waited >=
          milliseconds(20));
    CHECK(h.call(bash_tool(), cmd("true")).waited == milliseconds(0));
}

TEST_CASE("a staged diff over 8 MiB is scanned whole, not refused", "[tools][bash][slow]") {
    lol::test::ToolHarness h;
    const std::string id = "-c user.name=t -c user.email=t@example.com";
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git init -q")).is_error);
    // Just past 8 MiB of text, the key on its last line: the old 8 MiB cap refused before reading
    // it
    REQUIRE_FALSE(
        h.call(bash_tool(),
               cmd("seq -f 'line %.0f of filler text to make a large commit ok' 1 162000 > "
                   "big.txt && echo 'K=sk-or-v1-a83b5c71d9e24f6a8b0c2d4e6f80a1b3' >> "
                   "big.txt && git add big.txt && test $(stat -c %s big.txt) -gt "
                   "8388608"))
            .is_error);
    const auto r = h.call(bash_tool(), cmd("git " + id + " commit -qm big"));
    INFO(r.content.substr(0, 400));
    CHECK(r.is_error);
    CHECK(r.content.find("big.txt:162001") != std::string::npos);
    CHECK(r.content.find("too large") == std::string::npos);
    // the fix stages and commits
    REQUIRE_FALSE(h.call(bash_tool(), cmd("sed -i '$d' big.txt && git add big.txt")).is_error);
    CHECK_FALSE(h.call(bash_tool(), cmd("git " + id + " commit -qm big")).is_error);
}

TEST_CASE("a reset the user asked for keeps their staged version as well as the edited one",
          "[tools][bash]") {
    // kept/ copies the working file; the index's version, staged and edited again since, would be
    // lost to `git reset --hard` without a commit of its own.
    lol::test::ToolHarness h;
    const std::string id = "-c user.name=t -c user.email=t@example.com";
    REQUIRE_FALSE(
        h.call(bash_tool(), cmd("git init -q && echo base > c.txt && git add c.txt")).is_error);
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git " + id + " commit -qm base")).is_error);
    REQUIRE_FALSE(
        h.call(bash_tool(), cmd("echo staged > c.txt && git add c.txt && echo edited > c.txt"))
            .is_error);
    auto work = std::make_shared<lol::guards::UserWork>();
    work->root = std::filesystem::canonical(h.dir.path());
    work->files = {{.path = "c.txt", .hash = 1, .untracked = false}};
    work->asked = {"discard my changes"};
    work->asked_all = true;
    h.services.user_work = [work] { return work; };
    const auto r = h.call(bash_tool(), cmd("git reset -q --hard"));
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.contains("kept a copy of the user's c.txt"));
    const auto at = r.content.find("git stash apply --index ");
    REQUIRE(at != std::string::npos);
    const auto sha = r.content.substr(at + 24, 40);
    h.services.user_work = nullptr;
    CHECK(h.call(bash_tool(), cmd("git show " + sha + "^2:c.txt")).content.contains("staged"));
    CHECK(h.call(bash_tool(), cmd("git show " + sha + ":c.txt")).content.contains("edited"));
    CHECK(h.call(bash_tool(), cmd("git for-each-ref refs/lol/kept")).content.contains(sha));
    CHECK(h.call(bash_tool(), cmd("git stash list")).content.find("stash@") ==
          std::string::npos); // the stack is untouched
}

TEST_CASE("a loss the user asked for on an unborn branch keeps their staged version first",
          "[tools][bash]") {
    // `git stash create` fails without HEAD; that was taken for "nothing to keep", so `git rm -f`
    // took the staged version of a new file with the edited one.
    lol::test::ToolHarness h;
    REQUIRE_FALSE(h.call(bash_tool(),
                         cmd("git init -q && echo staged > n.txt && git add n.txt && "
                             "echo edited > n.txt"))
                      .is_error);
    auto work = std::make_shared<lol::guards::UserWork>();
    work->root = std::filesystem::canonical(h.dir.path());
    work->files = {{.path = "n.txt", .hash = 1, .untracked = false}};
    work->asked = {"remove n.txt"};
    work->asked_all = true;
    h.services.user_work = [work] { return work; };
    const auto r = h.call(bash_tool(), cmd("git rm -qf n.txt"));
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    const auto at = r.content.find("git read-tree ");
    REQUIRE(at != std::string::npos);
    const auto sha = r.content.substr(at + 14, 40);
    h.services.user_work = nullptr;
    CHECK(h.call(bash_tool(), cmd("git show " + sha + ":n.txt")).content.contains("staged"));
    CHECK(h.call(bash_tool(), cmd("git for-each-ref refs/lol/kept")).content.contains(sha));
}
