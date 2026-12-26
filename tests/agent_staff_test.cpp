#include "lol/agent/staff.hpp"
#include "lol/config/refs.hpp"
#include "lol/prompt/library.hpp"

#include "support/agent_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;

// "glm 5.4" → z-ai/glm-5.4; anything with "nope" is unknown.
class FakeResolver final : public ModelResolver {
public:
    std::expected<std::string, std::string> resolve(std::string_view ref) const override {
        if (ref.find("nope") != std::string_view::npos) {
            return std::unexpected(std::format("no model matches \"{}\"", ref));
        }
        std::string id(ref);
        std::ranges::replace(id, ' ', '-');
        return "z-ai/" + id;
    }
};

struct Board {
    FakeResolver resolver;
    std::vector<Staff> persisted;
    bool all_on_main = false;
    std::vector<std::vector<std::string>> chains; // main's `then` words
    StaffBoard board{Staff{.main = "opus",
                           .worker = Lineup::one("opus"),
                           .explore = Lineup::one("air"),
                           .judge = Lineup::one("glm"),
                           .compact = Lineup::one("air")},
                     resolver,
                     [this](const Staff& s, bool just) {
                         persisted.push_back(s);
                         all_on_main = just;
                         return std::expected<void, std::string>{};
                     }};

    Board() {
        board.chain_main([this](std::span<const std::string> refs) {
            chains.emplace_back(refs.begin(), refs.end());
            return std::expected<void, std::string>{};
        });
    }
};

} // namespace

TEST_CASE("staff: unknown refs, roles and durations are errors, nothing changes",
          "[agent][staff]") {
    Board b;
    auto bad_ref = b.board.apply({{"role", "plan"}, {"model", "nope 1"}});
    REQUIRE_FALSE(bad_ref);
    CHECK(bad_ref.error() == "no model matches \"nope 1\"");
    CHECK_FALSE(b.board.apply({{"role", "pilot"}, {"model", "glm"}}));
    CHECK_FALSE(b.board.apply({{"role", "all"}, {"model", "glm"}, {"until", "forever"}}));
    CHECK_FALSE(b.board.apply({{"role", "worker"}, {"model", " , "}}));
    CHECK_FALSE(b.board.apply({{"role", "worker"}}));
    CHECK_FALSE(b.board.apply({{"model", "glm"}}));
    CHECK(b.board.current().worker == Lineup::one("opus"));
}

TEST_CASE("staff: \"using X\" changes workers for this command only", "[agent][staff]") {
    Board b;
    auto r = b.board.apply({{"role", "worker"}, {"model", "glm 5.4"}});
    REQUIRE(r);
    CHECK(r->find("staff (until this command ends): main opus, worker z-ai/glm-5.4") !=
          std::string::npos);
    CHECK(r->find("Resolved: glm 5.4 → z-ai/glm-5.4") != std::string::npos);
    CHECK(b.board.current().main == "opus");
    CHECK(b.board.current().line() == "opus + glm-5.4");
    b.board.end_command();
    CHECK(b.board.current().worker == Lineup::one("opus"));
}

TEST_CASE("staff: \"just X\" sets every role; persist writes it", "[agent][staff]") {
    Board b;
    REQUIRE(b.board.apply({{"role", "all"}, {"model", "kimi k3"}, {"until", "always"}}));
    auto s = b.board.current();
    CHECK(s.main == "z-ai/kimi-k3");
    CHECK(s.judge == Lineup::one("z-ai/kimi-k3"));
    REQUIRE(b.persisted.size() == 1);
    b.board.end_command();
    CHECK(b.board.current().explore.first() == "z-ai/kimi-k3"); // persisted, not command-scoped
}

TEST_CASE("staff: a failing persist is reported", "[agent][staff]") {
    FakeResolver resolver;
    StaffBoard board(Staff::all("m"), resolver, [](const Staff&, bool) {
        return std::expected<void, std::string>(std::unexpected("disk full"));
    });
    auto r = board.apply({{"role", "all"}, {"model", "x"}, {"until", "always"}});
    REQUIRE_FALSE(r);
    CHECK(r.error() == "could not persist the staff: disk full");
    CHECK(board.current().main == "m");
}

TEST_CASE("staff: workers rotate across parallel tasks", "[agent][staff]") {
    Board b;
    REQUIRE(b.board.apply({{"role", "worker"}, {"model", "kimi, glm"}}));
    CHECK(b.board.models_for("worker") == std::vector<std::string>{"z-ai/kimi", "z-ai/glm"});
    CHECK(b.board.models_for("worker") == std::vector<std::string>{"z-ai/glm", "z-ai/kimi"});
    CHECK(b.board.models_for("explore") == std::vector<std::string>{"air"});
    CHECK(b.board.models_for("review") == std::vector<std::string>{"glm"});
}

TEST_CASE("staff: the set_models tool answers errors as tool errors", "[agent][staff]") {
    Board b;
    auto tool = b.board.tool();
    CHECK(tool.def.name == "set_models");
    auto out = run_co(
        [](LocalTool& t) -> asio::awaitable<CallOutcome> {
            co_return co_await t.run(call("1", "set_models", {{"role", "all"}, {"model", "nope"}}),
                                     CallContext{"main", {}});
        },
        tool);
    CHECK(out.result.is_error);
    // Always offered, so the description is what keeps the model from calling it unasked.
    CHECK(tool.def.description.contains("never otherwise"));
    const auto bytes =
        boost::json::serialize(boost::json::object{{"name", tool.def.name},
                                                   {"description", tool.def.description},
                                                   {"input_schema", tool.def.schema}})
            .size();
    CHECK(bytes < 720); // in every request
}

