#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/state.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_forge_fakes.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using lol::test::FakeGhRunner;
using lol::test::gh_fixture;
using lol::test::run_until;
using lol::test::ToolHarness;
using namespace std::chrono_literals;

namespace {

struct WaitHarness {
    FakeGhRunner gh;
    ToolHarness h;

    WaitHarness() {
        h.services.gh = &gh;
        gh.state().wait_first = 5ms;
        gh.state().wait_max = 20ms;
    }
};

} // namespace

TEST_CASE("pr wait gives up after repeated failed checks and says why",
          "[tools][forge][concurrency]") {
    WaitHarness w;
    w.gh.state().wait_error_limit = 3;
    w.gh.on({"api", "graphql"}, {.exit_code = 1, .out = "", .err = "HTTP 502: Bad Gateway"});
    const auto r = w.h.call(lol::tools::forge::pr_tool(), {{"action", "wait"}, {"pr", 12}});
    REQUIRE_FALSE(r.is_error);
    REQUIRE(run_until(w.h.io, [&] { return w.gh.state().live_waits() == 0; }));
    const auto got = w.h.agent.reminders->drain();
    REQUIRE(got.size() == 1);
    CHECK(got[0].find("could not be checked 3 times") != std::string::npos);
    CHECK(got[0].find("502") != std::string::npos);
    CHECK(got[0].find("pr {action: \"wait\", pr: 12} starts again") != std::string::npos);
}

TEST_CASE("pr wait returns a task id and wakes once when the verdict leaves pending",
          "[tools][forge][concurrency]") {
    WaitHarness w;
    w.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_pending.json"));
    w.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_pending.json"));
    w.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
    const auto r = w.h.call(lol::tools::forge::pr_tool(), {{"action", "wait"}, {"pr", 12}});
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.starts_with("task bg_"));
    // One that was only told not to poll wrote a program that waits, and sat in it.
    CHECK(r.content.ends_with("nothing else can go on: it wakes you. Never poll."));
    REQUIRE(run_until(w.h.io, [&] { return w.gh.state().live_waits() == 0; }));
    const auto got = w.h.agent.reminders->drain();
    REQUIRE(got.size() == 1);
    CHECK(got[0].find("PR #12 is no longer pending") != std::string::npos);
    CHECK(got[0].find("verdict: green") != std::string::npos);
    CHECK(w.gh.count("api graphql") == 3);
    // nothing more arrives later
    w.h.io.restart();
    w.h.io.run_for(50ms);
    CHECK(w.h.agent.reminders->drain().empty());
}

TEST_CASE("pr wait sees a re-run of what never ran through, and wakes once",
          "[tools][forge][concurrency]") {
    WaitHarness w;
    w.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_infra.json"));
    w.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_infra.json"));
    w.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_pending.json"));
    w.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
    w.gh.on({"run", "rerun", "777", "--failed"}, {.exit_code = 0, .out = "", .err = {}});
    (void)w.h.call(lol::tools::forge::pr_tool(), {{"action", "wait"}, {"pr", 12}});
    REQUIRE(run_until(w.h.io, [&] { return w.gh.state().live_waits() == 0; }));
    const auto got = w.h.agent.reminders->drain();
    REQUIRE(got.size() == 1);
    CHECK(got[0].find("verdict: green") != std::string::npos);
    CHECK(w.gh.count("run rerun 777 --failed") == 1);
}

TEST_CASE("pr wait stops silently when the session ends", "[tools][forge][concurrency]") {
    WaitHarness w;
    w.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_pending.json"));
    REQUIRE_FALSE(
        w.h.call(lol::tools::forge::pr_tool(), {{"action", "wait"}, {"pr", 12}}).is_error);
    REQUIRE(run_until(w.h.io, [&] { return w.gh.count("api graphql") >= 2; }));
    w.gh.state().stop_waits();
    REQUIRE(run_until(w.h.io, [&] { return w.gh.state().live_waits() == 0; }));
    CHECK(w.h.agent.reminders->drain().empty());
}

// ---- what a merge starts on its base branch ----------------------------------------------------

