#include "lol/app/plan_status.hpp"

#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <latch>
#include <optional>
#include <random>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using lol::app::PlanStatusFacts;
using lol::app::with_mechanics;
using lol::tools::TodoItem;
using lol::tools::TodoStatus;

namespace {

constexpr std::string_view kStatus = R"(plan: 101-x
title: "x"
status: in_progress      # not_started | in_progress | blocked | complete | superseded
percent: 33
current_focus: "the model's words"
slices:
  - { file: 01-spec.md, status: not_started, percent: 0 }
  - { file: 02-agent.md, status: done, percent: 100 }
  - { file: 03-ui.md, status: not_started, percent: 0 }
prs:
  - { id: a, slices: [01-spec.md], base: main, number: null, state: planned, review: { required: true, head: "", reviewers: [], findings: 0, open: 0 } }
  - { id: b, slices: [03-ui.md], base: feat/a, number: null, state: planned }
evidence: []
works:
  - "prose stays"
next_step: "prose"
last_updated: 2026-12-01
)";

} // namespace

TEST_CASE("plan status: nothing learned changes nothing, not even the date", "[app][plan_status]") {
    CHECK(with_mechanics(kStatus, {.today = "2026-12-18"}) == kStatus);
}

TEST_CASE("plan status: slices, PRs, evidence and the date follow the tools; prose stays",
          "[app][plan_status]") {
    PlanStatusFacts facts;
    facts.todo = {TodoItem{.text = "01-spec: drift lines", .status = TodoStatus::done},
                  TodoItem{.text = "01-spec.md markers", .status = TodoStatus::in_progress},
                  TodoItem{.text = "02-agent ladder", .status = TodoStatus::pending}, // done stays
                  TodoItem{.text = "unrelated", .status = TodoStatus::done}};
    lol::agent::PrEntry first{.number = 12,
                              .base = "main",
                              .head_sha = "abcdef0123456789",
                              .state = "merged",
                              .ci = "green",
                              .merged_at = "2026-12-18T10:00:00Z"};
    first.reviews.push_back(
        {.head_sha = "abcdef0123456789", .reviewer_model = "z/glm", .findings = 2, .open = 0});
    facts.prs = {first,
                 {.number = 13, .base = "feat/a", .state = "open"},
                 {.number = 14, .base = "main", .state = "open"}};
    facts.evidence = {"bin/check → exit 0"};
    facts.today = "2026-12-18";
    const auto out = with_mechanics(kStatus, facts);
    CHECK(out.contains("  - { file: 01-spec.md, status: in_progress, percent: 50 }\n"));
    CHECK(out.contains("  - { file: 02-agent.md, status: done, percent: 100 }\n"));
    CHECK(out.contains("  - { file: 03-ui.md, status: not_started, percent: 0 }\n"));
    CHECK(out.contains("status: in_progress      # not_started"));
    CHECK(out.contains("\npercent: 50\n"));
    CHECK(out.contains(
        "  - { id: a, slices: [01-spec.md], base: main, number: 12, state: merged, review: { "
        "required: true, head: \"abcdef0123456789\", reviewers: [\"z/glm\"], findings: 2, open: 0 "
        "}, ci: \"green\", head: abcdef012345, merged_at: \"2026-12-18T10:00:00Z\" }\n"));
    CHECK(out.contains("  - { id: b, slices: [03-ui.md], base: feat/a, number: 13, state: open }"));
    CHECK(out.contains("  - { number: 14, state: open, base: main }\nevidence:\n"));
    CHECK(out.contains("evidence:\n  - \"bin/check → exit 0\"\nworks:\n  - \"prose stays\"\n"));
    CHECK(out.contains("current_focus: \"the model's words\"\n"));
    CHECK(out.ends_with("last_updated: 2026-12-18\n"));
    // Again with the same facts: nothing new.
    CHECK(with_mechanics(out, facts) == out);
}