TEST_CASE("staff: a persisted change never carries a command-scoped override with it",
          "[agent][staff]") {
    Board b;
    REQUIRE(b.board.apply({{"role", "worker"}, {"model", "glm 5.4"}}));
    REQUIRE(b.board.apply({{"role", "judge"}, {"model", "kimi"}, {"until", "always"}}));
    REQUIRE(b.persisted.size() == 1);
    CHECK(b.persisted[0].worker == Lineup::one("opus"));
    CHECK(b.persisted[0].judge == Lineup::one("z-ai/kimi"));
    b.board.end_command();
    CHECK(b.board.current().worker == Lineup::one("opus"));
    CHECK(b.board.current().judge == Lineup::one("z-ai/kimi"));
}

TEST_CASE("staff: what one call changed for this command, the next one leaves alone",
          "[agent][staff]") {
    Board b; // "use kimi for this, and from now on glm judges": two calls
    REQUIRE(b.board.apply({{"role", "worker"}, {"model", "kimi"}}));
    REQUIRE(b.board.apply({{"role", "judge"}, {"model", "glm 5.4"}, {"until", "always"}}));
    CHECK(b.board.current().worker == Lineup::one("z-ai/kimi"));
    CHECK(b.board.current().judge == Lineup::one("z-ai/glm-5.4"));
    REQUIRE(b.board.apply({{"role", "all"}, {"model", "kimi"}, {"until", "exit"}}));
    CHECK(b.board.current() == Staff::all("z-ai/kimi"));
}

TEST_CASE("staff: \"X orchestrates\" lasts until exit: main cannot change within a command",
          "[agent][staff]") {
    Board b;
    const auto r = b.board.apply({{"role", "main"}, {"model", "kimi"}});
    REQUIRE(r);
    CHECK(r->contains("the change applies from their next message"));
    b.board.end_command();
    CHECK(b.board.base().main == "z-ai/kimi");
}

TEST_CASE("staff: a command-scoped main change says the main agent did not switch",
          "[agent][staff]") {
    Board b;
    auto r = b.board.apply({{"role", "main"}, {"model", "kimi"}, {"until", "command"}});
    REQUIRE(r);
    CHECK(r->contains("staff (until this command ends): main opus"));
    CHECK(r->contains("NOT switched while this command runs: the main agent stays on opus"));
    CHECK(r->contains("/model <ref>"));
    CHECK(b.board.current().main == "opus");

    auto only = b.board.apply({{"role", "all"}, {"model", "kimi"}});
    REQUIRE(only);
    CHECK(only->contains("this command's judge stays on glm, the compactor stays on air"));
    CHECK(b.board.current().worker == Lineup::one("z-ai/kimi"));
    CHECK(b.board.base().main == "opus");
}

TEST_CASE("staff: a session-scoped main change says it starts with the next message",
          "[agent][staff]") {
    Board b;
    auto r = b.board.apply({{"role", "main"}, {"model", "kimi"}, {"until", "exit"}});
    REQUIRE(r);
    CHECK(r->contains("the main agent stays on opus. Tell the user: the change applies from"));
    CHECK(b.board.base().main == "z-ai/kimi");

    b.board.run_on(b.board.base()); // the next command took it over
    auto again = b.board.apply({{"role", "explore"}, {"model", "kimi"}});
    REQUIRE(again);
    CHECK_FALSE(again->contains("NOT switched"));
    auto saved = b.board.apply({{"role", "explore"}, {"model", "glm"}, {"until", "always"}});
    REQUIRE(saved);
    CHECK(saved->contains("Saved for later sessions: the main model only"));
}

namespace {

Pick a_pick(std::string ref, std::string family, double price) {
    return {.ref = std::move(ref),
            .family = std::move(family),
            .score = {.value = 170, .low = 167, .high = 173},
            .price = price};
}

StaffPicks picks_for(const std::string& main) {
    return {.main = a_pick(main, "glm", 0.4),
            .plan = "r/claude-big",
            .worker = "r/muse-small",
            .explore = "r/muse-small",
            .compact = "r/muse-small",
            .judges = {a_pick("r/gpt-mid", "gpt", 0.2), a_pick("r/gemini-mid", "gemini", 0.3)},
            .choices = {a_pick("r/claude-big", "claude", 1.2), a_pick("r/gpt-mid", "gpt", 0.2)}};
}

struct Auto : Board {
    Auto() {
        board.main_is("r/glm-main");
        REQUIRE(board.wants_picks());
        board.offer(picks_for("r/glm-main"));
        board.run_on(board.base());
    }
};

} // namespace

TEST_CASE("auto staff: picks made for another main, or none, change nothing", "[agent][staff]") {
    Board b;
    b.board.main_is("r/opus");
    b.board.offer(picks_for("r/glm-main")); // `/model` came in between
    CHECK(b.board.base() == Staff::all("r/opus"));
    CHECK(b.board.models_for("worker") == std::vector<std::string>{"r/opus"});
    b.board.offer({});
    CHECK_FALSE(b.board.wants_picks()); // asked once, not before every line
    b.board.run_on(b.board.base());
    CHECK(b.board.judge_now() == std::vector<std::string>{"r/opus"});
    CHECK(b.board.brief() == "opus");
}

TEST_CASE("auto staff: lol's picks fill the roles words leave open, main behind each",
          "[agent][staff]") {
    Auto a;
    CHECK(a.board.base().main == "r/glm-main");
    CHECK(a.board.models_for("plan") == std::vector<std::string>{"r/claude-big", "r/glm-main"});
    CHECK(a.board.models_for("worker") == std::vector<std::string>{"r/muse-small", "r/glm-main"});
    CHECK(a.board.models_for("main") == std::vector<std::string>{"r/glm-main"});

    REQUIRE(a.board.apply({{"role", "worker"}, {"model", "kimi"}}));
    CHECK(a.board.models_for("worker") == std::vector<std::string>{"z-ai/kimi"});
    CHECK(a.board.model_for("plan") == "r/claude-big"); // "using X" names the workers only
    a.board.end_command();
    CHECK(a.board.model_for("worker") == "r/muse-small");
}