namespace {

namespace json = boost::json;
using Work = lol::tools::Reminders::Work;

constexpr std::string_view kMerge = "0123456789abcdef0123456789abcdef01234567";
constexpr std::string_view kSecond = "fedcba9876543210fedcba9876543210fedcba98";

// Every workflow is called `ci`: only its id tells it from another.
json::object
job(std::string_view name, std::string_view conclusion, int run = 77, int workflow = 5) {
    const bool over = !conclusion.empty();
    json::object of_run{{"databaseId", run}};
    of_run["workflow"] = json::object{{"name", "ci"}, {"databaseId", workflow}};
    return {
        {"__typename", "CheckRun"},
        {"name", name},
        {"status", over ? "COMPLETED" : "IN_PROGRESS"},
        {"conclusion", over ? json::value(conclusion) : json::value()},
        {"startedAt", "2026-12-14T10:05:00Z"},
        {"completedAt", over ? json::value("2026-12-14T10:06:00Z") : json::value()},
        {"databaseId", run * 10},
        {"checkSuite", {{"app", {{"slug", "github-actions"}}}, {"workflowRun", std::move(of_run)}}},
        {"steps", {{"totalCount", 3}}}};
}

// A merge commit on main with these checks, main being at `tip`.
std::string landed(json::array checks, std::string_view tip = kMerge) {
    json::array suites;
    for (const auto& c : checks) {
        suites.push_back(json::object{{"status", c.at("status")},
                                      {"conclusion", c.at("conclusion")},
                                      {"workflowRun", c.at("checkSuite").at("workflowRun")}});
    }
    // In steps: as one literal, ten levels deep, it kept clang-tidy busy for minutes.
    json::object contexts{{"pageInfo", {{"hasNextPage", false}, {"endCursor", nullptr}}}};
    contexts["nodes"] = std::move(checks);
    json::object rollup;
    rollup["contexts"] = std::move(contexts);
    json::object commit{{"committedDate", "2026-12-14T10:05:00Z"}};
    commit["checkSuites"] = json::object{{"nodes", std::move(suites)}};
    commit["statusCheckRollup"] = std::move(rollup);
    json::object repository{{"ref", {{"target", {{"oid", tip}}}}}};
    repository["object"] = std::move(commit);
    json::object data;
    data["repository"] = std::move(repository);
    json::object answer;
    answer["data"] = std::move(data);
    return json::serialize(answer);
}

struct Merges : WaitHarness {
    Merges() {
        gh.on({"compare/main..."}, {.exit_code = 0, .out = "0\n", .err = {}});
        gh.on({"pr merge"}, {.exit_code = 0, .out = "", .err = {}});
        ready(12, kMerge);
    }

    // As GitHub has it now: green and open, or merged as `merge_sha`.
    void is(int pr,
            std::string_view state,
            std::string_view merge_sha,
            std::string_view at,
            std::string_view base = "main") {
        auto v = json::parse(gh_fixture("status_green.json"));
        auto& o = v.at("data").at("repository").at("pullRequest").as_object();
        o["number"] = pr;
        o["url"] = std::format("https://github.com/acme/widget/pull/{}", pr);
        o["state"] = state;
        o["baseRefName"] = base;
        const json::object merged{{"state", state},
                                  {"mergeCommit", {{"oid", merge_sha}}},
                                  {"mergedAt", at},
                                  {"url", o["url"]}};
        if (state == "MERGED") {
            o["mergeCommit"] = merged.at("mergeCommit");
            o["mergedAt"] = at;
        }
        gh.reset({std::format("number={}", pr)},
                 {.exit_code = 0, .out = json::serialize(v), .err = {}});
        gh.reset({std::format("pr view {}", pr)},
                 {.exit_code = 0, .out = json::serialize(merged), .err = {}});
    }

    // Open and green; it becomes `merge_sha` once it is merged.
    void ready(int pr,
               std::string_view merge_sha,
               std::string_view at = "2026-12-14T10:05:00Z",
               std::string_view base = "main") {
        is(pr, "OPEN", merge_sha, at, base);
        gh.reset({std::format("pr view {}", pr)},
                 {.exit_code = 0,
                  .out = json::serialize(json::object{{"state", "MERGED"},
                                                      {"mergeCommit", {{"oid", merge_sha}}},
                                                      {"mergedAt", at},
                                                      {"url", "u"}}),
                  .err = {}});
    }

    // What GitHub says of the merge commit, one look after the other; the last one stays.
    void then(json::array checks, std::string_view sha = kMerge, std::string_view tip = kMerge) {
        gh.on_json({std::format("sha={}", sha)}, landed(std::move(checks), tip));
    }

    std::string merge(int pr = 12) {
        const auto r =
            h.call(lol::tools::forge::pr_write_tool(), {{"action", "merge"}, {"pr", pr}});
        INFO(r.content);
        REQUIRE_FALSE(r.is_error);
        return r.content;
    }

    // Each look comes `apart` after the one before.
    void looks(std::chrono::seconds apart) {
        gh.state().now = [this, apart] {
            return lol::test::must(lol::tools::forge::parse_time("2026-12-14T10:05:00Z")) +
                   apart * static_cast<int>(gh.count("sha="));
        };
    }

    [[nodiscard]] std::size_t held(Work work = Work::any) const {
        return h.agent.reminders->expected(0, work);
    }

