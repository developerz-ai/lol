#include "lol/app/secret_env.hpp"
#include "lol/app/shell.hpp"
#include "lol/app/tree_change.hpp"
#include "lol/config/scrub.hpp"

#include "support/fake_key.hpp"
#include "support/process_state.hpp"
#include "support/temp_dir.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace {

using ShellRun = std::expected<lol::agent::ShellResult, std::string>;

asio::awaitable<ShellRun> run_then_flag(lol::app::ProcessShell* shell, std::atomic<bool>* done) {
    auto result = co_await shell->run("sleep 0.5; echo ok", {});
    *done = true;
    co_return result;
}

// Ticks every 20 ms on the caller's executor until `done`.
asio::awaitable<void> tick(const std::atomic<bool>* done, std::atomic<int>* ticks) {
    asio::steady_timer timer{co_await asio::this_coro::executor};
    while (!*done) {
        timer.expires_after(20ms);
        co_await timer.async_wait(asio::use_awaitable);
        ++*ticks;
    }
}

asio::awaitable<void> run_to_the_end(lol::app::ProcessShell* shell) {
    static_cast<void>(co_await shell->run("exit 0", {}));
}

} // namespace

TEST_CASE("shell: a running command never blocks the caller's executor", "[app]") {
    asio::io_context io; // one thread: the agent strand stand-in
    asio::thread_pool blocking{1};
    lol::app::ProcessShell shell{blocking.get_executor()};

    std::atomic<bool> done{false};
    std::atomic<int> ticks{0};
    auto result = asio::co_spawn(io, run_then_flag(&shell, &done), asio::use_future);
    asio::co_spawn(io, tick(&done, &ticks), asio::detached);
    io.run();
    blocking.join();

    const auto ran = result.get();
    REQUIRE(ran.has_value());
    CHECK(ran->exit_code == 0);
    CHECK(ran->output == "ok\n");
    CHECK(ticks >= 10); // 500 ms at 20 ms per tick; a blocked io thread ticks at most once
}

// For TSan: the cancel and the command's coroutine meet on the pool, which has several threads.
TEST_CASE("shell: a cancel that meets a starting command is not a data race",
          "[app][concurrency]") {
    asio::thread_pool blocking{3};
    lol::app::ProcessShell shell{blocking.get_executor()};

    int ended = 0;
    for (int round = 0; round < 200; ++round) {
        asio::io_context io;
        asio::cancellation_signal esc;
        asio::co_spawn(io,
                       run_to_the_end(&shell),
                       asio::bind_cancellation_slot(
                           esc.slot(), [&ended](const std::exception_ptr&) { ++ended; }));
        io.poll(); // the command is handed to the pool
        esc.emit(asio::cancellation_type::terminal);
        io.run();
    }
    blocking.join();
    CHECK(ended == 200);
}

TEST_CASE("shell: output past the cap is cut and says so", "[app]") {
    asio::io_context io;
    asio::thread_pool blocking{1};
    lol::app::ProcessShell shell{blocking.get_executor()};
    auto result = asio::co_spawn(
        io,
        [](lol::app::ProcessShell* sh) -> asio::awaitable<ShellRun> {
            co_return co_await sh->run("head -c 5000000 /dev/zero; echo small >&2", {});
        }(&shell),
        asio::use_future);
    io.run();
    blocking.join();
    const auto ran = result.get();
    REQUIRE(ran);
    CHECK(ran->truncated);
    CHECK(ran->output.size() == lol::app::kOutputCap + 6);
}

TEST_CASE("diff scan: a check loosened late in a huge diff is found, in bounded pieces", "[app]") {
    lol::app::DiffScanner scanner;
    // A 3 MB file, one hunk of added lines, the skip in its last line; fed in odd chunks.
    std::string diff = "diff --git a/test_t.py b/test_t.py\n--- a/test_t.py\n+++ b/test_t.py\n@@ "
                       "-0,0 +1,30001 @@\n";
    for (int i = 0; i < 30000; ++i) {
        diff += "+x = " + std::string(90, 'a') + "\n";
    }
    diff += "+@pytest.mark.skip\n";
    diff += "diff --git a/b.test.js b/b.test.js\n--- a/b.test.js\n+++ b/b.test.js\n@@ -4,1 +4,2 "
            "@@\n-ok()\n+ok()\n"
            "+it.only('x')\n";
    for (std::size_t at = 0; at < diff.size(); at += 7777) {
        scanner.feed(std::string_view(diff).substr(at, 7777));
    }
    const auto found = scanner.finish();
    REQUIRE(found.size() == 2);
    CHECK(found[0].file == "test_t.py");
    CHECK(found[0].line == 30001);
    CHECK(found[1].file == "b.test.js");
    CHECK(found[1].line == 5);
    CHECK(scanner.pieces() >= 3);
}