TEST_CASE("plan status: done slices with a PR still open are no complete plan",
          "[app][plan_status]") {
    const std::string yml = "status: in_progress\nslices:\n  - { file: 01-a.md, status: "
                            "in_progress, percent: 10 }\nnext_step: x\n";
    PlanStatusFacts facts{.todo = {TodoItem{.text = "01-a.md", .status = TodoStatus::done}},
                          .prs = {{.number = 3, .state = "open"}},
                          .evidence = {"make test → exit 0"}};
    const auto out = with_mechanics(yml, facts);
    CHECK(out.contains("status: in_progress\n"));
    CHECK(out.contains("percent: 100"));
    CHECK(out.contains("prs:\n  - { number: 3, state: open }\n"));
    CHECK(out.contains("evidence:\n  - \"make test → exit 0\"\n"));
    // Once it merged, the plan is complete.
    facts.prs = {{.number = 3, .state = "merged"}};
    CHECK(with_mechanics(out, facts).contains("status: complete\n"));
    // A planned PR not yet opened keeps it open too.
    const std::string planned = yml + "prs:\n  - { id: x, base: main, number: null }\n";
    facts.prs = {};
    CHECK_FALSE(with_mechanics(planned, facts).contains("status: complete"));
}

TEST_CASE("plan status: inline slice lists and commented rows are read; an unreadable list is "
          "never complete",
          "[app][plan_status]") {
    PlanStatusFacts facts{.todo = {TodoItem{.text = "01-a.md", .status = TodoStatus::done},
                                   TodoItem{.text = "02-b.md", .status = TodoStatus::in_progress}}};
    const std::string flow = "status: not_started\nslices: [{ file: 01-a.md, status: not_started, "
                             "percent: 0 }, { file: 02-b.md, status: not_started, percent: 0 }]\n";
    const auto out = with_mechanics(flow, facts);
    CHECK(out.contains("slices: [{ file: 01-a.md, status: done, percent: 100 }, { file: 02-b.md, "
                       "status: in_progress, percent: 0 }]\n"));
    CHECK(out.contains("status: in_progress\n"));
    const std::string commented = "status: in_progress\nslices:\n  - { file: 01-a.md, status: "
                                  "not_started, percent: 0 } # why it waits\n";
    CHECK(with_mechanics(commented, facts) ==
          "status: complete\nslices:\n  - { file: 01-a.md, status: done, percent: 100 } # why it "
          "waits\npercent: 100\n");
    // A block mapping among the rows: what it says is not known, so the plan is not complete.
    const std::string mixed = "status: in_progress\nslices:\n  - { file: 01-a.md, status: done, "
                              "percent: 100 }\n  - file: 02-b.md\n    status: not_started\n";
    CHECK_FALSE(with_mechanics(mixed, {.todo = {}}).contains("complete"));
}

TEST_CASE("plan status: a PR is bound to a planned entry only when one alone fits",
          "[app][plan_status]") {
    const std::string yml = "prs:\n  - { id: a, base: main, number: null }\n  - { id: b, base: "
                            "main, number: null }\n  - { id: c, base: feat/c, number: null }\n";
    const auto out = with_mechanics(
        yml,
        {.prs = {{.number = 7, .base = "main", .state = "open"},
                 {.number = 8, .base = "feat/c", .state = "open", .ci = "blocked: billing"}}});
    CHECK(out.contains("  - { id: a, base: main, number: null }\n")); // two fit: no guess
    CHECK(out.contains("  - { id: c, base: feat/c, number: 8, state: open, ci: \"blocked: "
                       "billing\" }\n"));
    CHECK(out.contains("  - { number: 7, state: open, base: main }\n"));
}

TEST_CASE("plan status: the file is replaced only when something changed", "[app][plan_status]") {
    lol::test::TempDir dir;
    const auto path = dir.path() / "status.yml";
    std::ofstream(path) << kStatus;
    auto same = lol::app::update_plan_status(path, {.today = "2026-12-18"});
    REQUIRE(same);
    CHECK_FALSE(*same);
    auto changed =
        lol::app::update_plan_status(path, {.evidence = {"make → exit 0"}, .today = "2026-12-18"});
    REQUIRE(changed);
    CHECK(*changed);
    std::stringstream text;
    text << std::ifstream(path).rdbuf();
    CHECK(text.str().contains("  - \"make → exit 0\""));
    CHECK_FALSE(lol::app::update_plan_status(dir.path() / "missing.yml", {}));
}