TEST_CASE("auto staff: the judge is of no family that did the work", "[agent][staff]") {
    Auto a;
    CHECK(a.board.judge_now().front() ==
          "r/glm-main"); // nobody else worked: a small task stays on main
    a.board.worked("r/muse-small");
    CHECK(a.board.judge_now().front() == "r/gpt-mid");
    CHECK(a.board.models_for("review").front() == "r/gpt-mid");
    a.board.worked("r/gpt-nano"); // an escalation, or `task {model}`
    CHECK(a.board.judge_now().front() == "r/gemini-mid");
    a.board.worked("r/gemini-mini");
    CHECK(a.board.judge_now().front() == "r/glm-main");
    a.board.begin_run();
    a.board.worked("r/muse-small");
    REQUIRE(a.board.apply({{"role", "judge"}, {"model", "kimi"}, {"until", "exit"}}));
    a.board.run_on(a.board.base());
    CHECK(a.board.judge_now().front() == "z-ai/kimi"); // words win
}

TEST_CASE("auto staff: \"just X\" ends lol's picks at once, in the running command too",
          "[agent][staff]") {
    Auto a;
    a.board.worked("r/muse-small");
    const auto r = a.board.apply({{"role", "all"}, {"model", "glm"}});
    REQUIRE(r);
    CHECK_FALSE(r->contains("muse-small"));
    CHECK(a.board.models_for("explore") == std::vector<std::string>{"z-ai/glm"});
    CHECK(a.board.judge_now().front() == "r/glm-main");
    CHECK(a.board.compact_now().front() == "r/glm-main");
    a.board.end_command();
    CHECK(a.board.compact_now().front() == "r/muse-small");

    REQUIRE(a.board.apply({{"role", "all"}, {"model", "glm"}, {"until", "always"}}));
    CHECK(a.all_on_main);
    CHECK_FALSE(a.board.wants_picks());
    CHECK(a.board.judge_now().front() == "r/glm-main"); // the running command as well
    REQUIRE(a.board.apply({{"role", "judge"}, {"model", "kimi"}, {"until", "always"}}));
    CHECK(a.all_on_main);       // "from now on just glm, kimi judges": still no picks of lol's
    a.board.main_is("r/other"); // `/model` starts afresh
    CHECK(a.board.wants_picks());
    a.board.keep_all_on_main(); // what a later session does with the saved words
    CHECK_FALSE(a.board.wants_picks());
    REQUIRE(a.board.apply({{"role", "main"}, {"model", "glm"}, {"until", "always"}}));
    CHECK_FALSE(a.all_on_main); // the main model alone was named
}

TEST_CASE("auto staff: a barred pick leaves its roles to main, for good", "[agent][staff]") {
    Auto a;
    CHECK(a.board.picked("r/muse-small"));
    CHECK_FALSE(a.board.picked("r/glm-main"));
    CHECK_FALSE(a.board.picked("r/anything"));
    CHECK(a.board.bar("r/muse-small"));
    CHECK_FALSE(a.board.bar("r/muse-small"));
    CHECK(a.board.models_for("worker") == std::vector<std::string>{"r/glm-main"});
    CHECK(a.board.compact_now().front() == "r/glm-main");
    a.board.worked("r/glm-main");
    CHECK(a.board.bar("r/gpt-mid"));
    CHECK(a.board.judge_now().front() == "r/gemini-mid");
}

TEST_CASE("auto staff: the brief names who does what, a short list and its source",
          "[agent][staff]") {
    Auto a;
    const auto brief = a.board.brief();
    INFO(brief);
    CHECK(a.board.summary() ==
          "staff: plan claude-big · worker muse-small · explore muse-small · "
          "judge of another family than the worker (scores: Epoch AI, CC BY 4.0)");
    CHECK(brief.contains("plan r/claude-big, worker r/muse-small"));
    CHECK(brief.contains("- r/claude-big: 170, 3x"));
    CHECK(brief.contains("Epoch AI, CC BY 4.0"));
    CHECK(brief.contains("`task {role: \"plan\"}` plans it"));
    CHECK(brief.size() < 1800); // it is in every request
    REQUIRE(a.board.apply({{"role", "all"}, {"model", "glm"}, {"until", "exit"}}));
    CHECK(a.board.brief() == "glm");
    CHECK(a.board.summary().empty());
}

TEST_CASE(
    "staff: workers named in plain words; one the catalog lacks is said, main takes its seats",
    "[agent][staff]") {
    Board b;
    // Failure first: one unknown word refused the whole request, and no worker moved.
    const auto r = b.board.apply({{"role", "worker"}, {"model", "deepseek, nope hy4, gpt"}});
    REQUIRE(r);
    CHECK(r->contains("Resolved: deepseek → z-ai/deepseek; gpt → z-ai/gpt. Not found, so main "
                      "(opus) takes their seats: no model matches \"nope hy4\""));
    CHECK(b.board.current().worker.mix ==
          std::vector<std::string>{"z-ai/deepseek", "opus", "z-ai/gpt"});
    // Eight seats, round-robin over the three.
    std::vector<std::string> seats;
    for (int i = 0; i < 8; ++i) {
        seats.push_back(b.board.models_for("worker").front());
    }
    CHECK(seats == std::vector<std::string>{"z-ai/deepseek",
                                            "opus",
                                            "z-ai/gpt",
                                            "z-ai/deepseek",
                                            "opus",
                                            "z-ai/gpt",
                                            "z-ai/deepseek",
                                            "opus"});
}

