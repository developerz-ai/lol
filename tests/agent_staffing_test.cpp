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

std::vector<ServedModel> openrouter(std::string_view day = "2026-12-16") {
    std::vector<ServedModel> out;
    auto models = parse_model_list(fixture_text(std::format("openrouter-{}.json", day))).value();
    for (auto& m : models) {
        out.push_back({.ref = "openrouter/" + m.id, .info = std::move(m)});
    }
    return out;
}

// The lists of 2027-01-01, two weeks on: new scores on top, the cheap models where they were.
const ScoreIndex& index_2027() {
    static const auto scores = ScoreIndex::parse(fixture_text("eci-scores-2027-01-01.csv")).value();
    return scores;
}

// What one vendor sells, at OpenRouter's prices: the vendors' own.
std::vector<ServedModel> sold_by(std::string_view vendor) {
    auto models = openrouter("2027-01-01");
    std::erase_if(models, [&](const ServedModel& m) { return !m.info.id.starts_with(vendor); });
    return models;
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
    CHECK(picks.worker == "openrouter/deepseek/deepseek-v4.1-flash-1017");
    CHECK(picks.explore == picks.worker);
    CHECK(picks.compact == picks.worker);
    CHECK(judge(picks, {picks.worker}) == "openrouter/openai/gpt-6.1-terra");
    // After an escalation to the planner's model, and when the judge's own family did the work.
    CHECK(judge(picks, {picks.worker, picks.plan}) == "openrouter/openai/gpt-6.1-terra");
    CHECK(judge(picks, {"openrouter/openai/gpt-6-luna"}) == "openrouter/google/gemini-4-hydrogen");
}

TEST_CASE("auto staff: a main on a subscription is never left for a bill", "[agent][staff]") {
    // Failure first: a router that lists what its OpenRouter account serves had the plans go to the
    // dearest of those, billed by the token, with main on a plan that is paid for.
    const auto billed = [](std::string ref, double in, double out, std::string billing) {
        auto m = priced(std::move(ref), in, out);
        m.info.billing = std::move(billing);
        return m;
    };
    std::vector<ServedModel> models{billed("p/mid", 2, 8, "subscription"),
                                    billed("p/small", 0.6, 2, "subscription"),
                                    billed("p/dear", 10, 50, "metered"),
                                    billed("p/penny", 0.1, 0.3, "metered")};
    const auto picks = pick_staff("p/mid", models, ScoreIndex{});
    CHECK(picks.plan == "p/mid");
    CHECK(picks.worker == "p/small");
    CHECK(picks.explore == "p/small");
    CHECK(std::ranges::none_of(picks.choices, [](const auto& choice) {
        return choice.ref == "p/dear" || choice.ref == "p/penny";
    }));

    // Main itself billed by the token: all of them are fair.
    models[0].info.billing = "metered";
    const auto open = pick_staff("p/mid", models, ScoreIndex{});
    CHECK(open.plan == "p/dear");
    CHECK(open.worker == "p/penny");
}

TEST_CASE("auto staff: a better model at the top takes no cheap model's work away",
          "[agent][staff]") {
    // Failure first: the floor for a worker was 15 points under the best, which rose by 2.6 in two
    // weeks with a model that nobody can call. Haiku fell out, and Sonnet coded at 16 times its
    // price.
    const auto claude = sold_by("anthropic/");
    const auto opus = pick_staff("openrouter/anthropic/claude-opus-5.6", claude, index_2027());
    CHECK(opus.plan == "openrouter/anthropic/claude-opus-5.6");
    CHECK(opus.worker == "openrouter/anthropic/claude-haiku-5.5");
    CHECK(opus.explore == opus.worker);
    const auto sonnet = pick_staff("openrouter/anthropic/claude-sonnet-5.6", claude, index_2027());
    CHECK(sonnet.plan == "openrouter/anthropic/claude-opus-5.6");
    CHECK(sonnet.worker == "openrouter/anthropic/claude-haiku-5.5");

    const auto gpt =
        pick_staff("openrouter/openai/gpt-6.3-astra", sold_by("openai/"), index_2027());
    CHECK(gpt.worker == "openrouter/openai/gpt-6-luna");

    const auto all =
        pick_staff("openrouter/anthropic/claude-opus-5.6", openrouter("2027-01-01"), index_2027());
    CHECK(all.worker == "openrouter/meta/muse-ember-1.1");
    CHECK(judge(all, {all.worker}) == "openrouter/openai/gpt-6.1-terra");
}