    // What the end of the run waits for.
    [[nodiscard]] std::string waits_for() const {
        const auto merged = h.agent.reminders->merged(0);
        return merged ? merged->what : "nothing";
    }

    std::vector<std::string> told() {
        REQUIRE(run_until(h.io, [&] { return gh.state().live_waits() == 0; }));
        CHECK(held() == 0);
        return h.agent.reminders->drain();
    }
};

} // namespace

TEST_CASE("a merge whose base branch turns red wakes main once, with the jobs and their run",
          "[tools][forge][concurrency]") {
    Merges m;
    m.then({});
    m.then({job("build", "SUCCESS"), job("deploy", "")});
    m.then({job("build", "SUCCESS"), job("deploy", "FAILURE"), job("e2e", "TIMED_OUT", 78)});
    const auto said = m.merge();
    CHECK(said.starts_with("PR #12 merged: merge sha 0123456789abcdef"));
    CHECK(said.contains("\nlol watches what 012345678 runs on main now: red wakes main, green says "
                        "nothing. Go on, and never poll it"));
    const auto got = m.told();
    REQUIRE(got.size() == 1);
    CAPTURE(got[0]);
    CHECK(got[0].starts_with(
        "PR #12 is merged, and main is red at its merge commit 012345678: deploy, e2e. Why: pr "
        "{action: \"logs\", run: 77}, pr {action: \"logs\", run: 78}. Mend main in a new PR"));
    CHECK(m.gh.count("run rerun") == 0); // a deploy is not started twice
    CHECK(m.gh.count("sha=") == 4);      // red ends the watch no sooner than green: at two looks
}

TEST_CASE("a merge whose base branch stays green is silent", "[tools][forge][concurrency]") {
    Merges m;
    m.then({job("build", "")});
    m.then({job("build", "SUCCESS")});
    SECTION("nothing more comes") {
        (void)m.merge();
        CHECK(m.told().empty());
        CHECK(m.gh.count("sha=") == 3); // green twice
    }
    SECTION("a deploy that starts once CI is over is seen") {
        m.then({job("build", "SUCCESS"), job("deploy", "", 78)});
        m.then({job("build", "SUCCESS"), job("deploy", "FAILURE", 78)});
        (void)m.merge();
        const auto got = m.told();
        REQUIRE(got.size() == 1);
        CHECK(got[0].contains(": deploy. Why: pr {action: \"logs\", run: 78}"));
    }
}

TEST_CASE("a base branch where nothing runs is looked at twice, and silent",
          "[tools][forge][concurrency]") {
    Merges m;
    m.then({});
    (void)m.merge();
    CHECK(m.told().empty());
    CHECK(m.gh.count("sha=") == 2);
}

TEST_CASE("a base branch whose last commit had no checks either holds a run for one look",
          "[tools][forge][concurrency]") {
    Merges m;
    const auto base = [&m](const json::value& rollup) {
        auto v = json::parse(gh_fixture("status_green.json"));
        v.at("data").at("repository").at("pullRequest").as_object()["baseRef"] =
            json::object{{"target", {{"statusCheckRollup", rollup}}}};
        m.gh.reset({"number=12"}, {.exit_code = 0, .out = json::serialize(v), .err = {}});
    };
    SECTION("nothing runs on a push") {
        base(nullptr);
        m.then({});
        (void)m.merge();
        CHECK(m.told().empty());
        CHECK(m.gh.count("sha=") == 1);
    }
    SECTION("it had some: this commit's may be late") {
        base(json::object{{"state", "SUCCESS"}});
        m.then({});
        m.then({job("deploy", "FAILURE")});
        (void)m.merge();
        CHECK(m.told().size() == 1);
    }
    SECTION("this commit has some all the same") {
        base(nullptr);
        m.then({job("deploy", "")});
        m.then({job("deploy", "FAILURE")});
        (void)m.merge();
        CHECK(m.told().size() == 1);
    }
}

TEST_CASE("the watch of a merge holds no turn as a pr wait does, and no run for hours",
          "[tools][forge][concurrency]") {
    Merges m;
    m.then({job("deploy", "")});
    SECTION("the end of a run waits for it, 20 minutes at most") {
        const auto before = std::chrono::steady_clock::now();
        (void)m.merge();
        CHECK(m.held(Work::any) == 1);
        CHECK(m.held(Work::that_ends) == 0);
        CHECK(m.held(Work::merged) == 1);
        CHECK(m.waits_for() == "what PR #12 started on main");
        const auto until = lol::test::must(m.h.agent.reminders->merged(0)).until;
        CHECK(until >= before + 20min);
        CHECK(until <= std::chrono::steady_clock::now() + 20min);
    }
    SECTION("also while gh sits out a rate limit: nobody looks then") {
        m.gh.state().merge_hold = 1ms;
        m.gh.hold("sha=", 100ms);
        (void)m.merge();
        REQUIRE(run_until(m.h.io, [&] { return m.held() == 0; }));
        CHECK(m.waits_for() == "nothing");
        CHECK(m.gh.state().live_waits() == 1);
    }
    // Whoever is still there hears of it.
    m.gh.reset({std::format("sha={}", kMerge)},
               {.exit_code = 0, .out = landed({job("deploy", "FAILURE")}), .err = {}});
    CHECK(m.told().size() == 1);
}

