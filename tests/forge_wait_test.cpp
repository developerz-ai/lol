#include "lol/tools/builtin.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_forge_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>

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

TEST_CASE("pr_wait gives up after repeated failed checks and says why",
          "[tools][forge][concurrency]") {
    WaitHarness w;
    w.gh.state().wait_error_limit = 3;
    w.gh.on({"api", "graphql"}, {.exit_code = 1, .out = "", .err = "HTTP 502: Bad Gateway"});
    const auto r = w.h.call(lol::tools::forge::pr_wait_tool(), {{"pr", 12}});
    REQUIRE_FALSE(r.is_error);
    REQUIRE(run_until(w.h.io, [&] { return w.gh.state().live_waits() == 0; }));
    const auto got = w.h.agent.reminders->drain();
    REQUIRE(got.size() == 1);
    CHECK(got[0].find("could not be checked 3 times") != std::string::npos);
    CHECK(got[0].find("502") != std::string::npos);
}

TEST_CASE("pr_wait returns a task id and wakes once when the verdict leaves pending",
          "[tools][forge][concurrency]") {
    WaitHarness w;
    w.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_pending.json"));
    w.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_pending.json"));
    w.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
    const auto r = w.h.call(lol::tools::forge::pr_wait_tool(), {{"pr", 12}});
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.starts_with("task bg_"));
    CHECK(r.content.find("never poll") != std::string::npos);
    REQUIRE(run_until(w.h.io, [&] { return w.gh.state().live_waits() == 0; }));
    const auto got = w.h.agent.reminders->drain();
    REQUIRE(got.size() == 1);
    CHECK(got[0].find("PR #12 is no longer pending") != std::string::npos);
    CHECK(got[0].find("verdict: green") != std::string::npos);
    CHECK(w.gh.count("api graphql") == 3);
    CHECK(w.gh.state().green(12)); // the wake also records the green head for pr_merge
    // nothing more arrives later
    w.h.io.restart();
    w.h.io.run_for(50ms);
    CHECK(w.h.agent.reminders->drain().empty());
}

TEST_CASE("pr_wait stops silently when the session ends", "[tools][forge][concurrency]") {
    WaitHarness w;
    w.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_pending.json"));
    REQUIRE_FALSE(w.h.call(lol::tools::forge::pr_wait_tool(), {{"pr", 12}}).is_error);
    REQUIRE(run_until(w.h.io, [&] { return w.gh.count("api graphql") >= 2; }));
    w.gh.state().stop_waits();
    REQUIRE(run_until(w.h.io, [&] { return w.gh.state().live_waits() == 0; }));
    CHECK(w.h.agent.reminders->drain().empty());
}
