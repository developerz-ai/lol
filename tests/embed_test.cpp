#include "lol/embedded.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace {

// Every {{name}} a built-in prompt or skill may use; lol::prompt::render fills them at runtime.
// A name outside this set would reach the model as literal text, so it fails here instead.
constexpr std::array<std::string_view, 21> kAllowedPlaceholders{
    "agents",      "args",   "done_when", "elapsed", "environment",          "evidence",
    "files_owned", "goal",   "pace",      "page",    "project_instructions", "prs",
    "question",    "recent", "role",      "roster",  "scratch_dir",          "skills_index",
    "todo",        "why",    "worktree"};

} // namespace

TEST_CASE("embed: an unknown path is nullopt", "[embed]") {
    CHECK_FALSE(lol::embedded::get("prompts/nope.md").has_value());
    CHECK_FALSE(lol::embedded::get("").has_value());
    CHECK_FALSE(lol::embedded::get("prompts/system.md ").has_value());
}

TEST_CASE("embed: the system prompt and every skill are embedded", "[embed]") {
    const auto system = lol::embedded::get("prompts/system.md");
    CHECK(system.has_value());
    CHECK_FALSE(system.value_or(std::string_view{}).empty());
    CHECK(lol::embedded::get("prompts/commands/feature.md").has_value());
    CHECK(lol::embedded::get("skills/verify/SKILL.md").has_value());
}

TEST_CASE("embed: entries are sorted, unique and non-empty", "[embed]") {
    const auto entries = lol::embedded::all();
    REQUIRE_FALSE(entries.empty());
    CHECK(std::ranges::is_sorted(entries, {}, &lol::embedded::Entry::path));
    CHECK(std::ranges::adjacent_find(entries, {}, &lol::embedded::Entry::path) == entries.end());
    for (const auto& entry : entries) {
        INFO(entry.path);
        CHECK_FALSE(entry.content.empty());
        CHECK(lol::embedded::get(entry.path) == entry.content);
    }
}

TEST_CASE("embed: every placeholder is in the allowed set", "[embed]") {
    for (const auto& entry : lol::embedded::all()) {
        const std::string_view text = entry.content;
        for (auto open = text.find("{{"); open != std::string_view::npos;
             open = text.find("{{", open + 2)) {
            const auto close = text.find("}}", open + 2);
            INFO(entry.path);
            REQUIRE(close != std::string_view::npos);
            const auto name = text.substr(open + 2, close - open - 2);
            INFO(std::string(name));
            CHECK(std::ranges::find(kAllowedPlaceholders, name) != kAllowedPlaceholders.end());
        }
    }
}