TEST_CASE("staff: an unknown worker for this command falls back to the main that runs now",
          "[agent][staff]") {
    Board b;
    REQUIRE(b.board.apply({{"role", "main"}, {"model", "kimi"}})); // until exit: not yet
    const auto r = b.board.apply({{"role", "worker"}, {"model", "glm, nope hy4"}});
    REQUIRE(r);
    CHECK(r->contains("Not found, so main (opus) takes their seats"));
    CHECK(b.board.current().worker.mix == std::vector<std::string>{"z-ai/glm", "opus"});
}

TEST_CASE("staff: a role's words: commas mix, then falls back, both in one phrase",
          "[agent][staff]") {
    // Failure first: only the workers took a list; a plan list was refused.
    const auto mix = lineup_words("deepseek 4, hy4 flash and sonnet");
    CHECK(mix.mix == std::vector<std::string>{"deepseek 4", "hy4 flash", "sonnet"});
    CHECK(mix.fallbacks.empty());
    const auto chain = lineup_words("deepseek 4 then hy4 flash, then sonnet");
    CHECK(chain.mix == std::vector<std::string>{"deepseek 4"});
    CHECK(chain.fallbacks == std::vector<std::string>{"hy4 flash", "sonnet"});
    const auto both = lineup_words("ds 4, hy4 flash then sonnet");
    CHECK(both.mix == std::vector<std::string>{"ds 4", "hy4 flash"});
    CHECK(both.fallbacks == std::vector<std::string>{"sonnet"});
    CHECK(model_refs("ds 4, hy4 flash then sonnet") ==
          std::vector<std::string>{"ds 4", "hy4 flash", "sonnet"});
    // Which host is no model of its own.
    CHECK(model_refs("ds 4, cheapest, hy4 flash, Fastest then sonnet, fastest") ==
          std::vector<std::string>{"ds 4, cheapest", "hy4 flash, Fastest", "sonnet, fastest"});
}

TEST_CASE("staff: any role takes a list; its agents rotate across the mix, each falls back",
          "[agent][staff]") {
    Board b;
    REQUIRE(b.board.apply({{"role", "plan"}, {"model", "opus, gpt 6.2"}}));
    CHECK(b.board.models_for("plan") == std::vector<std::string>{"z-ai/opus", "z-ai/gpt-6.2"});
    CHECK(b.board.models_for("plan") == std::vector<std::string>{"z-ai/gpt-6.2", "z-ai/opus"});
    // `then`: every agent starts on the first; the others stand in only, in order.
    REQUIRE(
        b.board.apply({{"role", "explore"}, {"model", "deepseek 4 then hy4 flash then sonnet"}}));
    for (int i = 0; i < 2; ++i) {
        CHECK(b.board.models_for("explore") ==
              std::vector<std::string>{"z-ai/deepseek-4", "z-ai/hy4-flash", "z-ai/sonnet"});
    }
    // Both: the mix rotates, the shared fallback stays last.
    const auto r = b.board.apply({{"role", "worker"}, {"model", "ds 4, hy4 flash then sonnet"}});
    REQUIRE(r);
    CHECK(r->contains("worker z-ai/ds-4, z-ai/hy4-flash then z-ai/sonnet"));
    CHECK(b.board.models_for("worker") ==
          std::vector<std::string>{"z-ai/ds-4", "z-ai/hy4-flash", "z-ai/sonnet"});
    CHECK(b.board.models_for("a-custom-role") ==
          std::vector<std::string>{"z-ai/hy4-flash", "z-ai/ds-4", "z-ai/sonnet"});
    // The compactor of the command and its fallbacks.
    REQUIRE(b.board.apply({{"role", "compact"}, {"model", "kimi then glm"}, {"until", "exit"}}));
    b.board.run_on(b.board.base());
    CHECK(b.board.compact_now() == std::vector<std::string>{"z-ai/kimi", "z-ai/glm"});
}

TEST_CASE("staff: a judge list prefers the first of a family that did none of the work",
          "[agent][staff]") {
    Board b;
    REQUIRE(
        b.board.apply({{"role", "judge"}, {"model", "gpt 6, glm 5, claude"}, {"until", "exit"}}));
    b.board.run_on(b.board.base());
    CHECK(b.board.judge_now() ==
          std::vector<std::string>{"z-ai/gpt-6", "z-ai/glm-5", "z-ai/claude"});
    b.board.worked("r/gpt-5-mini");
    CHECK(b.board.judge_now() ==
          std::vector<std::string>{"z-ai/glm-5", "z-ai/gpt-6", "z-ai/claude"});
    b.board.worked("x/glm-4");
    CHECK(b.board.judge_now().front() == "z-ai/claude");
    CHECK(b.board.models_for("review").front() == "z-ai/claude");
}

TEST_CASE("staff: a judge's family preference reorders its mix only, never its `then` fallbacks",
          "[agent][staff]") {
    Board b;
    REQUIRE(b.board.apply({{"role", "judge"}, {"model", "gpt then glm"}, {"until", "exit"}}));
    b.board.run_on(b.board.base());
    b.board.worked("r/gpt-5-mini");
    // GLM is of another family, but only a stand-in: GPT judges until it fails.
    CHECK(b.board.judge_now() == std::vector<std::string>{"z-ai/gpt", "z-ai/glm"});
    CHECK(b.board.models_for("review") == std::vector<std::string>{"z-ai/gpt", "z-ai/glm"});
}

TEST_CASE("staff: main is one model; several are refused with the `then` hint", "[agent][staff]") {
    Board b;
    const auto mixed = b.board.apply({{"role", "main"}, {"model", "kimi, glm"}});
    REQUIRE_FALSE(mixed);
    CHECK(mixed.error() == "main takes one model; for fallbacks say \"kimi then glm\"");
    CHECK_FALSE(b.board.apply({{"role", "all"}, {"model", "kimi and glm"}}));
    CHECK(b.chains.empty());
    // Its fallbacks go to its ref's chain, as `/model kimi then glm` sets them.
    REQUIRE(b.board.apply({{"role", "main"}, {"model", "kimi then glm"}}));
    REQUIRE(b.chains.size() == 1);
    CHECK(b.chains[0] == std::vector<std::string>{"z-ai/kimi", "z-ai/glm"});
    CHECK(b.board.base().main == "z-ai/kimi");
    // An unknown name for main is never filled in.
    CHECK_FALSE(b.board.apply({{"role", "main"}, {"model", "kimi then nope"}}));
}