TEST_CASE("plan status: evidence carries no secret, in front of the command or in it",
          "[app][plan_status]") {
    const std::string token = "ghp_" + std::string(36, 'A');
    const lol::config::Scrubber scrubber{std::span<const std::string>{}};
    std::vector<lol::agent::ProofRecord> proofs{
        {.item = "a",
         .call = {.agent = "main", .command = "GH_TOKEN=" + token + " gh pr checks 12"}},
        {.item = "b",
         .call = {.agent = "main", .command = "env A='x y' B=1 curl -H 'token " + token + "' x"}},
        {.item = "c", .call = {.agent = "main", .command = "make test", .exit_code = 2}},
        {.item = "d", .call = {.agent = "main", .command = "{}", .tool = "read"}}};
    const auto lines = lol::app::evidence_of(proofs, scrubber);
    REQUIRE(lines.size() == 2);
    CHECK(lines[0] == "gh pr checks 12 → exit 0");
    CHECK_FALSE(lines[1].contains(token));
    CHECK(lines[1].starts_with("curl -H 'token «redacted»"));
    CHECK(lol::app::without_env("A=1 make") == "make");
    CHECK(lol::app::without_env("make A=1") == "make A=1");
    CHECK(lol::app::without_env("=x y") == "=x y");
}

TEST_CASE("plan status: an edit of the model's that holds the file is never lost",
          "[app][plan_status][concurrency]") {
    lol::test::TempDir dir;
    const auto path = dir.path() / "status.yml";
    std::ofstream(path) << kStatus;
    lol::tools::PathLocks locks;
    std::latch held{1};
    std::latch go{1};
    std::atomic<int> written = 0; // Catch2 assertions are for the test's own thread
    std::jthread model([&] {
        const auto lock = locks.lock(path);
        held.count_down();
        go.wait();
        std::string text{kStatus};
        text.replace(text.find("\"the model's words\""), 19, "\"new focus\"");
        written += lol::tools::write_atomic(path, text) ? 1 : 0;
    });
    held.wait();
    std::jthread lol_side([&] {
        written += lol::app::update_plan_status(
                       path, {.evidence = {"make → exit 0"}, .today = "2026-12-18"}, &locks)
                       ? 1
                       : 0;
    });
    go.count_down();
    model.join();
    lol_side.join();
    REQUIRE(written == 2);
    std::stringstream text;
    text << std::ifstream(path).rdbuf();
    CHECK(text.str().contains("current_focus: \"new focus\""));
    CHECK(text.str().contains("  - \"make → exit 0\""));
}

TEST_CASE("plan status: block PR rows, deeper indentation, `}, ]` and closed PRs",
          "[app][plan_status]") {
    const PlanStatusFacts done{.todo = {TodoItem{.text = "01-a.md", .status = TodoStatus::done}}};
    const std::string slices =
        "status: in_progress\nslices:\n  - { file: 01-a.md, status: done, percent: 100 }\n";
    // An open PR as a block mapping: not read, so never taken for landed.
    CHECK_FALSE(with_mechanics(slices + "prs:\n  -\n    number: 3\n    state: open\n", done)
                    .contains("status: complete"));
    // Items indented by four: an appended one is too, or the YAML breaks.
    const auto deep = with_mechanics("prs:\n    - { number: 1, state: open }\n",
                                     {.prs = {{.number = 2, .state = "open"}}});
    CHECK(deep == "prs:\n    - { number: 1, state: open }\n    - { number: 2, state: open }\n");
    // A trailing comma before `]` is valid YAML: read, not thrown on.
    const auto flow =
        with_mechanics("slices: [{ file: 01-a.md, status: not_started, percent: 0 }, ]\n", done);
    CHECK(flow.contains("slices: [{ file: 01-a.md, status: done, percent: 100 }]"));
    // The only PR closed unmerged: nothing landed. Closed beside a merged one: abandoned for it.
    CHECK_FALSE(with_mechanics(slices + "prs:\n  - { number: 3, state: closed }\n", done)
                    .contains("status: complete"));
    CHECK(with_mechanics(slices + "prs:\n  - { number: 3, state: closed }\n  - { number: 4, state: "
                                  "merged }\n",
                         done)
              .contains("status: complete"));
}

