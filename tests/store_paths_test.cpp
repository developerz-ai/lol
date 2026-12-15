#include "lol/store/clock.hpp"
#include "lol/store/paths.hpp"
#include "lol/store/runner.hpp"

#include "support/store_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::store;
using lol::store::test::TempDir;

TEST_CASE("runner: a missing binary is an error, a non-zero exit is an output", "[store]") {
    const TempDir dir;
    SystemRunner runner;
    auto missing = runner.run({"lol-no-such-binary-x"}, dir.path());
    REQUIRE_FALSE(missing);
    CHECK(missing.error().code == Code::io);
    CHECK_FALSE(runner.run({}, dir.path()));

    auto failed = runner.run({"sh", "-c", "echo out; echo err >&2; exit 3"}, dir.path()).value();
    CHECK(failed.exit_code == 3);
    CHECK(failed.out == "out\n");
    CHECK(failed.err == "err\n");

    auto checked = run_checked(runner, {"sh", "-c", "echo nope >&2; exit 2"}, dir.path());
    REQUIRE_FALSE(checked);
    CHECK(checked.error().code == Code::command);
    CHECK(checked.error().message == "`sh -c echo nope >&2; exit 2` exited 2: nope");
}

TEST_CASE("runner: runs in cwd, stdin is /dev/null, git never prompts", "[store]") {
    const TempDir dir;
    SystemRunner runner;
    CHECK(runner.run({"pwd"}, dir.path()).value().out == dir.path().string() + "\n");
    CHECK(runner.run({"cat"}, dir.path()).value().out.empty());
    CHECK(runner.run({"sh", "-c", "echo $GIT_TERMINAL_PROMPT"}, dir.path()).value().out == "0\n");
    // Large output on both pipes at once does not deadlock.
    auto big =
        runner
            .run({"sh", "-c", "head -c 300000 /dev/zero; head -c 300000 /dev/zero >&2"}, dir.path())
            .value();
    CHECK(big.out.size() == 300000);
    CHECK(big.err.size() == 300000);
}

TEST_CASE("paths: layout under home, scratch in tmp/lol only when the repo has tmp/", "[store]") {
    const TempDir dir;
    const Paths paths = Paths::under("/h");
    CHECK(paths.db() == "/h/.lol/lol.db");
    CHECK(paths.locks() == "/h/.lol/locks");
    CHECK(paths.logs() == "/h/.lol/logs");
    CHECK(paths.snapshots() == "/h/.lol/snap");
    CHECK(paths.cache == "/h/.cache/lol");

    const auto repo = dir.path() / "repo";
    std::filesystem::create_directories(repo);
    CHECK(paths.scratch(repo) == paths.cache / repo_hash(repo.string()));
    std::filesystem::create_directories(repo / "tmp");
    CHECK(paths.scratch(repo) == repo / "tmp" / "lol");
}

TEST_CASE("repo_hash is stable FNV-1a, 16 hex digits", "[store]") {
    CHECK(repo_hash("") == "cbf29ce484222325");
    CHECK(repo_hash("a") == "af63dc4c8601ec8c");
    CHECK(repo_hash("/repo/a") != repo_hash("/repo/b"));
}

TEST_CASE("utc_day is the UTC calendar day", "[store]") {
    using namespace std::chrono;
    CHECK(utc_day(sys_days{year{2026} / December / 14} + hours(23) + minutes(59)) == "2026-12-14");
    CHECK(utc_day(sys_days{year{2026} / December / 15}) == "2026-12-15");
    CHECK(from_ms(to_ms(sys_days{year{2026} / January / 1})) == sys_days{year{2026} / January / 1});
}
