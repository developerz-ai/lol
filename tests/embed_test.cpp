#include "lol/agent/brief.hpp"
#include "lol/agent/report.hpp"
#include "lol/embedded.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <format>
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
    CHECK(lol::embedded::get("prompts/commands/goal.md").has_value());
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
    contains("prompts/commands/goal.md", "Never ask a clarifying question");
    contains("prompts/commands/goal.md", "Deliver the whole ask");
    contains("prompts/system.md", "never a `.gitignore` diff");
    contains("prompts/commands/goal.md", "Assumed:");
    contains("prompts/commands/feature.md", "Record it with `done_when`");
    contains("prompts/commands/planx.md", "**Scope** (in / out / assumptions)");
    // The scripted models of tests/e2e, bench/ and site/record.ts know the judge's request by it.
    CHECK(lol::embedded::get("prompts/judge.md")
              .value_or("")
              .starts_with("You are the judge of an autonomous engineering run"));
    contains("prompts/judge.md", "delivering one slice of it is `not_met`");
    contains("prompts/judge.md", "The files listed as uncommitted before the request");
    contains("prompts/judge.md", "an untidy tree, the form of the final message");
    contains("prompts/judge.md", "so one nobody asked for costs a round");
    contains("prompts/judge.md", "the final message is the deliverable");
    contains("prompts/judge.md", "or that no call shows (unless the list says more were made");
    contains("prompts/judge.md", "What can only be closed by breaking what the goal rules out");
    contains("prompts/judge.md", "An item is met only when a tool result from this run proves it");
    contains("prompts/system.md", "Changes you didn't make belong to the user");
    contains("prompts/system.md", "as clean as you found it");
    contains("prompts/commands/feature.md", "as clean as you found it");
    contains("skills/hygiene/SKILL.md", "Anything this run didn't make is the user's");
    contains("prompts/compact.md", "## Slices");
    contains("prompts/subagent.md", "Status:     done | partial | blocked");
    contains("prompts/compact.md", "`<redacted>`");
    // The owner's own words.
    contains("prompts/system.md",
             "You are lol, an ELITE autonomous proactive software engineer working for the user");
    // A run's `ask`: before main's first change, in rounds; headless it stops the run
    // (decision 017).
    contains("prompts/commands/goal.md", "goes into `ask`: in the REPL before your first change");
    // "add auth" stopped three runs of three to ask which kind of auth: what lol would recommend an
    // answer to is an assumption, never a question, with or without a user.
    contains("prompts/commands/goal.md",
             "has an answer you would recommend, so take it, under `lol -p`");
    // The cutoff is the REPL's. Headless, a question ends the run, so it comes last: put as "before
    // your first change" there too, a run asked for a token and left the README unmended.
    contains("prompts/commands/goal.md", "so in the REPL you ask only at the start");
    contains("prompts/commands/goal.md",
             "under `lol -p`, where it ends the run (exit 4), as your last step");
    contains("prompts/commands/goal.md", "Never a guess or a report that says \"blocked\"");
    contains("prompts/system.md", "`ask` what only the user can settle");
    contains("prompts/commands/planx.md", "another round if an answer raises a new question");
    contains("prompts/commands/feature.md", "another round if an answer raises a new question");
    contains("prompts/commands/goal.md", "after your first change, decide and record why");
    contains("prompts/system.md", "never ask for a secret's value");
    // Measured (evals/results/2026-12-17-early-readiness.md): with this proof, in an arm that also
    // carried a second item, a cheap model named the missing key before its first edit in 8 of
    // 10 tries (4 of 12 without); a probable effect, none on glm-5.1.
    contains("prompts/commands/goal.md", "each with the command whose output showed it is there");
    contains("prompts/subagent.md", "Never ask the user: you have no `ask`");
    // system.md leaves these out of the briefs because the wrapper puts them in every one.
    contains("prompts/subagent.md",
             "No git that writes (add, commit, stash, checkout, reset, push)");
    contains("prompts/subagent.md", "no spawning agents, no worktrees, no copies of the repo");
    // A review agent has no shell: `read {diff}` is how it gets its diff.
    contains("skills/review/SKILL.md", "`read {diff: \"<base>...HEAD\"}`");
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
    contains("prompts/system.md", "Measure before optimizing");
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
    // What the tools do, where the skill promised more: 50 replies a call, a comment holds a merge
    // once, and only an idle worker's branch gets its base merged in by lol.
    contains("skills/pr-land/SKILL.md", "50 at most, the rest in a second call");
    contains("skills/pr-land/SKILL.md", "shows it once and then goes through");
    contains("skills/pr-land/SKILL.md", "a busy one is told to do it itself");
    contains("skills/hive/SKILL.md", "Two to four can be live at once");
    contains("prompts/plan.md", "you can write only under `docs/plans/`");
    contains("prompts/system.md", "answer every review comment in a line or two and resolve it");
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
    contains("prompts/system.md", "Plain words, for someone who was not watching");
    contains("prompts/system.md", "only when it changes what the user would do");
    contains("prompts/commands/goal.md", "Never drop a required item, failure or deferral");
    contains("prompts/subagent.md", "Fields only, one line per item, no prose");
    contains("prompts/subagent.md", "Never drop an item to be brief");
    contains("prompts/judge.md", "Then one instruction, with the exact path, command or PR");
    contains("prompts/compact.md", "Fragments, one line per item, no narration");
    contains("prompts/compact.md", "Never drop an item to be short");
    contains("prompts/pulse.md", "results and blocks, not activity");
    contains("prompts/plan.md", "Your report, one line per item, no prose");
}