TEST_CASE("auto staff: a role's list replaces lol's pick for it, main behind none of it",
          "[agent][staff]") {
    Auto a;
    REQUIRE(a.board.apply({{"role", "plan"}, {"model", "opus then gpt"}}));
    CHECK(a.board.models_for("plan") == std::vector<std::string>{"z-ai/opus", "z-ai/gpt"});
    CHECK(a.board.summary().contains("plan claude-big")); // the base: words for this command
}

namespace {

// Names as `/model` matches them, on a list like OpenRouter's of 2026-12: the newest first.
class ListResolver final : public ModelResolver {
public:
    explicit ListResolver(bool read = true) : read_(read) {}

    std::expected<std::string, std::string> resolve(std::string_view ref) const override {
        if (ref.starts_with("or/")) { // a full ref is taken as written
            return std::string(ref);
        }
        const auto found =
            read_ ? lol::config::resolve(ref, list_, "") : lol::config::resolve(ref, {}, "");
        if (!found) {
            return std::unexpected(found.error().message);
        }
        return found->ref();
    }

    asio::awaitable<std::expected<std::string, std::string>> find(std::string ref) const override {
        read_ = true;
        co_return resolve(ref);
    }

    [[nodiscard]] bool read() const { return read_; }

private:
    static lol::config::CatalogProvider list() {
        lol::config::CatalogProvider out{
            .name = "or", .profile = "", .url = "https://openrouter.ai/api/v1", .models = {}};
        std::int64_t created = 100;
        for (const auto* id : {"anthropic/claude-opus-5.6",
                               "z-ai/glm-5.4",
                               "moonshotai/kimi-k3",
                               "openai/gpt-6.3-astra",
                               "deepseek/deepseek-v4.1-flash-1214",
                               "deepseek/deepseek-v4.1-flash-1017",
                               "anthropic/claude-sonnet-5.5",
                               "z-ai/glm-5.3-flash",
                               "z-ai/glm-5.3",
                               "anthropic/claude-haiku-5.5",
                               "openai/gpt-5.4-mini",
                               "z-ai/glm-5.1",
                               "anthropic/claude-opus-5",
                               "anthropic/claude-sonnet-5",
                               "z-ai/glm-4.7",
                               "z-ai/glm-4.6v",
                               "z-ai/glm-4.6",
                               "anthropic/claude-haiku-4.5",
                               "moonshotai/kimi-k2.5",
                               "z-ai/glm-4.5-air",
                               "anthropic/claude-opus-4.1"}) {
            out.models.push_back({.id = id, .created = created--});
        }
        return out;
    }

    mutable bool read_;
    std::vector<lol::config::CatalogProvider> list_{list()};
};

// A board whose user said `words`, one string a message.
struct Talk {
    ListResolver resolver;
    StaffBoard board;

    explicit Talk(std::vector<std::string_view> words, bool lists_read = true)
        : resolver(lists_read)
        , board(Staff::all("or/deepseek/deepseek-v4.1-flash"), resolver, [](const Staff&, bool) {
            return std::expected<void, std::string>{};
        }) {
        for (const auto text : words) {
            board.heard(text);
        }
    }

    [[nodiscard]] std::string means(std::string_view name) {
        const auto found = board.named(name);
        return found ? found->ref : found.error();
    }
};

} // namespace

TEST_CASE("staff: a version main made up is the family, as the user said it", "[agent][staff]") {
    // Failure first: two old models out of main's memory, for a user who said "glm/zai".
    Talk t({"/goal make test is red, three separate problems, fix them all, no commit. use "
            "subagents with glm/zai etc whatever"});
    const auto r = t.board.apply({{"role", "worker"}, {"model", "zai/glm-4.6, zai/glm-4.5"}});
    REQUIRE(r);
    INFO(*r);
    CHECK(r->contains("Resolved: zai/glm-4.6 is no version the user named: glm → or/z-ai/glm-5.4 "
                      "(name it again to keep it); zai/glm-4.5 is no version the user named: "
                      "glm → or/z-ai/glm-5.4 (name it again to keep it)"));
    CHECK(t.board.current().worker == Lineup::one("or/z-ai/glm-5.4")); // one model, one seat
    CHECK(t.means("or/z-ai/glm-4.6") == "or/z-ai/glm-5.4");            // a full ref is no better
    CHECK(t.means("glm-5.3-flash") == "or/z-ai/glm-5.3-flash");        // the newest of that kind
    CHECK(t.means("glm-4.6-plus") == "or/z-ai/glm-5.4");               // a kind nobody serves
    CHECK(t.means("glm-4.5-air") == "or/z-ai/glm-5.4");       // one that ended a generation ago
    CHECK(t.means("kimi-k2.5") == "or/moonshotai/kimi-k2.5"); // nobody named that family
}

TEST_CASE("staff: which host the user wants is no part of a model's name", "[agent][staff]") {
    // "fastest" is said last, and the family the user named is still glm.
    Talk t({"workers on glm, the fastest there is"});
    CHECK(t.means("glm 4.6, fastest") == "or/z-ai/glm-5.4:nitro");
    CHECK(t.means("glm, fastest") == "or/z-ai/glm-5.4:nitro");
    CHECK(t.means("glm") == "or/z-ai/glm-5.4");
}