TEST_CASE("the watch of a merge counts from the merge, however old its commit is",
          "[tools][forge][concurrency]") {
    // Failure first: a commit made more than 2 h before had a deploy that "never starts" at the
    // first look, and the watch ended without a word.
    Merges m;
    m.gh.state().now = [] {
        return lol::test::must(lol::tools::forge::parse_time("2026-12-14T13:05:00Z"));
    };
    auto queued = job("deploy", "");
    queued["status"] = "QUEUED";
    queued["startedAt"] = nullptr;
    m.then({queued});
    m.then({job("deploy", "FAILURE")});
    (void)m.merge();
    CHECK(m.told().size() == 1);
    CHECK(m.gh.count("sha=") == 3);
}

TEST_CASE("the end of a run waits for the newest merge into a branch alone",
          "[tools][forge][concurrency]") {
    Merges m;
    m.ready(13, kSecond, "2026-12-14T10:06:00Z");
    m.then({job("deploy", "")});
    m.then({job("deploy", "")}, kSecond, kSecond);
    const auto [first, then] = GENERATE(std::pair{12, 13}, std::pair{13, 12});
    CAPTURE(first); // two workers: the older merge may be told of last
    (void)m.merge(first);
    (void)m.merge(then);
    CHECK(m.held(Work::merged) == 1);
    CHECK(m.waits_for() == "what PR #13 started on main");
    CHECK(m.gh.state().live_waits() == 2);
    m.gh.state().stop_waits();
    CHECK(m.told().empty());
}

TEST_CASE("the older of two merges still reports what the newer one does not run",
          "[tools][forge][concurrency]") {
    Merges m;
    m.looks(1min);
    m.ready(13, kSecond, "2026-12-14T10:06:00Z");
    m.then({job("deploy", "")});
    std::size_t reminders = 0;
    SECTION("its deploy: the newer one touched other paths") {
        m.then({job("docs", "SUCCESS", 79, 6)}, kSecond, kSecond);
        reminders = 1;
    }
    SECTION("nothing: the newer one deploys as well, and that is the result that counts") {
        m.then({job("deploy", "SUCCESS", 79)}, kSecond, kSecond);
    }
    SECTION("its deploy: the newer one runs that of another workflow of the same name") {
        m.then({job("deploy", "SUCCESS", 79, 6)}, kSecond, kSecond);
        reminders = 1;
    }
    SECTION("its deploy: the newer one runs another job of that workflow only") {
        m.then({job("build", "SUCCESS", 79)}, kSecond, kSecond);
        reminders = 1;
    }
    SECTION("its deploy: the newer one skipped it") {
        m.then({job("build", "SUCCESS", 79), job("deploy", "SKIPPED", 79)}, kSecond, kSecond);
        reminders = 1;
    }
    SECTION("the newer one's deploy still runs, or is still to come: as it ends") {
        const std::string_view running = GENERATE("deploy", "build");
        const std::string_view ends = GENERATE("SUCCESS", "SKIPPED");
        CAPTURE(running, ends);
        for (int look = 0; look < 6; ++look) {
            m.then({job(running, "", 79)}, kSecond, kSecond);
        }
        m.then({job("build", "SUCCESS", 79), job("deploy", ends, 79)}, kSecond, kSecond);
        reminders = ends == "SKIPPED" ? 1 : 0;
    }
    (void)m.merge(12);
    (void)m.merge(13);
    m.gh.reset({std::format("sha={}", kMerge)},
               {.exit_code = 0, .out = landed({job("deploy", "FAILURE")}, kSecond), .err = {}});
    const auto got = m.told();
    REQUIRE(got.size() == reminders);
    if (reminders > 0) {
        CHECK(got[0].starts_with(
            "PR #12 is merged, and main is red at its merge commit 012345678: deploy."));
    }
}

