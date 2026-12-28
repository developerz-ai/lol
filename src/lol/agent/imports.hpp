#pragma once

#include "lol/prompt/library.hpp"
#include "lol/tools/watch.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What lol loads from a repo set up for any agent (docs/idea/08 § Auto-detect). Detection is by
// file presence; the ecosystems are rows in the tables in imports.cpp, not code paths.
namespace lol::agent::imports {

struct Roots {
    std::filesystem::path git_root; // == cwd outside a repo
    std::filesystem::path cwd;
    std::filesystem::path home; // user-level files; empty = none
};

// Walks up from `cwd` to the nearest dir holding `.git` (a dir, or a file for worktrees).
[[nodiscard]] Roots find_roots(const std::filesystem::path& cwd, const std::filesystem::path& home);

inline constexpr std::size_t kInstructionBudget = std::size_t{32} * 1024;
inline constexpr std::size_t kMaxInlineFile = std::size_t{512} * 1024;

struct Instruction {
    std::string path; // absolute; shown to the model so it can say which rule it followed
    std::string ecosystem;
    std::string body;             // after paragraph dedup
    std::filesystem::path root{}; // the tree discovery accepted it under: the repo, or home
};

struct Listed {
    std::string path;
    std::string why; // "over the 32 KB budget", "612 KB, too large to inline", a rule description
    // What the user can do about a file that nobody reads. Empty: nothing is lost, the model reads
    // it itself or needs not to.
    std::string fix{};
};

// A rule that applies only to matching paths (Cursor `globs`, Copilot `applyTo`).
struct ScopedRule {
    std::string path;
    std::string ecosystem;
    std::filesystem::path base; // globs are relative to this dir
    std::vector<std::string> globs;
    std::string body;
};

// Project + user instructions: the always-on part for the system prompt, and the lazy part
// (subdirectory files, glob-scoped rules) injected the first time a tool touches a path.
class InstructionSet {
public:
    [[nodiscard]] static InstructionSet discover(const Roots& roots);

    [[nodiscard]] std::span<const Instruction> always() const { return always_; }

    [[nodiscard]] std::span<const Listed> listed() const { return listed_; }

    [[nodiscard]] std::span<const ScopedRule> scoped() const { return scoped_; }

    // Files a config names as instructions (aider's `read:`, opencode's literal entries), there
    // or not: one that appears later is a change.
    [[nodiscard]] std::span<const std::filesystem::path> declared() const { return declared_; }

    // The dirs a config's globs (opencode's `guides/*.md`) search, to their depth: a first match
    // that appears later changes one of them.
    [[nodiscard]] std::span<const tools::Watched> glob_roots() const { return glob_roots_; }

    // `<instructions path="…">…</instructions>` blocks, then the listed files.
    [[nodiscard]] std::string render() const;

    // Instructions that apply to `path` and were not shown yet, rendered as blocks. Each file
    // and each scoped rule is returned at most once per session.
    [[nodiscard]] std::vector<std::string> on_touch(const std::filesystem::path& path);

private:
    struct Loaded;
    void load_dir(const std::filesystem::path& dir, std::vector<Loaded>& out);
    // `root`: the tree `file` was found for (the repo, or home for user files); a file that
    // resolves outside it is listed, never read. `scope`: the dir whose scan found it (the repo
    // root for `.claude/CLAUDE.md`), which decides its budget priority.
    void load_file(const std::filesystem::path& file,
                   std::string_view ecosystem,
                   const std::filesystem::path& root,
                   const std::filesystem::path& scope,
                   std::vector<Loaded>& out);

    Roots roots_;
    std::vector<Instruction> always_;
    std::vector<Listed> listed_;
    std::vector<ScopedRule> scoped_;
    std::vector<bool> scoped_shown_;
    std::vector<std::filesystem::path> declared_;
    std::vector<tools::Watched> glob_roots_;
    std::set<std::filesystem::path> scanned_dirs_;
    std::set<std::filesystem::path> seen_paths_; // canonical paths already loaded
    std::set<std::uint64_t> seen_paragraphs_;
};

// What each discovery reads, for a tools::FileWatch (08 § When a change takes effect): the files
// and dirs of the tables in imports.cpp, under the roots, whether they exist yet or not. A dir's
// depth is the depth discovery reads it to.
[[nodiscard]] std::vector<tools::Watched> instruction_paths(const Roots& roots,
                                                            const InstructionSet& set);
// Of those, what `set` names: the files it loaded, and what a config imports.
[[nodiscard]] std::vector<tools::Watched> found_instructions(const Roots& roots,
                                                             const InstructionSet& set);
// The instruction files alone, never a config that names some (opencode.json, .aider.conf.yml):
// the only ones whose text goes to the model as an edit reminder. The files a config imports are
// instructions too (their text is in the prompt): `set`'s loaded and declared files are in it.
[[nodiscard]] std::vector<tools::Watched> instruction_files(const Roots& roots,
                                                            const InstructionSet& set);
[[nodiscard]] std::vector<tools::Watched> command_paths(const Roots& roots);
[[nodiscard]] std::vector<tools::Watched> role_paths(const Roots& roots);
[[nodiscard]] std::vector<tools::Watched> skill_paths(const Roots& roots);

// The instruction files as a run found them, and their edits while it runs: each edit reaches the
// model as a reminder, while the system prompt keeps the text it was sent with (the cached prefix).
class InstructionEdits {
public:
    struct Edit {
        std::string path;
        std::string reminder;
        // The file's text now, when the reminder has it: not of one that is gone, or left to read.
        std::optional<std::string> text{};
    };

