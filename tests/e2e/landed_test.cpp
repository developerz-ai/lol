// What a merge starts on its base branch: the run that merged does not end before it knows, and
// says what it waits for.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/long_run.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::e2e;

namespace {

std::string report(std::string_view what) {
    return std::format(
        "{}\nChanged: nothing.\nVerified: PR #1 merged.\nDeferred: nothing.\nNext: nothing.", what);
}

// The merge commit with one job, `deploy`, as GitHub answers for it.
std::string deploy(std::string_view status, std::string_view conclusion) {
    const auto run = R"("workflowRun":{"databaseId":77,"workflow":{"name":"deploy"}})";
    const auto how = std::format(R"("status":"{}","conclusion":{})", status, conclusion);
    return std::format(
        R"({{"data":{{"repository":{{"ref":{{"target":{{"oid":"abc"}}}},"object":{{)"
        R"("committedDate":"2026-12-14T10:05:00Z","checkSuites":{{"nodes":[{{{0},{1}}}]}},)"
        R"("statusCheckRollup":{{"contexts":{{"pageInfo":{{"hasNextPage":false}},"nodes":[)"
        R"({{"__typename":"CheckRun","name":"deploy",{0},"databaseId":770,)"
        R"("checkSuite":{{{1}}},"steps":{{"totalCount":3}}}}]}}}}}}}}}}}})",
        how,
        run);
}

struct Landed {
    Captured ran;
    std::string asked; // every request of the run
    ScriptedModel model;
};

// `lol -p` merges PR #1 and reports, while the deploy that this starts still runs; then it ends
// with `conclusion`.
Landed land(std::string_view conclusion) {
    // Some looks, 30 ms apart here: the report has to come before the last one.
    std::vector<std::string> landed(20, deploy("IN_PROGRESS", "null"));
    landed.push_back(deploy("COMPLETED", conclusion));
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Call{"t0", "pr_write", R"({"action":"merge","pr":1})"}},
                {Say{report("LANDED")}},
                {Say{report("MENDED")}}});
    model.judge({ScriptedModel::met()});
    const auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    const auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    REQUIRE(repo->git({"remote", "add", "origin", "https://github.com/acme/widget.git"}));
    LolWorld world{(*provider)->base_url()};
    (void)with_fake_gh(world, landed);
    auto ran = world.run(repo->root(), {"-p", "land PR 1"});
    REQUIRE(ran.has_value());
    std::string asked;
    for (const auto& request : (*provider)->requests()) {
        asked += request.body;
    }
    return {.ran = std::move(*ran), .asked = std::move(asked), .model = std::move(model)};
}

constexpr std::string_view kWaits = "waiting for what PR #1 started on main";

} // namespace

TEST_CASE("e2e: a run whose merge turns main red hears of it before it ends", "[e2e]") {
    const auto r = land(R"("FAILURE")");
    INFO(r.ran.out << "\n--- stderr\n" << r.ran.err << "\n--- misses\n" << r.model.misses_text());
    CHECK(r.ran.exit.code == 0);
    CHECK(r.ran.err.contains(kWaits));
    CHECK(r.asked.contains("main is red at its merge commit abc: deploy"));
    CHECK(r.model.main_served() == 3);
    CHECK(r.model.judge_calls() == 1); // nobody judged the report that came too early
    CHECK(r.ran.out.contains("MENDED"));
}

TEST_CASE("e2e: a run whose merge leaves main green ends with its report", "[e2e]") {
    const auto r = land(R"("SUCCESS")");
    INFO(r.ran.out << "\n--- stderr\n" << r.ran.err << "\n--- misses\n" << r.model.misses_text());
    CHECK(r.ran.exit.code == 0);
    CHECK(r.ran.err.contains(kWaits));
    CHECK(r.model.main_served() == 2); // no turn for it
    CHECK(r.ran.out.contains("LANDED"));
}
