// The score index on Epoch's own file, and what the real lists say against an automatic pick.

#include "lol/provider/catalog.hpp"
#include "lol/provider/scores.hpp"

#include "support/provider_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <set>
#include <string>

using namespace lol::provider;
using namespace lol::provider::testing;

namespace {

std::string staff_fixture(std::string_view name) {
    return read_file(std::filesystem::path(LOL_SOURCE_DIR) / "tests/fixtures/staff" / name);
}

} // namespace

TEST_CASE("scores: a changed format is an error, never a guess", "[provider][staff]") {
    CHECK_FALSE(ScoreIndex::parse("").has_value());
    CHECK_FALSE(ScoreIndex::parse("<html>moved</html>").has_value());
    CHECK_FALSE(ScoreIndex::parse("Display name,score\nGLM-5.4,156\n").has_value());
    CHECK_FALSE(ScoreIndex::parse("Display name,eci,eci_ci_low,eci_ci_high\nX,,,\n").has_value());
}

TEST_CASE("scores: quoted names, rows without a score and a name listed twice",
          "[provider][staff]") {
    const auto index = ScoreIndex::parse("eci_ci_low,Display name,eci,eci_ci_high\r\n"
                                         "1,\"Alpha, the \"\"first\"\"\",2,3\r\n"
                                         ",Beta,,\r\n"
                                         "10,Gamma,12,14\n"
                                         "8,Gamma,9,10\n");
    REQUIRE(index.has_value());
    CHECK(index->size() == 2);
    CHECK(index->find("alpha-the-first") == Score{.value = 2, .low = 1, .high = 3});
    CHECK(must(index->find("gamma")).value == 9); // the entry that promises less
    CHECK_FALSE(index->find("beta").has_value());
}

TEST_CASE("scores: a row whose score is no number, or outside its interval, is no score",
          "[provider][staff]") {
    const auto index = ScoreIndex::parse("Display name,eci,eci_ci_low,eci_ci_high\n"
                                         "Nan,nan,1,3\n"
                                         "Inf,inf,1,3\n"
                                         "Outside,170,171,173\n"
                                         "Upside,5,6,4\n"
                                         "Fine,2,1,3\n");
    REQUIRE(index.has_value());
    CHECK(index->size() == 1);
    CHECK(index->find("fine").has_value());
}

TEST_CASE("scores: Epoch's file, found by exact name only", "[provider][staff]") {
    const auto index = ScoreIndex::parse(staff_fixture("eci-scores-2026-12-16.csv"));
    REQUIRE(index.has_value());
    CHECK(index->top() == 175.08);
    CHECK(must(index->find("z-ai/glm-5.4")).value == 156.66);
    CHECK(must(index->find("glm-5.4")).value == 156.66);
    CHECK(must(index->find("claude-opus-5-5")).value == 167.79);        // Anthropic's spelling
    CHECK(must(index->find("anthropic/z-ai/glm-5.4")).value == 156.66); // a router's dialect view
    CHECK(must(index->find("tencent/hy4")).value == 160.57);            // "Tencent Hy4"
    for (const auto* other : {"deepseek/deepseek-v4.1-flash-1214",      // a newer snapshot
                              "openai/gpt-6.2-sol-pro",
                              "z-ai/glm-5.4:batch",
                              "minimax/minimax-m4",
                              "glm"}) {
        INFO(other);
        CHECK_FALSE(index->find(other).has_value());
    }
    const auto again = ScoreIndex::parse(index->digest());
    REQUIRE(again.has_value());
    CHECK(again->size() == index->size());
    CHECK(again->find("glm-5.4") == index->find("glm-5.4"));
}

TEST_CASE("scores: the top is a model that anybody can call", "[provider][staff]") {
    // Failure first: GPT-Ada, which its lab gives to a few, raised every floor of auto staff.
    const auto index = ScoreIndex::parse(staff_fixture("eci-scores-2027-01-01.csv"));
    REQUIRE(index.has_value());
    CHECK(must(index->find("gpt-ada")).value == 177.67); // known, for who is served it
    CHECK(index->top() == 176.46);
    CHECK(ScoreIndex::parse(index->digest()).value().top() == index->top());
    const auto few =
        ScoreIndex::parse("Display name,eci,eci_ci_low,eci_ci_high,Model accessibility\n"
                          "A,9,8,10,Unreleased\nB,8,7,9,Hosted access (no API)\n"
                          "C,7,6,8,Unknown\nD,6,5,7,Open weights (restricted use)\n");
    REQUIRE(few.has_value());
    CHECK(few->top() == 7);
}

TEST_CASE("scores: comparable is mutual, not an overlap", "[provider][staff]") {
    const auto index = ScoreIndex::parse(staff_fixture("eci-scores-2026-12-16.csv"));
    REQUIRE(index.has_value());
    const auto score = [&](std::string_view id) { return must(index->find(id)); };
    CHECK(comparable(score("claude-fable-5.2"), score("gpt-6.3-astra")));
    const auto fable = score("claude-fable-5.2");
    const auto terra = score("gpt-6.1-terra");
    REQUIRE(terra.high > fable.low); // the intervals overlap
    CHECK_FALSE(comparable(fable, terra));
    CHECK_FALSE(comparable(terra, fable));
}

TEST_CASE("catalog: what a publisher says against an automatic pick is kept",
          "[provider][catalog][staff]") {
    const auto listed = parse_model_list(staff_fixture("openrouter-2026-12-16.json"));
    REQUIRE(listed.has_value());
    std::set<std::string> uses;
    for (const auto& m : *listed) {
        if (m.unfit == "uses your data") {
            uses.insert(m.id);
        }
    }
    CHECK(uses == std::set<std::string>{"meta/muse-spark-1.2-contributor",
                                        "meta/muse-spark-1.3-contributor",
                                        "upstage/solar-pro-4-contributor"});
    for (const auto& m : *listed) {
        CHECK(model_from_json(to_json(m)) == m);
    }
    const auto dev = parse_models_dev(staff_fixture("models-dev-2026-12-16.json"));
    REQUIRE(dev.has_value());
    CHECK(dev->at("anthropic/claude-opus-4-5").unfit == "deprecated");
    CHECK(dev->at("anthropic/claude-opus-5-5").unfit.empty());
}
