#include "lol/config/scrub.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/process.hpp"

#include "support/fake_key.hpp"
#include "support/platform.hpp"
#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"
#include "ui_pty.hpp"
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace lol::tools;
namespace asio = boost::asio;
using std::chrono::milliseconds;

namespace {

SpawnSpec sh(std::string script, const std::filesystem::path& cwd = "/") {
    return SpawnSpec{
        .argv = {"bash", "-c", std::move(script)}, .cwd = cwd, .env = child_environment({})};
}

asio::awaitable<std::string> read_all(asio::readable_pipe& p) {
    std::string out;
    std::array<char, 4096> buf{};
    for (;;) {
        auto awaited =
            co_await p.async_read_some(asio::buffer(buf), asio::as_tuple(asio::use_awaitable));
        auto& [ec, n] = awaited;
        out.append(buf.data(), n);
        if (ec) {
            co_return out;
        }
    }
}

bool gone(pid_t pgid) {
    // killed members can linger as zombies of init for a moment: poll briefly
    for (int i = 0; i < 100; ++i) {
        if (group_members(pgid).empty()) {
            return true;
        }
        std::this_thread::sleep_for(milliseconds(10));
    }
    return group_members(pgid).empty();
}

} // namespace

TEST_CASE("spawn fails with a named error for a missing program", "[tools][process]") {
    asio::io_context io;
    auto c =
        Child::spawn(io.get_executor(), SpawnSpec{.argv = {"lol-no-such-program-xyz"}, .cwd = "/"});
    REQUIRE_FALSE(c);
    CHECK(c.error().find("not found") != std::string::npos);
}

TEST_CASE("spawn rejects an empty argv", "[tools][process]") {
    asio::io_context io;
    REQUIRE_FALSE(Child::spawn(io.get_executor(), SpawnSpec{}));
}

TEST_CASE("child runs in its own process group with stdin /dev/null", "[tools][process]") {
    asio::io_context io;
    auto c = Child::spawn(io.get_executor(),
                          sh("ps -o pgid= -p $$; read x && echo got-input || echo eof"));
    REQUIRE(c);
    auto& child = **c;
    const auto out = lol::test::run(io, read_all(child.out()));
    const auto code = lol::test::run(io, child.wait());
    CHECK(code == 0);
    CHECK(out.find(std::to_string(child.pid())) != std::string::npos); // pgid == its own pid
    CHECK(out.find("eof") != std::string::npos);
    CHECK(child.reaped());
}

TEST_CASE("a command cannot reach lol's terminal: a tty prompt fails at once, nothing painted",
          "[tools][process]") {
    // lol on a real terminal (the pty), a command that prompts on /dev/tty as sudo, ssh-keygen and
    // pinentry do. Sharing lol's session, the prompt painted over the screen and the line the user
    // typed next went to the command (or it stopped on SIGTTIN and hung): a command has no tty.
    lol::ui::test::PtyChild lol_on_tty(24, 80, [] {
        asio::io_context io;
        const auto start = std::chrono::steady_clock::now();
        auto r = lol::test::run(
            io,
            run_command(sh("echo PAINTED-PROMPT >/dev/tty; read x </dev/tty; echo rc=$?"),
                        nullptr,
                        1024,
                        milliseconds(5000)));
        const auto took = std::chrono::steady_clock::now() - start;
        if (!r || r->out.find("rc=0") != std::string::npos || took >= milliseconds(1000)) {
            return 1;
        }
        std::printf("ASKED\n"); // NOLINT(cppcoreguidelines-pro-type-vararg): the pty's reader
        (void)std::fflush(stdout);
        std::string line(64, '\0');
        const auto n = ::read(STDIN_FILENO, line.data(), line.size()); // lol still has the line
        return n > 0 && line.starts_with("next line") ? 0 : 2;
    });
    REQUIRE(lol_on_tty.ok());
    REQUIRE(lol_on_tty.wait_for("ASKED", std::chrono::seconds{10}));
    lol_on_tty.type("next line\n");
    CHECK(lol_on_tty.wait_exit() == 0);
    CHECK(lol_on_tty.output().find("PAINTED-PROMPT") == std::string::npos);
}