namespace {

// PR 12's merge fails `migrate` and `deploy`, each a workflow of its own (a job of one that still
// runs can still come); PR 13's, the newer one, runs `deploy` again.
struct TwoReds : Merges {
    TwoReds() {
        looks(1min);
        ready(13, kSecond, "2026-12-14T10:06:00Z");
        then({job("deploy", "")});
        then({job("deploy", "", 79)}, kSecond, kSecond);
        (void)merge(12);
        (void)merge(13);
        now_is(kMerge, {job("migrate", "FAILURE", 78, 6), job("deploy", "FAILURE")});
    }

    void now_is(std::string_view sha, json::array checks) {
        gh.reset({std::format("sha={}", sha)},
                 {.exit_code = 0, .out = landed(std::move(checks), kSecond), .err = {}});
    }

    // The reminder that comes next.
    std::string next() {
        REQUIRE(run_until(h.io, [&] { return !h.agent.reminders->empty(); }));
        const auto got = h.agent.reminders->drain();
        REQUIRE(got.size() == 1);
        return got[0];
    }
};

constexpr std::string_view kRed = "main is red at its merge commit 012345678: ";

} // namespace

namespace {

// "ci/build red, cd/deploy runs": the checks of the `nth` commit, each word before a slash the
// workflow of the job behind it.
json::array checks_of(std::string_view row, int nth) {
    json::array out;
    for (const auto part : std::views::split(row, std::string_view(", "))) {
        const std::string_view check(part);
        const auto slash = check.find('/');
        const auto space = check.find(' ');
        const auto how = check.substr(space + 1);
        int workflow = 0;
        for (const char c : check.substr(0, slash)) {
            workflow = (workflow * 31) + c;
        }
        out.push_back(job(check.substr(slash + 1, space - slash - 1),
                          how == "green"       ? "SUCCESS"
                          : how == "red"       ? "FAILURE"
                          : how == "skipped"   ? "SKIPPED"
                          : how == "cancelled" ? "CANCELLED"
                                               : "",
                          (workflow * 10) + nth,
                          workflow));
        if (how == "waits") { // for somebody's approval
            out.back().as_object()["status"] = "WAITING";
        }
    }
    return out;
}

// What the merges of PR 12, 13 and 14 run, for long enough that every watch has seen it. A commit
// is merged where it is first named.
struct Phase {
    std::array<std::string_view, 3> runs;
    std::vector<std::string> told; // "12: deploy, e2e" or "12: unread 13", a reminder each
    std::size_t live = 0;          // watches that go on
};

struct RuleCase {
    std::string_view name;
    std::vector<Phase> phases;
};

struct Story : Merges {
    std::array<std::string, 3> shas{
        std::string(40, 'a'), std::string(40, 'b'), std::string(40, 'c')};
    std::size_t merged = 0;

    Story() {
        looks(30s);
        gh.state().wait_first = 1ms;
        gh.state().wait_max = 1ms;
        gh.state().wait_error_limit = 3;
    }

    void enter(const Phase& phase) {
        const auto named =
            std::ranges::count_if(phase.runs, [](std::string_view runs) { return !runs.empty(); });
        const auto& tip = shas.at(static_cast<std::size_t>(named) - 1);
        for (std::size_t i = 0; i < static_cast<std::size_t>(named); ++i) {
            const auto runs = phase.runs.at(i);
            const std::vector<std::string> asks{std::format("sha={}", shas.at(i))};
            if (runs == "unreadable") {
                gh.reset(asks, {.exit_code = 1, .out = "", .err = "HTTP 502: Bad Gateway"});
                continue;
            }
            gh.reset(asks,
                     {.exit_code = 0,
                      .out = landed(checks_of(runs, static_cast<int>(i)), tip),
                      .err = {}});
        }
        for (; merged < static_cast<std::size_t>(named); ++merged) {
            const auto pr = 12 + static_cast<int>(merged);
            ready(pr, shas.at(merged), std::format("2026-12-14T10:{}:00Z", pr));
            (void)merge(pr);
        }
        const auto before = gh.count("sha=");
        REQUIRE(run_until(
            h.io, [&] { return gh.state().live_waits() == 0 || gh.count("sha=") >= before + 24; }));
    }

    // Sorted: two watches look in no order of their own.
    std::vector<std::string> heard() {
        std::vector<std::string> out;
        for (const auto& text : h.agent.reminders->drain()) {
            if (text.contains(" could not be read ")) {
                const auto commit = text.substr(text.find("--commit ") + 9, 40);
                out.push_back(std::format("{}: unread {}",
                                          text.substr(text.find('#') + 1, 2),
                                          12 + (std::ranges::find(shas, commit) - shas.begin())));
                continue;
            }
            const auto from = text.find(": ") + 2;
            out.push_back(std::format(
                "{}: {}", text.substr(4, 2), text.substr(from, text.find('.', from) - from)));
        }
        std::ranges::sort(out);
        return out;
    }
};

} // namespace