TEST_CASE("diff scan: an assertion one hunk takes out and the next puts back is not lost",
          "[app]") {
    lol::app::DiffScanner scanner;
    scanner.feed("diff --git a/tests/t.py b/tests/t.py\n--- a/tests/t.py\n+++ b/tests/t.py\n"
                 "@@ -3,1 +3,0 @@\n-    assert fee(1) == 2\n"
                 "@@ -20,0 +19,1 @@\n+    assert fee(1) == 2\n");
    CHECK(scanner.finish().empty());
    scanner.feed("diff --git a/tests/t.py b/tests/t.py\n--- a/tests/t.py\n+++ b/tests/t.py\n"
                 "@@ -3,1 +3,1 @@\n-    assert fee(1) == 2\n+    assert fee(1) == 3\n"
                 "@@ -20,1 +20,1 @@\n-    assert fee(2) == 4\n+    assert fee(2) == 5\n");
    CHECK(scanner.finish().size() ==
          2); // one for each assertion; the report puts a file's on one line
    CHECK(scanner.pieces() == 4);
}

TEST_CASE("diff scan: an added line over 1 MiB is said to be unscanned, not passed over", "[app]") {
    lol::app::DiffScanner scanner;
    std::string diff = "diff --git a/gen.cpp b/gen.cpp\n--- a/gen.cpp\n+++ b/gen.cpp\n"
                       "@@ -0,0 +1,2 @@\n+int ok;\n+";
    diff += std::string(lol::app::DiffScanner::kLineMax + 10, 'x') + " // NOLINT\n";
    for (std::size_t at = 0; at < diff.size(); at += 65536) {
        scanner.feed(std::string_view(diff).substr(at, 65536));
    }
    const auto found = scanner.finish();
    REQUIRE(found.size() == 1);
    CHECK(found[0].file == "gen.cpp");
    CHECK(found[0].line == 2);
    CHECK(found[0].what.starts_with("not scanned past its first 1 MiB"));
}

TEST_CASE("diff scan: the whole diff of a real checkout, streamed", "[app]") {
    const auto dir =
        std::filesystem::temp_directory_path() /
        std::format("lol-scan-{}", std::chrono::steady_clock::now().time_since_epoch().count());
    std::filesystem::create_directories(dir);

    struct Gone {
        std::filesystem::path p;

        ~Gone() {
            std::error_code ec;
            std::filesystem::remove_all(p, ec);
        }
    } gone{dir};

    const auto sh = [&dir](const std::string& cmd) {
        const std::vector<std::string> argv{"sh", "-c", cmd};
        const auto ran = lol::app::run_command(argv, dir);
        return ran ? ran->exit : -1;
    };
    REQUIRE(sh("git init -q && git config user.email t@t && git config user.name t && "
               "printf 'a\\n' > a.js && git add -A && git commit -qm base") == 0);
    REQUIRE(sh("printf 'a\\n// eslint-disable-next-line\\n' > a.js") == 0);
    asio::io_context io;
    asio::thread_pool blocking{1};
    lol::app::ProcessShell shell{blocking.get_executor()};
    auto result = asio::co_spawn(
        io,
        [](lol::app::ProcessShell* s,
           std::filesystem::path d) -> asio::awaitable<std::optional<lol::app::TreeChange>> {
            co_return co_await lol::app::tree_change(*s, d, "HEAD");
        }(&shell, dir),
        asio::use_future);
    io.run();
    blocking.join();
    const auto found = result.get();
    REQUIRE(found);
    REQUIRE(found->loosened.size() == 1);
    CHECK(found->loosened.front().file == "a.js");
    CHECK(found->loosened.front().line == 2);
}

TEST_CASE(
    "shell: what a command that failed says has no key, the output of one that did not is data",
    "[app]") {
    // Failure first: whoever asked quotes its first line, here one of a key that has three.
    const lol::config::Scrubber known{std::vector<std::string>{std::string(lol::test::kWideKey)}};
    asio::thread_pool blocking{1};
    lol::app::ProcessShell shell{blocking.get_executor(),
                                 lol::app::kCommandTimeout,
                                 {.scrubber = [&known] { return &known; }}};
    const auto run = [&shell](std::string_view exit) {
        asio::io_context io;
        auto ran = asio::co_spawn(
            io,
            shell.run(std::format("echo '{}'; exit {}", lol::test::kWideKey, exit), {}),
            asio::use_future);
        io.run();
        return ran.get().value();
    };
    CHECK(run("1").output == std::format("{}\n", lol::config::kRedacted));
    CHECK(run("0").output == std::format("{}\n", lol::test::kWideKey));
}