TEST_CASE("exit status and signal deaths map to shell codes", "[tools][process]") {
    asio::io_context io;
    auto a = Child::spawn(io.get_executor(), sh("exit 7"));
    REQUIRE(a);
    CHECK(lol::test::run(io, (*a)->wait()) == 7);
    auto b = Child::spawn(io.get_executor(), sh("kill -KILL $$"));
    REQUIRE(b);
    CHECK(lol::test::run(io, (*b)->wait()) == 128 + SIGKILL);
    CHECK((*b)->term_signal() == SIGKILL);
    CHECK_FALSE((*b)->killed_by_us());
}

TEST_CASE("the environment is non-interactive and free of provider keys", "[tools][process]") {
    const lol::test::ScopedEnv vars{{"OPENAI_API_KEY", "sk-test-not-a-real-key"},
                                    {"LOL_PRIVATE_SOCKET", "x"},
                                    {"MY_CONFIGURED_KEY", "y"}};
    const auto env =
        child_environment({.strip = {"MY_CONFIGURED_KEY"}, .set = {"LOL_TOOL_CALL_ID=c1"}});
    auto has = [&](std::string_view kv) { return std::ranges::find(env, kv) != env.end(); };
    auto has_key = [&](std::string_view k) {
        return std::ranges::any_of(
            env, [k](const std::string& e) { return e.starts_with(std::string(k) + "="); });
    };
    CHECK_FALSE(has_key("OPENAI_API_KEY"));
    CHECK_FALSE(has_key("LOL_PRIVATE_SOCKET"));
    CHECK_FALSE(has_key("MY_CONFIGURED_KEY"));
    CHECK(has("GIT_TERMINAL_PROMPT=0"));
    CHECK(has("PAGER=cat"));
    CHECK(has("PYTHONUNBUFFERED=1"));
    CHECK(has("LOL_AGENT=1"));
    CHECK(has("LOL_TOOL_CALL_ID=c1"));
}