TEST_CASE("plan status: a row whose title has an escaped quote or an apostrophe is read",
          "[app][plan_status]") {
    // Failure first: neither row was read, so each merged PR got a second one beside it.
    const std::string yml =
        "prs:\n"
        "  - { number: 7, title: \"say \\\"hi, you\\\" #1\", state: open }  # first\n"
        "  - { number: 8, title: don't merge, state: open }\n";
    const PlanStatusFacts facts{
        .prs = {{.number = 7, .state = "merged"}, {.number = 8, .state = "merged"}}};
    const auto out = with_mechanics(yml, facts);
    CHECK(out == "prs:\n"
                 "  - { number: 7, title: \"say \\\"hi, you\\\" #1\", state: merged }  # first\n"
                 "  - { number: 8, title: don't merge, state: merged }\n");
    CHECK(with_mechanics(out, facts) == out);
}

TEST_CASE("plan status: a proof is written once, whatever its lines, escapes or list form",
          "[app][plan_status]") {
    // Failure first: a multi-line proof was appended again every round.
    PlanStatusFacts facts{.evidence = {"make test\n  && make lint → exit 0"}};
    const auto once = with_mechanics("evidence: []\nworks: []\n", facts);
    CHECK(once == "evidence:\n  - \"make test\\n  && make lint → exit 0\"\nworks: []\n");
    CHECK(with_mechanics(once, facts) == once);

    // Its lines are kept: two commands on two lines are not the one command on one line.
    facts.evidence = {"make test make lint → exit 0"};
    CHECK(with_mechanics(once, facts) == "evidence:\n  - \"make test\\n  && make lint → exit 0\"\n"
                                         "  - \"make test make lint → exit 0\"\nworks: []\n");

    // Escapes in what is there are read: the same proof is not added again.
    facts.evidence = {"grep \"x\" a\\b → exit 0"};
    const std::string escaped = "evidence:\n  - \"grep \\\"x\\\" a\\\\b → exit 0\"\n";
    CHECK(with_mechanics(escaped, facts) == escaped);

    // An inline list becomes a block list the new proof can join: valid YAML, nothing lost.
    facts.evidence = {"b → exit 0", "a → exit 0"};
    CHECK(with_mechanics("evidence: [\"a → exit 0\", 'it''s → exit 0']  # proofs\nworks: []\n",
                         facts) ==
          "evidence:  # proofs\n  - \"a → exit 0\"\n  - \"it's → exit 0\"\n  - \"b → exit 0\"\n"
          "works: []\n");

    // A doubled apostrophe closes no quote: the comma after it splits nothing.
    CHECK(with_mechanics("evidence: ['it''s a,b → exit 0', 'a → exit 0']\nworks: []\n", facts) ==
          "evidence:\n  - \"it's a,b → exit 0\"\n  - \"a → exit 0\"\n  - \"b → exit 0\"\n"
          "works: []\n");

    // Over several lines, an escaped quote and a bracket in an item: the same block list.
    CHECK(with_mechanics("evidence: [\n  \"a \\\"]\\\" → exit 0\",\n  'c → exit 0'\n]  # proofs\n"
                         "works: []\n",
                         facts) ==
          "evidence:  # proofs\n  - \"a \\\"]\\\" → exit 0\"\n  - \"c → exit 0\"\n"
          "  - \"b → exit 0\"\n  - \"a → exit 0\"\nworks: []\n");

    // CRLF line ends are no value either: a comma in the quotes after one splits nothing.
    const auto crlf =
        with_mechanics("evidence: [\r\n  \"make a,b → exit 0\"\r\n]\r\nworks: []\r\n", facts);
    INFO(crlf);
    CHECK(crlf.contains("  - \"make a,b → exit 0\"\n"));
    CHECK(with_mechanics(crlf, facts) == crlf);

    // A comment inside a flow list over several lines: left as written, never read as a proof
    // or as the list's end.
    for (const std::string commented :
         {"evidence: [\"a → exit 0\",  # checked\n  \"c → exit 0\"\n]\nworks: []\n",
          "evidence: [  # ]\n  \"a → exit 0\"\n]\nworks: []\n"}) {
        INFO(commented);
        CHECK(with_mechanics(commented, facts) == commented);
    }

    // A flow list that never closes is left as written: nothing appended makes it worse.
    const std::string broken = "evidence: [\"a → exit 0\",\nworks: []\n";
    CHECK(with_mechanics(broken, facts) == broken);
}

