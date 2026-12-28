// What a merge starts on its base branch: the run that merged does not end before it knows.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/long_run.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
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
    int looks = 0;     // at the merge commit, before the run ended
    ScriptedModel model;
};

// A deploy that ends with `conclusion` after 20 looks, 30 ms apart here: the report comes first.
std::vector<std::string> deploys(std::string_view conclusion) {
    std::vector<std::string> landed(20, deploy("IN_PROGRESS", "null"));
    landed.push_back(deploy("COMPLETED", conclusion));
    return landed;
}

// `lol -p` merges PR #1, which starts `landed`, and ends its turn with `said`.
Landed land(const std::vector<std::string>& landed,
            const std::string& said = report("LANDED"),
            std::chrono::milliseconds slow = {}) {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Call{"t0", "pr_write", R"({"action":"merge","pr":1})"}},
                {Say{said}},
                {Say{report("MENDED")}}});
    model.judge({ScriptedModel::met()});
    const auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    const auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    REQUIRE(repo->git({"remote", "add", "origin", "https://github.com/acme/widget.git"}));
    LolWorld world{(*provider)->base_url()};
    (void)with_fake_gh(world, landed, slow);
    auto ran = world.run(repo->root(), {"-p", "land PR 1"});
    REQUIRE(ran.has_value());
    std::string asked;
    for (const auto& request : (*provider)->requests()) {
        asked += request.body;
    }
    return {.ran = std::move(*ran),
            .asked = std::move(asked),
            .looks = looks_at_landed(world),
            .model = std::move(model)};
}

} // namespace

TEST_CASE("e2e: a run whose merge turns main red hears of it before it ends", "[e2e]") {
    const auto r = land(deploys(R"("FAILURE")"));
    INFO(r.ran.out << "\n--- stderr\n" << r.ran.err << "\n--- misses\n" << r.model.misses_text());
    CHECK(r.ran.exit.code == 0);
    CHECK(r.looks == 22); // as a green one: nothing more came
    CHECK(r.asked.contains("main is red at its merge commit abc: deploy"));
    CHECK(r.model.main_served() == 3);
    CHECK(r.model.judge_calls() == 1); // nobody judged the report that came too early
    CHECK(r.ran.out.contains("MENDED"));
}

TEST_CASE("e2e: a run whose merge leaves main green ends with its report", "[e2e]") {
    const auto r = land(deploys(R"("SUCCESS")"));
    INFO(r.ran.out << "\n--- stderr\n" << r.ran.err << "\n--- misses\n" << r.model.misses_text());
    CHECK(r.ran.exit.code == 0);
    CHECK(r.looks == 22);              // green twice, and the run was still there
    CHECK(r.model.main_served() == 2); // no turn for it
    CHECK(r.ran.out.contains("LANDED"));
}

TEST_CASE("e2e: a run whose merge starts nothing does not speak of a wait", "[e2e]") {
    // Failure first: with a gh that takes its time, it announced a wait of 20 minutes.
    std::string said = report("LANDED");
    SECTION("after a report") {
    }
    SECTION("after a last word that is none") {
        said = "LANDED, all done.";
    }
    const auto r = land({std::string(kNoChecks)}, said, std::chrono::milliseconds{200});
    INFO(r.ran.out << "\n--- stderr\n" << r.ran.err << "\n--- misses\n" << r.model.misses_text());
    CHECK(r.ran.exit.code == 0);
    CHECK(r.looks == 2);
    CHECK_FALSE(r.ran.err.contains("waiting for"));
    CHECK(r.model.main_served() == 2);
    CHECK(r.ran.out.contains("LANDED"));
}
