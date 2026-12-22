#include "lol/app/plan_status.hpp"

#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <fstream>
#include <latch>
#include <span>
#include <sstream>
#include <string>
#include <thread>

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