TEST_CASE("the watch of a merge tells each red job once, and ends when nothing more can come",
          "[tools][forge][concurrency]") {
    const std::vector<RuleCase> cases{
        {"what was told does not end it while another job runs",
         {{{"ci/build red, cd/deploy runs"}, {"12: build"}, 1},
          {{"ci/build red, cd/deploy red"}, {"12: deploy"}, 0}}},
        {"nor what still runs of the same workflow",
         {{{"ci/build red, ci/e2e runs"}, {"12: build"}, 1},
          {{"ci/build red, ci/e2e green"}, {}, 0}}},
        {"a job that waits for an approval does not run",
         {{{"ci/build red, cd/deploy waits"}, {"12: build"}, 0}}},
        {"what no newer commit runs is told at once, the rest when it ended there: green",
         {{{"db/migrate red, cd/deploy red", "cd/deploy runs"}, {"12: migrate"}, 2},
          {{"db/migrate red, cd/deploy red", "cd/deploy green"}, {}, 0}}},
        {"red there: both are red",
         {{{"cd/deploy red", "cd/deploy runs"}, {}, 2},
          {{"cd/deploy red", "cd/deploy red"}, {"12: deploy", "13: deploy"}, 0}}},
        {"skipped there",
         {{{"cd/deploy red", "ci/build green, cd/deploy runs"}, {}, 2},
          {{"cd/deploy red", "ci/build green, cd/deploy skipped"}, {"12: deploy"}, 0}}},
        {"cancelled there, by somebody",
         {{{"cd/deploy red", "cd/deploy runs"}, {}, 2},
          {{"cd/deploy red", "cd/deploy cancelled"}, {"12: deploy", "13: deploy"}, 0}}},
        {"cancelled there by a third merge, which runs it as well",
         {{{"cd/deploy red", "cd/deploy runs"}, {}, 2},
          {{"cd/deploy red", "cd/deploy cancelled", "cd/deploy runs"}, {}, 2},
          {{"cd/deploy red", "cd/deploy cancelled", "cd/deploy green"}, {}, 0}}},
        {"cancelled there by a third merge, which does not",
         {{{"cd/deploy red", "cd/deploy cancelled", "ci/docs green"}, {"12: deploy"}, 0}}},
        {"waiting there, for somebody's approval",
         {{{"cd/deploy red", "cd/deploy waits"}, {"12: deploy"}, 0}}},
        {"green on one, while another cannot be read",
         {{{"cd/deploy red", "cd/deploy runs", "cd/deploy runs"}, {}, 3},
          {{"cd/deploy red", "cd/deploy green", "unreadable"}, {"14: unread 14"}, 0}}},
        {"green there, while its own commit cannot be read any more",
         {{{"cd/deploy red", "cd/deploy runs"}, {}, 2},
          {{"unreadable", "cd/deploy green"}, {"12: unread 12"}, 0}}},
        {"unreadable there: nobody knows, so it is told",
         {{{"cd/deploy red", "cd/deploy runs"}, {}, 2},
          {{"cd/deploy red", "unreadable"}, {"12: deploy", "12: unread 13", "13: unread 13"}, 0}}},
        {"gone there: its workflow was over without it",
         {{{"cd/deploy red", "cd/build runs"}, {}, 2},
          {{"cd/deploy red", "cd/build green"}, {"12: deploy"}, 0}}},
        {"a third merge that does not run it says nothing of the second, which still does",
         {{{"cd/deploy red", "cd/deploy runs"}, {}, 2},
          {{"cd/deploy red", "cd/deploy runs", "ci/docs green"}, {}, 2},
          {{"cd/deploy red", "cd/deploy green", "ci/docs green"}, {}, 0}}},
        {"what fails after a newer merge is held back as well",
         {{{"ci/build red, cd/deploy runs"}, {"12: build"}, 1},
          {{"ci/build red, cd/deploy red", "cd/deploy runs"}, {}, 2},
          {{"ci/build red, cd/deploy red", "cd/deploy skipped"}, {"12: deploy"}, 0}}},
    };
    for (const auto& c : cases) {
        Story story;
        for (std::size_t i = 0; i < c.phases.size(); ++i) {
            CAPTURE(c.name, i);
            story.enter(c.phases[i]);
            CHECK(story.heard() == c.phases[i].told);
            CHECK(story.gh.state().live_waits() == c.phases[i].live);
        }
    }
}

