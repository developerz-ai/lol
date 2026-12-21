// The picking rules on real model lists of 2026-12-16 (tests/fixtures/staff/README.md).

#include "lol/agent/staff.hpp"
#include "lol/agent/staffing.hpp"

#include "support/provider_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

using namespace lol::agent;
using namespace lol::provider;
using lol::provider::testing::must;
using lol::provider::testing::read_file;

namespace {

std::string fixture_text(std::string_view name) {
    return read_file(std::filesystem::path(LOL_SOURCE_DIR) / "tests/fixtures/staff" / name);
}

const ScoreIndex& index() {
    static const auto scores = ScoreIndex::parse(fixture_text("eci-scores-2026-12-16.csv")).value();
    return scores;
}

// As lol knows the provider's models: its own list, filled up from models.dev.
std::vector<ServedModel> served(std::string_view provider, std::string_view url) {
    auto models =
        parse_model_list(fixture_text(std::format("{}-models-2026-12-16.json", provider))).value();
    enrich(
        models,
        parse_models_dev(fixture_text("models-dev-2026-12-16.json")).value(),
        models_dev_seller(Endpoint{.name = std::string{provider}, .base_url = std::string{url}}));
    std::vector<ServedModel> out;
    for (auto& m : models) {
        out.push_back({.ref = std::format("{}/{}", provider, m.id), .info = std::move(m)});
    }
    return out;
}

std::vector<ServedModel> openrouter() {
    std::vector<ServedModel> out;
    auto models = parse_model_list(fixture_text("openrouter-2026-12-16.json")).value();
    for (auto& m : models) {
        out.push_back({.ref = "openrouter/" + m.id, .info = std::move(m)});
    }
    return out;
}

std::string judge(const StaffPicks& picks, std::vector<std::string> worked) {
    return picks.judge_of(worked, "main's");
}

} // namespace

TEST_CASE("auto staff: without facts about main everything stays on main", "[agent][staff]") {
    const auto check_all_main = [](std::string_view main, const std::vector<ServedModel>& models) {
        const auto picks = pick_staff(main, models, index());
        INFO(main);
        CHECK_FALSE(picks.any());
        CHECK(picks.plan == main);
        CHECK(picks.worker == main);
        CHECK(picks.explore == main);
        CHECK(picks.compact == main);
        CHECK(picks.choices.empty());
        CHECK(judge(picks, {std::string{main}}) == "main's");
    };
    check_all_main("local/llama", {});
    // Ids only, and prices under names lol does not read.
    check_all_main("requesty/glm-5.4", served("requesty", "https://router.requesty.ai/v1"));
    // A profile with main alone.
    const auto all = openrouter();
    const auto alone = std::ranges::find(all, "openrouter/z-ai/glm-5.4", &ServedModel::ref);
    REQUIRE(alone != all.end());
    check_all_main("openrouter/z-ai/glm-5.4", {*alone});
}

namespace {

ServedModel priced(std::string ref, double in, double out) {
    return {.ref = ref,
            .info = {.id = ref.substr(ref.find('/') + 1),
                     .context = 200'000,
                     .pricing = Pricing{.in = in, .out = out},
                     .tools = true}};
}

} // namespace

TEST_CASE("auto staff: without a score, the dearest model plans and a cheap capable one works",
          "[agent][staff]") {
    // Failure first: no index entry for main meant everything on main, a plan on a mid model.
    const std::vector<ServedModel> profile{priced("p/mid-coder", 2, 8),
                                           priced("p/frontier", 15, 75),
                                           priced("p/cheap-coder", 0.3, 1.2),
                                           priced("p/tiny", 0.05, 0.1)};
    auto small = profile;
    small[3].info.context = 32'000; // under the floor: never a worker
    const auto picks = pick_staff("p/mid-coder", small, ScoreIndex{});
    REQUIRE(picks.main.has_value());
    CHECK(picks.plan == "p/frontier");
    CHECK(picks.worker == "p/cheap-coder");
    CHECK(picks.explore == "p/cheap-coder");
    CHECK(picks.compact == "p/mid-coder");
    CHECK(judge(picks, {"p/cheap-coder"}) == "p/mid-coder");
    CHECK(picks.any());
    // Main the dearest and nothing in the cheap tier: everything stays on main.
    const std::vector<ServedModel> dear{priced("p/frontier", 15, 75), priced("p/mid", 2, 8)};
    const auto top = pick_staff("p/frontier", dear, ScoreIndex{});
    CHECK(top.plan == "p/frontier");
    CHECK(top.worker == "p/frontier");
    CHECK_FALSE(top.any());
}

TEST_CASE("auto staff: without a score, a cache-cheap model over the input ceiling hides no worker",
          "[agent][staff]") {
    auto cached = priced("p/cached-big", 1.5, 6); // cheapest at the mix, but over $1 input
    cached.info.pricing = Pricing{.in = 1.5, .out = 6, .cache_read = 0.01};
    const std::vector<ServedModel> profile{
        priced("p/mid-coder", 2, 8), cached, priced("p/cheap-coder", 0.5, 2)};
    const auto picks = pick_staff("p/mid-coder", profile, ScoreIndex{});
    CHECK(picks.worker == "p/cheap-coder");
    CHECK(picks.explore == "p/cheap-coder");
}