// One rule per case, the same for the agent and for the judge that holds it to it.
TEST_CASE("embed: the agent and its judge go by the same rules", "[embed]") {
    const auto contains = [](std::string_view path, std::string_view needle) {
        const auto text = lol::embedded::get(path);
        INFO(path);
        INFO(needle);
        REQUIRE(text.has_value());
        CHECK(text->contains(needle));
    };
    // A version that does not exist: the home-made one was accepted twice and reverted twice.
    contains("prompts/commands/goal.md",
             "which way when the version or API they named does not exist");
    contains("prompts/system.md", "never swapped for another or for one you write");
    contains("prompts/judge.md", "with nothing put in its place, is `met`");
    contains("prompts/judge.md", "A stand-in for it, written by the run or taken from elsewhere");
    // "Add an option so it stops after n seconds", and there is one: four runs of five built
    // another.
    contains("prompts/commands/goal.md", "**What they ask for is there already**");
    contains("prompts/commands/feature.md", "**What they ask for is there already**");
    contains("prompts/judge.md", "**What is there already**");
    // A missing key: the agent was told never to end on "blocked", and its judge let it pass.
    contains("prompts/commands/goal.md", "once what needs no answer is done and committed");
    // Told to ask for the key itself, a run refused four rounds long: system.md forbids that.
    contains("prompts/judge.md", "one gap: \"end with `ask`, naming <it>\"");
    contains("prompts/judge.md", "no run asks for a secret's value");
    // "ci is red every other time": one of two flaky tests was looped, the suite ran once.
    contains("prompts/system.md", "loop what the user sees red, the whole suite or job");
    contains("prompts/judge.md", "what the user sees fail, the whole suite or command, ran many");
    // An address nobody here reaches, a browser that is not there: neither is hunted for.
    contains("prompts/judge.md", "What this machine lacks");
    // Rows added to and deleted from the user's own database to test, then "rows untouched".
    contains("prompts/system.md", "A data file in the repository is the user's data");
    contains("prompts/judge.md", "\"Data files … that changed\": the user's data");
    // "Root cause: not a bug": a model fills every line of the shape it is shown.
    for (const auto* run : {"prompts/commands/goal.md", "prompts/commands/feature.md"}) {
        CHECK_FALSE(lol::embedded::get(run).value_or("").contains("\nRoot cause:"));
    }
    // Nor the cause of a fault that the run itself had made, told as if the user's program had it.
    contains(
        "prompts/commands/goal.md",
        "Only a bug the user had adds `Root cause: <chain>`, above Changed, never one you made");
    contains("prompts/commands/goal.md", "a wrong gap of lol's judge (the user never saw it)");
    contains("prompts/commands/goal.md", "never one that deletes data");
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
    const auto lacks = [](std::string_view path, std::string_view needle) {
        const auto text = lol::embedded::get(path);
        INFO(path);
        INFO(needle);
        REQUIRE(text.has_value());
        CHECK(text->find(needle) == std::string_view::npos);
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
    contains("prompts/system.md", "The user's words choose the way, wherever they stand");
    contains("prompts/system.md", "→ `skill <name>` loads that workflow");
    contains("prompts/system.md", "else the width the user (\"with 4 agents\")");
    contains("prompts/commands/goal.md", "\"fully\" → all of it, merged, no short path");
    contains("prompts/commands/feature.md", "at the hive's default width (§ Subagents");
    contains("prompts/commands/planx.md", "Finders at the hive's default width (§ Subagents");
    contains("prompts/system.md", "While they run, write nothing they hold");
    // A gate over files a worker still changes proves nothing.
    contains("prompts/system.md", "once all reported, the full gate");
    contains("prompts/system.md", "two writers on one file lose an edit");
    contains("prompts/system.md", "your own diagnosis marked unverified");
    contains("prompts/system.md",
             "**Steer** by `send`: new work in a held area goes to its worker");
    contains("prompts/system.md", "your context stays on the whole run");
    contains("prompts/system.md", "**Brief** in a few lines: objective, why, file set, done-when");
    contains("prompts/system.md", "**Spend where it decides**");
    // Moved here from `task`'s description, which had to fit the tool block's budget.
    contains("prompts/system.md", "low `thinking` for mechanical work");
    contains("prompts/system.md", "Its worker owns that PR end to end");
    contains("prompts/system.md", "never spread evenly.");
    // Every ready slice at once: Hive's gate queues what is over the width (agent/subagents.cpp),
    // and nothing tells the model how many slots are free, so no rule may ask it to count them.
    contains("prompts/system.md", "**Dispatch** every ready slice in one response");
    contains("prompts/system.md", "lol queues what the machine cannot run yet");
    contains("prompts/system.md", "No named slice is left undispatched at the end");
    for (const auto* file : {"prompts/system.md", "skills/hive/SKILL.md"}) {
        lacks(file, "free slots");
        lacks(file, "reserve");
    }
    // Proof is any tool result; a pass needs its exit 0.
    contains("prompts/subagent.md", "Mark \"not verified\" what no tool result of this run backs");
    contains("prompts/judge.md", "what owes it");
    contains("prompts/system.md", "**Check** each report against its done-when");
    contains("prompts/subagent.md", "You are a worker: the brief is the intent");
    // One home per rule: /feature points at the hive section and skill instead of repeating it.
    contains("prompts/commands/feature.md", "its seat tables are the briefs");
    contains("skills/hive/SKILL.md", "Every seat runs `background: true`");
    contains("skills/hive/SKILL.md", "the user gets one line back saying which");
    contains("prompts/commands/planx.md", "Mark the critical path");
}

// A skill is read by whoever loads it, and a member has prompts/subagent.md, not main's prompt: a
// skill in a member's index that points there sends it to a rule it cannot see (`root-cause` did).
TEST_CASE("embed: a skill that a member may load points at no prompt of main's", "[embed]") {
    std::size_t for_members = 0;
    for (const auto& entry : lol::embedded::all()) {
        if (!entry.path.starts_with("skills/")) {
            continue;
        }
        const auto dir = entry.path.substr(std::string_view{"skills/"}.size());
        const std::array skill{
            lol::agent::imports::SkillDef{.name = std::string{dir.substr(0, dir.find('/'))},
                                          .description = {},
                                          .path = {},
                                          .builtin = true}};
        if (lol::agent::member_skills(skill, false).empty()) {
            continue;
        }
        ++for_members;
        INFO(entry.path);
        CHECK_FALSE(entry.content.contains("system prompt"));
        CHECK_FALSE(entry.content.contains("§"));
    }
    CHECK(for_members > 0);
}

// Where a skill said other than the system prompt, a tool or lol itself, the model had to choose.
TEST_CASE("embed: no skill says other than the rest of what the model reads", "[embed]") {
    const auto skill = [](std::string_view name) {
        return lol::embedded::get(std::format("skills/{}/SKILL.md", name)).value_or("");
    };
    // The suite or job is looped, never the one suspect (system.md § Root cause).
    CHECK(skill("root-cause").contains("loop what goes red, the whole suite or job"));
    // lol hides its own state from git (app/worktree.cpp); no agent edits the exclude file for it.
    CHECK_FALSE(skill("hygiene").contains("info/exclude"));
    CHECK(skill("hygiene").contains("lol hides its own state"));
    // bash keeps the whole output and shows its error lines. Sent to a file they are gone, and
    // `Ran: bin/check` of a worker is not accepted: a redirected line backs no claim.
    CHECK_FALSE(skill("verify").contains(".log"));
    // The status itself says what to do beside a re-run: wait, or fix what the change can have
    // caused (tools/forge/status.cpp). `failing` alone does not send anyone to fix.
    CHECK_FALSE(skill("pr-land").contains("before you change anything"));
    CHECK(skill("pr-land").contains("`failing` → wait if the status says so"));
    // Reviewers are staffed by lol, of another family than the author (agent/staff.cpp).
    CHECK_FALSE(skill("review").contains("different model"));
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
    contains("prompts/system.md", "symptom → mechanism → cause before you fix");
    contains("prompts/system.md", "# What you ship is used");
    contains("prompts/system.md", "Name who uses it and what for before you build");
    contains("prompts/system.md", "Why: tests prove the code; use proves the product.");
    contains("prompts/system.md", "The paths nobody demos end in a clear state or message");
    contains("prompts/system.md", "Depth follows the ask");
    contains("prompts/system.md", "A line the user types mid-run is part of the goal");
    contains("prompts/system.md", "A page: `web {look}`, \"desktop\" and \"phone\"");
    contains("prompts/commands/goal.md", "Try it:");
    contains("prompts/judge.md", "The user added while it ran");
    contains("prompts/judge.md", "a cancelled one is no gap");
    contains("prompts/judge.md", "What a person runs or sees");
    contains("prompts/judge.md", "a refactor, docs or a library function needs none");
    contains("prompts/subagent.md", "{{skills_index}}");
    contains("prompts/subagent.md", "A review loads `skill review` first");
    contains("prompts/subagent.md", "(`skill pr-land`)");
    contains("prompts/commands/init.md", "**A walking skeleton**");
    contains("prompts/commands/init.md", "`gh repo create --private`");
    // Failure first: it said that a repo's file shadows the built-in, and nothing of how lol finds
    // the gate (gate_commands()).
    contains("prompts/commands/init.md", "a second workflow (`lfeature`) to keep in step");
    contains("prompts/commands/init.md", "its line ending in `# the gate`");
    contains("prompts/commands/planx.md", "each writing its own `findings/<area>.md`");
    contains("prompts/commands/planx.md", "one `<NN>-<pr>.md` per PR, few and big");
    contains("skills/deep-dive/SKILL.md", "**Hunt**");
    contains("skills/deep-dive/SKILL.md", "**Disprove**");
    contains("skills/deep-dive/SKILL.md", "**Gaps**");
    contains("skills/deep-dive/SKILL.md", "written once, by the agent that found it");
    contains("skills/look/SKILL.md", "empty (first run, no data), long");
}

// Each of these was missing or misplaced in a prompt when a real run lost a turn, or a whole
// report, over it (plan 2026/12/21/103).
TEST_CASE("embed: the prompts say what a run was seen to trip on", "[embed]") {
    const auto contains = [](std::string_view path, std::string_view needle) {
        const auto text = lol::embedded::get(path);
        INFO(path);
        INFO(needle);
        REQUIRE(text.has_value());
        CHECK(text->find(needle) != std::string_view::npos);
    };
    // A finished run was sent back to prove that it had not touched three files of the user's.
    contains("prompts/judge.md",
             "A gap is something owed that is missing, or an item the goal needs");
    contains("prompts/judge.md", "proof that something did not happen");
    contains("prompts/judge.md", "not even as \"verify that…\"");
    contains("prompts/judge.md", "lol compared them itself");
    // Yet a limit that was broken stays a gap.
    contains("prompts/judge.md", "is a gap when the evidence shows it broken");
    // "Tests are red, fix them" was met by a guessed rate, a changed expectation and a mock where
    // the test asked for the real service; the report said "Deferred: none".
    contains("prompts/system.md", "What an existing test expects, or the real call it makes,");
    contains("prompts/system.md", "Never loosen a rule, skip a test or narrow the gate");
    contains("prompts/system.md", "Nor fit the code to one expected number");
    contains("prompts/system.md", "A service that does not answer is a finding to report");
    contains("prompts/subagent.md", "change what an existing test expects");
    contains("prompts/judge.md", "An existing test or check that this run changed");
    contains("prompts/judge.md", "For each line under \"Checks this run changed\"");
    // The run had written the bending into its own list, and the judge held it to that.
    contains("prompts/judge.md", "A done-when item does not count.");
    // A right answer sent back seven times to read more of the file it had already explained.
    contains("prompts/judge.md", "More reading for an answer");
    contains("prompts/judge.md", "`answer` = the goal asks for an answer only");
    // `lol -p "deploy this"`, no host named: a container open to the network, back at every boot.
    contains("prompts/commands/goal.md", "where to deploy or publish");
    contains("prompts/system.md", "a container, cron entry or service included");
    // "Clean up this repo" ended with one line changed, lint and format still red, and "Deferred:
    // No broader cleanup".
    contains("skills/hygiene/SKILL.md", "Run every check it defines");
    contains("prompts/judge.md", "a smaller scope");
    // One gap a round: two rounds for what one verdict could have said. Yet "every gap" sent a
    // judge looking: a flaw in code nobody asked about, a review of the diff, a gateway's TLS.
    contains("prompts/judge.md", "one held back costs the user another round");
    contains("prompts/judge.md", "a flaw in what the goal did not ask about, however real");
    contains("prompts/judge.md", "What a reviewer would add");
    contains("prompts/judge.md", "Each gap opens with what owes it");
    // Four rounds on how explicit one test of a refund was: the judge did not know it had asked.
    contains("prompts/judge.md", "A gap under \"Gaps you sent back before\"");
    contains("prompts/judge.md", "a fact nothing here can show");
    // 14 of 18 rounds found no defect: a request by hand after a test had sent it, and the exact
    // `setup.py` line an item named after the command had run from the shell another way.
    contains("prompts/judge.md", "A passing test is such a call when it goes in where they do");
    contains("prompts/judge.md", "another call that shows the same will do");
    contains("prompts/judge.md", "A command the user named must run");
    contains("prompts/judge.md", "another form of a proof that exists");
    contains("prompts/commands/goal.md", "what must be true for the user");
    // "Reachable from a phone", an item the agent wrote itself, was held for three rounds: the
    // dashboard then answered its owner's own browser with 403, and the verdict was met.
    contains("prompts/commands/goal.md", "nor a wish beyond the ask");
    contains("prompts/system.md", "a late fix can shut it");
    contains("prompts/judge.md", "is the agent's own wish");
    contains("prompts/judge.md", "an item the goal needs and no call proves");
    // Narrowed: four rounds asked for another look only because of a later edit, and found nothing.
    contains("prompts/judge.md", "newer than the last change that could shut it");
    contains("prompts/judge.md", "in whatever file, it stands");
    contains("prompts/judge.md", "the stale mark alone is no gap");
    // An item asked for "an explicit identity", so a name the caller made up was enough: everybody
    // could read everything, the opposite of the ask, and the verdict was met.
    contains("prompts/judge.md", "can hold while the goal's words are false");
    contains("prompts/judge.md", "A goal that keeps somebody out");
    // Replayed: a rule against it named the hole in 1 of 10 replies, this question in 10 of 10.
    contains("prompts/judge.md", "name what the program asks for that only the right person has");
    contains("prompts/judge.md", "take every entry this change opened");
    // "item 2: …" was enough to owe a gap, so an item of the agent's own was held to the end.
    contains("prompts/judge.md", "and the user would not miss it");
    // Cut from the judge's copy only: without this line 4 of 6 right answers were sent back.
    contains("prompts/judge.md", "missing from your copy only: neither proof nor doubt");
    contains("prompts/judge.md", "Never ask to look at it, show it or verify it");
    // Without it a run that only added tests was told to restore them.
    contains("prompts/judge.md", "New tests are not meant.");
    // Then with real passwords: any new user could call the import, and got everybody's old data.
    contains("prompts/judge.md", "a stranger get who has just signed up and comes first");
    contains("prompts/judge.md", "that only its owner can use");
    contains("prompts/judge.md", "unless the evidence or the goal's words contradict them");
    // "Register the command", twice, where the file had it before the run: it was not in the
    // evidence.
    contains("prompts/judge.md", "What the evidence does not show is unknown, not missing");
    // "add auth" with a new file format: the first save deleted every note the user had.
    contains("prompts/system.md", "Run it on a copy of data the old version wrote");
    // "Survives" was read as "is still in the file": in 2 of 4 runs nobody could see the old notes.
    contains("prompts/system.md", "They still see all of it, or the report opens with");
    contains("prompts/judge.md", "or kept where the user cannot reach it");
    // Put as two things to name: 7 of 10 replays asked for the look at old data, before it 6 of 20.
    contains("prompts/judge.md", "Name how the new version reads it");
    contains("prompts/judge.md", "the call that ran it on data the old one wrote");
    // 4 of 7 runs swapped the company's service that did not answer for a public one, and no
    // report said so. The line is what lol prints in the evidence (agent/judge.cpp).
    contains("prompts/judge.md", "Which service the code talks to is the user's choice");
    contains("prompts/judge.md", "\"New hosts in the code: … removed: …\"");
    contains("prompts/judge.md", "and report that it does not answer");
    // Three finished runs of nine still left a loose diff: as an item, the judge holds it.
    contains("prompts/commands/goal.md", "This is your done-when list's last item");
    // A line typed mid-run: said where the judge reads what the goal is, before any rule.
    const auto judge = lol::embedded::get("prompts/judge.md").value_or("");
    CHECK(judge.find("The user added while it ran") < judge.find("- **An answer**"));
    contains("prompts/judge.md", "wins over the rest, a later line over an earlier one");
    contains("prompts/judge.md", "a question or a remark is no item");
    // The stop at a commit lets the branch and the checks run first (guards/commit.cpp), so one
    // call does it all; tools_bash_test.cpp runs this very line.
    contains("prompts/system.md",
             "`git switch -c <branch> && git add <paths> && git commit -m '…' "
             "-- <paths> && git push`");
    // Without a remote, three finished runs of three left their work uncommitted, though the
    // README and the guide promise a commit.
    contains("prompts/commands/goal.md", "none → committed on the branch you were on");
    // Beside a remote that is no GitHub, 4 runs of 14 looked for a login, and 3 told the user to
    // fix one; others left the work unpushed (plan 2026/12/23/104).
    contains("prompts/commands/goal.md", "a remote without PRs → pushed, no login hunt, say so");
    contains("prompts/commands/feature.md", "ends at a verified commit on the branch you were on");
    // 19 of 92 turns held nothing but a `todo` call, the last one before the report among them.
    contains("prompts/system.md", "a `todo` update always goes with another call");
    // The size decides the path in terms a model can check, and a planner is sent to the one text
    // that has status.yml's form, which lol parses.
    contains("prompts/commands/goal.md", "you can name the files, about ten or fewer");
    contains("prompts/plan.md", "Load `skill planx` first");
    contains("prompts/commands/planx.md", "in this form, since lol reads and updates it");
}

// A plain line is a message, a command's prompt opens a run (decision 027). The system prompt is
// one for both, so it says how to tell them apart, and what belongs to a run alone is in the
// run's own prompt: no message pays for it, or reads it as an order.
TEST_CASE("embed: the system prompt tells a message from a run", "[embed]") {
    const auto system = lol::embedded::get("prompts/system.md").value_or("");
    for (const auto* rule : {
             "**A run** starts with a command's prompt",
             "after a stop or a summary lol says that its goal still stands",
             "After its report, the next line is a message again",
             "Do what it says, no more, then end your turn",
             "A question → the answer, short, with what it rests on; change nothing",
             "A small edit → the edit, the check that proves it",
             "No scope list, `done_when`, plan or report",
             "No commit, push, PR or merge unless the line or the repo's rules ask",
             "Ask when the answer would change the work",
             "`/goal <it>` works until it is done. Never lecture.",
             // A worktree for a small edit would hide it from the user who asked for it.
             "No PR → edit right here, where the user looks",
         }) {
        INFO(rule);
        CHECK(system.contains(rule));
    }
    for (const auto* of_a_run : {"Deliver the whole ask",
                                 "The user leaves once you start",
                                 "Record them with `done_when`",
                                 "Never end on a question",
                                 "a cap or a crash keeps only commits",
                                 "Changed:"}) {
        INFO(of_a_run);
        CHECK_FALSE(system.contains(of_a_run));
        CHECK(lol::embedded::get("prompts/commands/goal.md").value_or("").contains(of_a_run));
    }
    // The headings by which it knows a run.
    for (const auto* name : {"goal", "feature", "planx", "init"}) {
        INFO(name);
        const auto prompt =
            lol::embedded::get(std::format("prompts/commands/{}.md", name)).value_or("");
        CHECK(prompt.starts_with(std::format("# /{}\n", name)));
        CHECK(system.contains(std::format("`# /{}`", name)));
    }
}

// What lol adds to a report as "not stated" is what the prompt must ask for (agent/report.cpp).
TEST_CASE("embed: the report shape holds every section lol looks for", "[embed]") {
    const auto report_of = [](std::string_view path) {
        const auto text = lol::embedded::get(path).value_or("");
        const auto at = text.find("\n## The report\n");
        return at == std::string_view::npos ? std::string_view{} : text.substr(at);
    };
    const auto report = report_of("prompts/commands/goal.md");
    const auto from = report.find("```\n<one line: what is now true for the user");
    REQUIRE(from != std::string_view::npos);
    const auto shape = report.substr(from, report.find("\n```\n", from) - from);
    CHECK(lol::agent::is_final_report(shape));
    CHECK(lol::agent::missing_report_sections(shape).empty());
    // /feature never sees /goal's prompt: the same section, word for word.
    CHECK(report_of("prompts/commands/feature.md") == report);
    const auto init = lol::embedded::get("prompts/commands/init.md").value_or("");
    CHECK(lol::agent::missing_report_sections(init.substr(init.rfind("\n## Both\n"))).empty());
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

// One line per skill goes into every request of main and of every subagent: a description says
// what it is and when to load it, no list of synonyms.
TEST_CASE("embed: the skill descriptions stay within their size budget", "[embed]") {
    std::size_t bytes = 0;
    for (const auto& entry : lol::embedded::all()) {
        const std::string_view text = entry.content;
        if (!entry.path.starts_with("skills/")) {
            continue;
        }
        INFO(entry.path);
        const auto at = text.find("\ndescription: ");
        REQUIRE(at != std::string_view::npos);
        bytes += text.find('\n', at + 1) - at;
    }
    CHECK(bytes <= 1'650);
}

// The system prompt goes with every request, a message's too: a new rule replaces a weaker one, it
// is not added on top, and one that only a run needs goes into the run's prompt, sent once.
TEST_CASE("embed: the system prompt and the prompt of a run stay within their size budgets",
          "[embed]") {
    CHECK(lol::embedded::get("prompts/system.md").value_or("").size() <= 13'100);
    CHECK(lol::embedded::get("prompts/commands/goal.md").value_or("").size() <= 4'800);
}
