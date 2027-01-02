#include "lol/config/scrub.hpp"
#include "lol/guards/guards.hpp"
#include "lol/os/process.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/git_stop.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/tasks.hpp"

#include "support/fake_key.hpp"
#include "support/tools_fakes.hpp"
#include "support/tools_small_fakes.hpp"
#include <unistd.h>

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/system/system_error.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <future>
#include <iterator>
#include <latch>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <stop_token>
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
    return lol::os::start_time(pid).has_value(); // a zombie still answers kill(0): it has none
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
    auto r = h.call(bash_tool(), cmd("echo pid=$(ps -o pgid= -p $$ | tr -d ' ')"));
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
                    cmd("echo prompt=$GIT_TERMINAL_PROMPT key=${ANTHROPIC_API_KEY:-none} "
                        "mine=${LOL_TEST_PROVIDER_KEY:-none} call=$LOL_TOOL_CALL_ID"));
    CHECK(r.content.find("prompt=0 key=none mine=none call=call_") != std::string::npos);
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
    put(h.dir, "test.sh", "echo one; echo two; exit 3\n");
    CHECK(output_of("bash -euo pipefail test.sh | tail -1") ==
          "exit=0\ntwo\n[exit codes of the pipe: 3 0]");
    std::filesystem::permissions(put(h.dir, "python3", "#!/bin/sh\necho one\necho two\nexit 3\n"),
                                 std::filesystem::perms::owner_all);
    CHECK(output_of("PATH=.:$PATH; python3 -O tests/run.py | tail -1") ==
          "exit=0\ntwo\n[exit codes of the pipe: 3 0]");
    CHECK(output_of("cd . && IFS=, && ./check.sh | tail -1 | cat") ==
          "exit=0\ntwo\n[exit codes of the pipe: 3 0 0]");
    CHECK(output_of("./check.sh | tail -1; exit 4") ==
          "exit=4\ntwo\n[exit codes of the pipe: 3 0]");
    // Written by a here-document and run on one line, the usual way to try a new test.
    CHECK(output_of("cat > in.txt <<'EOF'\nx\nEOF\n./check.sh < in.txt | tail -1") ==
          "exit=0\ntwo\n[exit codes of the pipe: 3 0]");
    CHECK(output_of("cat <<<$((1<<3)) > in.txt; ./check.sh | tail -1") ==
          "exit=0\ntwo\n[exit codes of the pipe: 3 0]");
    CHECK(output_of("./check.sh | tail -1; cat <<EOF\nno end").ends_with("two\nno end"));
    // The shell joins the last two lines, so this one has no end either.
    CHECK(output_of("./check.sh | tail -1; cat <<EOF\nno \\\nEOF").ends_with("two\nno EOF"));
    CHECK(output_of("cat <<'EOF' > in.txt\nx \\\nEOF\n./check.sh | tail -1") ==
          "exit=0\ntwo\n[exit codes of the pipe: 3 0]");
    CHECK(output_of("./check.sh | tail -1 # seen \\") == "exit=0\ntwo"); // never a broken line
    CHECK(output_of("./check.sh") == "exit=3\none\ntwo"); // no pipe: its own code says it
    CHECK(output_of("false | echo hi") == "exit=0\nhi");  // no check: no word about it
}

TEST_CASE("bash: a check with more commands behind it says how it ended, too", "[tools][bash]") {
    // Seen in 10 of 33 runs of a suite: `npx jest | tail; git status`. The report then had it as
    // `unknown`, under a green run.
    lol::test::ToolHarness h;
    h.services.bash.gate_commands = {"./check.sh"};
    std::filesystem::permissions(put(h.dir, "check.sh", "#!/bin/sh\necho one\nexit ${1:-3}\n"),
                                 std::filesystem::perms::owner_all);
    const auto said = [&h](std::string c) {
        const auto r = h.call(bash_tool(), cmd(std::move(c)));
        INFO(r.content);
        CHECK(r.content.starts_with("exit=0 ("));
        const auto at = r.content.rfind("[exit codes");
        return at == r.content.npos ? std::string("nothing") : r.content.substr(at);
    };
    CHECK(said("./check.sh 2>&1 | tail -1; true") == "[exit codes: check.sh 3 | tail 0; true 0]");
    CHECK(said("./check.sh || true") == "[exit codes: check.sh 3 || true 0]");
    // The repo's own gate, whatever it is called.
    std::filesystem::copy_file(h.dir / "check.sh", h.dir / "gate");
    h.services.bash.gate_commands = {"./gate"};
    CHECK(said("./gate | tail -1; true") == "[exit codes: gate 3 | tail 0; true 0]");
    CHECK(said("X=1 ./check.sh 0 | cat && A=2; false\ncat <<'EOF' | cat # both\nx; y\nEOF") ==
          "[exit codes: check.sh 0 | cat 0 && A= 0; false 1; cat 0 | cat 0]");
    // What did not run says so, whatever stands around it.
    CHECK(said("false && ./check.sh | cat || true; ./check.sh 0; ls | cat | cat; true") ==
          "[exit codes: false 1 && check.sh - | cat - || true 0; check.sh 0; ls 0 | cat 0 | cat 0; "
          "true 0]");
    CHECK(said("[ a = b ] && ./check.sh; true") == "[exit codes: [ 1 && check.sh -; true 0]");
    CHECK(said("set -o pipefail; IFS=0; ./check.sh | cat || true; true") ==
          "[exit codes: set 0; IFS= 0; check.sh 3 | cat 0 || true 0; true 0]");
    // The next command still reads the codes of the pipe itself.
    const auto own = h.call(bash_tool(), cmd("./check.sh | cat; echo \"${PIPESTATUS[0]}\"; true"));
    CAPTURE(own.content);
    const bool old_bash =
        h.call(bash_tool(), cmd("echo \"${BASH_VERSINFO[0]}\"")).content.ends_with("\n3");
    CHECK(own.content.ends_with(old_bash
                                    ? "\n3" // macOS's own: only by leaving the line alone
                                    : "\n3\n[exit codes: check.sh 3 | cat 0; echo 0; true 0]"));
    // A cd still lasts, and the line's own code is the line's.
    std::filesystem::create_directories(h.dir / "sub");
    const auto red = h.call(bash_tool(), cmd("./check.sh; cd sub; false"));
    CHECK(red.content.starts_with("exit=1 ("));
    CHECK(red.content.contains("[exit codes: check.sh 3; cd 0; false 1]\n[cwd is now "));
    CHECK(h.cwd.filename() == "sub");
    (void)h.call(bash_tool(), cmd("cd .."));
    // Stopped by `set -e`, the rest never ran.
    CHECK(h.call(bash_tool(), cmd("set -e; ./check.sh 0; ./check.sh; true"))
              .content.ends_with("[exit codes: set 0; check.sh 0; check.sh 3; true -]"));
    // Nothing hidden, no check, or a line whose commands nobody can count before it runs. Read as
    // two commands, a `[[ a && b ]]` moved every code by one: `check.sh 0` for a check that failed.
    for (const auto* const quiet : {"cd . && ./check.sh 0",
                                    "true; ./check.sh 0",
                                    "false; true",
                                    "for i in 1 2; do ./check.sh; done; true",
                                    "(./check.sh; true); true",
                                    "f() { ./check.sh; }; f; true",
                                    "eval './check.sh; true'; true",
                                    "./check.sh & wait",
                                    "[[ -n \"$HOME\" && -d . ]]; ./check.sh; ls -d .",
                                    "./check.sh; [[ -z \"$HOME\" || -d . ]]; true",
                                    "(( 1 && 1 )); ./check.sh; true",
                                    "case a in a|b) ./check.sh;; esac; true",
                                    "if ./check.sh; then true; fi; true",
                                    "{ ./check.sh; true; }; true",
                                    "./check.sh > >(cat); true",
                                    "! ./check.sh; true",
                                    "command eval './check.sh; true'; true",
                                    "exec > run.log; ./check.sh; true",
                                    "exec > run.log; true; ./check.sh | cat",
                                    "set -a; ./check.sh; true",
                                    "echo ': x' > env.sh; . ./env.sh; ./check.sh; true",
                                    "C=./check.sh; $C; ./check.sh; true",
                                    "echo $(./check.sh; true); true"}) {
        CAPTURE(quiet);
        CHECK(said(quiet) == "nothing");
    }
    CHECK(slurp(h.dir, "run.log") == "one\n"); // the row was a line of the user's file
}

TEST_CASE("bash: what may be a check that lol does not know says how it ended, too",
          "[tools][bash]") {
    // `dart test | tail -1` was red and read as `exit=0`, without a word: no list knows every
    // runner, and agents pipe into tail all the time.
    lol::test::ToolHarness h;
    std::filesystem::permissions(
        put(h.dir, "zspec", "#!/bin/sh\necho one\necho 1 failed\nexit ${1:-3}\n"),
        std::filesystem::perms::owner_all);
    const auto said = [&h](std::string c) {
        const auto r = h.call(bash_tool(), cmd(std::move(c)));
        const auto at = r.content.rfind("[exit codes");
        return at == r.content.npos ? std::string("nothing") : r.content.substr(at);
    };
    CHECK(said("./zspec | tail -1") == "[exit codes of the pipe: 3 0]");
    CHECK(said("./zspec 2>&1 | grep -i fail") == "[exit codes of the pipe: 3 0]");
    CHECK(said("{ ./zspec; } 2>&1 | tail -1") == "[exit codes of the pipe: 3 0]");
    CHECK(said("./zspec > out.txt; tail -3 out.txt") == "[exit codes: zspec 3; tail 0]");
    CHECK(said("./zspec 0 | tail -1; git --version") == "[exit codes: zspec 0 | tail 0; git 0]");
    CHECK(said("X=1 timeout 9 ./zspec || echo red") == "[exit codes: zspec 3 || echo 0]");
    // Nothing that only looks, moves or talks; and nothing is hidden where the line's code tells.
    for (const auto* const quiet : {"ls | tail -1",
                                    "cat zspec | grep one | wc -l",
                                    "cd . && git --version | head -1",
                                    "echo a > b; cat b",
                                    "./zspec",
                                    "cd . && ./zspec",
                                    "./zspec --help | head -1",
                                    "for i in 1 2; do echo $i; done | tail -1"}) {
        CAPTURE(quiet);
        CHECK(said(quiet) == "nothing");
    }
}

TEST_CASE("bash: a line runs as written beside the row of its codes", "[tools][bash]") {
    // `mkdir -p build && cd $_` went to a directory named 0, and a `readonly i` printed an error at
    // every command behind it.
    lol::test::ToolHarness h;
    h.services.bash.gate_commands = {"./check.sh"};
    std::filesystem::permissions(put(h.dir, "check.sh", "#!/bin/sh\nexit 3\n"),
                                 std::filesystem::perms::owner_all);
    const auto [line, printed] = GENERATE(table<std::string, std::string>({
        {"mkdir -p a/b && cd $_ && pwd | tail -c 5 && cd ../..; ./check.sh; true",
         "/a/b\n[exit codes: mkdir 0 && cd 0 && pwd 0 | tail 0 && cd 0; check.sh 3; true 0]"},
        {"echo one two; echo \"$_\"; ./check.sh; true",
         "one two\ntwo\n[exit codes: echo 0; echo 0; check.sh 3; true 0]"},
        {"readonly i=1 r=2 o=3; ./check.sh; echo $i$r$o",
         "123\n[exit codes: readonly 0; check.sh 3; echo 0]"},
        {"./check.sh; env | grep -c __lol; true",
         "0\n[exit codes: check.sh 3; env 0 | grep 1; true 0]"},
    }));
    CAPTURE(line);
    const auto r = h.call(bash_tool(), cmd(line));
    CHECK(r.content.substr(r.content.find('\n') + 1) == printed);
    // What the first command finds in `$_` is what it finds without a row.
    const auto first = [&h](std::string_view then) {
        const auto said = h.call(bash_tool(), cmd(std::format("echo \"<$_>\"; {}", then)));
        return said.content.substr(said.content.find('<'),
                                   said.content.find('>') - said.content.find('<'));
    };
    CHECK(first("./check.sh; true") == first("true; true"));
}

