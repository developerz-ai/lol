#include "lol/store/clock.hpp"
#include "lol/store/paths.hpp"

#include "support/store_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::store;
using lol::store::test::TempDir;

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