TEST_CASE("more red jobs than one reminder names make a second one",
          "[tools][forge][concurrency]") {
    Merges m;
    json::array red;
    for (int i = 1; i <= 9; ++i) {
        red.push_back(job(std::format("j{}", i), "FAILURE", 70 + i));
    }
    m.then(std::move(red));
    (void)m.merge();
    const auto got = m.told();
    REQUIRE(got.size() == 2);
    CHECK(got[0].contains(": j1, j2, j3, j4, j5, j6, j7, j8. Why: "));
    CHECK(got[1].contains(": j9. Why: pr {action: \"logs\", run: 79}. Mend main"));
}

TEST_CASE("a failure held back for a newer commit is told when the watch ends before that one",
          "[tools][forge][concurrency]") {
    TwoReds m;
    (void)m.next();
    SECTION("after two hours") {
        m.looks(10min);
    }
    SECTION("because GitHub cannot be read any more") {
        m.gh.reset({std::format("sha={}", kMerge)},
                   {.exit_code = 1, .out = "", .err = "HTTP 502: Bad Gateway"});
    }
    SECTION("because newer merges take its place") {
        for (int pr = 14; pr < 16; ++pr) {
            const std::string sha(40, static_cast<char>('a' + pr - 14));
            m.ready(pr, sha, std::format("2026-12-14T10:{}:00Z", pr));
            m.then({job("deploy", "")}, sha, sha);
            (void)m.merge(pr);
        }
    }
    REQUIRE(run_until(m.h.io, [&] { return !m.h.agent.reminders->empty(); }));
    CHECK(m.h.agent.reminders->drain().front().contains(std::format("{}deploy. ", kRed)));
    m.gh.state().stop_waits();
    (void)m.told();
}

TEST_CASE("one commit that two branches got is watched on both", "[tools][forge][concurrency]") {
    Merges m;
    m.gh.on({"compare/release..."}, {.exit_code = 0, .out = "0\n", .err = {}});
    m.ready(13, kMerge, "2026-12-14T10:06:00Z", "release");
    m.then({job("deploy", "")});
    CHECK(m.merge(12).contains("runs on main now"));
    CHECK(m.merge(13).contains("runs on release now"));
    CHECK(m.held(Work::merged) == 2);
    m.gh.state().stop_waits();
    CHECK(m.told().empty());
}

TEST_CASE("three merges are watched at a time, the newest ones", "[tools][forge][concurrency]") {
    Merges m;
    for (int pr = 12; pr < 16; ++pr) {
        const std::string sha(40, static_cast<char>('a' + pr - 12));
        m.ready(pr, sha, std::format("2026-12-14T10:{}:00Z", pr));
        m.then({job("deploy", "")}, sha, sha);
        (void)m.merge(pr);
    }
    REQUIRE(run_until(m.h.io, [&] { return m.gh.state().live_waits() == 3; }));
    CHECK(m.waits_for() == "what PR #15 started on main");
    const auto of_the_first = std::format("sha={}", std::string(40, 'a'));
    const auto looks = m.gh.count(of_the_first);
    const auto all = m.gh.count("sha=");
    REQUIRE(run_until(m.h.io, [&] { return m.gh.count("sha=") >= all + 6; }));
    CHECK(m.gh.count(of_the_first) == looks);
    m.gh.state().stop_waits();
    CHECK(m.told().empty());
}

TEST_CASE("what a merge queue merged for this session is watched as well",
          "[tools][forge][concurrency]") {
    Merges m;
    m.then({job("deploy", "FAILURE")});
    const auto queue = [&m] {
        m.gh.reset({"pr view 12"},
                   {.exit_code = 0,
                    .out = R"({"state":"OPEN","mergeCommit":null,"mergedAt":null,"url":"u"})",
                    .err = {}});
        CHECK(m.merge().contains("queued to merge"));
        CHECK(m.gh.state().live_waits() == 0); // nothing is merged yet
    };
    SECTION("from the pr wait that sees it land") {
        queue();
        m.is(12, "MERGED", kMerge, "2026-12-14T10:05:00Z");
        const auto r = m.h.call(lol::tools::forge::pr_tool(), {{"action", "wait"}, {"pr", 12}});
        REQUIRE_FALSE(r.is_error);
        const auto got = m.told();
        REQUIRE(got.size() == 2);
        CHECK(got[0].contains("PR #12 is no longer pending"));
        CHECK(got[0].contains("\nlol watches what 012345678 runs on main now"));
        CHECK(got[1].contains("main is red at its merge commit 012345678: deploy"));
    }
    SECTION("from the next merge call, once") {
        queue();
        m.is(12, "MERGED", kMerge, "2026-12-14T10:05:00Z");
        const auto said = m.merge();
        CHECK(said.starts_with("PR #12 merged: merge sha 0123456789abcdef"));
        CHECK(said.contains("\nlol watches what 012345678 runs on main now"));
        CHECK_FALSE(m.merge().contains("lol watches"));
        CHECK(m.told().size() == 1);
    }
    SECTION("not a PR that this session never asked to merge") {
        m.is(12, "MERGED", kMerge, "2026-12-14T10:05:00Z");
        CHECK_FALSE(m.merge().contains("lol watches"));
        CHECK(m.gh.state().live_waits() == 0);
    }
}