TEST_CASE("auto staff: a meh main on OpenRouter plans high, codes cheap, checks elsewhere",
          "[agent][staff]") {
    const auto picks = pick_staff("openrouter/z-ai/glm-5.4", openrouter(), index());
    CHECK(picks.any());
    CHECK(picks.plan == "openrouter/anthropic/claude-fable-5.2");
    CHECK(picks.worker == "openrouter/meta/muse-ember-1.1");
    CHECK(picks.explore == picks.worker);
    CHECK(picks.compact == picks.worker);
    CHECK(judge(picks, {picks.worker}) == "openrouter/openai/gpt-6.1-terra");
    // After an escalation to the planner's model, and when the judge's own family did the work.
    CHECK(judge(picks, {picks.worker, picks.plan}) == "openrouter/openai/gpt-6.1-terra");
    CHECK(judge(picks, {"openrouter/openai/gpt-6-luna"}) == "openrouter/google/gemini-4-hydrogen");
}

TEST_CASE("auto staff: one family serves a plan and a worker, and main judges", "[agent][staff]") {
    const auto claude = served("anthropic", "https://api.anthropic.com");
    const auto picks = pick_staff("anthropic/claude-sonnet-5-5", claude, index());
    CHECK(picks.plan == "anthropic/claude-fable-5-2");
    CHECK(picks.worker == "anthropic/claude-haiku-5-5");
    CHECK(judge(picks, {picks.worker}) == "main's");

    const auto strongest = pick_staff("anthropic/claude-fable-5-2", claude, index());
    CHECK(strongest.plan == "anthropic/claude-fable-5-2"); // nothing above it
    CHECK(strongest.worker == "anthropic/claude-haiku-5-5");
}

TEST_CASE("auto staff: a worker never costs more than main, however weak main is",
          "[agent][staff]") {
    const auto picks =
        pick_staff("openai/gpt-6-luna", served("openai", "https://api.openai.com/v1"), index());
    CHECK(picks.plan == "openai/gpt-6.3-astra");
    CHECK(picks.worker == "openai/gpt-6-luna");
    const auto zai =
        pick_staff("zai/glm-5.4", served("zai", "https://api.z.ai/api/paas/v4"), index());
    CHECK_FALSE(zai.any());
}

TEST_CASE("auto staff: every pick is fit, scored, over its floor and within main's price",
          "[agent][staff]") {
    const auto models = openrouter();
    const auto info = [&](std::string_view ref) {
        return std::ranges::find(models, ref, &ServedModel::ref)->info;
    };
    for (const auto& m : models) {
        const auto picks = pick_staff(m.ref, models, index());
        if (!picks.main) {
            continue;
        }
        INFO(m.ref);
        for (const auto& ref : {picks.plan, picks.worker, picks.explore, picks.compact}) {
            CHECK((ref == m.ref || unfit_reason(info(ref)).empty()));
        }
        if (picks.worker != m.ref) {
            CHECK(price_at_mix(must(info(picks.worker).pricing)) <= must(picks.main).price);
        }
        if (!index().find(m.info.id)) {
            // Priced, not scored: the plan costs more than main, if it is not main.
            CHECK((picks.plan == m.ref ||
                   price_at_mix(must(info(picks.plan).pricing)) > must(picks.main).price));
            continue;
        }
        if (picks.worker != m.ref) {
            CHECK(must(index().find(info(picks.worker).id)).value >= index().top() - kWorkerFloor);
        }
        CHECK(must(index().find(info(picks.plan).id)).value >= must(picks.main).score.value);
        CHECK(picks.choices.size() <= kMaxChoices);
        for (const auto& c : picks.choices) {
            CHECK(c.ref != m.ref);
            CHECK(unfit_reason(info(c.ref)).empty());
        }
    }
}

TEST_CASE("auto staff: what is never picked, however good its price", "[agent][staff]") {
    const auto models = openrouter();
    for (const auto& m : models) {
        const bool offer = m.info.id.contains(':') || m.info.id.starts_with('~') ||
                           m.info.id.contains("contributor") || m.info.id.contains("preview");
        if (offer) {
            INFO(m.ref);
            CHECK_FALSE(unfit_reason(m.info).empty());
        }
    }
    // The description alone is enough: the same offer under an ordinary name.
    auto sold = *std::ranges::find(models, "openrouter/meta/muse-ember-1.1", &ServedModel::ref);
    CHECK(unfit_reason(sold.info).empty());
    sold.info.unfit = "uses your data";
    CHECK(unfit_reason(sold.info) == "uses your data");
    sold.info.unfit.clear();
    sold.info.tools.reset(); // unknown is not yes
    CHECK_FALSE(unfit_reason(sold.info).empty());
}

TEST_CASE("auto staff: a dear cache makes a cheap input price dear", "[agent][staff]") {
    CHECK(price_at_mix({.in = 1, .out = 1, .cache_read = 0.1}) <
          price_at_mix({.in = 0.5, .out = 1, .cache_read = 0.5}));
    CHECK(price_at_mix({.in = 1, .out = 1}) == price_at_mix({.in = 1, .out = 1, .cache_read = 1}));
}

TEST_CASE("auto staff: the brief orders a review only where a slice is risky", "[agent][staff]") {
    // Failure first: "after a slice" put a review after every one, doubling each slice's cost.
    const auto brief = staff_brief(Staff::all("m"), StaffPicks{}, false);
    CHECK_FALSE(brief.contains("After a slice"));
    CHECK(brief.contains("A risky slice (a contract, concurrency, security, data) can get a "
                         "`task {role: \"review\"}`"));
}