// Real asks are one vague line for big work; these anchors keep the built-in prompts on that
// path (infer scope, never ask, whole ask or not met) and keep lol's state out of .gitignore.
TEST_CASE("embed: the prompts carry the big-vague-ask and ignore-hygiene rules", "[embed]") {
    const auto contains = [](std::string_view path, std::string_view needle) {
        const auto text = lol::embedded::get(path);
        INFO(path);
        INFO(needle);
        REQUIRE(text.has_value());
        CHECK(text->find(needle) != std::string_view::npos);
    };
    contains("prompts/system.md", "Never ask a clarifying question");
    contains("prompts/system.md", "Deliver the whole ask");
    contains("prompts/system.md", "`git rev-parse --git-path info/exclude`");
    contains("prompts/system.md", "never a `.gitignore` diff");
    contains("prompts/system.md", "Assumed:");
    contains("prompts/commands/feature.md", "Record it with `done_when`");
    contains("prompts/commands/planx.md", "**Scope** (in / out / assumptions)");
    contains("prompts/judge.md", "delivering one slice of it is `not_met`");
    contains("prompts/judge.md", "What was uncommitted before the request is the user's");
    contains("prompts/judge.md", "A change outside the goal is no gap.");
    contains("prompts/judge.md", "a missing heading never sends finished work back");
    contains("prompts/judge.md", "the final message is the deliverable");
    contains("prompts/judge.md", "Work reported as done that no tool call did is `not_met`.");
    contains("prompts/judge.md", "Never name a gap that can only be closed by breaking it.");
    contains("prompts/judge.md", "An item is met only when the evidence contains a tool result");
    contains("prompts/system.md", "Changes you didn't make belong to the user");
    contains("prompts/system.md", "as clean as you found it");
    contains("prompts/commands/feature.md", "as clean as you found it");
    contains("skills/hygiene/SKILL.md", "Anything this run didn't make is the user's");
    contains("prompts/compact.md", "## Slices");
    contains("prompts/subagent.md", "Status:     done | partial | blocked");
    contains("skills/hygiene/SKILL.md", "`git rev-parse --git-path info/exclude`");
    contains("prompts/compact.md", "`<redacted>`");
    // The owner's own words.
    contains("prompts/system.md",
             "You are lol, an ELITE autonomous proactive software engineer working for the user");
    // `ask` before main's first change, in rounds; headless it stops the run (decision 017).
    contains("prompts/system.md", "goes into `ask` before your first change");
    // The cutoff is the REPL's: headless, a gap found after the first change is still an `ask`.
    contains("prompts/system.md", "so in the REPL you ask only at the start");
    contains("prompts/system.md",
             "Under `lol -p` a gap, then or later, is an `ask` that ends the run");
    contains("prompts/system.md", "`ask` what only the user can settle");
    contains("prompts/commands/planx.md", "another round if an answer raises a new question");
    contains("prompts/commands/feature.md", "another round if an answer raises a new question");
    contains("prompts/system.md", "after your first change, decide and record why");
    contains("prompts/system.md", "never ask for a secret's value");
    // Measured (evals/results/2026-12-17-early-readiness.md): with this proof, in an arm that also
    // carried a second item, a cheap model named the missing key before its first edit in 8 of
    // 10 tries (4 of 12 without); a probable effect, none on glm-5.1.
    contains("prompts/system.md", "each with the command whose output showed it is there");
    contains("prompts/subagent.md", "Never ask the user: you have no `ask`");
    // system.md leaves these out of the briefs because the wrapper puts them in every one.
    contains("prompts/subagent.md", "No git commands, no spawning agents");
    contains("prompts/subagent.md", "at concurrency 1");
    contains("prompts/subagent.md", "stop and report the collision");
}

// A program of PRs, 100 lines to 100k (plan 2026/12/18/101 § 12): each rule is in the prompt
// that is loaded when it applies, with its why, and the tool words it names exist.
TEST_CASE("embed: the prompts carry the PR-program rules", "[embed]") {
    const auto contains = [](std::string_view path, std::string_view needle) {
        const auto text = lol::embedded::get(path);
        INFO(path);
        INFO(needle);
        REQUIRE(text.has_value());
        CHECK(text->find(needle) != std::string_view::npos);
    };
    // The old cap of two PRs in flight is gone: parallel PRs run in worktree workers, only then.
    const auto system = lol::embedded::get("prompts/system.md").value_or("");
    CHECK(system.find("At most two PRs in flight") == std::string_view::npos);
    contains("prompts/system.md", "PR size follows the work, 100 lines to 100k");
    contains("prompts/system.md", "green and revertible alone");
    contains("prompts/system.md",
             "`task {worktree:\"<branch>\"}` only when a second branch must be live at once");
    contains("prompts/system.md", "sequential PRs never need a worktree");
    contains("prompts/system.md", "stacks on its branch");
    contains("prompts/system.md", "`edit {paths}`");
    contains("prompts/system.md", "`read {diff}`");
    contains("prompts/system.md", "`grep {def}`");
    contains("prompts/system.md", "before reading files, since it lands on the line");
    contains("prompts/system.md", "for a codemod");
    // The owner's bar: act, the fewest steps, reuse, the repo's own gate as done.
    contains("prompts/system.md", "Act, don't narrate");
    contains("prompts/system.md", "The fewest steps that finish the job well");
    contains("prompts/system.md", "two near-copies become one primitive");
    contains("prompts/system.md", "it is the repo's definition of done");
    contains("prompts/system.md", "measure before optimizing");
    contains("prompts/plan.md", "`prs:` list");
    contains("prompts/commands/planx.md", "   prs:");
    contains("prompts/commands/planx.md", "depends_on:");
    contains("prompts/commands/planx.md", "split:");
    contains("skills/pr-land/SKILL.md", "is the stack ledger");
    contains("skills/pr-land/SKILL.md", "Land bottom-up");
    // Merge = green and every comment answered and resolved; no reviewer is ever a gate.
    contains("skills/pr-land/SKILL.md", "never spawn reviewers as a gate");
    contains("skills/pr-land/SKILL.md", "`fixed in <sha>: <what>` or `kept: <why>`");
    contains("skills/pr-land/SKILL.md", "Only a thread whose last word is already yours");
    contains("skills/pr-land/SKILL.md", "read every page before you count 0 unresolved");
    contains("prompts/system.md", "answer every review comment in a line or two and resolve it");
    contains("skills/hive/SKILL.md", "sequential ones stay in this checkout");
}