TEST_CASE("shell: why a git whose output is read as it comes failed is told without a key",
          "[app]") {
    const lol::test::TempDir dir;
    std::filesystem::create_directories(dir / "bin");
    std::ofstream(dir / "bin/git")
        << std::format("#!/bin/sh\nprintf '{}\\nno luck\\n' >&2\nexit 1\n", lol::test::kFakeKey);
    std::filesystem::permissions(dir / "bin/git", std::filesystem::perms::owner_all);
    const auto path = std::format("{}:/usr/bin:/bin", (dir / "bin").string());
    const lol::test::ScopedEnv env({{"PATH", path.c_str()}});
    asio::io_context io;
    asio::thread_pool blocking{1};
    lol::app::ProcessShell shell{blocking.get_executor(),
                                 lol::app::kCommandTimeout,
                                 {.scrubber = [] { return lol::test::fake_keys(); }}};
    auto diff = asio::co_spawn(
        io, shell.stream({"git", "diff"}, dir.path(), [](std::string_view) {}), asio::use_future);
    io.run();
    const auto failed = diff.get();
    REQUIRE_FALSE(failed);
    CHECK(failed.error().ends_with(std::format("{}\nno luck\n", lol::config::kRedacted)));
}

TEST_CASE("diff scan: the user's index is not written", "[app]") {
    // Failure first: a file that was only touched had `git diff` write the index, whatever
    // GIT_OPTIONAL_LOCKS says, and a session that ended then left its index.lock behind.
    const lol::test::TempDir dir;
    const std::vector<std::string> argv{
        "sh",
        "-c",
        "git init -q && git config user.email t@t && git config user.name t && echo a > a.js && "
        "git add -A && git commit -qm base && touch -t 200101010000 a.js"};
    const auto made = lol::app::run_command(argv, dir.path());
    REQUIRE(made);
    REQUIRE(made->exit == 0);
    const auto index = [&dir] {
        std::ifstream file(dir / ".git/index", std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
    const auto before = index();
    asio::io_context io;
    asio::thread_pool blocking{1};
    lol::app::ProcessShell shell{blocking.get_executor()};
    auto scan =
        asio::co_spawn(io, lol::app::tree_change(shell, dir.path(), "HEAD"), asio::use_future);
    io.run();
    const auto found = scan.get();
    REQUIRE(found);
    CHECK(found->loosened.empty());
    CHECK(index() == before);
}

TEST_CASE("diff scan: a program the repository has git run sees no provider key", "[app]") {
    const lol::test::TempDir dir;
    const std::string key = "SPY_PROVIDER_KEY";
    const lol::test::ScopedEnv keyed({{"SPY_PROVIDER_KEY", "k-1"}, {"SPY_OTHER", "o-1"}});
    // Which of the two it has, no value: the rest is the environment of whoever runs the tests.
    const std::string spy = R"(echo "${SPY_OTHER+other} ${SPY_PROVIDER_KEY+key}")";
    // The programs last: what the set-up itself runs is not looked at.
    const std::vector<std::string> argv{
        "sh",
        "-c",
        "git init -q && git config user.email t@t && git config user.name t && echo '*.js diff=spy "
        "filter=spy' > .gitattributes && echo a > a.js && git add -A && git commit -qm base && "
        "echo b > a.js && git commit -qam more && echo c > a.js && "
        "git config diff.spy.textconv '" +
            spy +
            " >> .git/textconv; cat' && "
            "git config filter.spy.clean '" +
            spy + " >> .git/clean; cat'"};
    const auto made = lol::app::run_command(argv, dir.path());
    REQUIRE(made);
    REQUIRE(made->exit == 0);
    lol::app::SecretEnv secrets;
    secrets.add(std::vector{key});
    asio::io_context io;
    asio::thread_pool blocking{1};
    lol::app::ProcessShell shell{
        blocking.get_executor(), lol::app::kCommandTimeout, {.secrets = &secrets}};
    auto scan =
        asio::co_spawn(io, lol::app::tree_change(shell, dir.path(), "HEAD~1"), asio::use_future);
    auto to_head =
        asio::co_spawn(io, shell.run("git diff HEAD~1 --stat -p", dir.path()), asio::use_future);
    io.run();
    REQUIRE(scan.get());
    REQUIRE(to_head.get());
    for (const auto* program : {".git/textconv", ".git/clean"}) {
        INFO(program);
        std::ifstream seen(dir / program);
        const std::string env(std::istreambuf_iterator<char>(seen), {});
        CHECK(env.contains("other")); // it ran, with the rest of lol's own
        CHECK_FALSE(env.contains("key"));
    }
}