TEST_CASE("bash: no pkill -f or pgrep -f finds the line it stands in", "[tools][bash]") {
    // `pkill -f "notes.web --port 876"; …` ended its own shell with exit 143, four times in 19
    // runs.
    lol::test::ToolHarness h;
    const auto pattern = std::format("lol-test-{} --port", ::getpid());
    const auto r = h.call(bash_tool(),
                          cmd(std::format("pkill -f '{0}'; pgrep -f '{0}' || echo none; env | "
                                          "grep -c LOL_RUN; nocommand",
                                          pattern)));
    INFO(r.content);
    CHECK(r.content.starts_with("exit=127 (")); // it took over 100 ms: said, and no matter here
    CHECK(r.content.contains("\nnone\n0\n"));
#if defined(__APPLE__)
    CHECK(r.content.contains("nocommand: command not found")); // its bash 3.2 counts from one less
#else
    CHECK(r.content.contains("line 2: nocommand: command not found")); // as `bash -c` counts
#endif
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
    // Inside the repo a cd stays, and only the call that moved says so: `cd docs && ls`, and the
    // `make test` of the next call found no Makefile.
    const auto moved = h.call(bash_tool(), cmd("cd sub; echo ok"));
    CHECK(moved.content.ends_with("\nok\n[cwd is now " + (h.dir / "sub").string() +
                                  ", for the later calls too]"));
    CHECK(h.cwd.filename() == "sub");
    CHECK_FALSE(h.call(bash_tool(), cmd("cd ../sub && cd .")).content.contains("cwd"));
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

TEST_CASE("the kill of a silent watch mode says how to run it once", "[tools][bash]") {
    // The job sees the line lol builds around the command; the hint reads the command itself.
    lol::test::ToolHarness h;
    h.services.bash.default_silence = milliseconds(300);
    const auto r = h.call(bash_tool(), cmd("sleep 600; : jest --watch"));
    INFO(r.content);
    CHECK(r.content.contains("[killed by lol: silence"));
    CHECK(r.content.contains("without its --watch flag"));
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

TEST_CASE("a leftover that makes a group of its own only after the command has exited is stopped",
          "[tools][bash]") {
    // `timeout 600 npm run dev & echo started`: the shell was gone before `timeout` ran, and the
    // server outlived the call, then lol. Here the one that makes the group says that it runs,
    // waits for the shell's end, is deaf to the SIGTERM that comes then, and leaves once it is
    // made.
    lol::test::ToolHarness h;
    h.services.bash.kill_grace = std::chrono::seconds(2);
    const auto late = h.dir / "late";
    std::filesystem::permissions(put(h.dir,
                                     "late.sh",
                                     "#!/bin/bash\ntrap '' TERM\necho pid=$$ >late\necho >runs\n"
                                     "while kill -0 \"$1\" 2>/dev/null; do :; done\n"
                                     "set -m\nsleep 30 &\necho pid=$! >>late\n"),
                                 std::filesystem::perms::owner_all);
    const auto r = h.call(bash_tool(),
                          cmd("mkfifo runs; ./late.sh $$ >/dev/null 2>&1 & read -r _ <runs; "
                              "echo started"));
    INFO(r.content);
    CHECK(r.content.contains("started"));
    std::ifstream in(late);
    const std::string said{std::istreambuf_iterator<char>(in), {}};
    INFO(said);
    const auto left = pids_in(said);
    CHECK(left.size() == 2); // the one that made the group, and who is in it
    const bool dead = all_dead(left);
    CHECK(dead);
    for (const auto pid : left) {
        if (!dead) {
            ::kill(pid, SIGKILL);
        }
    }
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
    auto before = lol::os::processes();
    std::erase_if(before, [&](const auto& p) { return p.second.pgrp != pgid; });
    cancel.emit(asio::cancellation_type::terminal);
    REQUIRE(lol::test::run_until(h.io, [&] { return done; }));
    // The kill ladder runs on the io_context after the cancelled call returns: run it (no other
    // action) and every process of the call must be gone and reaped within the grace.
    const auto leftovers = [&] {
        std::vector<pid_t> out;
#if defined(__linux__)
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
#else // macOS shows nobody another process's environment: those that were in the group
        for (const auto& [pid, process] : before) {
            if (lol::os::start_time(pid) == process.started) {
                out.push_back(pid);
            }
        }
#endif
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
    // One that was not told wrote a second command that waits for the first, and sat in it.
    // Not that it has to end the turn: a server never exits, and what it is for goes on.
    CHECK(r.content.contains(
        "Keep working meanwhile, or end your turn if nothing else can go on: it wakes you"));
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

TEST_CASE("command after command leaves no descriptor, process or zombie", "[tools][bash]") {
    // A run is thousands of commands long. A task that had ended kept its log and its pipe open
    // for as long as it was listed: up to 64 of them.
    lol::test::ToolHarness h;
    h.services.bash.fast_fail_window = milliseconds(1);
    std::size_t notes = 0;
    h.agent.reminders->on_push([&] { ++notes; });
    const auto open_descriptors = [] {
        return std::distance(std::filesystem::directory_iterator("/dev/fd"),
                             std::filesystem::directory_iterator{});
    };
    const auto round = [&] {
        CHECK(h.call(bash_tool(), cmd("seq 1 3000")).content.contains("lines elided"));
        CHECK(h.call(bash_tool(), cmd("sleep 30 & exit 3")).content.starts_with("exit=3"));
        auto args = cmd("sleep 0.05; echo done");
        args["background"] = true;
        const auto due = notes + 1;
        if (h.call(bash_tool(), args).content.contains("started")) { // else it had ended by then
            REQUIRE(lol::test::run_until(h.io, [&] { return notes >= due; }));
        }
    };
    round(); // what is opened once
    const auto before = open_descriptors();
    for (int i = 0; i < 12; ++i) {
        round();
    }
    CHECK(open_descriptors() <= before);
    CHECK(h.tasks.running() == 0);
    CHECK(lol::test::run_until(h.io, [] { return zombie_children().empty(); }));
}

TEST_CASE("a failed command's long output shows its error lines", "[tools][bash]") {
    lol::test::ToolHarness h;
    const auto noisy = [](int code) {
        return cmd(
            std::format("seq 1 4000; echo 'src/a.cpp:7:2: error: no member x'; seq 4001 9000; "
                        "exit {}",
                        code));
    };
    const auto red = h.call(bash_tool(), noisy(2));
    CHECK(red.content.contains("; of them:\n  4001: src/a.cpp:7:2: error: no member x\n…\n"));
    CHECK_FALSE(h.call(bash_tool(), noisy(0)).content.contains("no member x"));

    h.services.bash.fast_fail_window = milliseconds(1);
    auto args = noisy(2);
    args["command"] = "sleep 0.2; " + std::string(args["command"].as_string());
    args["background"] = true;
    int notes = 0;
    h.agent.reminders->on_push([&] { ++notes; });
    REQUIRE(h.call(bash_tool(), args).content.contains("started"));
    REQUIRE(lol::test::run_until(h.io, [&] { return notes > 0; }));
    const auto said = h.agent.reminders->drain();
    REQUIRE(said.size() == 1);
    CAPTURE(said[0]);
    CHECK(said[0].contains("earlier lines of the log that tell of a failure:\n"
                           "  4001: src/a.cpp:7:2: error: no member x\nlast lines:\n"));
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
    const auto* const server =
        GENERATE("python3 -m http.server 0 --bind 127.0.0.1 2>&1",
                 // in a process group of its own
                 "timeout 600 python3 -m http.server 0 --bind 127.0.0.1 2>&1; true");
    CAPTURE(server);
    lol::test::ToolHarness h;
    h.services.bash.server_check = milliseconds(50);
    const auto r = h.call(bash_tool(), cmd(server));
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

namespace {

// The user at the keyboard while a call runs; type() from any thread.
class Typist {
public:
    lol::tools::UserLines lines() {
        return {.waiting =
                    [this] {
                        const bool yes =
                            typed_ && (taken_back_after_ < 0 || seen_ < taken_back_after_);
                        seen_ += yes ? 1 : 0;
                        return yes;
                    },
                .listen = [this](std::function<void()> wake) -> std::shared_ptr<void> {
                    auto hold = std::make_shared<std::function<void()>>(std::move(wake));
                    const std::scoped_lock lock(mutex_);
                    wake_ = hold;
                    return hold;
                }};
    }

    void type() {
        typed_ = true;
        std::shared_ptr<std::function<void()>> wake;
        {
            const std::scoped_lock lock(mutex_);
            wake = wake_.lock();
        }
        if (wake) {
            (*wake)();
        }
    }

    // As `↑` does: gone once it was seen so often.
    void take_back_after(int seen) { taken_back_after_ = seen; }

    // How often somebody asked and heard that a line waits.
    [[nodiscard]] int seen() const { return seen_; }

private:
    std::mutex mutex_;
    std::weak_ptr<std::function<void()>> wake_;
    std::atomic<bool> typed_ = false;
    std::atomic<int> seen_ = 0;
    std::atomic<int> taken_back_after_ = -1;
};

constexpr milliseconds kNeverInATest = std::chrono::minutes(10);

} // namespace

TEST_CASE("a line the user types ends the wait for a foreground command, not the command",
          "[tools][bash][concurrency]") {
    // Two lines sat unread for 196 s behind a gate, until the user hit Esc.
    lol::test::ToolHarness h;
    h.services.bash.line_grace = milliseconds(100);
    Typist user;
    h.user = user.lines();
    lol::test::TalkPipe gate(h.dir);
    auto args =
        cmd(std::format("echo started; touch up; read -r _ < '{}'; echo late", gate.path()));
    const bool until = GENERATE(false, true);
    if (until) {
        args["until"] = "late";
    }
    const auto call = start_printed(h, std::move(args));
    SECTION("while it runs") {
        CHECK_FALSE(lol::test::run_until(h.io, [&] { return call->done(); }, milliseconds(20)));
        std::jthread([&user] { user.type(); }).join(); // on its own thread, as the REPL posts
    }
    SECTION("before the call first looks") {
        user.type();
    }
    const auto typed = std::chrono::steady_clock::now();
    REQUIRE(lol::test::run_until(h.io, [&] { return call->done(); }));
    CHECK(std::chrono::steady_clock::now() - typed >= h.services.bash.line_grace);
    const auto r = call->result.get();
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(r.let_go);
    CHECK(r.content.starts_with(
        "the user wrote to you, so this went to the background as bg_1 (pgid "));
    CHECK(r.content.ends_with(std::format("), not killed; a reminder arrives {}when it exits. Read "
                                          "their line now.\noutput so far:\nstarted",
                                          until ? "when a line matches `until`, and " : "")));
    REQUIRE(h.tasks.running() == 1);
    REQUIRE(gate.say("\n"));
    REQUIRE(lol::test::run_until(h.io, [&] { return h.tasks.running() == 0; }));
    const auto notes = h.agent.reminders->drain();
    REQUIRE(notes.size() == (until ? 2 : 1));
    CHECK(notes.back().contains("exited=0"));
    CHECK(notes.back().contains("started\nlate"));
}

TEST_CASE("a command that ends soon after the user's line answers as ever",
          "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    h.services.bash.line_grace = kNeverInATest;
    Typist user;
    h.user = user.lines();
    SECTION("the line comes while it runs") {
        lol::test::TalkPipe gate(h.dir);
        const auto call = start_printed(
            h, cmd(std::format("touch up; read -r _ < '{}'; echo late", gate.path())));
        user.type();
        REQUIRE(lol::test::run_until(h.io, [&] { return user.seen() > 0; }));
        CHECK_FALSE(call->done());
        REQUIRE(gate.say("\n"));
        REQUIRE(lol::test::run_until(h.io, [&] { return call->done(); }));
        const auto r = call->result.get();
        CHECK(r.content.starts_with("exit=0 ("));
        CHECK(r.content.ends_with("\nlate"));
        CHECK_FALSE(r.let_go);
    }
    SECTION("the line waits before it starts") {
        user.type();
        CHECK(h.call(bash_tool(), cmd("echo quick")).content.ends_with("\nquick"));
    }
    CHECK(h.tasks.list().empty());
}

TEST_CASE("a line the user takes back leaves the command where it is",
          "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    h.services.bash.line_grace = milliseconds(1);
    Typist user;
    user.take_back_after(1);
    h.user = user.lines();
    lol::test::TalkPipe gate(h.dir);
    const auto call = h.start(bash_tool(), cmd(std::format("read -r _ < '{}'", gate.path())));
    user.type();
    CHECK_FALSE(lol::test::run_until(h.io, [&] { return call->done(); }, milliseconds(50)));
    CHECK(user.seen() == 1);
    REQUIRE(gate.say("\n"));
    REQUIRE(lol::test::run_until(h.io, [&] { return call->done(); }));
    CHECK(call->result.get().content.starts_with("exit=0"));
}

TEST_CASE("a line typed at any moment of a wait is never missed", "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    h.services.bash.line_grace = milliseconds(1);
    for (int i = 0; i < 12; ++i) {
        Typist user;
        h.user = user.lines();
        const auto call = h.start(bash_tool(), cmd("exec sleep 30"));
        const std::jthread typing([&user, i] {
            std::this_thread::sleep_for(std::chrono::microseconds(700 * i));
            user.type();
        });
        REQUIRE(lol::test::run_until(h.io, [&] { return call->done(); }));
        CHECK(call->result.get().content.starts_with("the user wrote to you"));
    }
}

TEST_CASE("an Esc while a command has its last moments after a line kills it as ever",
          "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    h.services.bash.line_grace = kNeverInATest;
    Typist user;
    h.user = user.lines();
    pid_t pgid = 0;
    h.services.on_spawn = [&](pid_t g, std::string_view) {
        pgid = g;
        return std::uint64_t{1};
    };
    const auto tool = bash_tool();
    auto ctx = h.ctx();
    const auto args = cmd("sleep 30 & sleep 30");
    asio::cancellation_signal esc;
    auto call = asio::co_spawn(
        h.io, tool.run(args, ctx), asio::bind_cancellation_slot(esc.slot(), asio::use_future));
    user.type();
    REQUIRE(lol::test::run_until(h.io, [&] { return pgid != 0 && user.seen() > 0; }));
    esc.emit(asio::cancellation_type::terminal);
    REQUIRE(lol::test::run_until(
        h.io, [&] { return call.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }));
    CHECK_THROWS_AS(call.get(), boost::system::system_error);
    CHECK(lol::test::run_until(
        h.io, [&] { return group_members(pgid).empty() && zombie_children().empty(); }));
    CHECK(h.tasks.list().empty());
}

TEST_CASE("a line the user types ends the wait for a slot of the heavy queue",
          "[tools][bash][concurrency]") {
    // A queue that is full, free or broken, and knows whether somebody still stands in it.
    struct Queue final : HeavyGate {
        enum class Is : std::uint8_t { full, free, broken };

        Is is = Is::full;
        int standing = 0;

        boost::asio::awaitable<std::expected<std::unique_ptr<HeavyLease>, std::string>>
        acquire(std::string, OnHeavyWait) override {
            struct Place {
                int& n;

                explicit Place(int& count) : n(count) { ++n; }

                Place(const Place&) = delete;
                Place& operator=(const Place&) = delete;
                Place(Place&&) = delete;
                Place& operator=(Place&&) = delete;

                ~Place() { --n; }
            } const place(standing);

            if (is == Is::broken) {
                throw std::runtime_error("the ledger is gone");
            }
            if (is == Is::full) {
                asio::steady_timer never(co_await asio::this_coro::executor, kNeverInATest);
                co_await never.async_wait(asio::use_awaitable);
            }
            co_return std::make_unique<HeavyLease>();
        }
    } queue;

    lol::test::ToolHarness h;
    h.services.heavy = &queue;
    h.services.bash.line_grace = kNeverInATest;
    Typist user;
    h.user = user.lines();
    const auto tool = bash_tool();
    auto ctx = h.ctx();
    const auto args = cmd("touch ran; make -q nothing >/dev/null 2>&1 || true");
    asio::cancellation_signal esc;
    const auto start = [&] {
        return asio::co_spawn(
            h.io, tool.run(args, ctx), asio::bind_cancellation_slot(esc.slot(), asio::use_future));
    };
    const auto over = [&h](std::future<ToolResult>& call) {
        return lol::test::run_until(h.io, [&call] {
            return call.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        });
    };
    const auto gave_up = [&](std::future<ToolResult>& call) {
        REQUIRE(over(call));
        const auto r = call.get();
        INFO(r.content);
        CHECK(r.is_error);
        CHECK(r.let_go);
        CHECK(r.content.starts_with("not started: the user wrote to you"));
        CHECK(r.waited > milliseconds(0));
        CHECK(queue.standing == 0);
        CHECK_FALSE(std::filesystem::exists(h.dir / "ran"));
    };
    SECTION("typed while it waits") {
        auto call = start();
        REQUIRE(lol::test::run_until(h.io, [&] { return queue.standing == 1; }));
        std::jthread([&user] { user.type(); }).join();
        gave_up(call);
    }
    SECTION("typed before") {
        user.type();
        auto call = start();
        gave_up(call);
    }
    SECTION("typed before, and a slot is free") {
        queue.is = Queue::Is::free;
        user.type();
        auto call = start();
        REQUIRE(over(call));
        CHECK(call.get().content.starts_with("exit=0"));
        CHECK(std::filesystem::exists(h.dir / "ran"));
    }
    SECTION("an Esc") {
        auto call = start();
        REQUIRE(lol::test::run_until(h.io, [&] { return queue.standing == 1; }));
        esc.emit(asio::cancellation_type::terminal);
        REQUIRE(over(call));
        CHECK_THROWS_AS(call.get(), boost::system::system_error);
        CHECK(queue.standing == 0);
        CHECK_FALSE(std::filesystem::exists(h.dir / "ran"));
    }
    SECTION("nobody types, and the queue fails") {
        queue.is = Queue::Is::broken;
        auto call = start();
        REQUIRE(over(call));
        CHECK_THROWS_AS(call.get(), std::runtime_error);
    }
}

namespace {

// One slot, as on a small machine. Who waits is told of the command that has it.
struct OneSlot final : HeavyGate {
    struct Lease final : HeavyLease {
        OneSlot& gate;

        explicit Lease(OneSlot& of) : gate(of) {}

        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&&) = delete;
        Lease& operator=(Lease&&) = delete;

        ~Lease() override { gate.holder.clear(); }
    };

    std::string holder; // empty: it is free
    bool broken = false;

    asio::awaitable<std::expected<std::unique_ptr<HeavyLease>, std::string>>
    acquire(std::string label, OnHeavyWait waits) override {
        if (!holder.empty() && waits) {
            waits({.holder = holder, .repo = "/src/other", .ahead = 1});
        }
        while (!holder.empty()) {
            if (broken) {
                throw std::runtime_error("the ledger is gone");
            }
            asio::steady_timer again(co_await asio::this_coro::executor, milliseconds(1));
            co_await again.async_wait(asio::use_awaitable);
        }
        holder = std::move(label);
        co_return std::make_unique<Lease>(*this);
    }
};

// What Services::on_heavy_wait is told, a line each.
struct Told {
    std::vector<std::string> lines;

    explicit Told(Services& services) {
        services.on_heavy_wait = [this](std::string_view agent,
                                        std::string_view command,
                                        const HeavyWait& wait,
                                        bool waits) {
            lines.push_back(std::format(
                "{} {} {}{}",
                agent,
                waits          ? "waits:"
                : wait.gave_up ? "gave up:"
                               : "is through:",
                command,
                wait.holder.empty()
                    ? ""
                    : std::format(" ({} of {}, {} ahead)", wait.holder, wait.repo, wait.ahead)));
        };
    }
};

void put_script(const lol::test::TempDir& dir, std::string_view name, std::string_view text) {
    std::filesystem::permissions(put(dir, name, std::format("#!/bin/sh\n{}\n", text)),
                                 std::filesystem::perms::owner_all);
}

} // namespace

TEST_CASE("a background command that waits for a heavy slot takes no place from another",
          "[tools][bash][concurrency]") {
    // Failure first: with sixteen builds in the queue a dev server was refused, as "16 background
    // tasks are running", when none was.
    OneSlot gate;
    lol::test::ToolHarness h;
    h.services.bash.fast_fail_window = milliseconds(1);
    h.services.heavy = &gate;
    gate.holder = "another lol's";
    const auto tool = bash_tool();
    const auto in_background = [](std::string command) {
        auto args = cmd(std::move(command));
        args["background"] = true;
        return args;
    };
    std::vector<std::unique_ptr<lol::test::ToolHarness::Running>> queued;
    for (int i = 0; i < 16; ++i) {
        queued.push_back(h.start(tool, in_background("make -q x; sleep 30")));
    }
    h.io.restart();
    h.io.run_for(milliseconds(50)); // all of them stand in line now
    CHECK(h.tasks.running() == 0);
    for (int i = 0; i < 16; ++i) {
        const auto r = h.call(tool, in_background("sleep 30"));
        INFO(r.content);
        REQUIRE(r.content.starts_with("task bg_"));
    }
    gate.holder.clear(); // its turn comes, and there is no room
    h.io.restart();
    h.io.run_for(std::chrono::seconds(5));
    for (auto& call : queued) {
        REQUIRE(call->done());
        CHECK(call->result.get().content.starts_with("not started: 16 background tasks are "));
    }
    CHECK(h.tasks.running() == 16);
}

TEST_CASE("builds that wait behind an external heavy take no place from a server",
          "[tools][bash][concurrency]") {
    // Failure first: sixteen of them, none begun, and a dev server was refused.
    lol::test::ToolHarness h;
    lol::test::TalkPipe gate(h.dir);
    const lol::test::TempDir bin;
    put_script(bin, "heavy", std::format("read -r _ < '{}'", gate.path()));
    put_script(h.dir, "build.sh", "echo built");
    const auto path = std::format("{}:/usr/bin:/bin", bin.path().string());
    const lol::test::ScopedEnv env({{"PATH", path.c_str()}});
    h.services.bash.external_heavy = true;
    h.services.bash.fast_fail_window = milliseconds(1);
    const auto starts = [&h](std::string command) {
        auto args = cmd(std::move(command));
        args["background"] = true;
        const auto r = h.call(bash_tool(), args);
        INFO(r.content);
        return r.content.starts_with("task bg_");
    };
    for (int i = 0; i < 16; ++i) {
        REQUIRE(starts("./build.sh"));
    }
    CHECK(h.tasks.running() == 16); // an exit ends them all
    for (int i = 0; i < 16; ++i) {
        CHECK(starts("sleep 30"));
    }
    CHECK_FALSE(starts("sleep 30"));
}

TEST_CASE("the user is told which command waits for a heavy slot, and when that is over",
          "[tools][bash][concurrency]") {
    // It said nothing for as long as the queue was full: lol seemed to hang.
    OneSlot gate;
    lol::test::ToolHarness h;
    put_script(h.dir, "build.sh", "echo built");
    h.services.heavy = &gate;
    h.agent.name = "main";
    Told told(h.services);
    Typist user;
    h.user = user.lines();
    const auto tool = bash_tool();
    auto ctx = h.ctx();
    const auto args = cmd("./build.sh sk-abcdefghij0123456789 # all of it\ntrue");
    const std::string line = "./build.sh «redacted» # all of it";
    asio::cancellation_signal esc;
    const auto start = [&] {
        return asio::co_spawn(
            h.io, tool.run(args, ctx), asio::bind_cancellation_slot(esc.slot(), asio::use_future));
    };
    const auto over = [&h](std::future<ToolResult>& call) {
        return lol::test::run_until(h.io, [&call] {
            return call.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        });
    };
    SECTION("a free slot is no wait") {
        auto call = start();
        REQUIRE(over(call));
        CHECK(call.get().content.starts_with("exit=0"));
        CHECK(told.lines.empty());
        return;
    }
    gate.holder = "make all";
    auto call = start();
    REQUIRE(lol::test::run_until(h.io, [&] { return !told.lines.empty(); }));
    CHECK(told.lines.back() ==
          std::format("main waits: {} (make all of /src/other, 1 ahead)", line));
    CHECK_FALSE(
        lol::test::run_until(h.io, [&] { return told.lines.size() > 1; }, milliseconds(20)));
    bool ran = false;
    SECTION("it gets the slot") {
        gate.holder.clear();
        REQUIRE(over(call));
        CHECK(call.get().content.starts_with("exit=0"));
        ran = true;
    }
    SECTION("it gives up its place for a line of the user's") {
        user.type();
        REQUIRE(over(call));
        CHECK(call.get().content.starts_with("not started: the user wrote to you"));
    }
    SECTION("an Esc") {
        esc.emit(asio::cancellation_type::terminal);
        REQUIRE(over(call));
        CHECK_THROWS_AS(call.get(), boost::system::system_error);
    }
    SECTION("the queue fails") {
        gate.broken = true;
        REQUIRE(over(call));
        CHECK_THROWS_AS(call.get(), std::runtime_error);
    }
    REQUIRE(told.lines.size() == 2);
    CHECK(told.lines.back() == std::format("main {}: {}", ran ? "is through" : "gave up", line));
}

TEST_CASE("a server behind a build gives its heavy slot to the next build",
          "[tools][bash][concurrency]") {
    // `make dev` in the background held it until somebody stopped it: with one slot no build of
    // the machine ran again, and the agent waited for its own server.
    lol::test::FakeSteadyClock clock;
    OneSlot gate;
    lol::test::ToolHarness h;
    h.services.bash.clock = clock.fn();
    h.services.bash.fast_fail_window = milliseconds(1);
    h.services.bash.slot_idle = milliseconds(100);
    put_script(h.dir, "build-and-serve.sh", "echo built; echo ready; exec sleep 600");
    put_script(h.dir, "build.sh", "echo built");
    h.services.heavy = &gate;
    auto args = cmd("./build-and-serve.sh");
    args["background"] = true;
    const bool until = GENERATE(true, false);
    if (until) {
        args["until"] = "ready";
    }
    const auto r = h.call(bash_tool(), args);
    INFO(r.content);
    REQUIRE(r.content.starts_with("task bg_1 started"));
    CHECK(r.content.contains("it holds a slot of the heavy queue") != until);
    CHECK(gate.holder == "./build-and-serve.sh");
    const auto next = h.start(bash_tool(), cmd("./build.sh"));
    const auto done = [&] {
        clock.advance(milliseconds(5));
        return next->done();
    };
    if (until) {
        REQUIRE(lol::test::run_until(h.io, done));
        CHECK(next->result.get().content.ends_with("\nbuilt"));
        CHECK(h.tasks.running() == 1);
    } else { // nobody can tell it from a build that waits
        CHECK_FALSE(lol::test::run_until(h.io, done, milliseconds(500)));
        h.tasks.kill_all();
        REQUIRE(lol::test::run_until(h.io, done));
    }
}

TEST_CASE("a command in the queue of an external heavy is not taken for stuck",
          "[tools][bash][concurrency]") {
    // It says nothing and does nothing there: after two minutes it was killed before it had begun.
    lol::test::FakeSteadyClock clock;
    lol::test::ToolHarness h;
    lol::test::TalkPipe gate(h.dir);
    const lol::test::TempDir bin;
    // One that knows nothing of a second place: a call from within would wait for the first.
    put_script(
        bin,
        "heavy",
        std::format("[ \"$1\" = --label ] && shift 2\nread -r _ < '{}'\nexec \"$@\"", gate.path()));
    put_script(h.dir, "build.sh", "echo begun; touch up; exec sleep 600");
    put_script(h.dir, "job.sh", "echo begun; touch up; exec sleep 600");
    const auto path = std::format("{}:/usr/bin:/bin", bin.path().string());
    const lol::test::ScopedEnv env({{"PATH", path.c_str()}});
    h.services.bash.external_heavy = true;
    h.services.bash.clock = clock.fn();
    h.services.bash.default_silence = kQuiet;
    h.agent.name = "main";
    Told told(h.services);
    // The second is light, but for what the line itself says.
    const std::string command = GENERATE("./build.sh", "heavy --label x ./job.sh");
    CAPTURE(command);
    const auto marks = [&h] {
        return std::ranges::count_if(
            std::filesystem::directory_iterator(h.pad.path()), [](const auto& entry) {
                return entry.path().filename().string().starts_with("begin");
            });
    };
    SECTION("its own silence counts once it has begun") {
        const auto call = h.start(bash_tool(), cmd(command));
        REQUIRE(lol::test::run_until(h.io, [&] {
            clock.advance(kQuiet);
            return !told.lines.empty();
        }));
        CHECK(told.lines.back() == std::format("main waits: {}", command));
        long_silence(h, clock);
        REQUIRE_FALSE(call->done());
        CHECK(marks() == 1);
        REQUIRE(gate.say("\n"));
        REQUIRE(lol::test::run_until(h.io, [&] { return told.lines.size() == 2; }));
        CHECK(told.lines.back() == std::format("main is through: {}", command));
        REQUIRE(lol::test::poll_until([&] { return std::filesystem::exists(h.dir / "up"); }));
        REQUIRE_FALSE(call->done());
        REQUIRE(lol::test::run_until(h.io, [&] {
            clock.advance(kQuiet);
            return call->done();
        }));
        const auto r = call->result.get();
        INFO(r.content);
        CHECK(r.content.contains("\nbegun\n[killed by lol: silence"));
        CHECK(r.waited >= std::chrono::seconds(2)); // no work of the command's
        CHECK(marks() == 0);
    }
    SECTION("the window ends before it has begun") {
        h.services.bash.foreground_window = milliseconds(20);
        const auto r = h.call(bash_tool(), cmd(command));
        INFO(r.content);
        CHECK(r.content.starts_with("still waiting in the queue of `heavy` after "));
        CHECK(h.tasks.running() == 1);
    }
}

TEST_CASE("a line that calls an external heavy stands there as it asked", "[tools][bash]") {
    lol::test::ToolHarness h;
    const lol::test::TempDir bin;
    put_script(
        bin,
        "heavy",
        "while [ \"${1#--}\" != \"$1\" ]; do printf '%s %s ' \"$1\" \"$2\" >>asked; shift 2; done\n"
        "exec \"$@\"");
    put_script(h.dir, "build.sh", "echo built");
    const auto path = std::format("{}:/usr/bin:/bin", bin.path().string());
    const lol::test::ScopedEnv env({{"PATH", path.c_str()}});
    h.services.bash.external_heavy = true;

    struct Case {
        std::string_view line, stands, says;
    };

    const auto c = GENERATE(
        Case{"./build.sh", "--label lol ", "exit=0"},
        Case{"heavy ./build.sh", "--label lol ", "exit=0"},
        Case{"heavy --mb 16000 --label gate ./build.sh", "--label gate --mb 16000 ", "exit=0"},
        // One place for the whole line: it has to do for each of them.
        Case{"heavy --mb 500 ./build.sh && heavy --label b --mb 900 ./build.sh",
             "--label b --mb 900 ",
             "built\nbuilt"},
        Case{"heavy --mb", "--label lol ", "heavy: --mb needs a value"});
    CAPTURE(c.line);
    const auto r = h.call(bash_tool(), cmd(std::string(c.line)));
    INFO(r.content);
    CHECK(r.content.contains(c.says));
    CHECK(slurp(h.dir, "asked") == c.stands);
}

TEST_CASE("a reservation that only the shell knows is asked for as a number", "[tools][bash]") {
    // It was dropped, and the build ran beside others that left no room for it.
    lol::test::ToolHarness h;
    h.services.bash.external_heavy = true;
    // Nor one of more digits than any memory has: it counted as none.
    const std::string mb = GENERATE("$mb", "4294967296", "16g");
    const auto r =
        h.call(bash_tool(), cmd(std::format("mb=16000; heavy --mb \"{}\" touch ran", mb)));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.starts_with(
        std::format("not run: in `heavy --mb {}` write the number itself.", mb)));
    CHECK_FALSE(std::filesystem::exists(h.dir / "ran"));
}

TEST_CASE("a command that is done before anybody looked ran for its own time alone",
          "[tools][bash][concurrency]") {
    lol::test::FakeSteadyClock clock;
    lol::test::ToolHarness h;
    lol::test::TalkPipe gate(h.dir);
    const lol::test::TempDir bin;
    put_script(bin,
               "heavy",
               std::format("shift 2\nread -r _ < '{}'\n\"$@\"\nprintf %s \"$__LOL_BEGIN\" >began\n"
                           "touch over",
                           gate.path()));
    put_script(h.dir, "build.sh", "echo built");
    const auto path = std::format("{}:/usr/bin:/bin", bin.path().string());
    const lol::test::ScopedEnv env({{"PATH", path.c_str()}});
    h.services.bash.external_heavy = true;
    h.services.bash.clock = clock.fn();
    const auto call = h.start(bash_tool(), cmd("./build.sh"));
    REQUIRE_FALSE(lol::test::run_until(h.io, [&] { return call->done(); }, milliseconds(50)));
    clock.advance(std::chrono::minutes(3));
    REQUIRE(gate.say("\n"));
    // Nobody looks meanwhile: lol's own loop stands still.
    REQUIRE(lol::test::poll_until([&] { return std::filesystem::exists(h.dir / "over"); }));
    // As if it had begun 40 s before its end: so the times are known, whoever looks first now.
    std::filesystem::last_write_time(slurp(h.dir, "began"),
                                     std::filesystem::file_time_type::clock::now() -
                                         std::chrono::seconds(40));
    REQUIRE(lol::test::run_until(h.io, [&] { return call->done(); }));
    const auto r = call->result.get();
    INFO(r.content);
    CHECK(r.content.contains("\nbuilt"));
    // 180 s in all, less than one of them this machine's own since that line.
    CHECK(r.content.starts_with("exit=0 (40"));
    CHECK(r.waited > std::chrono::seconds(139));
    CHECK(r.waited <= std::chrono::seconds(140));
}

TEST_CASE("what an external heavy never started has not run for the time it waited",
          "[tools][bash][concurrency]") {
    lol::test::FakeSteadyClock clock;
    lol::test::ToolHarness h;
    lol::test::TalkPipe gate(h.dir);
    const lol::test::TempDir bin;
    put_script(bin, "heavy", std::format("read -r _ < '{}'\necho no room; exit 75", gate.path()));
    put_script(h.dir, "build.sh", "echo built");
    const auto path = std::format("{}:/usr/bin:/bin", bin.path().string());
    const lol::test::ScopedEnv env({{"PATH", path.c_str()}});
    h.services.bash.external_heavy = true;
    h.services.bash.clock = clock.fn();
    const auto call = h.start(bash_tool(), cmd("./build.sh"));
    REQUIRE_FALSE(lol::test::run_until(h.io, [&] { return call->done(); }, milliseconds(50)));
    clock.advance(std::chrono::minutes(3));
    REQUIRE(gate.say("\n"));
    REQUIRE(lol::test::run_until(h.io, [&] { return call->done(); }));
    const auto r = call->result.get();
    INFO(r.content);
    CHECK(r.content.starts_with("exit=75 (0 ms)"));
    CHECK(r.waited == std::chrono::minutes(3));
}

TEST_CASE("a command too long for the system to start says how to run it", "[tools][bash]") {
    // `bash: Argument list too long`, and the agent cut the file it wrote into pieces.
    lol::test::ToolHarness h;
    const auto r =
        h.call(bash_tool(),
               cmd(std::format("cat > page.html <<'EOF'\n{}\nEOF", std::string(1'200'000, 'x'))));
    CHECK(r.is_error);
    CHECK(r.content.size() < 500);
    CHECK(r.content.contains("The command has 1200 KB, more than the system takes in one: put the "
                             "long text in a file with `write`"));
    CHECK_FALSE(std::filesystem::exists(h.dir / "page.html"));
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

TEST_CASE("a silence_ms too short to mean a silence is not used, without a word", "[tools][bash]") {
    // 1000, meant as a poll interval, killed a background `pip install` before it had printed.
    lol::test::ToolHarness h;
    h.services.bash.min_silence = 20 * kQuiet;
    h.services.bash.fast_fail_window = milliseconds(1);
    auto args = cmd("sleep 30");
    args["background"] = true;
    args["silence_ms"] = kQuiet.count();
    const auto server = h.call(bash_tool(), args);
    REQUIRE(server.content.starts_with("task bg_1 started"));
    CHECK_FALSE(server.content.contains("silence_ms"));
    args = cmd("sleep 0.5; echo done"); // silent for five times as long as it asks for
    args["silence_ms"] = kQuiet.count();
    const auto r = h.call(bash_tool(), args);
    CHECK(r.content.starts_with("exit=0 ("));
    CHECK(r.content.ends_with("\ndone"));
    CHECK(h.tasks.running() == 1);

    // 0 is "none given": the default, not a kill at once.
    CHECK(h.call(bash_tool(), {{"command", "true"}, {"silence_ms", 0}})
              .content.starts_with("exit=0"));
    CHECK(BashOptions{}.min_silence == BashOptions{}.default_silence);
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

TEST_CASE("the tasks are listed while commands move to the background",
          "[tools][bash][concurrency]") {
    // A foreground command opens its log only when it moves there, and under another name where an
    // earlier call left one. The list read that name while the job's strand wrote it.
    constexpr int kTasks = 24;
    const lol::test::TempDir dir;
    asio::io_context io;
    std::vector<std::jthread> pool;
    auto work = asio::make_work_guard(io); // gone before the pool is joined
    for (int i = 0; i < 2; ++i) {
        pool.emplace_back([&io] { io.run(); });
    }
    const auto reminders = std::make_shared<Reminders>();
    std::latch ended(kTasks);
    std::size_t listed = 0;
    {
        TaskTable tasks(kTasks);
        tasks.on_end([&ended](const std::string&, const Job&) { ended.count_down(); });
        const std::jthread reader([&](const std::stop_token& stop) {
            while (!stop.stop_requested()) {
                listed = std::max(listed, tasks.list().size());
            }
        });
        for (int i = 0; i < kTasks; ++i) {
            const auto log = put(dir, std::format("call_{}.log", i), "an earlier call's\n");
            auto job = Job::start(io.get_executor(),
                                  JobSpec{.spawn = SpawnSpec{.argv = {"sh", "-c", "echo mine"},
                                                             .cwd = dir.path(),
                                                             .env = child_environment({})},
                                          .log = log});
            REQUIRE(job);
            REQUIRE(tasks.adopt(std::format("bg_{}", i), *job, "", reminders));
        }
        ended.wait();
    }
    work.reset();
    pool.clear();
    CHECK(listed > 0);
    const auto said = reminders->drain();
    REQUIRE(said.size() == kTasks);
    for (int i = 0; i < kTasks; ++i) {
        const auto own = dir / std::format("call_{}.2.log", i);
        CHECK(std::ranges::any_of(said, [&](const auto& text) {
            return text.ends_with("full output: " + own.string());
        }));
        CHECK(read_file(own).value_or("") == "mine\n");
        CHECK(slurp(dir, std::format("call_{}.log", i)) == "an earlier call's\n");
    }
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

TEST_CASE("until sees a ready line that nobody ends", "[tools][bash][concurrency]") {
    // `printf 'Listening on 3000'`, or a last redraw that ends in `\r`: the server was killed as
    // stuck after its silence, with the ready text in its output. The clock stands still: no
    // silence ends the call here.
    const auto* const text = GENERATE("Listening on 3000", "wait\\rListening on 3000\\r");
    CAPTURE(text);
    lol::test::FakeSteadyClock clock;
    lol::test::ToolHarness h;
    h.services.bash.clock = clock.fn();
    h.services.bash.default_silence = kQuiet;
    auto args = cmd(std::format("echo booting; printf '{}'; sleep 30", text));
    args["until"] = R"(Listening on \d+)";
    const auto call = h.start(bash_tool(), args);
    REQUIRE(lol::test::run_until(h.io, [&] { return call->done(); }));
    const auto r = call->result.get();
    INFO(r.content);
    CHECK(r.content.starts_with("matched: Listening on 3000\nstill running as bg_1"));
    long_silence(h, clock); // as after any match: a ready server may be quiet
    CHECK(h.tasks.running() == 1);
}

TEST_CASE("until quotes no line that a key goes on in", "[tools][bash][concurrency]") {
    // Failure first: the line stood in the answer and in the reminder without the rest of the key,
    // so nobody knew it.
    const lol::config::Scrubber known{std::vector<std::string>{std::string(lol::test::kWideKey)}};
    for (const std::string word : {"1111", "2222", "3333", "ready"}) {
        for (const bool background : {false, true}) {
            CAPTURE(word, background);
            lol::test::ToolHarness h;
            h.services.scrubber = [&known] { return &known; };
            h.services.bash.fast_fail_window = milliseconds(1);
            // In one write: bash's echo makes one of each line, and what is shown of the output so
            // far may have the first alone.
            put(h.dir, "key.txt", std::string(lol::test::kWideKey) + "\n");
            auto args = cmd("cat key.txt; echo is ready; sleep 30");
            args["until"] = word;
            args["background"] = background;
            const auto call = h.start(bash_tool(), args);
            REQUIRE(lol::test::run_until(h.io, [&] { return call->done(); }));
            auto said = call->result.get().content;
            if (background) {
                std::vector<std::string> notes;
                REQUIRE(lol::test::run_until(h.io, [&] {
                    std::ranges::move(h.agent.reminders->drain(), std::back_inserter(notes));
                    return !notes.empty();
                }));
                said = notes.front();
            }
            const auto shown = lol::config::scrubbed(said, &known);
            INFO(shown);
            CHECK_FALSE(lol::test::holds_part_of_wide(shown));
            const auto quoted =
                word == "ready" ? std::string_view("is ready") : lol::config::kRedacted;
            CHECK(shown.starts_with(background
                                        ? std::format("task bg_1 matched: {}", quoted)
                                        : std::format("matched: {}\nstill running", quoted)));
        }
    }
}

TEST_CASE("until quotes no half line of a key either", "[tools][bash][concurrency]") {
    // Failure first: a line without its break was looked at as if it had one, so it was no key's.
    const lol::config::Scrubber known{std::vector<std::string>{std::string(lol::test::kWideKey)}};
    for (const auto& [says, quoted] :
         {std::pair{"one-1111-of-it\\ntwo-22", lol::config::kRedacted},
          std::pair{"a step\\nyour two", std::string_view("your two")}}) {
        CAPTURE(says);
        lol::test::ToolHarness h;
        h.services.scrubber = [&known] { return &known; };
        auto args = cmd(std::format("printf '{}'; sleep 30", says));
        args["until"] = "two";
        const auto call = h.start(bash_tool(), args);
        REQUIRE(lol::test::run_until(h.io, [&] { return call->done(); }));
        CHECK(call->result.get().content.starts_with(
            std::format("matched: {}\nstill running", quoted)));
    }
}

TEST_CASE("until matches a prompt once, not again when its line ends",
          "[tools][bash][concurrency]") {
    lol::test::ToolHarness h;
    h.services.bash.fast_fail_window = milliseconds(1);
    lol::test::TalkPipe talk(h.dir);
    auto args = cmd(std::format("cat '{}'", talk.path()));
    args["background"] = true;
    args["until"] = "name: ?$";
    REQUIRE(h.call(bash_tool(), args).content.starts_with("task bg_1 started"));
    std::vector<std::string> notes;
    const auto noted = [&](std::size_t n) {
        std::ranges::move(h.agent.reminders->drain(), std::back_inserter(notes));
        return notes.size() >= n;
    };
    REQUIRE(talk.say("your name: "));
    REQUIRE(lol::test::run_until(h.io, [&] { return noted(1); }));
    CHECK(notes.front() == "task bg_1 matched: your name: ");
    REQUIRE(talk.say("\nyour name: \n"));
    talk.close();
    REQUIRE(lol::test::run_until(h.io, [&] { return noted(2); })); // its end, and nothing between
    REQUIRE(notes.size() == 2);
    CHECK(notes.back().contains(" exited=0 ("));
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
    // Not that it ran for the window in which a bad flag shows, and was ended in the middle of it.
    auto refused = cmd("touch ran; sleep 30");
    refused["background"] = true;
    const auto no = h.call(bash_tool(), refused);
    CHECK(no.is_error);
    CHECK(no.content.starts_with("not started: 16 background tasks are running (the cap)."));
    CHECK(no.content.contains("Nothing of this call ran."));
    CHECK_FALSE(std::filesystem::exists(h.dir / "ran"));
    h.services.bash.foreground_window = milliseconds(20);
    const auto r = h.call(bash_tool(), cmd("sleep 30"));
    INFO(r.content);
    CHECK(r.content.find("moved to the background as") != std::string::npos);
    CHECK(h.tasks.running() == 17);
}

TEST_CASE("a background command that ended, or never started, leaves its place to the next",
          "[tools][bash]") {
    lol::test::ToolHarness h;
    h.services.bash.fast_fail_window = std::chrono::seconds(60);
    auto args = cmd("exit 2");
    args["background"] = true;
    for (int i = 0; i < 17; ++i) {
        REQUIRE(h.call(bash_tool(), args).content.starts_with("exit=2"));
    }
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
}

namespace {

// Built from two strings: a key as a whole is one that lol refuses to commit.
const std::string kKey = std::string("sk-or-v1-") + "a83b5c71d9e24f6a8b0c2d4e6f80a1b3";

// A clone of its own remote with one commit, and a session's one bash tool.
struct Clone {
    lol::test::ToolHarness h;
    Tool bash = bash_tool();

    Clone() {
        const auto made =
            run("git init -q --bare -b main r.git && git clone -q r.git w 2>/dev/null; cd w && git "
                "checkout -q -B main && git config user.name t && git config user.email "
                "t@example.com && echo a > a.txt && echo b > b.txt && git add . && git commit -qm "
                "base && git push -q origin main && git config push.default current");
        INFO(made.content);
        REQUIRE_FALSE(made.is_error);
        h.repo_root = h.cwd;
    }

    ToolResult run(const std::string& line) { return h.call(bash, cmd(line)); }

    // What a command printed, without the first line: that holds the time it took.
    std::string out(const std::string& line) {
        const auto r = run(line);
        const auto head = r.content.find('\n');
        return head == std::string::npos ? std::string() : r.content.substr(head + 1);
    }
};

} // namespace

TEST_CASE("the line that ends a piece of work runs whole: branch, tests, commit, push",
          "[tools][bash]") {
    // F9: refused in 7 of 34 real runs, a turn each, and again in 4 of 16.
    for (
        const auto* line : {
            // as prompts/system.md says it
            "echo c >> a.txt; git switch -c x && git add a.txt && git commit -m 'c' -- a.txt && "
            "git push",
            "git checkout -b x && echo c >> a.txt && git add a.txt && git commit -qm c && git push "
            "-q",
            "git switch -qc x && rm -rf __pycache__ && echo c >> a.txt && git add -A && git commit "
            "-qm c && git push -qu origin x 2>&1 | tail -3",
            "sh -c 'echo c >> a.txt' && git checkout -q -b x && git commit -qam c && git push -q",
            "echo c > c.txt; git add -A; git commit -qm 'c' ; git push -q origin HEAD; git status",
            "echo c >> a.txt\ngit commit -qa -F - <<'EOF'\nc\nEOF\ngit push -q",
            "printf 'c\\n\\nwhy\\n' > ../m && echo c >> a.txt && git commit -qa -F ../m && git "
            "push "
            "-q",
            "echo c >> a.txt && printf 'c\\n\\nwhy\\n' | git commit -qaF - && git push -q",
            "V=c; echo $V >> a.txt; git commit -qam \"$V\" && git push -q",
            "for f in a b; do echo c >> $f.txt; git add $f.txt; git commit -qm c; done; git push "
            "-q",
            "if echo c >> a.txt && git commit -qam c; then git push -q; fi",
            "(cd .. && cd w && echo c >> a.txt && git commit -qam c) && git push -q",
            "d=..; cd \"$d\"; echo c >> w/a.txt; git -C w commit -qam c && cd w && git push -q",
            "bash -c 'echo c >> a.txt && git commit -qam c && git push -q'",
            "echo c >> a.txt; timeout 60 git commit -qam c && timeout 60 git push -q",
            "set -euo pipefail; echo c >> a.txt; git commit -qam c | cat; git push -q",
        }) {
        CAPTURE(line);
        Clone c;
        const auto r = c.run(line);
        INFO(r.content);
        CHECK_FALSE(r.is_error);
        CHECK(c.out("git log -1 --format=%s HEAD") == "c");
        CHECK(c.out("git log --oneline HEAD --not --remotes").empty()); // all of it is out
        CHECK(lol::test::run_until(                                     // nothing is left behind
            c.h.io,
            [&c] { return std::filesystem::is_empty(c.h.pad.path()); }));
    }
}

TEST_CASE("no commit with a key is made, and nothing behind it runs", "[tools][bash]") {
    const std::string keyed = "echo 'K=" + kKey + "' >> a.txt; ";
    for (const auto& line : std::vector<std::string>{
             keyed + "git commit -qam x && git push -q; echo still",
             keyed + "git commit -qam x; echo still",
             keyed + "git commit -qam x 2>&1 | tail -1; echo still",
             keyed + "(git commit -qam x); echo still",
             keyed + "{ git commit -qam x; } || echo still; echo still",
             keyed + "y=$(git commit -qam x); echo still",
             keyed + "y=\"$(git commit -qam x 2>&1)\"; echo still",
             keyed + "if y=\"$(git commit -qam x 2>&1)\"; then echo still; fi; echo still",
             keyed + "bash -euo pipefail -c 'git commit -qam x | cat; echo still'; echo still",
             keyed + "if ! git commit -qam x; then echo still; fi; echo still",
             keyed + "git commit -qam x & wait; echo still",
             keyed + "bash -c 'git commit -qam x; echo still'; echo still",
             keyed + "bash <<'EOF'\ngit commit -qam x\nEOF\necho still",
             keyed + "eval 'git commit -qam x'; echo still",
             keyed + "timeout 60 git commit -qam x; echo still",
             keyed + "env LC_ALL=C git commit -qam x; echo still",
             keyed + "echo a.txt | xargs git commit -qm x; echo still",
             keyed + "$(command -v git) --version; /usr/bin/env git commit -qam x; echo still",
             keyed + "cd /; git -C '@' commit -qam x; echo still",
             keyed + "cd /; GIT_DIR='@/.git' GIT_WORK_TREE='@' git commit -qam x; echo still",
             keyed + "set +e; git commit -q --only a.txt -m x; echo still",
             "echo " + kKey +
                 " | tr -d ' ' > m; git add b.txt; git commit --allow-empty -qF m; "
                 "echo still",
             "echo 'use " + kKey + "' | git commit --allow-empty -qF -; echo still",
             "M=" + kKey + "; git commit --allow-empty -qm \"use $M\"; echo still",
             "cd nowhere; printf 'A=1\\n' > .env; git add -f .env; git commit -qm x; echo still",
         }) {
        CAPTURE(line);
        Clone c;
        auto here = line;
        for (auto at = here.find('@'); at != here.npos; at = here.find('@')) {
            here.replace(at, 1, c.h.cwd.string());
        }
        const auto r = c.run(here);
        INFO(r.content);
        CHECK(r.is_error);
        CHECK(r.content.contains("The call stopped there"));
        CHECK_FALSE(r.content.contains("still"));
        CHECK_FALSE(r.content.contains(kKey));
        c.h.cwd = c.h.repo_root;
        CHECK(c.out("git log --format=%s") == "base");
    }
}

TEST_CASE("a stop names the file, the line and the way on", "[tools][bash]") {
    Clone c;
    const auto r = c.run("echo safe > c.txt && echo 'K=" + kKey +
                         "' >> c.txt && git add c.txt && "
                         "git commit -qm x");
    INFO(r.content);
    CHECK(r.content.contains("- c.txt:2: "));
    CHECK(r.content.contains("git restore --staged <file>"));
    CHECK(c.out("git status --porcelain") == "A  c.txt"); // what stood before it ran
    CHECK_FALSE(c.run("echo safe > c.txt && git add c.txt && git commit -qm x").is_error);
    // Where the call went is where the next one starts, as ever.
    REQUIRE_FALSE(c.run("mkdir sub").is_error);
    CHECK(c.run("cd sub && echo 'K=" + kKey + "' > k && git add k && git commit -qm x").is_error);
    CHECK(c.h.cwd == c.h.repo_root / "sub");
}

TEST_CASE("a stopped line's own shell behaves as if nobody watched it", "[tools][bash]") {
    Clone c;
    REQUIRE_FALSE(c.run("git switch -qc x").is_error);
    // Exit codes are git's.
    CHECK(c.out("git commit -qm none >/dev/null; echo $?; git commit --bad 2>/dev/null; echo $?; "
                "git push nowhere 2>/dev/null; echo $?") == "1\n129\n128");
    CHECK(c.out("git commit -qm none | cat >/dev/null; echo ${PIPESTATUS[*]}") == "1 0");
    // `set -e` ends the line at a failure, and not in a condition; `set -u` finds all it needs.
    CHECK(c.out("set -eu; if ! git commit -qm none >/dev/null; then echo nothing; fi; git commit "
                "-qm none >/dev/null; echo still") == "nothing");
    // IFS, a name of its own for the commit, what the line reads and sets.
    CHECK(c.out("IFS=,; echo c >> a.txt; GIT_AUTHOR_NAME=zed git commit -qam 'c  d'; git log -1 "
                "--format='%an %s'; echo [${GIT_AUTHOR_NAME-unset}]") == "zed c  d\n[unset]");
    CHECK(c.out("printf '1\\n2\\n' | while read -r n; do echo $n >> a.txt; git commit -qam \"$n\"; "
                "done; git log -2 --format=%s") == "2\n1");
    // The user's own function of that name goes on being called.
    std::string own;
    {
        const lol::test::ScopedEnv mine{
            {"BASH_FUNC_git%%", "() { echo mine $1; command git \"$@\"; }"}};
        own = c.out("echo d >> a.txt; git commit -qam d; git log -1 --format=%s");
    }
    CHECK(own == "mine commit\nmine log\nd");
    // A message with what only looks like a program's words, and one without a repository.
    CHECK_FALSE(c.run("git log --grep commit; git branch push; git branch -D push").is_error);
    CHECK(c.run("cd / && git commit -m x").content.contains("not a git repository"));
}

TEST_CASE("what stops a line before git hides none of the user's variables", "[tools][bash]") {
    // `export p=8080; timeout 60 ./serve.sh; timeout 60 git push`: serve.sh got p=/usr/bin/timeout.
    Clone c;
    const auto r =
        c.run("export a=1 d=out p=8080; timeout 60 sh -c 'echo \"got $a $d $p\"'; readonly "
              "a d p; echo c >> a.txt; timeout 60 git commit -qam c && echo \"$a $d $p\"");
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(r.content.contains("got 1 out 8080\n1 out 8080"));
    CHECK(c.out("git log -1 --format=%s") == "c");
}

TEST_CASE("a key is found whatever git's configuration shows of a diff", "[tools][bash]") {
    // With diff.relative git leaves out what lies outside the directory the line stands in.
    Clone c;
    const auto r = c.run("git config diff.relative true; mkdir sub; echo 'K=" + kKey +
                         "' >> a.txt; git add a.txt; cd sub; git commit -qm x; echo still");
    INFO(r.content);
    CHECK(r.is_error);
    CHECK_FALSE(r.content.contains("still"));
}

TEST_CASE("a push takes no key along, however its commit was made", "[tools][bash]") {
    Clone c;
    const auto by_script = [&c](const std::string& lines) {
        std::ofstream(c.h.dir / "s.sh") << "set -e\n" << lines;
        const auto r = c.run("sh ../s.sh");
        INFO(r.content);
        REQUIRE_FALSE(r.is_error);
    };
    const auto refused = [&c](const std::string& line) {
        const auto r = c.run(line);
        INFO(r.content);
        CHECK(r.is_error);
        CHECK_FALSE(r.content.contains(kKey));
        return r.content.contains("- a.txt:2: ") && r.content.contains("The call stopped there");
    };
    by_script("echo 'K=" + kKey + "' >> a.txt; git commit -qam keyed");
    const auto keyed = c.out("git rev-parse HEAD");
    CHECK(refused("git push -q"));
    CHECK(refused("git -C . push -q origin main; echo still"));
    CHECK_FALSE(c.run("git push -q --dry-run").is_error);
    // Taken out by a later commit, it is still in what a push sends.
    REQUIRE_FALSE(c.run("echo a > a.txt && git commit -qam fixed").is_error);
    CHECK(refused("git push -q origin main"));
    // On another branch it holds back that branch alone.
    REQUIRE_FALSE(c.run("git branch keep && git reset -q --hard HEAD~2").is_error);
    CHECK(refused("git push -q origin keep"));
    CHECK(refused("git push -q origin +keep:other"));
    CHECK(refused("git push -q --all"));
    CHECK(refused("echo keep | xargs git push -q origin"));
    CHECK(refused("echo keep | xargs -I{} git push -q origin {}"));
    CHECK_FALSE(c.run("echo c >> a.txt && git commit -qam c && git push -q origin main").is_error);
    // What the refusal names takes it back, and the push goes.
    REQUIRE_FALSE(c.run("git switch -q keep").is_error);
    const auto told = c.run("git push -q origin keep").content;
    const auto back = "git reset --soft " + keyed.substr(0, 12) + "~1";
    CHECK(told.contains("`" + back + "`"));
    REQUIRE_FALSE(c.run(back + " && git commit -q --allow-empty -m again").is_error);
    CHECK_FALSE(c.run("git push -q origin keep").is_error);
    // A message, too; and what a remote has already holds nothing back.
    by_script("git commit -q --allow-empty -m 'use " + kKey + "'");
    CHECK(c.run("git push -q").content.contains("the message of a commit it sends"));
    by_script("git push -q");
    CHECK_FALSE(c.run("git push -q").is_error);
}

TEST_CASE("a push takes no key along that settling a merge conflict brought in", "[tools][bash]") {
    // `git merge --continue` is no `git commit`, and the key is in neither of the merge's parents.
    Clone c;
    const std::string sides =
        "git checkout -q -b topic && echo topic > a.txt && git commit -qam topic && git checkout "
        "-q main && echo main > a.txt && git commit -qam main && ! git merge -q topic >/dev/null";
    REQUIRE_FALSE(c.run(sides).is_error);
    REQUIRE_FALSE(c.run("printf 'topic\\nK=" + kKey +
                        "\\n' > a.txt && git add a.txt && GIT_EDITOR=true git merge --continue")
                      .is_error);
    const auto r = c.run("git push -q; echo still");
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.contains("- a.txt:2: "));
    CHECK_FALSE(r.content.contains("still"));
    CHECK_FALSE(r.content.contains(kKey));
    // Settled without one, it goes, whatever its sides hold that the remote has.
    REQUIRE_FALSE(
        c.run("git reset -q --hard HEAD~1 && ! git merge -q topic >/dev/null && echo both "
              "> a.txt && git add a.txt && GIT_EDITOR=true git merge --continue")
            .is_error);
    const auto sent = c.run("git push -q");
    INFO(sent.content);
    CHECK_FALSE(sent.is_error);
}

TEST_CASE("a push is read with a git that cannot redo a merge, too", "[tools][bash]") {
    // Before 2.35 git ends with an error at `--remerge-diff`: no reason to hold every push.
    const lol::test::TempDir bin;
    const auto real = lol::tools::find_program("git").string();
    std::ofstream(bin / "git") << "#!/bin/sh\nfor a; do [ \"$a\" != --remerge-diff ] || { echo "
                                  "\"fatal: unrecognized argument: $a\" >&2; exit 128; }; done\n"
                                  "exec '"
                               << real << "' \"$@\"\n";
    std::filesystem::permissions(bin / "git", std::filesystem::perms::owner_all);
    const std::string path =
        bin.path().string() + ":" + std::getenv("PATH"); // NOLINT(concurrency-mt-unsafe)
    const lol::test::ScopedEnv env{{"PATH", path.c_str()}};
    Clone c;
    const auto sent = c.run("echo c >> a.txt && git commit -qam c && git push -q");
    INFO(sent.content);
    CHECK_FALSE(sent.is_error);
    std::ofstream(c.h.dir / "s.sh") << "echo 'K=" << kKey << "' >> a.txt; git commit -qam keyed\n";
    REQUIRE_FALSE(c.run("sh ../s.sh").is_error);
    const auto held = c.run("git push -q");
    INFO(held.content);
    CHECK(held.is_error);
    CHECK(held.content.contains("- a.txt:3: "));
}

TEST_CASE("a push is not held for what came from the remote, or from before lol", "[tools][bash]") {
    Clone c;
    const std::string old = "cd '" + c.h.cwd.string() + "' && echo 'K=" + kKey +
                            "' > old.txt && git add old.txt && "
                            "GIT_COMMITTER_DATE='2026-01-02T03:04:05Z' git commit -qm old && ";
    const auto by_hand = [](const std::string& line) {
        INFO(line);
        REQUIRE(std::system(line.c_str()) == 0); // NOLINT(concurrency-mt-unsafe)
    };
    // Theirs, pulled in and merged.
    by_hand(old + "git push -q origin HEAD:theirs && git reset -q --hard HEAD~1");
    const auto merged = c.run("echo c >> a.txt && git commit -qam c && git merge -q --no-edit "
                              "origin/theirs && git push -q");
    INFO(merged.content);
    CHECK_FALSE(merged.is_error);
    // The user's own, committed before this lol was there.
    by_hand("cd '" + c.h.cwd.string() + "' && echo 'L=" + kKey +
            "' >> old.txt && GIT_COMMITTER_DATE='2026-01-02T03:04:05Z' git commit -qam older");
    CHECK_FALSE(c.run("git push -q").is_error);
}

TEST_CASE("a commit in the background is read as well, and its refusal wakes the agent",
          "[tools][bash][concurrency]") {
    Clone c;
    const auto line = "echo 'K=" + kKey + "' >> a.txt; git commit -qam keyed; echo still";
    const auto started =
        c.h.call(c.bash, {{"command", "sleep 0.1; " + line}, {"background", true}});
    INFO(started.content);
    // It may be over within the fast-fail window, and then says so itself.
    auto told = started.content;
    REQUIRE(lol::test::run_until(c.h.io, [&] { return c.h.tasks.running() == 0; }));
    told += c.h.agent.reminders->drain_block();
    CHECK(told.contains("- a.txt:2: "));
    // One that moved there on its way.
    REQUIRE_FALSE(c.run("git checkout -q a.txt").is_error);
    lol::test::TalkPipe gate(c.h.dir);
    c.h.services.bash.foreground_window = milliseconds(20);
    const auto moved = c.run(std::format("read -r _ < '{}'; {}", gate.path(), line));
    INFO(moved.content);
    REQUIRE(moved.content.contains("moved to the background as bg_"));
    c.h.services.bash.foreground_window = std::chrono::minutes(10);
    REQUIRE(gate.say("\n"));
    REQUIRE(lol::test::run_until(c.h.io, [&] { return c.h.tasks.running() == 0; }));
    const auto later = c.h.agent.reminders->drain_block();
    INFO(later);
    CHECK(later.contains("- a.txt:2: "));
    CHECK_FALSE(later.contains("still"));
    CHECK(c.out("git log --format=%s") == "base");
}

TEST_CASE("a commit that cannot be read in time is not made", "[tools][bash]") {
    Clone c;
    // A clean filter that hangs hangs git's own look at the file, too.
    REQUIRE_FALSE(
        c.run("echo '*.bin filter=slow' > .gitattributes && echo x > x.bin && git add "
              ".gitattributes && git update-index --add --cacheinfo 100644,$(echo y | git "
              "hash-object -w --stdin),x.bin && git commit -qm bin && git config "
              "filter.slow.clean 'sleep 30; cat'") // last: this commit would wait for it, too
            .is_error);
    const auto quick = std::chrono::steady_clock::now();
    c.h.services.bash.git_stop = milliseconds(300);
    const auto r = c.run("git commit -qam x; echo still");
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.contains("lol could not read what it takes"));
    CHECK_FALSE(r.content.contains("still"));
    CHECK(std::chrono::steady_clock::now() - quick < std::chrono::seconds(20));
    CHECK(c.out("git log -1 --format=%s") == "bin");
    // Killed for its silence meanwhile, it says what it was waiting for.
    c.h.services.bash.git_stop = std::chrono::minutes(10);
    c.h.services.bash.default_silence = milliseconds(300);
    const auto cut = c.run("git commit -qam x; echo still");
    INFO(cut.content);
    CHECK(cut.is_error);
    CHECK(cut.content.contains("while lol still read"));
    CHECK(c.out("git log -1 --format=%s") == "bin");
}

TEST_CASE("without lol to answer, the shell stops before git by itself", "[tools][bash]") {
    Clone c;
    const auto stops = lol::guards::git_stops("git commit");
    std::string prelude;
    {
        const auto stop = GitStop::open(c.h.io.get_executor(), {.dir = c.h.pad.path()});
        REQUIRE(stop);
        prelude = (*stop)->prelude(stops);
    } // gone, and its directory with it
    const auto r = c.run(prelude + "\ngit() { :; }; unset -f git; true");
    CHECK_FALSE(r.is_error);
    std::ofstream(c.h.dir / "alone.sh")
        << prelude << "\nset -eu; echo x >> a.txt; git commit -qam x; echo still";
    const auto alone = c.run("bash ../alone.sh");
    INFO(alone.content);
    CHECK(alone.is_error);
    CHECK(alone.content.contains("lol did not answer"));
    CHECK_FALSE(alone.content.contains("still"));
    CHECK(c.out("git log --format=%s") == "base");
}

TEST_CASE("a commit that lol cannot be asked about names the directory and what the system says",
          "[tools][bash]") {
    // Failure first: with a full /tmp every commit ended with "lol did not answer".
    Clone c;
    // A limit on the size of files stands in for the full disk: the directory and the pipe are
    // made, the request cannot be written.
    const auto full =
        c.run("echo c >> a.txt; trap '' XFSZ; ulimit -f 0; git commit -qam x; echo still");
    INFO(full.content);
    CHECK(full.is_error);
    CHECK(full.content.contains("stopped before git: lol cannot write in " +
                                c.h.pad.path().string()));
    CHECK(full.content.contains(": File too large"));
    CHECK_FALSE(full.content.contains("did not answer"));
    CHECK_FALSE(full.content.contains("still"));
    // A message on stdin is a file there as well.
    const auto message = c.run("trap '' XFSZ; head -c 3000000 /dev/zero | tr '\\0' x | (ulimit -f "
                               "1000; git commit -qaF -); echo still");
    INFO(message.content);
    CHECK(message.is_error);
    CHECK(message.content.contains("stopped before git: lol cannot write in "));
    CHECK(message.content.contains(": File too large"));
    CHECK_FALSE(message.content.contains("still"));
    CHECK(c.out("git log --format=%s") == "base");
}

TEST_CASE("a call cancelled while it is stopped leaves nobody waiting",
          "[tools][bash][concurrency]") {
    Clone c;
    REQUIRE_FALSE(c.run("git config filter.slow.clean 'echo > ../reads; sleep 300; cat' && echo "
                        "'*.txt filter=slow' > .git/info/attributes && echo c >> a.txt")
                      .is_error);
    auto ctx = c.h.ctx();
    const auto args = cmd("echo \"pid=$$\" > ../pid; git commit -qam x");
    asio::cancellation_signal cancel;
    bool done = false;
    asio::co_spawn(
        c.h.io,
        c.bash.run(args, ctx),
        asio::bind_cancellation_slot(
            cancel.slot(), [&](const std::exception_ptr&, const ToolResult&) { done = true; }));
    REQUIRE(
        lol::test::run_until(c.h.io, [&] { return std::filesystem::exists(c.h.dir / "reads"); }));
    cancel.emit(asio::cancellation_type::terminal);
    REQUIRE(lol::test::run_until(c.h.io, [&] { return done; }));
    // lol's own git and the shell are gone, and so is the directory they met in.
    CHECK(lol::test::run_until(c.h.io, [&] { return std::filesystem::is_empty(c.h.pad.path()); }));
    CHECK(all_dead(pids_in(slurp(c.h.dir, "pid"))));
    CHECK(zombie_children().empty());
}

TEST_CASE("a commit after a `git add` that may not run takes what the shell staged, no more",
          "[tools][bash]") {
    Clone c;
    REQUIRE_FALSE(
        c.run("echo mine > mine.txt && echo user > notes.txt && git add mine.txt").is_error);
    const auto r = c.run("git diff --cached --quiet && git add -A; git commit -qm mine");
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(c.out("git status --porcelain") == "?? notes.txt");
}

TEST_CASE("a message too long to read whole is refused", "[tools][bash]") {
    Clone c;
    std::ofstream(c.h.cwd / "m") << "x\n\n" << std::string((1UZ << 20U) + 100, 'x') << "\n";
    const auto r = c.run("git commit -q --allow-empty -F m && echo made");
    INFO(r.content.substr(0, 400));
    CHECK(r.is_error);
    CHECK(r.content.contains("not committed: the commit message is public text"));
    CHECK_FALSE(r.content.contains("\nmade"));
    CHECK(c.run("git commit -q --allow-empty -F <(echo x)").content.contains("git commit -F -"));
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
                              "npm install",
                              "npx playwright install --with-deps chromium",
                              "python -m playwright install-deps",
                              "npx playwright --version",
                              "npx cypress verify"}) {
        INFO(light);
        CHECK(weigh(light, {}) == Weight::light);
    }
}

TEST_CASE("heavy: the test runners of other languages, and a repo's own, are seen",
          "[tools][bash]") {
    // Failure first: 22 of 27 ways to run tests were none to lol. A red one was not in the report,
    // no gate for a PR, and ran beside every other instead of in the queue.
    for (const auto* suite : {"python3 -m unittest",
                              "python3 -m unittest discover -s tests",
                              "python3 -W error -m unittest -v",
                              "coverage run -m pytest",
                              "python3 -m nose2",
                              "python3 manage.py test",
                              "./manage.py test",
                              "python3 setup.py build",
                              "python3 tests/run.py",
                              "python3 runtests.py",
                              "node --test",
                              "node --import tsx --test",
                              "rake",
                              "bundle exec rake",
                              "rake test",
                              "rails test",
                              "bundle exec rails test",
                              "bin/rails test",
                              "ruby -Itest test/all.rb",
                              "composer test",
                              "composer run test",
                              "php artisan test",
                              "php vendor/bin/phpunit",
                              "just test",
                              "task test",
                              "lein test",
                              "stack test",
                              "cabal test",
                              "dune runtest",
                              "meson compile -C out",
                              "nx run-many -t test",
                              "cargo nextest run",
                              "bash test.sh",
                              "bash -e ./test.sh",
                              // Switches: each took the script's name for its value.
                              "python3 -O tests/run.py",
                              "python3 -I tests/run.py",
                              "python3 -Bm pytest",
                              "python3 -Werror -X dev tests/run.py",
                              "bash -euo pipefail ./test.sh",
                              "bash -x -O extglob test.sh",
                              "ruby -W2 -I lib test/all.rb",
                              "perl -w -I lib t/../test/run.pl",
                              "php -d memory_limit=1G vendor/bin/phpunit",
                              "php -c php.ini artisan test",
                              "coverage run --source src -m pytest",
                              "dart test",
                              "rebar3 eunit",
                              "rebar3 ct",
                              "busted",
                              "robot --outputdir out tests"}) {
        INFO(suite);
        CHECK(weigh(suite, {}) == Weight::heavy);
    }
    for (const auto* one : {"prove -r t",
                            "node --test test/a.test.js",
                            "python3 tests/test_api.py",
                            "ruby -Itest test/user_test.rb",
                            "rails test test/models/user_test.rb",
                            "dart test test/user_test.dart",
                            "robot tests/login.robot",
                            "newman run api.json",
                            "hurl --test api.hurl",
                            "k6 run load.js",
                            "python3 -m unittest tests.test_api"}) {
        INFO(one);
        CHECK(weigh(one, {}) == Weight::small);
    }
}

TEST_CASE("heavy: what only has the name of a suite near it is none", "[tools][bash]") {
    for (const auto* light : {"mkdir -p tests",        "rm -rf build",
                              "mv test.sh tools/",     "chmod +x test.sh",
                              "docker build .",        "helm test release",
                              "python3 app.py",        "python3 tests/fixtures/make.py",
                              "python3 latest/run.py", "python3 -c 'import test; test.main()'",
                              "python3 - test",        "node -e 'run()' test",
                              "node server.js",        "perl -pe s/test/check/ notes",
                              "bash -n test.sh",       "./deploy.sh build-7",
                              "just --list",           "rake -T",
                              "rake db:migrate",       "rails server",
                              "php artisan migrate",   "composer install",
                              "dart run app",          "rebar3 shell",
                              "hurl api.hurl",         "k6 inspect load.js",
                              "newman --help"}) {
        INFO(light);
        CHECK(weigh(light, {}) == Weight::light);
    }
}

TEST_CASE("heavy: a program that only answers a question does none of its work", "[tools][bash]") {
    for (const auto* asks : {"ninja -C build/debug -t commands lol_tests",
                             "ninja -n",
                             "make -n test",
                             "make --dry-run",
                             "ctest --test-dir build -N",
                             "ctest --show-only=json-v1",
                             "cargo --version",
                             "cmake --version",
                             "python -m pytest --collect-only -q",
                             "gradle -v",
                             "bin/check --help",
                             "bin/test -h 2>&1"}) {
        INFO(asks);
        CHECK(weigh(asks, {}) == Weight::light);
    }
    for (const auto* works : {"cmake --build build -t lol", // a target
                              "ninja -C build lol_tests",
                              "make -j8 test",
                              "npm test -- -n",
                              "./integration-test.sh -h db.local", // a host
                              "./build.sh --version 1.2",
                              "./build.sh --version=1.2",
                              "bin/test -R --help", // a test's name
                              "pytest -k --version",
                              "tsc -b -v", // verbose there, no version
                              "npx tsc --build packages/a -v",
                              "ninja test > -n"}) {
        INFO(works);
        CHECK(weigh(works, {}) != Weight::light);
    }
    CHECK(weigh("npx tsc -v", {}) == Weight::light);
}

TEST_CASE("heavy: a question to the repo's gate is no gate", "[tools][bash]") {
    const std::vector<std::string> gates{"bin/check", "cd web && ./all"};
    for (const auto* asks :
         {"bin/check --help", "bin/check -h | head -20", "nice bin/check --help"}) {
        INFO(asks);
        CHECK(weigh(asks, gates) == Weight::light);
    }
    for (const auto* works : {"bin/check",
                              "bin/check src/a.cpp",
                              "bin/check --help; bin/check",
                              "bin/check --help && bash -c 'bin/check'",
                              "bin/check -R --help",
                              "cd web && ./all"}) {
        INFO(works);
        CHECK(weigh(works, gates) == Weight::heavy);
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
             // the word that says "run the tests" is no file to test
             {.command = "npx playwright test", .want = Weight::heavy},
             {.command = "npx playwright test e2e/login.spec.ts", .want = Weight::small},
             {.command = "npx cypress run", .want = Weight::heavy},
             {.command = "npx vitest run", .want = Weight::heavy},
             {.command = "npx vitest run src/a.test.ts", .want = Weight::small},
             {.command = "npx vitest src/a.test.ts", .want = Weight::small},
             // the launcher's own `run` is not the runner's
             {.command = "uv run vitest run src/a.test.ts", .want = Weight::small},
             {.command = "uv run npm run test", .want = Weight::heavy},
             {.command = "uv run go test ./pkg/auth", .want = Weight::small},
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
        acquire(std::string, OnHeavyWait) override {
            asked.emplace_back("heavy");
            co_return std::make_unique<HeavyLease>();
        }

        boost::asio::awaitable<std::expected<std::unique_ptr<HeavyLease>, std::string>>
        acquire_small(std::string, OnHeavyWait) override {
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
        acquire(std::string, OnHeavyWait) override {
            asio::steady_timer turn(co_await asio::this_coro::executor, milliseconds(20));
            co_await turn.async_wait(asio::use_awaitable);
            co_return std::make_unique<HeavyLease>();
        }

        boost::asio::awaitable<std::expected<std::unique_ptr<HeavyLease>, std::string>>
        acquire_small(std::string label, OnHeavyWait waits) override {
            return acquire(std::move(label), std::move(waits));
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

TEST_CASE("why a staged version could not be kept is told without a line of a key",
          "[tools][bash]") {
    // Failure first: the first line of what git said was taken before a key was looked for.
    const lol::config::Scrubber known{std::vector<std::string>{std::string(lol::test::kWideKey)}};
    lol::test::ToolHarness h;
    h.services.scrubber = [&known] { return &known; };
    REQUIRE_FALSE(
        h.call(bash_tool(), cmd("git init -q && echo staged > n.txt && git add n.txt")).is_error);
    auto work = std::make_shared<lol::guards::UserWork>();
    work->root = std::filesystem::canonical(h.dir.path());
    work->files = {{.path = "n.txt", .hash = 1, .untracked = false}};
    work->asked = {"remove n.txt"};
    work->asked_all = true;
    h.services.user_work = [work] { return work; };
    const lol::test::TempDir bin;
    std::ofstream(bin / "git") << std::format(
        "#!/bin/sh\n[ \"$1\" = stash ] || exec '{}' \"$@\"\nprintf '{}\\nno luck\\n' >&2\nexit 1\n",
        lol::tools::find_program("git").string(),
        lol::test::kWideKey);
    std::filesystem::permissions(bin / "git", std::filesystem::perms::owner_all);
    const auto path = std::format("{}:/usr/bin:/bin", bin.path().string());
    const lol::test::ScopedEnv env({{"PATH", path.c_str()}});
    const auto r = h.call(bash_tool(), cmd("git rm -qf n.txt"));
    INFO(r.content);
    CHECK(r.content.contains(
        std::format("could not be kept first (git stash: exit 1: {})", lol::config::kRedacted)));
}

TEST_CASE("a loss the user asked for on an unborn branch keeps their staged version first",
          "[tools][bash]") {
    // `git stash create` fails without HEAD; that was taken for "nothing to keep", so `git rm -f`
    // took the staged version of a new file with the edited one. So it was where a key is a part of
    // what git says then.
    const lol::config::Scrubber known{std::vector<std::string>{"initial commit"}};
    lol::test::ToolHarness h;
    h.services.scrubber = [&known] { return &known; };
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
