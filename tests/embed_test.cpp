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
    "task",        "todo",   "why"};

void contains(std::string_view path, std::string_view needle) {
    INFO(path);
    INFO(needle);
    CHECK(lol::embedded::get(path).value_or("").find(needle) != std::string_view::npos);
}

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
    contains("prompts/system.md", "Never ask a clarifying question");
    contains("prompts/system.md", "Deliver the whole ask");
    contains("prompts/system.md", "`git rev-parse --git-path info/exclude`");
    contains("prompts/system.md", "never a `.gitignore` diff");
    contains("prompts/system.md", "Assumed:");
    // The owner's own words.
    contains("prompts/system.md",
             "You are lol, an ELITE autonomous proactive software engineer working for the user");
    contains("prompts/system.md", "Never ask for approval or confirmation");
    contains("prompts/commands/feature.md", "Record it with `done_when`");
    contains("prompts/commands/planx.md", "**Scope** (in / out / assumptions)");
    contains("prompts/judge.md", "delivering one slice of it is `not_met`");
    contains("prompts/compact.md", "## Slices");
    contains("prompts/subagent.md", "Status:     done | partial | blocked");
    contains("skills/hygiene/SKILL.md", "`git rev-parse --git-path info/exclude`");
    contains("prompts/compact.md", "`<redacted>`");
    contains("skills/pr-land/SKILL.md", "Never `admin: true` by default");
}

// The prompts ask the model to aim high and trust its ability. These are the limits of that:
// results are claimed from evidence only, the judge is strict, and a missing piece is said early.
TEST_CASE("embed: confidence stops at results: evidence, the strict judge, honest gaps",
          "[embed]") {
    contains("prompts/system.md", "never for results: what you report comes from a tool result");
    contains("prompts/system.md", "proven by a tool result from this run");
    contains("prompts/system.md", "never ask for a secret's value");
    contains("prompts/system.md", "Deferred:");
    contains("prompts/system.md", "The opposite failure is scope creep");
    contains("prompts/judge.md", "An item is met only when the evidence contains a tool result");
    contains("prompts/judge.md", "If it covers only part of the goal");
    contains("prompts/judge.md", "A question to the user in the final message is not a valid stop");
    contains("prompts/judge.md", "Be strict and brief.");
    contains("prompts/subagent.md", "what each attempt proved");
    // system.md leaves these out of the briefs because the wrapper puts them in every one.
    contains("prompts/subagent.md", "No git commands, no spawning agents");
    contains("prompts/subagent.md", "at concurrency 1");
    contains("prompts/subagent.md", "Never edit outside your file set");
    contains("prompts/system.md", "Take it all the way yourself.");
    contains("prompts/system.md", "the first slice builds the smallest real gate");
    contains("prompts/commands/init.md", "CI runs it on every PR");
    contains("prompts/commands/feature.md", "never installed on your own");
    contains("skills/hygiene/SKILL.md", "Anything this run didn't make is the user's");
    contains("prompts/system.md", "as clean as you found it");
    contains("prompts/commands/feature.md", "as clean as you found it");
}

// Foresight is behaviour with limits: proportional, and only real problems reach the report.
TEST_CASE("embed: the prompts look for the problem before it appears", "[embed]") {
    contains("prompts/system.md",
             "in proportion to the task. Before building, ask what will break");
    contains("prompts/system.md", "Prefer the design in which the problem can't occur");
    contains("prompts/system.md", "Follow it to its cause now if it bears on the goal");
    contains("prompts/commands/planx.md", "Risks lists only what is real here");
    contains("prompts/commands/feature.md", "Fix what you can make fail.");
    contains("skills/review/SKILL.md", "callers and readers outside the diff");
}

// Sent with every request of every run: a new rule replaces a weaker one, it is not added on top.
// 15,600 bytes is the size of the v0.1.0 prompt, about 3,650 tokens.
TEST_CASE("embed: the system prompt stays within its size budget", "[embed]") {
    CHECK(lol::embedded::get("prompts/system.md").value_or("").size() <= 15'600);
}
