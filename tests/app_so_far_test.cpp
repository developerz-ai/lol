// What a run did so far, as it is kept over a stop (04-commands § /resume).
#include "lol/app/stored_history.hpp"
#include "lol/app/unfinished.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <string>
#include <vector>

using namespace lol;
using namespace lol::app;
using namespace std::chrono_literals;

namespace {

SoFar back(const SoFar& so_far) {
    WorkState state;
    state.run.emplace().goal = "g";
    state.run->so_far = so_far;
    state = work_state_from(to_json(state));
    REQUIRE(state.run.has_value());
    return state.run.value_or(Unfinished{}).so_far;
}

} // namespace

TEST_CASE("so far: what a run did is stored and read back whole", "[app]") {
    const SoFar all{
        .files = {{.path = "src/a \xff%.cpp", .added = 3, .removed = 1},
                  {.path = "b.txt", .added = 1}},
        .checks = {{.command = "make \"test\"", .exit = 2},
                   {.command = "make lint", .exit = -1, .hidden_by = "make lint; ls"}},
        .other_prs = {{.repo = "o/r", .number = 3, .state = "merged", .url = "https://x"}},
        .unknown = {"whether #7 was merged: gh pr merge 7 | cat"},
        .data = lol::app::DataFiles{.files = {{.path = "data/\xff.db",
                                               .size = 8192,
                                               .inode = 77,
                                               .written = 1'766'480'000'123'456'789}},
                                    .whole = false},
        .copies = {{.path = "data/\xff.db", .copy = "/h/.lol/data/x/data/\xff.db"},
                   {.path = "big.db", .copy = {}, .why_not = "larger than 100 MB"}},
        .worked = 61'500ms,
        .usage_after = 41,
        .subs_before = 7,
        .estimated = true,
        .older = true,
        .killed = true};
    CHECK(back(all) == all);
    CHECK(back({}) == SoFar{}); // one that has not started has no mark yet
}

TEST_CASE("so far: a run of an older lol says that nobody kept it", "[app]") {
    // As v1.2.1 wrote it.
    const auto state = work_state_from(
        R"({"run":{"goal":"add auth","done_when":[],"gaps":[],"model":"","plan":{"dir":"",)"
        R"("open_prs":[],"merged_prs":[],"landed":false,"built":true,"handed_over":false},)"
        R"("judged":true,"paused":true,"start_commit":"abc","started_at":5,"stop_commit":"abc",)"
        R"("decided":[],"begun":true},"todo":[]})");
    REQUIRE(state.run.has_value());
    const auto run = state.run.value_or(Unfinished{});
    CHECK(run.goal == "add auth");
    CHECK(run.so_far.older);
    CHECK_FALSE(run.so_far.usage_after);
    // Damaged is as good as not there: nothing in it is made up.
    const auto odd = work_state_from(R"({"run":{"goal":"g","so_far":[1]}})");
    CHECK(odd.run.value_or(Unfinished{}).so_far.older);
}

TEST_CASE("so far: a file changed again adds its lines up, a check made again replaces", "[app]") {
    std::vector<FileChange> files{{.path = "a", .added = 1}};
    add_files(files, {{.path = "b", .added = 5, .removed = 5}, {.path = "a", .added = 2}});
    CHECK(files == std::vector<FileChange>{{.path = "a", .added = 3},
                                           {.path = "b", .added = 5, .removed = 5}});

    std::vector<PastCheck> checks{{.command = "make test", .exit = 2}, {.command = "make lint"}};
    add_checks(checks, {{.command = "make test"}});
    CHECK(checks == std::vector<PastCheck>{{.command = "make lint"}, {.command = "make test"}});
    for (int i = 0; i < 30; ++i) {
        add_checks(checks, {{.command = std::format("pytest {}", i)}});
    }
    CHECK(checks.size() == 20);
    CHECK(checks.back().command == "pytest 29");
}

TEST_CASE("so far: what news brought is added to the run it is of", "[app]") {
    SoFar run{.files = {{.path = "a", .added = 1}},
              .other_prs = {{.repo = "o/r", .number = 3, .state = "open"}},
              .unknown = {"x"},
              .worked = 5s};
    add(run,
        {.files = {{.path = "a", .added = 2}},
         .checks = {{.command = "make test"}},
         .other_prs = {{.repo = "o/r", .number = 3, .state = "merged"}},
         .unknown = {"x", "y"},
         .worked = 2s,
         .estimated = true});
    CHECK(run == SoFar{.files = {{.path = "a", .added = 3}},
                       .checks = {{.command = "make test"}},
                       .other_prs = {{.repo = "o/r", .number = 3, .state = "merged"}},
                       .unknown = {"x", "y"},
                       .worked = 7s,
                       .estimated = true});
}

TEST_CASE("so far: what stood there before a run stays what it was before its first part",
          "[app]") {
    const lol::app::DataFiles first{.files = {{.path = "a.db", .size = 1}}};
    const lol::app::DataFiles later{.files = {{.path = "a.db", .size = 0}}};
    SoFar run{.data = first};
    add(run, {.data = later});
    CHECK(run.data == first);
    SoFar none;
    add(none, {.data = later});
    CHECK(none.data == later);
}

TEST_CASE("so far: tokens written to the cache are in the stored count", "[app]") {
    const auto tokens = tokens_of({.in = 10, .out = 5, .cache_read = 100, .cache_write = 1000});
    CHECK(tokens.in + tokens.out + tokens.cached == 1115);
}