TEST_CASE("plan status: a done slice counts as a whole one, whether or not its percent is written",
          "[app][plan_status]") {
    // Failure first: `percent: 0` beside `status: complete`.
    const auto out = with_mechanics("status: in_progress\n"
                                    "percent: 50\n"
                                    "slices:\n"
                                    "  - { file: 01-a.md, status: done }\n"
                                    "  - { file: 02-b.md, status: complete }\n",
                                    {});
    CHECK(out.contains("\npercent: 100\n"));
    CHECK(out.contains("status: complete\n"));
}

TEST_CASE("plan status: a slice is named by its whole name, not by a part of another's",
          "[app][plan_status]") {
    PlanStatusFacts facts;
    facts.todo = {TodoItem{.text = "docs/plans/2026/12/23/105-api/01-db.md: the tables",
                           .status = TodoStatus::done},
                  TodoItem{.text = "02-ui-tests", .status = TodoStatus::done}};
    // Failure first: 05-api was done by the plan's directory, 02-ui by another slice.
    const auto out =
        with_mechanics("slices:\n"
                       "  - { file: 01-db.md, status: not_started, percent: 0 }\n"
                       "  - { file: 02-ui.md, status: not_started, percent: 0 }\n"
                       "  - { file: 02-ui-tests.md, status: not_started, percent: 0 }\n"
                       "  - { file: 05-api.md, status: not_started, percent: 0 }\n",
                       facts);
    CHECK(out.contains("{ file: 01-db.md, status: done, percent: 100 }"));
    CHECK(out.contains("{ file: 02-ui.md, status: not_started, percent: 0 }"));
    CHECK(out.contains("{ file: 02-ui-tests.md, status: done, percent: 100 }"));
    CHECK(out.contains("{ file: 05-api.md, status: not_started, percent: 0 }"));
}

TEST_CASE("plan status: evidence is added as deep as what is there: anything else is no YAML",
          "[app][plan_status]") {
    for (const std::string indent : {"", "    "}) {
        const auto out = with_mechanics("evidence:\n" + indent + "- \"make lint\"\nworks: []\n",
                                        {.evidence = {"make test"}});
        CHECK(out == "evidence:\n" + indent + "- \"make lint\"\n" + indent +
                         "- \"make test\"\nworks: []\n");
    }
    // `null` is an empty list to YAML, and nothing can stand under it.
    CHECK(with_mechanics("evidence: null\n", {.evidence = {"make test"}}) ==
          "evidence:\n  - \"make test\"\n");
    CHECK(with_mechanics("prs: ~\n", {.prs = {{.number = 7, .state = "open"}}}) ==
          "prs:\n  - { number: 7, state: open }\n");
}

TEST_CASE("plan status: a merged PR stays merged, and a plan with a PR open is not complete",
          "[app][plan_status]") {
    constexpr std::string_view kLanded = "status: complete\n"
                                         "percent: 100\n"
                                         "slices:\n"
                                         "  - { file: 01-a.md, status: done, percent: 100 }\n"
                                         "prs:\n"
                                         "  - { number: 7, state: merged }\n";
    // The ledger of a later run, which has not read the PR yet.
    CHECK(with_mechanics(kLanded, {.prs = {{.number = 7}}}) == kLanded);
    // Failure first: ticked before its PR was opened, the plan was complete for good.
    const auto more = with_mechanics(kLanded, {.prs = {{.number = 8, .state = "open"}}});
    CHECK(more.contains("status: in_progress\n"));
    CHECK(with_mechanics(more, {.prs = {{.number = 8, .state = "merged"}}})
              .contains("status: complete\n"));
}