TEST_CASE("a project's own tests see the user's NO_COLOR and CI, never lol's", "[tools][process]") {
    // NO_COLOR=1 failed the colour tests of a green suite, CI=1 a new snapshot (Bun, Jest and
    // Vitest write none there): red under lol alone, and an agent then "fixes" healthy code.
    asio::io_context io;
    const auto seen = [&io] {
        auto out = lol::test::run(
            io,
            run_command(
                sh("echo ${NO_COLOR-unset} ${CI-unset}"), nullptr, 4096, milliseconds(10'000)));
        REQUIRE(out);
        return out->out;
    };
    const lol::test::ScopedEnv own{{"NO_COLOR", "yes"}, {"CI", "true"}}; // puts back what was there
    CHECK(seen() == "yes true\n");
    ::unsetenv("NO_COLOR"); // NOLINT(concurrency-mt-unsafe)
    ::unsetenv("CI");       // NOLINT(concurrency-mt-unsafe)
    CHECK(seen() == "unset unset\n");
}

TEST_CASE("the user's git config from the environment is kept, lol's added after it",
          "[tools][process]") {
    const lol::test::ScopedEnv vars{{"GIT_CONFIG_COUNT", "1"},
                                    {"GIT_CONFIG_KEY_0", "safe.directory"},
                                    {"GIT_CONFIG_VALUE_0", "*"}};
    const auto env = child_environment({});
    auto has = [&](std::string_view kv) { return std::ranges::find(env, kv) != env.end(); };
    CHECK(has("GIT_CONFIG_COUNT=4"));
    CHECK(has("GIT_CONFIG_KEY_0=safe.directory"));
    CHECK(has("GIT_CONFIG_VALUE_0=*"));
    CHECK(has("GIT_CONFIG_KEY_1=core.pager"));
    CHECK(has("GIT_CONFIG_VALUE_1=cat"));
    CHECK(has("GIT_CONFIG_KEY_2=core.editor"));
    CHECK(has("GIT_CONFIG_VALUE_2=true"));
    CHECK(has("GIT_CONFIG_KEY_3=push.autoSetupRemote")); // the first push of a new branch
}

TEST_CASE("the user's choice of git config files reaches the command", "[tools][process]") {
    // GIT_CONFIG_GLOBAL and GIT_CONFIG_NOSYSTEM are not numbered entries: dropping them made git
    // read a config the user had turned away (a `safe.directory = *` the user did not want).
    const lol::test::ScopedEnv vars{{"GIT_CONFIG_GLOBAL", "/dev/null"},
                                    {"GIT_CONFIG_NOSYSTEM", "1"},
                                    {"GIT_CONFIG_KEY_7", "stale.entry"}};
    const auto env = child_environment({});
    auto has = [&](std::string_view kv) { return std::ranges::find(env, kv) != env.end(); };
    CHECK(has("GIT_CONFIG_GLOBAL=/dev/null"));
    CHECK(has("GIT_CONFIG_NOSYSTEM=1"));
    CHECK_FALSE(has("GIT_CONFIG_KEY_7=stale.entry")); // without a count, git ignores it anyway
}

TEST_CASE("a broken GIT_CONFIG_COUNT in the environment is replaced by lol's own",
          "[tools][process]") {
    const lol::test::ScopedEnv vars{{"GIT_CONFIG_COUNT", "many"}};
    const auto env = child_environment({});
    CHECK(std::ranges::find(env, std::string("GIT_CONFIG_COUNT=3")) != env.end());
}

TEST_CASE("a GIT_CONFIG_COUNT whose entries are missing is replaced by lol's own",
          "[tools][process]") {
    // A count of 1 without GIT_CONFIG_KEY_0 became a count of 3 with entry 0 missing: git then
    // refused to run at all.
    const lol::test::ScopedEnv vars{{"GIT_CONFIG_COUNT", "2"},
                                    {"GIT_CONFIG_KEY_0", "user.name"},
                                    {"GIT_CONFIG_VALUE_0", "someone"},
                                    {"GIT_CONFIG_KEY_1", "user.email"}};
    ::unsetenv("GIT_CONFIG_VALUE_1"); // NOLINT(concurrency-mt-unsafe): one thread here
    const auto env = child_environment({});
    auto has = [&](std::string_view kv) { return std::ranges::find(env, kv) != env.end(); };
    CHECK(has("GIT_CONFIG_COUNT=3"));
    CHECK(has("GIT_CONFIG_KEY_0=core.pager"));
    CHECK(has("GIT_CONFIG_KEY_1=core.editor"));
    CHECK(has("GIT_CONFIG_VALUE_1=true"));
    CHECK_FALSE(has("GIT_CONFIG_KEY_1=user.email"));
}

TEST_CASE("the environment points gpg at no terminal", "[tools][process]") {
    // pinentry opens $GPG_TTY even when the command has no controlling terminal
    const lol::test::ScopedEnv vars{{"GPG_TTY", "/dev/pts/0"}};
    const auto env = child_environment({});
    CHECK(
        std::ranges::none_of(env, [](const std::string& e) { return e.starts_with("GPG_TTY="); }));
}

TEST_CASE("kill_tree takes down grandchildren and leaves no zombie", "[tools][process]") {
    asio::io_context io;
    // the shell ignores TERM; its grandchild sleeps: the ladder must escalate to KILL
    auto c = Child::spawn(io.get_executor(), sh("trap '' TERM; sleep 30 & sleep 30 & wait"));
    REQUIRE(c);
    const pid_t pgid = (*c)->pid();
    // the shell and both sleeps: they started after the trap was set
    REQUIRE(lol::test::poll_until([&] { return group_members(pgid).size() == 3; }));
    const auto outcome = lol::test::run(io, (*c)->kill_tree(milliseconds(200)));
    CHECK(outcome == KillOutcome::killed);
    CHECK(gone(pgid));
    CHECK((*c)->reaped());
    CHECK(zombie_children().empty());
}

TEST_CASE("the destructor kills an unreaped child's whole group", "[tools][process]") {
    asio::io_context io;
    pid_t pgid = 0;
    {
        auto c = Child::spawn(io.get_executor(), sh("sleep 30 & sleep 30 & wait"));
        REQUIRE(c);
        pgid = (*c)->pid();
        (*c)->set_grace(milliseconds(200));
        REQUIRE(lol::test::poll_until([&] { return group_members(pgid).size() == 3; }));
    }
    CHECK(gone(pgid));
    CHECK(zombie_children().empty());
}

TEST_CASE("cancelling a wait and dropping the child leaves nothing",
          "[tools][process][concurrency]") {
    asio::io_context io;
    auto c = Child::spawn(io.get_executor(), sh("sleep 30"));
    REQUIRE(c);
    std::shared_ptr<Child> child(std::move(*c));
    const pid_t pgid = child->pid();
    asio::cancellation_signal cancel;
    bool aborted = false;
    asio::co_spawn(
        io,
        [](std::shared_ptr<Child> waited) -> asio::awaitable<int> {
            co_return co_await waited->wait();
        }(child),
        asio::bind_cancellation_slot(cancel.slot(),
                                     [&](std::exception_ptr e, int) { aborted = e != nullptr; }));
    io.run_for(milliseconds(50));
    cancel.emit(asio::cancellation_type::terminal);
    io.run_for(milliseconds(50));
    CHECK(aborted);
    child->set_grace(milliseconds(100));
    child.reset();
    io.run_for(milliseconds(10));
    CHECK(gone(pgid));
}

TEST_CASE("a child dies when its parent is SIGKILLed (pdeathsig)", "[tools][process]") {
    // A middle process spawns a Child then dies by SIGKILL; the grandchild must not survive.
    int fds[2];
    REQUIRE(::pipe(fds) == 0);
    const pid_t middle = ::fork();
    REQUIRE(middle >= 0);
    if (middle == 0) {
        ::close(fds[0]);
        asio::io_context io;
        auto c = Child::spawn(io.get_executor(), sh("sleep 30"));
        const pid_t pid = c ? (*c)->pid() : -1;
        // the parent fails the test if the pid never arrives; nothing to do with a short write
        if (::write(fds[1], &pid, sizeof pid) != static_cast<ssize_t>(sizeof pid) || pid < 0) {
            ::_exit(1); // a failed spawn: exit, never pause with nothing to wait for
        }
        ::pause();
        ::_exit(0);
    }

    // The middle process is killed and reaped on every exit, a failed REQUIRE below included.
    struct Reaper {
        pid_t pid;

        explicit Reaper(pid_t p) : pid(p) {}

        Reaper(const Reaper&) = delete;
        Reaper& operator=(const Reaper&) = delete;
        Reaper(Reaper&&) = delete;
        Reaper& operator=(Reaper&&) = delete;

        ~Reaper() {
            ::kill(pid, SIGKILL);
            int status = 0;
            ::waitpid(pid, &status, 0);
        }
    };

    std::optional<Reaper> reaper(std::in_place, middle);
    ::close(fds[1]);
    pid_t grandchild = -1;
    REQUIRE(::read(fds[0], &grandchild, sizeof grandchild) == sizeof grandchild);
    ::close(fds[0]);
    REQUIRE(grandchild > 0);
    reaper.reset(); // SIGKILL the middle and reap it: pdeathsig must take the grandchild along
    CHECK(gone(grandchild));
}

TEST_CASE("a command runs only once whoever ends it knows its group", "[tools][process]") {
    // A middle process is killed while it is told of the group. What the command would have put in
    // the background by then ran on: nobody had written it down.
    const lol::test::TempDir dir;
    const auto ran = dir.path() / "ran";
    int fds[2];
    REQUIRE(::pipe(fds) == 0);
    const pid_t middle = ::fork();
    REQUIRE(middle >= 0);
    if (middle == 0) {
        ::close(fds[0]);
        asio::io_context io;
        auto spec = sh(std::format("sleep 30 & : > '{}'; sleep 30", ran.string()));
        spec.hooks.on_spawn = [&](pid_t pgid, std::string_view) -> std::uint64_t {
            for (int i = 0; i < 20 && !std::filesystem::exists(ran); ++i) {
                std::this_thread::sleep_for(milliseconds(10)); // time enough to run too early
            }
            (void)!::write(fds[1], &pgid, sizeof pgid);
            ::raise(SIGKILL);
            return 0;
        };
        ::_exit(Child::spawn(io.get_executor(), spec) ? 2 : 1); // never comes here
    }
    ::close(fds[1]);
    pid_t pgid = -1;
    CHECK(::read(fds[0], &pgid, sizeof pgid) == sizeof pgid);
    ::close(fds[0]);
    int status = 0;
    REQUIRE(::waitpid(middle, &status, 0) == middle);
    CHECK(WTERMSIG(status) == SIGKILL);
    REQUIRE(pgid > 0);
    CHECK(gone(pgid));
    (void)::kill(-pgid, SIGKILL); // a red run leaves nothing either
    CHECK_FALSE(std::filesystem::exists(ran));
}

TEST_CASE("a program that could not start is told as ended", "[tools][process]") {
    asio::io_context io;
    const lol::test::TempDir dir;
    const auto script = put(dir, "not-executable.sh", "#!/bin/sh\necho hi\n");
    std::vector<pid_t> started;
    std::vector<std::uint64_t> ended;
    auto c = Child::spawn(
        io.get_executor(),
        SpawnSpec{.argv = {script.string()},
                  .cwd = "/",
                  .hooks = {.on_spawn =
                                [&](pid_t pgid, std::string_view) {
                                    started.push_back(pgid);
                                    return std::uint64_t{7};
                                },
                            .on_exit = [&](std::uint64_t token) { ended.push_back(token); }}});
    REQUIRE_FALSE(c);
    CHECK(started.size() == 1);
    CHECK(ended == std::vector<std::uint64_t>{7});
}

TEST_CASE("reported_cwd reads fd 3", "[tools][process]") {
    asio::io_context io;
    lol::test::TempDir dir;
    auto spec = sh("cd " + dir.path().string() + " && pwd -P >&3");
    spec.report_cwd = true;
    auto c = Child::spawn(io.get_executor(), spec);
    REQUIRE(c);
    (void)lol::test::run(io, read_all((*c)->out()));
    CHECK(lol::test::run(io, (*c)->wait()) == 0);
    CHECK(lol::test::must((*c)->reported_cwd()) == dir.path());
}

TEST_CASE("run_command collects stdout and stderr separately", "[tools][process]") {
    asio::io_context io;
    auto r = lol::test::run(
        io, run_command(sh("echo out; echo err >&2; exit 3"), nullptr, 1024, milliseconds(5000)));
    REQUIRE(r);
    CHECK(r->exit_code == 3);
    CHECK(r->out == "out\n");
    CHECK(r->err.contains("err"));
}

TEST_CASE("run_command kills a command past its deadline", "[tools][process]") {
    asio::io_context io;
    auto r = lol::test::run(io, run_command(sh("sleep 30"), nullptr, 1024, milliseconds(200)));
    REQUIRE_FALSE(r);
    CHECK(r.error().find("deadline") != std::string::npos);
    CHECK(zombie_children().empty());
}

TEST_CASE("a child whose exit no descriptor tells is looked at less often as it runs on",
          "[tools][process]") {
    // Failure first: every 50 ms, for a server that is up all day.
    using namespace std::chrono_literals;
    using lol::tools::next_look;
    CHECK(next_look(0ms) == 50ms);
    CHECK(next_look(1s) == 50ms);
    CHECK(next_look(10s) == 500ms);
    CHECK(next_look(std::chrono::hours(24)) == 1000ms);
}

TEST_CASE("run_command returns at its deadline when a process outside the group holds its output",
          "[tools][process]") {
    asio::io_context io;
    lol::test::TempDir dir;
    // The command exits at once; its escaped child (own session) keeps both pipes open.
    const auto t0 = std::chrono::steady_clock::now();
    const auto r = lol::test::run(
        io,
        run_command(sh(std::format("setsid sleep 20 & echo $! > '{}'", (dir / "pid").string())),
                    nullptr,
                    1024,
                    milliseconds(500)));
    const auto took = std::chrono::steady_clock::now() - t0;
    pid_t escaped = 0;
    std::ifstream(dir / "pid") >> escaped;
    REQUIRE(escaped > 0);
    ::kill(escaped, SIGKILL);
    REQUIRE_FALSE(r);
    CHECK(r.error().find("deadline") != std::string::npos);
    CHECK(took < std::chrono::seconds(15)); // not the 20 s the holder lives
}

TEST_CASE("run_command caps stdout and says so", "[tools][process]") {
    asio::io_context io;
    auto r = lol::test::run(
        io, run_command(sh("head -c 10000 /dev/zero"), nullptr, 100, milliseconds(5000)));
    REQUIRE(r);
    CHECK(r->out.size() == 100);
    CHECK(r->truncated);
}

TEST_CASE("run_command cuts its stdout through no key", "[tools][process]") {
    // Failure first: the cap cut wherever it was. A key is known by all of it, however long: as
    // much is read past the cap.
    for (const auto& key : {std::string(lol::test::kWideKey), lol::test::long_key()}) {
        const lol::config::Scrubber known{std::vector<std::string>{key}};
        for (const std::size_t cap : {4UZ, 20UZ, 40UZ}) {
            CAPTURE(key.size(), cap);
            asio::io_context io;
            const auto r =
                lol::test::run(io,
                               run_command(sh(std::format("printf 'ab\\n{}\\nmore'", key)),
                                           &known,
                                           cap,
                                           milliseconds(5000)));
            REQUIRE(r);
            CHECK(r->out == "ab\n");
            CHECK(r->truncated);
        }
    }
}

TEST_CASE("what a command says on stderr has a mark for each key", "[tools][process]") {
    // Failure first: it came as it was, and whoever picked a line of it, as errors do, showed that
    // line of a key that goes over several.
    const lol::config::Scrubber known{std::vector<std::string>{std::string(lol::test::kWideKey)}};
    const auto script = std::format("printf '{}\\nno luck\\n' >&2; exit 1", lol::test::kWideKey);
    asio::io_context io;
    const auto whole = lol::test::run(io, run_command(sh(script), &known, 64, milliseconds(5000)));
    REQUIRE(whole);
    CHECK(whole->err.shown() == std::format("{}\nno luck\n", lol::config::kRedacted));
    const auto streamed = lol::test::run(
        io,
        stream_command(
            sh(script), &known, [](std::string_view) { return true; }, milliseconds(5000)));
    REQUIRE(streamed);
    CHECK(streamed->err.shown() == whole->err.shown());
}

TEST_CASE("find_program looks on PATH", "[tools][process]") {
    CHECK_FALSE(find_program("bash").empty());
    CHECK(find_program("lol-no-such-program-xyz").empty());
}

TEST_CASE("200 spawns while other threads allocate never hang between fork and exec",
          "[tools][process][concurrency][slow]") {
    // lol is multithreaded: a child that allocates after fork can deadlock on a lock another
    // thread held at that instant (malloc's, ASan's). The child must run only
    // async-signal-safe calls, so this never hangs, however busy the other threads are.
    // A watchdog ends the test when a spawn never returns: by the spawns, as a loaded machine may
    // take minutes for all of them.
    std::atomic<int> spawned = 0;
    std::jthread watchdog([&spawned](const std::stop_token& done) {
        std::mutex m;
        std::condition_variable_any cv;
        std::unique_lock lock(m);
        for (int before = -1; before != spawned;) {
            before = spawned;
            cv.wait_for(lock, done, std::chrono::seconds(60), [] { return false; });
            if (done.stop_requested()) {
                return;
            }
        }
        std::fputs(std::format("no spawn in 60 s after {} of 200: a child hung between fork and "
                               "exec\n",
                               spawned.load())
                       .c_str(),
                   stderr);
        std::abort();
    });
    std::vector<std::jthread> churn; // destroyed first: stop requested, then joined
    for (int t = 0; t < 4; ++t) {
        churn.emplace_back([](const std::stop_token& stop) {
            std::vector<std::string> keep;
            while (!stop.stop_requested()) {
                keep.emplace_back(std::string(97, 'x'));
                if (keep.size() > 512) {
                    keep.clear();
                }
            }
        });
    }
    asio::io_context io;
    for (int i = 0; i < 200; ++i) {
        auto spec = sh("exit 3");
        spec.hooks.on_spawn = [](pid_t, std::string_view) { return std::uint64_t{1}; };
        auto c = Child::spawn(io.get_executor(), spec); // held at its exec until the hook is done
        REQUIRE(c);
        CHECK(lol::test::run(io, (*c)->wait()) == 3);
        ++spawned;
    }
}

TEST_CASE("an exec failure is reported with errno, and the child is reaped", "[tools][process]") {
    asio::io_context io;
    lol::test::TempDir dir;
    const auto script = put(dir, "not-executable.sh", "#!/bin/sh\necho hi\n");
    auto c = Child::spawn(io.get_executor(), SpawnSpec{.argv = {script.string()}, .cwd = "/"});
    REQUIRE_FALSE(c);
    CHECK(c.error().find("Permission denied") != std::string::npos);
    // The failed child was reaped: no child of this process is left a zombie. Not "no child at
    // all": a shard runs many cases in this process, and an earlier one may own a live child.
    CHECK(::waitpid(-1, nullptr, WNOHANG) <= 0);
}

TEST_CASE("a child starts with no signal blocked even when the spawning thread blocks one",
          "[tools][process]") {
    asio::io_context io;
    sigset_t usr1;
    sigset_t old;
    sigemptyset(&usr1);
    sigaddset(&usr1, SIGUSR1);
    REQUIRE(::pthread_sigmask(SIG_BLOCK, &usr1, &old) == 0);
    auto c = Child::spawn(io.get_executor(), sh(lol::test::kNoSignalBlocked));
    REQUIRE(::pthread_sigmask(SIG_SETMASK, &old, nullptr) == 0);
    REQUIRE(c);
    CHECK(lol::test::run(io, (*c)->wait()) == 0);
}

TEST_CASE("a child inherits no descriptor lol opened without CLOEXEC", "[tools][process]") {
    asio::io_context io;
    // No O_CLOEXEC, as some libraries do; closed on every exit, a failed REQUIRE included.
    const lol::tools::UniqueFd leaked(::open("/dev/null", O_RDONLY));
    REQUIRE(leaked);
    auto c = Child::spawn(io.get_executor(), sh(std::format("test -e /dev/fd/{}", leaked.get())));
    REQUIRE(c);
    CHECK(lol::test::run(io, (*c)->wait()) == 1);
}

TEST_CASE("a child starts with SIGPIPE at its default even when lol ignores it",
          "[tools][process]") {
    asio::io_context io;
    const lol::test::ScopedSignal ignored(SIGPIPE, SIG_IGN); // back on every exit
    REQUIRE(ignored.ok());
    auto c = Child::spawn(io.get_executor(), sh(lol::test::kNoSignalIgnored));
    REQUIRE(c);
    CHECK(lol::test::run(io, (*c)->wait()) == 0);
}