namespace {

// gh in a directory that is gone fails, as the real one does.
class PlacedGh final : public lol::tools::forge::GhRunner {
public:
    explicit PlacedGh(FakeGhRunner& in) : in_(in) {
        state().now = in.state().now;
        state().wait_first = in.state().wait_first;
        state().wait_max = in.state().wait_max;
    }

    PlacedGh(const PlacedGh&) = delete;
    PlacedGh& operator=(const PlacedGh&) = delete;
    PlacedGh(PlacedGh&&) = delete;
    PlacedGh& operator=(PlacedGh&&) = delete;

    ~PlacedGh() override { state().stop_waits(); }

    boost::asio::awaitable<std::expected<lol::tools::forge::GhOutput, std::string>>
    run(std::vector<std::string> args,
        std::string_view stdin_data,
        const std::filesystem::path& cwd) override {
        if (!std::filesystem::is_directory(cwd)) {
            co_return std::unexpected("no such directory: " + cwd.string());
        }
        co_return co_await in_.run(std::move(args), stdin_data, cwd);
    }

private:
    FakeGhRunner& in_;
};

} // namespace

TEST_CASE("the watch of a merge outlives the worktree that merged", "[tools][forge][concurrency]") {
    Merges m;
    PlacedGh gh(m.gh);
    m.h.services.gh = &gh;
    m.then({job("deploy", "")});
    m.then({job("deploy", "FAILURE")});
    m.h.cwd = m.h.dir.path() / "wt";
    std::filesystem::create_directory(m.h.cwd);
    (void)m.merge();
    std::filesystem::remove(m.h.cwd);
    REQUIRE(run_until(m.h.io, [&] { return gh.state().live_waits() == 0; }));
    const auto got = m.h.agent.reminders->drain();
    REQUIRE(got.size() == 1);
    CHECK(got[0].contains("main is red at its merge commit 012345678: deploy"));
    // No directory says which repository it is, so the call does.
    CHECK(m.gh.count("--hostname github.com -f owner=acme -f name=widget") == 3);
}

TEST_CASE("what a later push cancelled on the base branch is no red",
          "[tools][forge][concurrency]") {
    Merges m;
    SECTION("somebody pushed after the merge") {
        m.then({job("build", "SUCCESS"), job("deploy", "CANCELLED")}, kMerge, kSecond);
        (void)m.merge();
        CHECK(m.told().empty());
    }
    SECTION("nobody did: it was stopped, or ran out of its time") {
        m.then({job("build", "SUCCESS"), job("deploy", "CANCELLED")});
        (void)m.merge();
        CHECK(m.told().size() == 1);
    }
    SECTION("one failed before the push") {
        m.then({job("build", "FAILURE"), job("deploy", "CANCELLED")}, kMerge, kSecond);
        (void)m.merge();
        CHECK(m.told().size() == 1);
    }
}

TEST_CASE("a watch of a merge that cannot look says so: silence would mean green",
          "[tools][forge][concurrency]") {
    Merges m;
    m.gh.state().wait_error_limit = 3;
    m.gh.on({"sha="}, {.exit_code = 1, .out = "", .err = "HTTP 502: Bad Gateway"});
    (void)m.merge();
    const auto got = m.told();
    REQUIRE(got.size() == 1);
    CAPTURE(got[0]);
    CHECK(got[0].contains("could not be read 3 times in a row, and nothing watches them now"));
    CHECK(got[0].contains(std::format("`gh run list --commit {}`", kMerge)));
}

TEST_CASE("the watch of a merge ends silently with the session", "[tools][forge][concurrency]") {
    Merges m;
    m.then({job("deploy", "")});
    (void)m.merge();
    REQUIRE(run_until(m.h.io, [&] { return m.gh.count("sha=") >= 2; }));
    m.gh.state().stop_waits();
    CHECK(m.told().empty());
}

TEST_CASE("a worker's merge that turns the base branch red wakes main",
          "[tools][forge][concurrency]") {
    Merges m;
    const auto main = std::make_shared<lol::tools::Reminders>();
    m.h.services.main_news = [main] { return main; };
    m.then({job("deploy", "FAILURE")});
    (void)m.merge();
    CHECK(main->expected(0, Work::any) == 1);
    CHECK(m.told().empty()); // the worker that merged has nothing to wait for
    CHECK(main->drain().size() == 1);
}