namespace {

// One plan as a model may have written it, and a run that works on it: its todo list and its PRs
// move on at random, forward only, as the tools report them.
class PlanWalk {
public:
    explicit PlanWalk(std::uint32_t seed) : rng_(seed) {
        const bool block = pick(3) != 0;
        const std::string dash = std::array{"- ", "  - ", "    - "}.at(pick(3));
        yml_ =
            "plan: 101-x\ntitle: \"it's: [a] # plan\"\nstatus: not_started  # by lol\npercent: 0\n";
        yml_ += block ? "slices:\n" : "slices: [";
        for (std::size_t i = 0; i < kSlices; ++i) {
            const auto row = std::format("{{ file: {}, status: not_started{} }}",
                                         kFiles.at(i),
                                         pick(2) == 0 ? ", percent: 0" : "");
            yml_ += block ? dash + row + "\n" : (i == 0 ? "" : ", ") + row;
        }
        yml_ += block ? "" : "]\n";
        yml_ += std::array{"prs: []\n", "prs:\n", "", "prs: null\n"}.at(pick(4));
        yml_ += std::array{"evidence: []\n", "evidence: [\"make a\"]\n", ""}.at(pick(3));
        if (pick(2) == 0 && !yml_.contains("evidence")) {
            yml_ += "evidence:\n" + dash + "\"make a\"  \n";
        }
        yml_ += std::string{kProse};
        for (const auto* file : kFiles) {
            facts_.todo.push_back({.text = std::format("docs/plans/105-api/{}: do it", file)});
        }
    }

    void step() {
        switch (pick(4)) {
        case 0: {
            auto& item = facts_.todo.at(pick(kSlices));
            item.status =
                item.status == TodoStatus::pending ? TodoStatus::in_progress : TodoStatus::done;
            break;
        }
        case 1:
            facts_.prs.push_back({.number = static_cast<int>(facts_.prs.size()) + 7,
                                  .base = "main",
                                  .state = "open",
                                  .ci = "blocked: billing"});
            break;
        case 2:
            if (!facts_.prs.empty()) {
                auto& pr = facts_.prs.at(pick(facts_.prs.size()));
                pr.state = pr.state == "merged" || pick(4) != 0 ? "merged" : "closed";
            }
            break;
        default:
            facts_.evidence.push_back(kCommands.at(pick(kCommands.size())));
        }
        yml_ = with_mechanics(yml_, facts_);
        check();
    }

    [[nodiscard]] const std::string& yml() const { return yml_; }

private:
    static constexpr std::size_t kSlices = 3;
    static constexpr std::array<const char*, kSlices> kFiles{"01-db.md", "02-ui.md", "05-api.md"};
    static constexpr std::array<const char*, 4> kCommands{
        "make test", "echo \"a, b\" # c", "it's: [x]", "a\nb"};
    static constexpr std::string_view kProse = "works:\n  - \"prose: stays\"\nnext_step: \"p\"\n";

    std::size_t pick(std::size_t n) {
        return std::uniform_int_distribution<std::size_t>{0, n - 1}(rng_);
    }

    [[nodiscard]] std::size_t times(std::string_view what) const {
        std::size_t n = 0;
        for (auto at = yml_.find(what); at != yml_.npos; at = yml_.find(what, at + 1)) {
            ++n;
        }
        return n;
    }

    void check() {
        INFO(yml_);
        REQUIRE(with_mechanics(yml_, facts_) == yml_); // learned once
        REQUIRE(yml_.contains("\n" + std::string{kProse}));
        std::size_t done = 0;
        for (std::size_t i = 0; i < kSlices; ++i) {
            const bool is = facts_.todo[i].status == TodoStatus::done;
            done += is ? 1U : 0U;
            REQUIRE(yml_.contains(std::format("{{ file: {}, status: done", kFiles.at(i))) == is);
        }
        bool all_landed = facts_.prs.empty();
        for (const auto& pr : facts_.prs) {
            REQUIRE(times(std::format("{{ number: {}, state: {}", pr.number, pr.state)) == 1);
            all_landed = all_landed || pr.state == "merged";
        }
        all_landed = all_landed && std::ranges::none_of(facts_.prs, [](const auto& pr) {
                         return pr.state == "open";
                     });
        REQUIRE(yml_.contains("\nstatus: complete  # by lol\n") == (done == kSlices && all_landed));
        for (const auto& e : {std::pair{"make test", "\"make test\""},
                              std::pair{"a\nb", "\"a\\nb\""},
                              std::pair{"it's: [x]", "\"it's: [x]\""}}) {
            REQUIRE(times(e.second) == (std::ranges::contains(facts_.evidence, e.first) ? 1 : 0));
        }
        // One list is one depth: anything else is no YAML.
        std::string key;
        std::string depth;
        for (const auto part : std::views::split(yml_, '\n')) {
            const std::string_view line{part};
            const auto text = line.find_first_not_of(' ');
            if (text == line.npos) {
                continue;
            }
            if (line[text] == '-') {
                REQUIRE((depth.empty() || depth == std::format("{}:{}", key, text)));
                depth = std::format("{}:{}", key, text);
            } else if (text == 0) {
                key = line.substr(0, line.find(':'));
                depth.clear();
            }
        }
    }

