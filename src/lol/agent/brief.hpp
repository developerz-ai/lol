#pragma once

#include "lol/agent/imports.hpp"
#include "lol/prompt/render.hpp"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What a new agent reads before it does anything: its system prompt (prompts/subagent.md with its
// own facts), and behind main's words what the run learned before it came. Text in, text out: the
// hive (subagents.hpp) knows the facts.
namespace lol::agent {

// The skills a member is offered: main's, less lol's own workflows that spawn agents, own git or
// talk to the user, which its prompt forbids. A repo's skill of such a name stays, and so does
// `planx` for a planner, whose brief loads it.
[[nodiscard]] std::string member_skills(std::span<const imports::SkillDef> skills, bool plans);

// One agent's facts for prompts/subagent.md. Views: the caller keeps the strings for the call.
struct BriefFacts {
    std::string_view role{};
    std::string_view why{};    // main's; empty: it infers one, and says so
    std::string_view files{};  // files_owned as main named them, `a/**, b.cpp`; empty = none
    std::string_view shared{}; // what of them stays with others; the roster may only sum those up
    bool read_only = false;
    std::string_view roster{};
    std::string_view worktree{};     // its name; empty = the checkout
    std::string_view worktree_dir{}; // from the repo root
    std::string_view cwd{};
    std::string_view environment{};
    std::string_view instructions{};
    std::string_view skills{};
};

[[nodiscard]] std::expected<std::string, prompt::RenderError>
render_brief(std::string_view brief_template, const BriefFacts& facts);

// What the agents of a run wrote down for those after them, as its plan keeps it (`works` and
// `tried_failed` in status.yml): oldest first, as they are appended.
struct Learned {
    std::filesystem::path from{}; // that file, absolute
    std::vector<std::string> works{};
    std::vector<std::string> tried_failed{};
};

// All of the block below, its heading too: it is sent again with each of the worker's steps.
inline constexpr std::size_t kLearnedBytes = 2048;

// `learned` for the end of a worker's first message, or empty when there is nothing in it. Newest
// first, an item for each entry; what does not fit is left out whole, and counted. The file is
// named from `cwd`, the worker's, only when it lies below: a worktree has a copy of its own at the
// path the checkout has it, as its branch began.
[[nodiscard]] std::string learned_block(const Learned& learned, const std::filesystem::path& cwd);

} // namespace lol::agent