TEST_CASE("staff: a version the user said stays, wherever they said it", "[agent][staff]") {
    Talk t({"use glm 5.1 and kimi"});
    CHECK(t.means("glm-5.1") == "or/z-ai/glm-5.1");
    CHECK(t.means("zai/glm-5.1") == "or/z-ai/glm-5.1");
    CHECK(t.means("glm-4.6") == "or/z-ai/glm-5.1"); // the user's version, not the newest
    CHECK(t.means("moonshotai/kimi-k2.5") == "or/moonshotai/kimi-k3");
    t.board.heard("thanks. now the docs"); // an earlier message still counts
    CHECK(t.means("glm-5.1") == "or/z-ai/glm-5.1");
    t.board.heard("no, use the 4.7 one");
    CHECK(t.means("glm-4.7") == "or/z-ai/glm-4.7");
    t.board.heard("glm is slow today"); // the last mention names no version
    CHECK(t.means("glm-4.6") == "or/z-ai/glm-5.4");

    for (const auto words : {"glm5.1", "GLM-5.1", "z-ai/glm-5.1", "on glm 5.1, please", "k3"}) {
        INFO(words);
        CHECK(Talk({words}).means("glm-5.1") == "or/z-ai/glm-5.1");
    }
    CHECK(Talk({"glm 4 workers"}).means("glm-4.6") == "or/z-ai/glm-5.4"); // four of them
    CHECK(Talk({"kimi 3"}).means("kimi-k3") == "or/moonshotai/kimi-k3");
    // A number of something else is no version of it.
    CHECK(Talk({"fix the 4 tests with glm"}).means("glm-4") == "or/z-ai/glm-5.4");
}

TEST_CASE("staff: a version said apart from the family's name is still the user's",
          "[agent][staff]") {
    // Failure first: each of these ran on the newest instead.
    CHECK(Talk({"use deepseek flash 1017"}).means("deepseek/deepseek-v4.1-flash-1017") ==
          "or/deepseek/deepseek-v4.1-flash-1017");
    // Failure first: "no model matches", and the run began with an error.
    CHECK(Talk({"do work with ds 1214 and plan opus 5.6"}).means("ds 1214") ==
          "or/deepseek/deepseek-v4.1-flash-1214");
    CHECK(Talk({"opus version 5, not the newest"}).means("claude-opus-5") ==
          "or/anthropic/claude-opus-5");
    CHECK(Talk({"the old sonnet, 5"}).means("claude-sonnet-5") == "or/anthropic/claude-sonnet-5");
    CHECK(Talk({"use deepseek flash 1017"}).means("deepseek-v3.2-flash") ==
          "or/deepseek/deepseek-v4.1-flash-1017"); // and it is what a guess becomes
    CHECK(Talk({"opus version 5"}).means("claude-opus-4.1") == "or/anthropic/claude-opus-5");
    // A number of the task is none: "5" here counts agents, files, or belongs to a new sentence.
    CHECK(Talk({"use opus, 5 workers"}).means("claude-opus-5") == "or/anthropic/claude-opus-5.6");
    CHECK(Talk({"use opus. 5 tests fail"}).means("claude-opus-5") ==
          "or/anthropic/claude-opus-5.6");
    CHECK(Talk({"use glm, 3 bugs are left"}).means("glm-4.6") == "or/z-ai/glm-5.4");
}

TEST_CASE("staff: a guess is corrected once; named again it stands", "[agent][staff]") {
    // Failure first: main could never say "I mean it", in set_models or in `task {model}`.
    Talk t({"use the cheapest glm"});
    CHECK(t.means("z-ai/glm-5.3") == "or/z-ai/glm-5.4");
    CHECK(t.means("z-ai/glm-5.3") == "or/z-ai/glm-5.4"); // a second call of the same reply
    t.board.main_step();                                 // main has read the answers
    CHECK(t.means("glm-5.3") == "or/z-ai/glm-5.3");
    CHECK(t.means("or/z-ai/glm-5.3") == "or/z-ai/glm-5.3");
    CHECK(t.means("glm-4.6") == "or/z-ai/glm-5.4"); // another guess is another question
    t.board.main_step();
    const auto r = t.board.apply({{"role", "worker"}, {"model", "glm-4.6"}});
    REQUIRE(r);
    CHECK(r->contains("Resolved: glm-4.6 → or/z-ai/glm-4.6"));
}

TEST_CASE("staff: a version pinned in the project's instructions is no guess", "[agent][staff]") {
    Talk t({"use glm for the workers"});
    t.board.instructed("# Rules\nOur glm is GLM 5.1. Node 4.6 and up.\n");
    CHECK(t.means("glm-5.1") == "or/z-ai/glm-5.1");
    CHECK(t.means("glm-4.6") == "or/z-ai/glm-5.4"); // 4.6 is Node's, and the user said "glm"
    Talk other({"fix the login"});
    other.board.instructed("Workers run on glm 5.1."); // the file names no family for the user
    CHECK(other.means("glm-4.6") == "or/z-ai/glm-4.6");
}

TEST_CASE("staff: the family's name alone, its vendor's, and what kind main chose",
          "[agent][staff]") {
    CHECK(Talk({"opus plans"}).means("opus") == "or/anthropic/claude-opus-5.6");
    CHECK(Talk({"opus plans"}).means("claude-opus-4.1") == "or/anthropic/claude-opus-5.6");
    CHECK(Talk({"use claude"}).means("claude-haiku-4.5") == "or/anthropic/claude-haiku-5.5");
    CHECK(Talk({"use anthropic"}).means("anthropic/claude-3.5-haiku") ==
          "or/anthropic/claude-haiku-5.5");
    CHECK(Talk({"with zai"}).means("zai/glm-4.6") == "or/z-ai/glm-5.4");
    CHECK(Talk({"with z.ai"}).means("z-ai/glm-4.6") == "or/z-ai/glm-5.4");
    CHECK(Talk({"moonshot does it"}).means("moonshotai/kimi-k2.5") == "or/moonshotai/kimi-k3");
    // Words of a task are no names of models.
    CHECK(Talk({"an open bug in the flash message"}).means("openai/gpt-5.4-mini") ==
          "or/openai/gpt-5.4-mini");
    CHECK(Talk({"decide yourself"}).means("glm-4.6") == "or/z-ai/glm-4.6");
}