// Signal, not noise (thesis Principle 2): the dev reads for two seconds and tokens cost dollars, so
// every prompt that writes text for a reader carries the same rules, and concise never means
// incomplete.
TEST_CASE("embed: the prompts carry the signal-not-noise response rules", "[embed]") {
    const auto contains = [](std::string_view path, std::string_view needle) {
        const auto text = lol::embedded::get(path);
        INFO(path);
        INFO(needle);
        REQUIRE(text.has_value());
        CHECK(text->find(needle) != std::string_view::npos);
    };
    contains("prompts/system.md", "The user reads for two seconds, and every token costs money");
    contains("prompts/system.md", "Lead with the result or decision");
    contains("prompts/system.md",
             "No preamble, no restating the ask, no filler or hedging, no praise, no apology");
    contains("prompts/system.md", "Say \"not verified\" for a claim no tool result");
    contains("prompts/system.md", "Fragments and tables are fine");
    contains("prompts/system.md", "Complete over short: never drop a required item");
    contains("prompts/subagent.md", "Fields only, one line per item, no prose");
    contains("prompts/subagent.md", "Never drop an item to be brief");
    contains("prompts/judge.md", "Each gap: one instruction, with the exact path, command or PR");
    contains("prompts/compact.md", "Fragments, one line per item, no narration");
    contains("prompts/compact.md", "Never drop an item to be short");
    contains("prompts/pulse.md", "results and blocks, not activity");
    contains("prompts/plan.md", "Your report, one line per item, no prose");
}

