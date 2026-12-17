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
    contains("skills/pr-land/SKILL.md", "Review it yourself: `task {role:\"review\"}`");
    // The owner's own words.
    contains("prompts/system.md",
             "You are lol, an ELITE autonomous proactive software engineer working for the user");
    // `ask` is missing in -p, --json and subagents: every mention holds without the tool too.
    contains("prompts/system.md", "one `ask` call, when you have that tool");
    contains("prompts/commands/planx.md", "one `ask` call, when you have that tool");
    contains("prompts/commands/feature.md", "one `ask` when you have that tool");
    contains("prompts/system.md", "The one `ask` comes before the first change");
    contains("prompts/system.md", "never ask for a secret's value");
    // Measured (evals/results/2026-12-17-early-readiness.md): with this proof, in an arm that also
    // carried a second item, a cheap model named the missing key before its first edit in 8 of
    // 10 tries (4 of 12 without); a probable effect, none on glm-5.1.
    contains("prompts/system.md", "each with the command whose output showed it is there");
    contains("prompts/subagent.md", "Never ask a question");
    // system.md leaves these out of the briefs because the wrapper puts them in every one.
    contains("prompts/subagent.md", "No git commands, no spawning agents");
    contains("prompts/subagent.md", "at concurrency 1");
    contains("prompts/subagent.md", "stop and report the collision");
}

// Sent with every request of every run: a new rule replaces a weaker one, it is not added on top.
TEST_CASE("embed: the system prompt stays within its size budget", "[embed]") {
    CHECK(lol::embedded::get("prompts/system.md").value_or("").size() <= 15'600);
}