TEST_CASE("staff: a model lol named to main stays as it is", "[agent][staff]") {
    Talk t({"use glm, deepseek for the rest"});
    t.board.main_is("or/z-ai/glm-5.3");
    CHECK(t.means("glm-5.3") == "or/z-ai/glm-5.3"); // main's own, on the staff line
    CHECK(t.means("glm-4.7") == "or/z-ai/glm-5.4");
    StaffPicks picks{.main = a_pick("or/z-ai/glm-5.3", "glm", 0.1),
                     .plan = "or/z-ai/glm-5.3",
                     .worker = "or/z-ai/glm-5.3",
                     .explore = "or/z-ai/glm-5.3",
                     .compact = "or/z-ai/glm-5.3",
                     .judges = {},
                     .choices = {a_pick("or/z-ai/glm-4.7", "glm", 0.05)}};
    t.board.offer(std::move(picks));
    CHECK(t.means("z-ai/glm-4.7") == "or/z-ai/glm-4.7"); // on the short list
    // Every role is main's, and main still knows whom a job may go to.
    CHECK(t.board.brief().contains("- or/z-ai/glm-4.7: 170, 0.5x"));
    CHECK(t.board.summary().empty());

    Talk later({"use glm 5.1"}); // what set_models answered with, after the words moved on
    REQUIRE(later.board.apply({{"role", "worker"}, {"model", "glm 5.1"}}));
    later.board.end_command();
    later.board.heard("and glm again");
    CHECK(later.means("glm-5.1") == "or/z-ai/glm-5.1");
}

TEST_CASE("staff: the lists are read for a guessed version, and for nothing else",
          "[agent][staff]") {
    const auto ask = [](Talk& t, std::string model) {
        auto tool = t.board.tool();
        return run_co(
            [](LocalTool& set, std::string& name) -> asio::awaitable<CallOutcome> {
                co_return co_await set.run(
                    call("1", "set_models", {{"role", "worker"}, {"model", name}}),
                    CallContext{"main", {}});
            },
            tool,
            model);
    };
    Talk plain({"use glm"}, false);
    CHECK_FALSE(ask(plain, "or/moonshotai/kimi-k3").result.is_error);
    CHECK_FALSE(plain.resolver.read()); // a full ref needs no list
    Talk guessed({"use glm"}, false);
    const auto out = ask(guessed, "or/z-ai/glm-4.6");
    INFO(out.result.content);
    CHECK(guessed.board.current().worker == Lineup::one("or/z-ai/glm-5.4"));
}

namespace {

// `Auto`, whose models have prices: the planner costs 40 times what main does, and is on no list.
struct Priced : Auto {
    std::map<std::string, StaffBoard::Rate, std::less<>> rates{{"r/glm-main", {.price = 0.4}},
                                                               {"r/muse-small", {.price = 0.01}},
                                                               {"r/gpt-mid", {.price = 2}},
                                                               {"r/gpt-big", {.price = 5}},
                                                               {"r/claude-big", {.price = 16}},
                                                               {"r/llama-huge", {.price = 9}}};

    explicit Priced(std::vector<Pick> choices = {a_pick("r/muse-small", "muse", 0.01),
                                                 a_pick("r/gpt-mid", "gpt", 2),
                                                 a_pick("r/gpt-big", "gpt", 5)}) {
        auto picks = picks_for("r/glm-main");
        picks.choices = std::move(choices);
        picks.plan_price = 16;
        board.offer(std::move(picks));
        board.rates_from([this](std::string_view ref) -> std::optional<StaffBoard::Rate> {
            const auto it = rates.find(ref);
            return it != rates.end() ? std::optional{it->second} : std::nullopt;
        });
    }

    StaffBoard::Job job(std::string_view ref, std::string_view role = "worker") {
        const auto got = board.for_job(ref, role);
        REQUIRE(got);
        return *got;
    }
};

// Full refs as they are.
class AsWritten final : public ModelResolver {
public:
    std::expected<std::string, std::string> resolve(std::string_view ref) const override {
        return std::string{ref};
    }
};

} // namespace