    InstructionEdits() = default;

    InstructionEdits(const Roots& roots, const InstructionSet& set);

    // One reminder per path that changed since the last call: a file's new text (over the 32 KB
    // budget: its size, to read), or that it is gone. None for a file written anew with the text
    // the model has: a branch left and come back to, a formatter.
    [[nodiscard]] std::vector<Edit> reminders();

    // Stamp, then read: the files of a discovery after the stamps, exactly, and what they say. One
    // it kept keeps its stamp; one it added has no baseline, so it is reminded at the next look;
    // one it dropped (a file a config no longer imports) is never reminded.
    void use(const InstructionSet& set);

private:
    void shows(const InstructionSet& set);

    Roots roots_;
    tools::FileWatch watch_;

    struct Shown {
        std::string path;
        std::uint64_t text = 0; // its hash; 0: the model has no text of it
    };

    std::vector<Shown> shown_;
};

struct CommandDef {
    enum class Syntax { markdown, gemini_toml };

    std::string name; // `dir:name` for nested files
    std::string description;
    std::string argument_hint;
    std::string model;
    std::string agent;
    std::string body;
    std::string path;
    Syntax syntax = Syntax::markdown;
    bool project = false;
};

struct CommandCatalog {
    std::vector<CommandDef> commands;
    std::vector<CommandDef> shadowed; // lost a name clash; `/commands` lists them
    std::vector<Listed> problems;     // unparseable files, with the reason

    [[nodiscard]] const CommandDef* find(std::string_view name) const;
};

[[nodiscard]] CommandCatalog discover_commands(const Roots& roots);

inline constexpr std::size_t kRoleName = 64;

// A subagent role definition (`.claude/agents/*.md` and friends).
struct RoleDef {
    std::string name; // one line, at most kRoleName bytes: main reads it, and types it
    std::string description;
    std::string model;              // a lol ref; unknown vendor ids fall back to the staff's worker
    std::vector<std::string> tools; // narrows the role's tool set; empty = the role default
    std::string body;
    std::string path;
};

struct RoleCatalog {
    std::vector<RoleDef> roles;
    std::vector<Listed> problems;

    [[nodiscard]] const RoleDef* find(std::string_view name) const;
};

[[nodiscard]] RoleCatalog discover_roles(const Roots& roots);

// One line per role, `- name: the first sentence of its description`, for main's prompt; those that
// fit kRoleIndexBytes, then how many more there are and where: a repo can have hundreds. Empty
// without roles.
inline constexpr std::size_t kRoleIndexBytes = 4096;
[[nodiscard]] std::string render_role_index(std::span<const RoleDef> roles);

struct SkillDef {
    std::string name;
    std::string description;
    std::string path; // SKILL.md path, or the embedded `skills/<name>/SKILL.md` key
    bool builtin = false;
};

struct SkillCatalog {
    std::vector<SkillDef> skills;
    std::vector<Listed> problems;

    [[nodiscard]] const SkillDef* find(std::string_view name) const;
};

// Project > user > built-in for the same name.
[[nodiscard]] SkillCatalog discover_skills(const Roots& roots, const prompt::Library& builtins);

// One line per skill: `- name: description`.
[[nodiscard]] std::string render_skill_index(std::span<const SkillDef> skills);

// lol's own MCP configs (`.mcp.json`, `~/.lol/mcp.json`): what the prompt says of them. The
// servers themselves, of every agent's config, are tools/mcp/config.hpp's.
struct McpConfig {
    std::vector<Listed> problems;
    std::vector<std::string> sources; // the files there are, for the re-stat on each turn
};

[[nodiscard]] McpConfig discover_mcp(const Roots& roots);

} // namespace lol::agent::imports
