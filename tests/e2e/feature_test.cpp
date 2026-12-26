// `/feature` end to end: a premature "done" is caught by the judge, the gaps go back to the
// model, and the run continues until the judge says met.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::e2e;

TEST_CASE("e2e: /feature on a failing test loops until the judge says met", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({
        {Call{"t0", "done_when", R"({"items":["./test.sh exits 0"]})"}},
        // A false claim: nothing changed, nothing ran.
        {Say{"Done: the adder works.\nChanged: calc.sh.\nVerified: it works.\nDeferred: "
             "nothing.\nNext: nothing."}},
        {Call{"t1", "read", R"({"path":"calc.sh"})"}},
        {Call{
            "t2",
            "edit",
            R"j({"path":"calc.sh","edits":[{"old":"echo $(($1 - $2))","new":"echo $(($1 + $2))"}]})j"}},
        {Call{"t3", "bash", R"({"command":"./test.sh"})"}},
        // The work changed, so this is the whole report again. It is the one that is accepted, and
        // nobody asks for another.
        {Say{
            "The adder adds.\nChanged: calc.sh.\nVerified: ./test.sh exit 0.\nDeferred: nothing."}},
    });
    model.judge({ScriptedModel::not_met("./test.sh was never run and calc.sh is unchanged"),
                 ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    LolWorld world{(*provider)->base_url()};

    const auto result = world.run(repo->root(), {"-p", "/feature make ./test.sh pass"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    INFO(model.misses_text());
    CHECK(model.misses().empty());
    CHECK(result->exit.code == 0);
    CHECK(model.judge_calls() == 2);
    CHECK(result->out.starts_with("The adder adds.\nChanged: calc.sh."));
    CHECK_FALSE(result->out.contains("Since then:"));
    CHECK_FALSE(result->out.contains("Done: the adder works.")); // the claim that was sent back

    // The judge's gap came back to the model as the next user turn (contracts § 4).
    bool gap_injected = false;
    for (const auto& r : (*provider)->requests()) {
        gap_injected = gap_injected || (r.body.contains("Not done yet") &&
                                        r.body.contains("./test.sh was never run"));
    }
    CHECK(gap_injected);
    const auto gate = repo->run({"./test.sh"});
    REQUIRE(gate.has_value());
    CHECK(gate->exit.code == 0);
}