// The owner's model for a hive: main is the boss, workers own self-contained slices
// (decision 015: only main spawns; decision 017: workers report gaps, main asks).
TEST_CASE("embed: the prompts carry the boss-and-workers hive rules", "[embed]") {
    const auto contains = [](std::string_view path, std::string_view needle) {
        const auto text = lol::embedded::get(path);
        INFO(path);
        INFO(needle);
        REQUIRE(text.has_value());
        CHECK(text->find(needle) != std::string_view::npos);
    };
    // The owner's framing (2026-12-20): main = boss, plan = smart guys, build = workers; lol staffs
    // each role (agent/staffing.cpp), so the words name the role, not a model.
    contains("prompts/system.md",
             "You are the hive's boss: you talk to the user, decide and dispatch.");
    contains("prompts/system.md", "The smart guys plan (`task {role:\"plan\"}`");
    contains("prompts/commands/planx.md", "Steps 6–8 are the smart guys' work");
    // The owner: advisors are rare, for a question main cannot settle; ideas back, never work.
    contains("prompts/system.md", "a big call to the strongest model of 2-3 families in one reply");
    contains("prompts/system.md", "Rarely, most runs never");
    contains("prompts/system.md", "or a second opinion on your call and its why");
    contains("prompts/advisor.md", "Nothing outside it exists for you");
    contains("prompts/advisor.md", "What would change your answer");
    // The owner's default width (2026-12-20): 4 workers on disjoint file sets, none for work that
    // fits one context; the commands point at this one home instead of restating it.
    contains("prompts/system.md", "Default: 4 workers in parallel, each on its own file set");
    contains("prompts/system.md", "none when the work fits one context");
    // The user's own words pick the workflow and the width: a leading `/planx` is the command, a
    // workflow named in words is loaded with `skill` (it falls back to prompts/commands/).
    contains("prompts/system.md", "The user's words choose it, wherever they stand");
    contains("prompts/system.md", "→ `skill <name>` loads that workflow");
    contains("prompts/system.md", "\"with 4 agents\" → that hive width");
    contains("prompts/system.md", "\"fully\" → all of it, merged, no short path");
    contains("prompts/system.md", "lol's names are no syntax to learn");
    contains("prompts/commands/feature.md", "at the hive's default width (§ Subagents");
    contains("prompts/commands/planx.md", "Finders at the hive's default width (§ Subagents");
    contains("prompts/system.md", "while they run, write nothing they hold");
    contains("prompts/system.md", "evidence before your diagnosis (marked unverified)");
    contains("prompts/system.md", "New work in a held area goes to its worker by `send`");
    contains("prompts/system.md", "Command, don't fight");
    contains("prompts/system.md", "Why: your context stays on the whole run.");
    contains("prompts/system.md", "Orders state intent");
    contains("prompts/system.md", "Concentrate on the decisive point");
    // Moved here from `task`'s description, which had to fit the tool block's budget.
    contains("prompts/system.md", "low `thinking` for mechanical work");
    contains("prompts/system.md", "Its worker owns that PR end to end");
    contains("prompts/system.md", "never spread evenly. Why: value per dollar.");
    contains("prompts/system.md", "March apart, fight together");
    contains("prompts/system.md", "in reserve for the surprise");
    // Dispatch and reserve agree: the top slices fill the free slots but one, the rest queue.
    contains("prompts/system.md",
             "dispatch the highest-priority ready slices in one response, "
             "up to the free slots minus one kept in reserve");
    contains("prompts/system.md", "queue the rest and dispatch them as slots free");
    contains("prompts/system.md", "no named slice is left undispatched at the end");
    contains("skills/hive/SKILL.md", "up to the free slots minus one kept in reserve");
    // PR workers follow the same dispatch rule, not "all in one response".
    contains("skills/hive/SKILL.md", "dispatched by step 5's rule");
    // A hive of one keeps no reserve, or no worker would ever start.
    for (const auto* file : {"prompts/system.md", "skills/hive/SKILL.md"}) {
        contains(file, "no reserve when the hive holds one");
    }
    // Proof is any tool result; a pass needs its exit 0.
    contains("prompts/subagent.md", "Mark \"not verified\" what no tool result of this run backs");
    contains("prompts/judge.md", "otherwise name the missing deliverable");
    contains("prompts/system.md", "Read reports together");
    contains("prompts/subagent.md", "You are a worker: the brief is the intent");
    contains("prompts/subagent.md", "Only main spawns agents");
    // One home per rule: /feature points at the hive section and skill instead of repeating it.
    contains("prompts/commands/feature.md", "its seat tables are the briefs");
    contains("skills/hive/SKILL.md", "Every seat runs `background: true`");
    contains("skills/hive/SKILL.md", "never a second worker on its files");
    contains("skills/hive/SKILL.md", "the user gets one line back saying which");
    contains("skills/hive/SKILL.md", "objective, why, done-when, file set");
    contains("prompts/commands/planx.md", "Mark the critical path");
}

