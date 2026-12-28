// What a session writes down as its run goes on, beside the conversation.
#include "support/anthropic_sse.hpp"
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

using namespace lol::e2e;

TEST_CASE("e2e: status.yml follows a run that wrote only below its plan's directory", "[e2e]") {
    // Failure first: lol looked for it in findings/, where the run's first file is, and the plan
    // stayed as it was.
    constexpr std::string_view kPlan = "docs/plans/2026/12/28/101-api";
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Call{"w",
                      "write",
                      R"({"path":"docs/plans/2026/12/28/101-api/findings/a.md","content":"x\n"})"}},
                {Call{"t", "todo", R"({"items":[{"text":"01-api.md","status":"done"}]})"}},
                {Say{report("written")}}});
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    std::filesystem::create_directories(repo->root() / kPlan);
    std::ofstream(repo->root() / kPlan / "status.yml")
        << "status: in_progress\nslices:\n"
           "  - { file: 01-api.md, status: in_progress, percent: 10 }\nnext_step: x\n";
    const LolWorld world{(*provider)->base_url()};
    const auto ran = world.run(repo->root(), {"-p", "/goal look at the api"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    INFO(model.misses_text());
    REQUIRE(ran->exit.code == 0);
    const auto status = repo->read((std::filesystem::path{kPlan} / "status.yml").string());
    REQUIRE(status.has_value());
    INFO(*status);
    CHECK(status->contains("- { file: 01-api.md, status: done, percent: 100 }"));
}