    std::mt19937 rng_;
    std::string yml_;
    PlanStatusFacts facts_;
};

} // namespace

TEST_CASE("plan status: what the run learned is read however its lists are written",
          "[app][plan_status]") {
    using List = std::vector<std::string>;
    const auto learned = lol::app::learned_in(R"(status: in_progress
works:     # what held
  - "a \"draft\" PR as compile farm"   # CI
  - 'one build, don''t build per seat'
  # a line for whoever reads the file
  - PR #20 first, then the rest: it is stacked
  - a line that runs
    over two
  - >-
    folded
    text
  - what: a map
    why: as models write them
tried_failed: ["make -j, by hand", retry]
next_step: "x"
)");
    CHECK(learned.unreadable.empty());
    CHECK(learned.lists.works == List{"a \"draft\" PR as compile farm",
                                      "one build, don't build per seat",
                                      "PR #20 first, then the rest: it is stacked",
                                      "a line that runs over two",
                                      "folded\ntext",
                                      "what: a map why: as models write them"});
    CHECK(learned.lists.tried_failed == List{"make -j, by hand", "retry"});

    for (const std::string_view none :
         {"", "works: []\ntried_failed: null\n", "works:\ntried_failed: ~   # none yet\n"}) {
        CAPTURE(none);
        const auto empty = lol::app::learned_in(none);
        CHECK(empty.unreadable.empty());
        CHECK(empty.lists.works.empty());
        CHECK(empty.lists.tried_failed.empty());
    }
    for (const std::string_view over : {"complete", "superseded  # by 108"}) {
        CAPTURE(over);
        const auto done =
            lol::app::learned_in(std::format("status: {}\nworks:\n- \"it did\"\n", over));
        CHECK(done.lists.works.empty());
    }
}

TEST_CASE("plan status: an entry of the learned lists loses none of what it says",
          "[app][plan_status]") {
    const auto learned = lol::app::learned_in(R"(works:
  - |
    #!/bin/sh
    # one job at a time
    for f in *; do
      make "$f"   # slow

    done
  # a line for whoever reads the file
  - |2-
    "$HOME"/bin/x   # quoted
  - |2-
      deeper than what follows
    make
  - |2-
      deeper, all of it
  - |
      no indicator, no YAML
    make
  - "it runs on, and
    #212 is a part of it"
tried_failed: [{what: build, why: "two jobs, one disk"}, [a, b], plain]
)");
    CHECK(learned.unreadable.empty());
    constexpr std::string_view kSnippet = R"(#!/bin/sh
# one job at a time
for f in *; do
  make "$f"   # slow

done)";
    CHECK(learned.lists.works == std::vector<std::string>{std::string{kSnippet},
                                                          "\"$HOME\"/bin/x   # quoted",
                                                          "  deeper than what follows\nmake",
                                                          "  deeper, all of it",
                                                          "  no indicator, no YAML\nmake",
                                                          "it runs on, and #212 is a part of it"});
    CHECK(
        learned.lists.tried_failed ==
        std::vector<std::string>{"{what: build, why: \"two jobs, one disk\"}", "[a, b]", "plain"});
}

TEST_CASE("plan status: a list that is none says why, and leaves the other whole",
          "[app][plan_status]") {
    for (const auto& [yml, why] :
         {std::pair{"works: [\"a\", \"b\ntried_failed: [kept]\n",
                    "`works` never closes, or has a comment in it"},
          std::pair{"works: it all works\ntried_failed: [kept]\n", "`works` is no list"}}) {
        CAPTURE(yml);
        const auto learned = lol::app::learned_in(yml);
        CHECK(learned.unreadable == std::vector<std::string>{why});
        CHECK(learned.lists.works.empty());
        CHECK(learned.lists.tried_failed == std::vector<std::string>{"kept"});
    }
    const auto other = lol::app::learned_in("works: [kept]\ntried_failed:\n  first: this\n");
    CHECK(other.unreadable == std::vector<std::string>{"`tried_failed` is no list"});
    CHECK(other.lists.works == std::vector<std::string>{"kept"});
}