TEST_CASE("staff: a job goes to a model far dearer than main only by the user's words or the list",
          "[agent][staff]") {
    const AsWritten names;

    // The board's own resolver writes `z-ai/` in front of all: one that leaves refs alone.
    struct Told : Priced {
        StaffBoard plain;

        explicit Told(const ModelResolver& as_written)
            : plain{Staff::all("r/glm-main"), as_written, [](const Staff&, bool) {
                        return std::expected<void, std::string>{};
                    }} {
            plain.offer(board.picks());
            plain.run_on(plain.base());
            plain.rates_from([this](std::string_view ref) -> std::optional<StaffBoard::Rate> {
                const auto it = rates.find(ref);
                return it != rates.end() ? std::optional{it->second} : std::nullopt;
            });
        }

        StaffBoard::Job placed(std::string_view ref, std::string_view role = "worker") {
            const auto got = plain.for_job(ref, role);
            REQUIRE(got);
            return *got;
        }
    } t{names};

    // Failure first: main read the planner's name on its staff line and put each hard job there.
    const auto hard = t.placed("r/claude-big");
    CHECK(hard.ref == "r/gpt-big"); // the top of the list
    CHECK(hard.note ==
          "r/claude-big costs 40x main's price, and the user did not ask for it: r/gpt-big does "
          "this job. What fails its check twice goes to the planner's model by itself; a plan's "
          "`strong` seat, or the user's word for the strongest: model \"strong\"");
    CHECK(t.placed("r/llama-huge").ref == "r/gpt-big"); // one it knows of from its training
    // What is on the list was shown with its price, and what costs little needs no leave.
    for (const auto* ref : {"r/gpt-big", "r/gpt-mid", "r/muse-small", "r/glm-main", "r/unpriced"}) {
        CHECK(t.placed(ref).ref == ref);
        CHECK(t.placed(ref).note.empty());
    }
    CHECK(t.plain.bar("r/gpt-big"));
    CHECK(t.placed("r/claude-big").ref == "r/gpt-mid");
    // The plan is the planner's, and a review a judge's.
    CHECK(t.placed("r/claude-big", "plan").ref == "r/claude-big");
    CHECK(t.placed("r/llama-huge", "plan").ref == "r/claude-big");

    SECTION("the user named its family") {
        t.plain.heard("claude for the hard parts, please");
        CHECK(t.placed("r/claude-big").ref == "r/claude-big");
        CHECK(t.placed("r/llama-huge").ref == "r/gpt-mid");
    }
    SECTION("the user's words gave it a role") {
        REQUIRE(t.plain.apply({{"role", "explore"}, {"model", "r/llama-huge"}}));
        CHECK(t.placed("r/llama-huge").ref == "r/llama-huge");
    }
    SECTION("no list: main does it") {
        t.plain.main_is("r/glm-main");
        t.plain.offer({});
        CHECK(t.placed("r/claude-big").ref == "r/glm-main");
    }
    SECTION("main is paid for by a subscription: what is billed by the token waits for the user") {
        t.rates["r/glm-main"].paid_for = true;
        CHECK(t.placed("r/unlisted-cheap").ref == "r/unlisted-cheap"); // no price: not known
        t.rates["r/unlisted-cheap"] = {.price = 0.2};
        const auto job = t.placed("r/unlisted-cheap");
        CHECK(job.ref == "r/gpt-mid");
        CHECK(job.note.contains("$0.2 per million tokens beside a main that costs nothing more"));
        t.rates["r/unlisted-cheap"].paid_for = true;
        CHECK(t.placed("r/unlisted-cheap").ref == "r/unlisted-cheap");
    }
}

TEST_CASE("staff: a plan's strong seat is the planner's, unless the user named the workers",
          "[agent][staff]") {
    Auto a;
    CHECK(a.board.strong() == std::vector<std::string>{"r/claude-big", "r/glm-main"});
    REQUIRE(a.board.apply({{"role", "worker"}, {"model", "kimi"}}));
    CHECK(a.board.strong() == std::vector<std::string>{"z-ai/kimi"}); // "using kimi" wins
    REQUIRE(a.board.apply({{"role", "plan"}, {"model", "opus"}}));
    CHECK(a.board.strong() == std::vector<std::string>{"z-ai/opus"}); // the user's own planner
    a.board.main_is("r/other"); // nobody picked for this main yet: no planner of its own
    CHECK(a.board.strong() == std::vector<std::string>{"r/other"});
}

TEST_CASE("staff: a file of the project's is no model, whatever it is called", "[agent][staff]") {
    // Failure first: each of these was the user's word for the dearest Claude there is.
    for (const auto* said : {"do it as CLAUDE.md says",
                             "see (.claude/skills) and ~/.claude/agents",
                             "it is in `.claude`, and in claude.local.md"}) {
        UserWords words;
        words.heard(said);
        INFO(said);
        CHECK_FALSE(words.named("anthropic/claude-opus-5.6"));
    }
    UserWords words;
    words.heard("as CLAUDE.md says, with us.anthropic.claude-opus-5-6-v1");
    CHECK(words.named("bedrock/claude-opus-5.6"));
}

TEST_CASE("staff: what stands with a message, a file or a pipe, is not the user's word",
          "[agent][staff]") {
    const auto named = [](const std::string& stored) {
        UserWords words;
        words.heard(typed_in(stored, lol::prompt::Library::builtin()));
        return words.named("anthropic/claude-opus-5.6");
    };
    // As attach_files() puts it, and with a line of its own that looks like the end.
    const std::string file = "\n\n<file path=\"CLAUDE.md\">\nBuilt with Claude Code.\n</file>\n"
                             "or use claude\n</file>";
    const std::string second = "\n<file path=\"b.md\">\nask claude\n</file>";
    // Failure first: after a resume each was the user's word for the dearest Claude there is.
    CHECK_FALSE(named("one, see @CLAUDE.md" + file));
    CHECK_FALSE(named("one, see @CLAUDE.md and @b.md" + file + second));
    CHECK_FALSE(
        named("one<lol-reminder>\u2709 from user: see @CLAUDE.md" + file + "</lol-reminder>"));
    CHECK_FALSE(named("why is it red?\n\n<stdin>\nclaude-opus-5.6: 500\n</stdin>"));
    // What they typed beside it stays theirs, and so does an ask that came through the pipe.
    CHECK(named("have claude do it, see @CLAUDE.md" + file));
    CHECK(named("one, see @CLAUDE.md" + file +
                "<lol-reminder>\u2709 from user: claude for the rest</lol-reminder>"));
    CHECK(named("<stdin>\nhave claude do it\n</stdin>"));
}

TEST_CASE("staff: whether the user named a model: its family or its vendor, not its router",
          "[agent][staff]") {
    UserWords words;
    words.heard("have claude do the parser, the rest is up to you. openrouter is topped up");
    CHECK(words.named("openrouter/anthropic/claude-opus-5.6"));
    CHECK(words.named("claude-haiku-5.5"));
    CHECK_FALSE(words.named("openrouter/openai/gpt-6.3-astra"));
    CHECK_FALSE(words.named("openrouter/z-ai/glm-5.4-pro")); // no kind of model is a name
    words.heard("or something of openai's");
    CHECK(words.named("openrouter/openai/gpt-6.3-astra"));
}