TEST_CASE("auto staff: the scores of the others pick for a main that has none", "[agent][staff]") {
    // Failure first: prices alone decided, and the dearest of the list planned: GPT-5.5 Pro, at
    // 882 times the price of Kimi K3.2 Flash and no better than the workers.
    const auto models = openrouter("2027-01-01");
    const auto kimi = pick_staff("openrouter/moonshotai/kimi-k3.2-flash", models, index_2027());
    REQUIRE(kimi.main.has_value());
    CHECK(kimi.plan == "openrouter/anthropic/claude-opus-5.6");
    CHECK(kimi.worker == "openrouter/meta/muse-ember-1.1");
    CHECK(kimi.explore == kimi.worker);
    CHECK(kimi.compact == "openrouter/moonshotai/kimi-k3.2-flash");
    CHECK(judge(kimi, {kimi.worker}) == "openrouter/moonshotai/kimi-k3.2-flash");
    CHECK(kimi.plan_price / must(kimi.main).price < kPlanPrice);
    // Dearer than the best there is: its price says that it plans itself.
    const auto max = pick_staff("openrouter/qwen/qwen3.8-max-prime", models, index_2027());
    CHECK(max.plan == "openrouter/qwen/qwen3.8-max-prime");
    CHECK(max.worker == "openrouter/meta/muse-ember-1.1");
}

namespace {

ServedModel scored(std::string id, double in) {
    auto m = priced("p/" + id, in, in);
    m.info.id = std::move(id);
    return m;
}

ScoreIndex some_scores() {
    return ScoreIndex::parse("Display name,eci,eci_ci_low,eci_ci_high\nMain,157,155,159\n"
                             "Tiny,150,148,152\nSmall,160,158,162\nSmaller twin,160,158,162\n"
                             "Mid,161,159,163\nBig,168,165,171\nBig twin,169,166,172\n"
                             "Huge,175,171,179\nHuge twin,175,171,179\n")
        .value();
}

} // namespace

TEST_CASE("auto staff: no planner at a price nobody asked for", "[agent][staff]") {
    // Failure first: a main with a score had a planner at 62 times its price, one without at 882.
    const auto luna = pick_staff("openrouter/openai/gpt-6-luna", sold_by("openai/"), index_2027());
    CHECK(luna.plan == "openrouter/openai/gpt-6.1-terra");
    // Any price is no multiple of nothing: a main that is free plans itself.
    const std::vector<ServedModel> free{scored("main", 0), scored("huge", 40)};
    CHECK(pick_staff("p/main", free, some_scores()).plan == "p/main");
    for (const auto* day : {"2026-12-16", "2027-01-01"}) {
        const auto models = openrouter(day);
        const auto& scores = std::string_view{day} == "2026-12-16" ? index() : index_2027();
        for (const auto& m : models) {
            const auto picks = pick_staff(m.ref, models, scores);
            INFO(day << ' ' << m.ref << " plans on " << picks.plan);
            CHECK((!picks.main || picks.plan_price <= must(picks.main).price * kPlanPrice));
            // No index at all: a price is the only word for strength, and worth ten times at most.
            const auto blind = pick_staff(m.ref, models, ScoreIndex{});
            INFO("without an index: " << blind.plan);
            CHECK((!blind.main || blind.plan_price <= must(blind.main).price * kNearPrice));
        }
    }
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
    CHECK(picks.plan == "openai/gpt-6.1-terra"); // the best costs 62 times as much as main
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
            CHECK(must(index().find(info(picks.worker).id)).value >= index().top() - kChoiceFloor);
        }
        CHECK(must(index().find(info(picks.plan).id)).value >= must(picks.main).score.value);
        CHECK(picks.choices.size() <= kMaxChoices);
        for (const auto& c : picks.choices) {
            CHECK(c.ref != m.ref);
            CHECK(unfit_reason(info(c.ref)).empty());
            CHECK((c.price < must(picks.main).price ||
                   c.score.value > must(picks.main).score.value)); // dearer: better, too
        }
        CHECK(std::ranges::is_sorted(picks.choices, {}, &Pick::price));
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

namespace {

std::vector<std::string> refs_of(const std::vector<Pick>& picks) {
    std::vector<std::string> out;
    for (const auto& p : picks) {
        out.push_back(p.ref);
    }
    return out;
}

} // namespace

TEST_CASE("auto staff: the short list is a ladder: cheaper than main, near it, one step beyond",
          "[agent][staff]") {
    // Failure first: a cheap main saw only what costs ten times more and up, and equals twice.
    const std::vector<ServedModel> served{scored("main", 1),
                                          scored("tiny", 0.1),
                                          scored("small", 0.5),
                                          scored("smaller-twin", 0.7),
                                          scored("mid", 3),
                                          scored("big", 12),
                                          scored("big-twin", 20),
                                          scored("huge", 40),
                                          scored("huge-twin", 80)};
    const auto picks = pick_staff("p/main", served, some_scores());
    CHECK(refs_of(picks.choices) ==
          std::vector<std::string>{"p/small", "p/mid", "p/big"}); // huge plans, and rescues

    // A step that the next one beats for nearly the same price is none.
    auto near = served;
    near[5].info.pricing = Pricing{.in = 30, .out = 30};
    near[6].info.pricing = Pricing{.in = 31, .out = 31};
    CHECK(refs_of(pick_staff("p/main", near, some_scores()).choices) ==
          std::vector<std::string>{"p/small", "p/mid", "p/huge"});

    // A strong main: what is cheaper for the easy jobs, and nothing dearer that is no better.
    const auto top = pick_staff("p/huge", served, some_scores());
    CHECK(refs_of(top.choices) == std::vector<std::string>{"p/small", "p/big"});
}