// Strong models aimed at products people use (plan 2026/12/20/101, 04): the opening keeps the
// owner's high bar and points it at the people who meet the result; the judge holds what a person
// runs or sees to one call that used it, and the user's lines typed mid-run to the goal.
TEST_CASE("embed: the prompts aim the work at the people who use it", "[embed]") {
    const auto contains = [](std::string_view path, std::string_view needle) {
        const auto text = lol::embedded::get(path);
        INFO(path);
        INFO(needle);
        REQUIRE(text.has_value());
        CHECK(text->find(needle) != std::string_view::npos);
    };
    contains("prompts/system.md",
             "Their expectations are high: they expect great things from you.");
    contains("prompts/system.md", "judge it as they will meet it, not as the diff reads");
    // The owner (2026-12-20): lol is about solving root problems, said once, up front.
    contains("prompts/system.md", "a fix that only hides the error is not done");
    contains("prompts/system.md",
             "symptom → mechanism → cause before you fix, and name it in the report");
    contains("prompts/system.md", "# What you ship is used");
    contains("prompts/system.md", "Name who uses it and what for before you build");
    contains("prompts/system.md", "Why: tests prove the code; use proves the product.");
    contains("prompts/system.md", "The paths nobody demos end in a clear state or message");
    contains("prompts/system.md", "Depth follows the ask");
    contains("prompts/system.md", "A line the user types mid-run is part of the goal");
    contains("prompts/system.md", "`bash {until:");
    contains("prompts/system.md", "A page: `web {look}`, \"desktop\" and \"phone\".");
    contains("prompts/system.md", "Try it:");
    contains("prompts/judge.md", "The user added while it ran");
    contains("prompts/judge.md", "a cancelled one is no gap");
    contains("prompts/judge.md", "Something a person runs or sees");
    contains("prompts/judge.md", "a refactor, docs or a library function needs none");
    contains("prompts/subagent.md", "{{skills_index}}");
    contains("prompts/subagent.md", "A review loads `skill review` first");
    contains("prompts/subagent.md", "(`skill pr-land`)");
    contains("prompts/commands/init.md", "**A walking skeleton**");
    contains("prompts/commands/init.md", "No `.claude/commands/planx.md` or `feature.md`");
    contains("prompts/commands/planx.md", "each writing its own `findings/<area>.md`");
    contains("prompts/commands/planx.md", "one `<NN>-<pr>.md` per PR, few and big");
    contains("skills/deep-dive/SKILL.md", "**Hunt**");
    contains("skills/deep-dive/SKILL.md", "**Disprove**");
    contains("skills/deep-dive/SKILL.md", "**Gaps**");
    contains("skills/deep-dive/SKILL.md", "written once, by the agent that found it");
    contains("skills/look/SKILL.md", "empty (first run, no data), long");
}

// The provider caches a prompt's prefix: what changes between requests of one session (the date,
// git state, staff; a spawn's role and files) goes last, so a resume or a staff change keeps the
// long stable part warm. lol splits main's prompt at the last "\n# Environment\n" (RT13).
TEST_CASE("embed: the volatile parts of a system prompt come last", "[embed]") {
    const auto system = lol::embedded::get("prompts/system.md").value_or("");
    const auto env = system.rfind("\n# Environment\n");
    REQUIRE(env != std::string_view::npos);
    CHECK(system.substr(env) == "\n# Environment\n{{environment}}\n");
    CHECK(system.find("{{project_instructions}}") < env);
    CHECK(system.find("{{skills_index}}") < env);

    const auto brief = lol::embedded::get("prompts/subagent.md").value_or("");
    const auto first_per_spawn = std::min({brief.find("{{role}}"),
                                           brief.find("{{why}}"),
                                           brief.find("{{files_owned}}"),
                                           brief.find("{{roster}}"),
                                           brief.find("{{worktree}}")});
    REQUIRE(first_per_spawn != std::string_view::npos);
    for (const auto* shared : {"Rules:",
                               "Status:     done",
                               "{{skills_index}}",
                               "{{project_instructions}}",
                               "{{environment}}"}) {
        INFO(shared);
        CHECK(brief.find(shared) < first_per_spawn);
    }
}

// Sent with every request of every run: a new rule replaces a weaker one, it is not added on top.
// 16,000: the PR-program rules (100 lines to 100k, worktree workers, stacks) replaced
// the two-in-flight cap; what they add past it is paid by cuts elsewhere where they could be made.
TEST_CASE("embed: the system prompt stays within its size budget", "[embed]") {
    CHECK(lol::embedded::get("prompts/system.md").value_or("").size() <= 16'000);
}