TEST_CASE("plan status: a run's plan is the one it wrote, else the one its goal names",
          "[app][plan_status]") {
    const lol::test::TempDir dir;
    const auto plan = [&dir](std::string_view at) {
        std::filesystem::create_directories(dir / at);
        std::ofstream(dir / at / "status.yml") << "works:\n  - " << at << "\n";
        return dir / at;
    };
    const auto own = plan("docs/plans/101-own");
    const auto named = plan("docs/plans/102-named");
    const auto api = plan("packages/api/docs/plans/103-api");
    std::filesystem::create_directories(own / "findings");
    std::filesystem::create_directories(dir / "docs/plans/104-bare");
    const auto& root = dir.path();
    const auto of = [&root](std::string_view wrote, std::string_view goal) {
        return lol::app::plan_dir_of(root, root, wrote, goal);
    };
    using Dir = std::optional<std::filesystem::path>;

    CHECK(of("docs/plans/101-own", "/feature docs/plans/102-named/") == Dir{own});
    // The facts have the directory of the first file written, which may lie below the plan's.
    CHECK(of("docs/plans/101-own/findings", "/feature docs/plans/102-named/") == Dir{own});
    CHECK(of("docs/plans/101-own/slices", "") == Dir{own}); // not there in this checkout
    // One that keeps no status.yml does not hide the goal's.
    CHECK(of("docs/plans/104-bare", "/feature docs/plans/102-named/") == Dir{named});
    CHECK(of("", "/feature docs/plans/102-named/slices/01.md") == Dir{named});
    CHECK_FALSE(of("", "fix the lexer"));
    CHECK_FALSE(of("docs/plans/105-gone", ""));

    // lol started below the root: a goal is meant from there, as the judge reads it, else from the
    // root; what the run wrote is always from the root.
    const auto below = dir / "packages/api";
    CHECK(lol::app::plan_dir_of(root, below, "", "do docs/plans/103-api") == Dir{api});
    CHECK(lol::app::plan_dir_of(root, below, "", "do docs/plans/102-named") == Dir{named});
    CHECK(lol::app::plan_dir_of(root, below, "docs/plans/101-own", "") == Dir{own});
    CHECK(lol::app::plan_dir_of({}, below, "", "do docs/plans/103-api") == Dir{api}); // no repo

    // Another checkout's plan is not this run's.
    const auto there = std::format("port {}", named.string());
    CHECK_FALSE(lol::app::plan_dir_of(below, below, "", there));
}

TEST_CASE("plan status: what the run learned comes with the file it stands in",
          "[app][plan_status]") {
    const lol::test::TempDir dir;
    const auto plan = dir / "docs/plans/101-x";
    std::filesystem::create_directories(plan / "findings");
    std::ofstream(plan / "status.yml") << "works: words\ntried_failed:\n  - a retry\n";
    const auto learned = [&dir](std::string_view wrote, std::string_view goal) {
        return lol::app::learned_so_far(dir.path(), dir.path(), wrote, goal);
    };
    for (const auto& found :
         {learned("docs/plans/101-x/findings", ""), learned("", "/feature docs/plans/101-x")}) {
        CHECK(found.from == plan / "status.yml");
        CHECK(found.works.empty()); // no list: the log says so
        CHECK(found.tried_failed == std::vector<std::string>{"a retry"});
    }
    CHECK(learned("", "fix the lexer").tried_failed.empty());
}

TEST_CASE("plan status: whatever order things happen in, the file says what is and stays YAML",
          "[app][plan_status]") {
    for (std::uint32_t seed = 1; seed <= 400; ++seed) {
        INFO("seed " << seed);
        PlanWalk walk(seed);
        for (int i = 0; i < 25; ++i) {
            walk.step();
        }
    }
}