TEST_CASE("auto staff: without scores the short list goes by price; with some, by those",
          "[agent][staff]") {
    // Failure first: no list at all.
    const std::vector<ServedModel> served{scored("main", 1),
                                          scored("a", 0.1),
                                          scored("b", 1.5),
                                          scored("c", 4),
                                          scored("d", 9),
                                          scored("e", 50)};
    const auto picks = pick_staff("p/main", served, ScoreIndex{});
    CHECK(refs_of(picks.choices) == std::vector<std::string>{"p/a", "p/c", "p/d"});
    const auto brief = staff_brief(Staff::all("p/main"), picks, false);
    INFO(brief);
    CHECK(brief.contains("Price against main:\n    - p/a: 0.1x\n    - p/c: 4x\n    - p/d: 9x"));
    CHECK_FALSE(brief.contains("Epoch")); // nothing of theirs is shown

    // Main is too new for the index; the others are in it.
    auto others = served;
    others.push_back(scored("small", 0.5));
    others.push_back(scored("big", 5));
    others[0] = scored("brand-new", 1);
    const auto mixed = pick_staff("p/brand-new", others, some_scores());
    CHECK(refs_of(mixed.choices) == std::vector<std::string>{"p/small", "p/big"});
}

TEST_CASE("auto staff: the brief has main staff each job, also when every role is main's",
          "[agent][staff]") {
    const std::vector<ServedModel> served{scored("small", 1), scored("main", 0.7)};
    const auto picks = pick_staff("p/small", served, some_scores());
    REQUIRE_FALSE(picks.any());
    REQUIRE(refs_of(picks.choices) == std::vector<std::string>{"p/main"});
    const auto brief = staff_brief(Staff::all("p/small"), picks, false);
    INFO(brief);
    CHECK(brief.starts_with("small\n")); // no claim of picks lol did not make
    CHECK(brief.contains("Staff each job by what it needs, `task {model}`"));
    CHECK(brief.contains("a step up, the top only where a miss costs more than its price"));
    CHECK(brief.contains("(160; scores: Epoch AI, CC BY 4.0)"));
    CHECK(brief.ends_with("- p/main: 157, 0.7x"));
    CHECK_FALSE(brief.contains("say why")); // read as an exception that needs an excuse
}

TEST_CASE("auto staff: beside a main that costs nothing the short list says dollars",
          "[agent][staff]") {
    // Failure first: a paid model read `0x`, and main is told to choose by price.
    const std::vector<ServedModel> served{scored("main", 0), scored("small", 0.5)};
    const auto picks = pick_staff("p/main", served, some_scores());
    const auto brief = staff_brief(Staff::all("p/main"), picks, false);
    INFO(brief);
    CHECK(brief.ends_with("- p/small: 160, $0.5"));
    CHECK(brief.contains("Capability, price per million tokens, main's is $0 (157; "));
}

TEST_CASE("auto staff: the planner's price stands beside its name, and no job is sent there",
          "[agent][staff]") {
    // Failure first: a bare name on the staff line, and "a slice you cannot specify that far goes
    // to the planner's model": a cheap main sent each hard job there, at 40 times its own price.
    const std::vector<ServedModel> served{
        scored("main", 1), scored("small", 0.5), scored("mid", 3), scored("huge", 40)};
    auto picks = pick_staff("p/main", served, some_scores());
    REQUIRE(picks.plan == "p/huge");
    auto staff = Staff::all("p/main");
    staff.plan = Lineup::one(picks.plan);
    staff.worker = Lineup::one(picks.worker);
    const auto brief = staff_brief(staff, picks, false);
    INFO(brief);
    CHECK(brief.contains("plan p/huge (40x), worker"));
    CHECK_FALSE(brief.contains("goes to the planner's model"));
    // Not known (a session of an earlier lol), or another model by the user's words: no price.
    CHECK(staff_brief(Staff::all("p/main"), picks, false).contains("plan p/main, worker"));
    picks.plan_price = 0;
    CHECK(staff_brief(staff, picks, false).contains("plan p/huge, worker"));
}
