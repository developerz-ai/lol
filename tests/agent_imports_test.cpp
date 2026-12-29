// Context-assembly golden tests, one fixture repo per ecosystem, built in a temp dir per test
// (a committed fixture cannot hold the `.git` marker or the symlinks these cases need).
#include "lol/agent/imports.hpp"

#include "support/agent_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_vector.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <span>
#include <string>
#include <vector>

namespace {

using namespace lol::agent;
using lol::agent::test::TempDir;
namespace fs = std::filesystem;

struct Repo {
    TempDir dir;
    TempDir home;

    Repo() { fs::create_directories(dir.path() / ".git"); }

    imports::Roots roots(const fs::path& sub = {}) const {
        auto cwd = sub.empty() ? dir.path() : dir.path() / sub;
        fs::create_directories(cwd);
        return imports::find_roots(cwd, home.path());
    }
};

std::vector<std::string> sources(const imports::InstructionSet& set, const fs::path& root) {
    std::vector<std::string> out;
    for (const auto& i : set.always()) {
        out.push_back(fs::path(i.path).lexically_relative(root).generic_string());
    }
    return out;
}

bool listed(const imports::InstructionSet& set, std::string_view suffix) {
    return std::ranges::any_of(set.listed(),
                               [&](const imports::Listed& l) { return l.path.ends_with(suffix); });
}

} // namespace

TEST_CASE("imports: a dir with no agent files loads nothing", "[agent][imports]") {
    Repo r;
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(set.always().empty());
    CHECK(set.render().empty());
}

TEST_CASE("imports: roots walk up to the .git dir", "[agent][imports]") {
    Repo r;
    auto roots = r.roots("a/b");
    CHECK(roots.git_root == r.dir.path());
    CHECK(roots.cwd == r.dir.path() / "a/b");
}

TEST_CASE("imports: claude code repo", "[agent][imports]") {
    Repo r;
    r.dir.write("CLAUDE.md", "Use bin/check.");
    r.dir.write("CLAUDE.local.md", "Local note.");
    r.dir.write(".claude/CLAUDE.md", "Nested claude.");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(sources(set, r.dir.path()) ==
          std::vector<std::string>{"CLAUDE.md", "CLAUDE.local.md", ".claude/CLAUDE.md"});
    CHECK(set.render().find("<instructions path=\"" + (r.dir.path() / "CLAUDE.md").string() +
                            "\">\nUse bin/check.") != std::string::npos);
}

TEST_CASE("imports: codex repo, AGENTS.override.md before AGENTS.md", "[agent][imports]") {
    Repo r;
    r.dir.write("AGENTS.md", "Base rules.");
    r.dir.write("AGENTS.override.md", "Override rules.");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(sources(set, r.dir.path()) ==
          std::vector<std::string>{"AGENTS.override.md", "AGENTS.md"});
}

TEST_CASE("imports: AGENTS.md -> CLAUDE.md symlink loads once", "[agent][imports]") {
    Repo r;
    r.dir.write("CLAUDE.md", "One file.");
    fs::create_symlink("CLAUDE.md", r.dir.path() / "AGENTS.md");
    auto set = imports::InstructionSet::discover(r.roots());
    REQUIRE(set.always().size() == 1);
    CHECK(set.always()[0].path.ends_with("AGENTS.md")); // table order: the AGENTS family first
}

TEST_CASE("imports: instruction files resolving outside the repo are listed, never read",
          "[agent][imports]") {
    Repo r;
    TempDir outside;
    outside.write("private.md", "PRIVATE KEY MATERIAL");
    fs::create_symlink(outside.path() / "private.md", r.dir.path() / "AGENTS.md");
    r.dir.write(".aider.conf.yml",
                "read:\n  - ../" + outside.path().filename().string() + "/private.md\n");
    r.dir.write("opencode.json",
                "{\"instructions\": [\"" + (outside.path() / "private.md").string() + "\"]}");
    fs::create_directories(r.dir.path() / ".cursor/rules");
    outside.write("rule.mdc", "---\nalwaysApply: true\n---\nPRIVATE RULE");
    fs::create_symlink(outside.path() / "rule.mdc", r.dir.path() / ".cursor/rules/rule.mdc");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(set.always().empty());
    CHECK(set.render().find("PRIVATE") == std::string::npos);
    REQUIRE(listed(set, "AGENTS.md"));
    CHECK(listed(set, "rule.mdc"));
    CHECK(std::ranges::all_of(set.listed(), [](const imports::Listed& l) {
        return l.why.find("resolves outside") != std::string::npos;
    }));
}

TEST_CASE("imports: two copies of one file load once", "[agent][imports]") {
    Repo r;
    r.dir.write("CLAUDE.md", "Same text.");
    r.dir.write("GEMINI.md", "Same text.");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(sources(set, r.dir.path()) == std::vector<std::string>{"CLAUDE.md"});
}

TEST_CASE("imports: opencode repo, instructions from opencode.jsonc", "[agent][imports]") {
    Repo r;
    r.dir.write("opencode.jsonc",
                "{\n // comment\n \"instructions\": [\"docs/rules.md\", \"guides/*.md\",],\n}");
    r.dir.write("docs/rules.md", "Rule A.");
    r.dir.write("guides/a.md", "Guide A.");
    r.dir.write("guides/b.md", "Guide B.");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(sources(set, r.dir.path()) ==
          std::vector<std::string>{"docs/rules.md", "guides/a.md", "guides/b.md"});
}

TEST_CASE("imports: a broken opencode.json is reported, not dropped", "[agent][imports]") {
    Repo r;
    r.dir.write("opencode.json", "{ nope");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(listed(set, "opencode.json"));
}

TEST_CASE("imports: gemini, qwen, crush, windsurf, kiro, junie repos", "[agent][imports]") {
    Repo r;
    r.dir.write("GEMINI.md", "g");
    r.dir.write("QWEN.md", "q");
    r.dir.write("CRUSH.md", "c");
    r.dir.write(".windsurfrules", "w1");
    r.dir.write(".windsurf/rules/b.md", "w2");
    r.dir.write(".kiro/steering/tech.md", "k");
    r.dir.write(".junie/guidelines.md", "j");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(sources(set, r.dir.path()) == std::vector<std::string>{"GEMINI.md",
                                                                 "QWEN.md",
                                                                 "CRUSH.md",
                                                                 ".windsurfrules",
                                                                 ".windsurf/rules/b.md",
                                                                 ".kiro/steering/tech.md",
                                                                 ".junie/guidelines.md"});
}

TEST_CASE("imports: cline rules as a file and as a dir, roo rules", "[agent][imports]") {
    Repo file_repo;
    file_repo.dir.write(".clinerules", "cline file");
    CHECK(sources(imports::InstructionSet::discover(file_repo.roots()), file_repo.dir.path()) ==
          std::vector<std::string>{".clinerules"});

    Repo dir_repo;
    dir_repo.dir.write(".clinerules/01-a.md", "a");
    dir_repo.dir.write(".clinerules/02-b.md", "b");
    dir_repo.dir.write(".roo/rules/x.md", "roo");
    CHECK(
        sources(imports::InstructionSet::discover(dir_repo.roots()), dir_repo.dir.path()) ==
        std::vector<std::string>{".clinerules/01-a.md", ".clinerules/02-b.md", ".roo/rules/x.md"});
}

TEST_CASE("imports: aider CONVENTIONS.md and read: files", "[agent][imports]") {
    Repo r;
    r.dir.write("CONVENTIONS.md", "conv");
    r.dir.write(".aider.conf.yml", "model: x\nread:\n  - STYLE.md\n  - missing.md\n");
    r.dir.write("STYLE.md", "style");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(sources(set, r.dir.path()) == std::vector<std::string>{"CONVENTIONS.md", "STYLE.md"});
}

TEST_CASE("imports: a glob of instruction files never reaches into another worktree",
          "[agent][imports]") {
    Repo r;
    r.dir.write("opencode.json", R"({"instructions": ["**/STYLE.md"]})");
    r.dir.write("docs/STYLE.md", "Ours.");
    // Failure first: lol -w's checkout of another branch had its STYLE.md loaded too.
    r.dir.write(".claude/worktrees/other/docs/STYLE.md", "Another branch's.");
    const auto set = imports::InstructionSet::discover(r.roots());
    CHECK(set.render().find("Ours.") != std::string::npos);
    CHECK(set.render().find("Another branch's.") == std::string::npos);
}

TEST_CASE("imports: the skills index names the built-in commands a skill does not shadow",
          "[agent][imports]") {
    // Failure first: `skill {name: "planx"}` loads, but no index said so.
    const auto empty = imports::render_skill_index({});
    CHECK(empty.contains("- planx: "));
    CHECK(empty.contains("- feature: "));
    const std::vector<imports::SkillDef> own{
        {.name = "planx", .description = "our own planx", .path = "x", .builtin = false}};
    const auto shadowed = imports::render_skill_index(own);
    CHECK(shadowed.starts_with("- planx: our own planx\n"));
    CHECK(shadowed.find("- planx: ", 1) == std::string::npos);
}

TEST_CASE("imports: cursor rules, always / globs / description", "[agent][imports]") {
    Repo r;
    r.dir.write(".cursorrules", "legacy");
    r.dir.write(".cursor/rules/always.mdc", "---\nalwaysApply: true\n---\nAlways on.");
    r.dir.write(".cursor/rules/ts.mdc",
                "---\nglobs: src/**/*.ts\nalwaysApply: false\n---\nTS rule.");
    r.dir.write(".cursor/rules/manual.mdc", "---\ndescription: Release checklist\n---\nSteps.");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(sources(set, r.dir.path()) ==
          std::vector<std::string>{".cursorrules", ".cursor/rules/always.mdc"});
    REQUIRE(set.scoped().size() == 1);
    CHECK(set.scoped()[0].body == "TS rule.");
    REQUIRE(listed(set, "manual.mdc"));
    CHECK(set.render().find("Release checklist") != std::string::npos);

    CHECK(set.on_touch(r.dir.path() / "README.md").empty());
    auto hit = set.on_touch(r.dir.path() / "src/app/main.ts");
    REQUIRE(hit.size() == 1);
    CHECK(hit[0].find("TS rule.") != std::string::npos);
    CHECK(set.on_touch(r.dir.path() / "src/other.ts").empty()); // once per session
}

TEST_CASE("imports: a rule glob past 256 brace alternatives is dropped and said, never matched",
          "[agent][imports]") {
    Repo r;
    std::string groups;
    for (int i = 0; i < 40; ++i) {
        groups += "{a,b}";
    }
    // Failure first: each touched file tried 2^40 spellings.
    r.dir.write(".cursor/rules/x.mdc", "---\nglobs: " + groups + ", src/**/*.go\n---\nGo rule.");
    r.dir.write(".github/instructions/y.instructions.md",
                "---\napplyTo: \"" + groups + "\"\n---\nNowhere.");
    auto set = imports::InstructionSet::discover(r.roots());
    REQUIRE(set.scoped().size() == 1);
    CHECK(listed(set, "x.mdc"));
    CHECK(listed(set, "y.instructions.md"));
    CHECK(set.render().find("more than 256 {a,b} alternatives") != std::string::npos);
    CHECK(set.on_touch(r.dir.path() / "src/a/b.cpp").empty());
    const auto hit = set.on_touch(r.dir.path() / "src/main.go");
    REQUIRE(hit.size() == 1);
    CHECK(hit[0].find("Go rule.") != std::string::npos);
    CHECK(set.render().find("Nowhere.") == std::string::npos);
}

TEST_CASE("imports: copilot instructions and applyTo", "[agent][imports]") {
    Repo r;
    r.dir.write(".github/copilot-instructions.md", "copilot");
    r.dir.write(".github/instructions/all.instructions.md",
                "---\napplyTo: \"**\"\n---\nEverywhere.");
    r.dir.write(".github/instructions/py.instructions.md",
                "---\napplyTo: \"**/*.py\"\n---\nPython.");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(sources(set, r.dir.path()) ==
          std::vector<std::string>{".github/copilot-instructions.md",
                                   ".github/instructions/all.instructions.md"});
    auto hit = set.on_touch("tool/x.py");
    REQUIRE(hit.size() == 1);
    CHECK(hit[0].find("Python.") != std::string::npos);
}

TEST_CASE("imports: copilot applyTo keeps brace globs whole", "[agent][imports]") {
    Repo r;
    r.dir.write(".github/instructions/ts.instructions.md",
                "---\napplyTo: \"**/*.{ts,tsx}\"\n---\nTypeScript.");
    auto set = imports::InstructionSet::discover(r.roots());
    REQUIRE(set.scoped().size() == 1);
    CHECK(set.scoped()[0].globs == std::vector<std::string>{"**/*.{ts,tsx}"});
    auto hit = set.on_touch("src/main.ts");
    REQUIRE(hit.size() == 1);
    CHECK(hit[0].find("TypeScript.") != std::string::npos);
}

TEST_CASE("imports: always-on cursor and copilot rules over 512 KB are listed, not read",
          "[agent][imports]") {
    Repo r;
    const std::string big(imports::kMaxInlineFile + 1, 'x');
    r.dir.write(".cursor/rules/huge.mdc", "---\nalwaysApply: true\n---\n" + big);
    r.dir.write(".github/instructions/huge.instructions.md", "---\napplyTo: \"**\"\n---\n" + big);
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(set.always().empty());
    CHECK(listed(set, "huge.mdc"));
    CHECK(listed(set, "huge.instructions.md"));
}

TEST_CASE("imports: a scoped rule applies only below the dir it was found in", "[agent][imports]") {
    Repo r;
    r.dir.write("pkg/a/.cursor/rules/py.mdc", "---\nglobs: \"**/*.py\"\n---\nA python.");
    r.dir.write("pkg/b/main.py", "");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(set.on_touch("pkg/a/notes.txt").empty()); // discovers pkg/a's rule, no match
    CHECK(set.on_touch("pkg/b/main.py").empty());
    auto hit = set.on_touch("pkg/a/x/tool.py");
    REQUIRE(hit.size() == 1);
    CHECK(hit[0].find("A python.") != std::string::npos);
}

TEST_CASE("imports: git root down to cwd, deepest last", "[agent][imports]") {
    Repo r;
    r.dir.write("AGENTS.md", "root");
    r.dir.write("pkg/AGENTS.md", "pkg");
    r.dir.write("pkg/app/CLAUDE.md", "app");
    r.dir.write("other/AGENTS.md", "sibling");
    auto set = imports::InstructionSet::discover(r.roots("pkg/app"));
    CHECK(sources(set, r.dir.path()) ==
          std::vector<std::string>{"AGENTS.md", "pkg/AGENTS.md", "pkg/app/CLAUDE.md"});
}

TEST_CASE("imports: subdirectory files load lazily on first touch", "[agent][imports]") {
    Repo r;
    r.dir.write("AGENTS.md", "root");
    r.dir.write("src/net/AGENTS.md", "net rules");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(sources(set, r.dir.path()) == std::vector<std::string>{"AGENTS.md"});
    auto hit = set.on_touch("src/net/client.cpp");
    REQUIRE(hit.size() == 1);
    CHECK(hit[0].find("net rules") != std::string::npos);
    CHECK(set.on_touch("src/net/other.cpp").empty());
    CHECK(set.on_touch("/elsewhere/file").empty());
}

TEST_CASE("imports: user level loads first and dedups with the repo", "[agent][imports]") {
    Repo r;
    r.home.write(".claude/CLAUDE.md", "Personal rule.\n\nShared rule.");
    r.home.write(".codex/AGENTS.md", "Codex personal.");
    r.dir.write("CLAUDE.md", "Shared rule.\n\nRepo rule.");
    auto set = imports::InstructionSet::discover(r.roots());
    REQUIRE(set.always().size() == 3);
    CHECK(set.always()[0].body == "Personal rule.\n\nShared rule.");
    CHECK(set.always()[2].body == "Repo rule."); // the copy-pasted paragraph costs tokens once
}

TEST_CASE("imports: mixed repo loads every ecosystem, repeated paragraphs once",
          "[agent][imports]") {
    Repo r;
    const std::string shared = "Never push to main.\n\nRun   the gate\nbefore a PR.";
    r.dir.write("CLAUDE.md", shared + "\n\nClaude only.");
    r.dir.write("AGENTS.md", "Agents only.\n\nNever push to main.");
    r.dir.write(".cursorrules", "Run the gate before a PR.\n\nCursor only.");
    r.dir.write("GEMINI.md", "Gemini only.");
    auto set = imports::InstructionSet::discover(r.roots());
    auto rendered = set.render();
    CHECK(sources(set, r.dir.path()) ==
          std::vector<std::string>{"AGENTS.md", "CLAUDE.md", "GEMINI.md", ".cursorrules"});
    auto count = [&](std::string_view s) {
        std::size_t n = 0;
        for (auto p = rendered.find(s); p != std::string::npos; p = rendered.find(s, p + 1)) {
            ++n;
        }
        return n;
    };
    CHECK(count("Never push to main.") == 1);
    CHECK(count("before a PR.") == 1);
    CHECK(count("Cursor only.") == 1);
}

TEST_CASE("imports: over the 32 KB budget, root and nearest stay whole, others listed",
          "[agent][imports]") {
    Repo r;
    std::string big(std::size_t{13} * 1024, 'r');
    r.dir.write("AGENTS.md", "root " + big);
    r.dir.write("a/AGENTS.md", "middle " + big);
    r.dir.write("a/b/AGENTS.md", "nearest " + big);
    r.home.write(".lol/AGENTS.md", "user " + std::string(2048, 'u'));
    auto set = imports::InstructionSet::discover(r.roots("a/b"));
    CHECK(sources(set, r.dir.path()) == std::vector<std::string>{"AGENTS.md", "a/b/AGENTS.md"});
    CHECK(listed(set, "a/AGENTS.md"));
    CHECK(listed(set, ".lol/AGENTS.md"));
}

TEST_CASE("imports: a file listed over budget never strips a paragraph from an inlined one",
          "[agent][imports]") {
    Repo r;
    r.home.write(".lol/AGENTS.md", "Shared paragraph.\n\nuser " + std::string(2048, 'u'));
    r.dir.write("AGENTS.md",
                "Shared paragraph.\n\nroot " + std::string(std::size_t{31} * 1024, 'r'));
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(listed(set, ".lol/AGENTS.md"));
    REQUIRE(set.always().size() == 1);
    CHECK(set.always()[0].body.starts_with("Shared paragraph."));
}

TEST_CASE("imports: a file over 512 KB is listed, never inlined", "[agent][imports]") {
    Repo r;
    r.dir.write("CLAUDE.md", std::string(imports::kMaxInlineFile + 1, 'x'));
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(set.always().empty());
    CHECK(listed(set, "CLAUDE.md"));
}

TEST_CASE("imports: commands from every ecosystem, project beats user, .claude first",
          "[agent][imports]") {
    Repo r;
    r.dir.write(
        ".claude/commands/ship.md",
        "---\ndescription: Ship it\nargument-hint: <pr>\nmodel: opus\n---\nShip $ARGUMENTS");
    r.dir.write(".claude/commands/git/sync.md", "Sync.");
    r.dir.write(".opencode/command/ship.md", "opencode ship");
    r.dir.write(".opencode/command/lint.md", "---\nagent: build\n---\nLint.");
    r.dir.write(".gemini/commands/git/commit.toml",
                "description = \"Commit\"\nprompt = \"\"\"Commit {{args}}\"\"\"\n");
    r.dir.write(".gemini/commands/bad.toml", "prompt = ");
    r.dir.write(".cursor/commands/review.md", "Review it.");
    r.dir.write(".claude/commands/feature.md", "Repo feature.");
    r.dir.write(".claude/commands/status.md", "Repo status.");
    r.dir.write(".github/prompts/explain-code.prompt.md", "Explain ${input:file}.");
    r.home.write(".claude/commands/ship.md", "user ship");
    r.home.write(".codex/prompts/explain.md", "Explain $1");
    auto cat = imports::discover_commands(r.roots());
    const auto* ship = cat.find("ship");
    REQUIRE(ship != nullptr);
    CHECK(ship->description == "Ship it");
    CHECK(ship->argument_hint == "<pr>");
    CHECK(ship->model == "opus");
    CHECK(ship->body == "Ship $ARGUMENTS");
    CHECK(ship->project);
    REQUIRE(cat.find("git:sync") != nullptr);
    REQUIRE(cat.find("lint") != nullptr);
    CHECK(cat.find("lint")->body == "Lint."); // its `agent:` is ignored
    const auto* commit = cat.find("git:commit");
    REQUIRE(commit != nullptr);
    CHECK(commit->syntax == imports::CommandDef::Syntax::gemini_toml);
    CHECK(commit->body == "Commit {{args}}");
    CHECK(commit->description == "Commit");
    CHECK(cat.find("review") != nullptr);
    // lol's own command names stay lol's: the repo's are reached as `/l<name>`, l for local.
    CHECK(cat.find("feature") == nullptr);
    REQUIRE(cat.find("lfeature") != nullptr);
    CHECK(cat.find("lfeature")->body == "Repo feature.");
    CHECK(cat.find("status") == nullptr);
    CHECK(cat.find("lstatus") != nullptr);
    REQUIRE(cat.find("explain-code") != nullptr); // Copilot's `.prompt.md` suffix is not the name
    CHECK(cat.find("explain-code")->body == "Explain ${input:file}.");
    CHECK(cat.find("explain") != nullptr);
    // Three files are named ship; the one above is the only `/ship`, whoever lists the commands.
    CHECK(std::ranges::count(cat.commands, "ship", &imports::CommandDef::name) == 1);
    REQUIRE(cat.problems.size() == 1);
    CHECK(cat.problems[0].path.ends_with("bad.toml"));
}

TEST_CASE("imports: only Copilot's dirs drop `.prompt` and `.agent` from a name",
          "[agent][imports]") {
    Repo r;
    r.dir.write(".claude/commands/release.prompt.md", "Release.");
    r.dir.write(".claude/agents/docs.agent.md", "Docs.");
    r.home.write(".copilot/agents/scribe.agent.md", "Scribe.");
    auto commands = imports::discover_commands(r.roots());
    CHECK(commands.find("release.prompt") != nullptr);
    CHECK(commands.find("release") == nullptr);
    auto roles = imports::discover_roles(r.roots());
    CHECK(roles.find("docs.agent") != nullptr);
    CHECK(roles.find("scribe") != nullptr);
}

TEST_CASE("imports: a real lfeature.md keeps /lfeature; feature.md is then left out",
          "[agent][imports]") {
    Repo r;
    r.dir.write(".claude/commands/feature.md", "Repo feature.");
    r.dir.write(".claude/commands/lfeature.md", "The repo's own lfeature.");
    r.dir.write(".claude/commands/planx.md", "Repo planx.");
    auto cat = imports::discover_commands(r.roots());
    REQUIRE(cat.find("lfeature") != nullptr);
    CHECK(cat.find("lfeature")->body == "The repo's own lfeature.");
    CHECK(cat.find("feature") == nullptr);
    REQUIRE(cat.find("lplanx") != nullptr);
    CHECK(cat.find("lplanx")->body == "Repo planx.");
    CHECK(cat.commands.size() == 2);
}

TEST_CASE("imports: subagent roles with model and tools", "[agent][imports]") {
    Repo r;
    r.dir.write(".claude/agents/reviewer.md",
                "---\nname: reviewer\ndescription: Reviews diffs\nmodel: sonnet\ntools: read, "
                "grep\n---\nYou review.");
    r.dir.write(".opencode/agent/reviewer.md", "---\nname: reviewer\n---\nshadowed");
    r.dir.write(".gemini/agents/docs.md", "Docs writer.");
    r.dir.write(".cursor/agents/tester.md", "---\ndescription: Writes tests\n---\nYou test.");
    r.dir.write(".github/agents/triage.agent.md", "Triage issues.");
    r.home.write(".copilot/agents/scribe.md", "Scribe.");
    auto cat = imports::discover_roles(r.roots());
    REQUIRE(cat.roles.size() == 5);
    CHECK(cat.find("tester") != nullptr);
    CHECK(cat.find("triage") != nullptr); // Copilot's `.agent.md` suffix is not the name
    CHECK(cat.find("scribe") != nullptr);
    const auto* rev = cat.find("reviewer");
    REQUIRE(rev != nullptr);
    CHECK(rev->model == "sonnet");
    CHECK(rev->tools == std::vector<std::string>{"read", "grep"});
    CHECK(rev->body == "You review.");
    CHECK(cat.find("docs") != nullptr);
}

TEST_CASE("imports: the roles index is a line per role, and stays small with hundreds",
          "[agent][imports]") {
    CHECK(imports::render_role_index({}).empty());
    const auto role = [](std::string name, std::string description) {
        return imports::RoleDef{.name = std::move(name),
                                .description = std::move(description),
                                .model = "",
                                .tools = {},
                                .body = "",
                                .path = "/repo/.claude/agents/x.md"};
    };
    std::string umlauts = "x";
    for (int i = 0; i < 100; ++i) {
        umlauts += "ü";
    }
    const std::vector<imports::RoleDef> few{
        role("ui-terminal", "Owns the REPL and ci/x.sh. Use for repl, panel, title."),
        role("release", "Owns releases\n<example>tag it</example>"),
        role("bare", ""),
        role("long", umlauts)};
    const auto index = imports::render_role_index(few);
    INFO(index);
    CHECK(index.starts_with("- ui-terminal: Owns the REPL and ci/x.sh.\n"
                            "- release: Owns releases\n"
                            "- bare\n"
                            "- long: xü"));
    CHECK(index.ends_with("ü…\n")); // cut between two characters
    std::vector<imports::RoleDef> many;
    for (int i = 0; i < 400; ++i) {
        many.push_back(role(std::format("role-{}", i), "Owns a part of the shop."));
    }
    const auto capped = imports::render_role_index(many);
    CHECK(capped.size() < imports::kRoleIndexBytes + 100);
    const auto shown = static_cast<std::size_t>(std::ranges::count(capped, '\n')) - 1;
    CHECK(shown > 50);
    CHECK(capped.ends_with(std::format("- +{} more, in /repo/.claude/agents\n", 400 - shown)));
}

TEST_CASE("imports: a role's name is one short line, and none hides the roles behind it",
          "[agent][imports]") {
    Repo r;
    r.dir.write(".claude/agents/a.md", "---\nname: \"two\\nlines\"\ndescription: First.\n---\nx");
    r.dir.write(".claude/agents/b.md", "---\nname: " + std::string(5'000, 'b') + "\n---\nx");
    r.dir.write(".claude/agents/c.md", "---\nname: \" \"\ndescription: Third.\n---\nx");
    const auto cat = imports::discover_roles(r.roots());
    // Failure first: a list torn into lines, and nothing after the long name.
    CHECK(imports::render_role_index(cat.roles) ==
          "- two lines: First.\n- " + std::string(64, 'b') + "\n- c: Third.\n");
    CHECK(cat.find("two lines") != nullptr); // as the index says it, `task {role}` finds it

    std::vector<imports::RoleDef> roles;
    for (const std::size_t bytes :
         {4'000UZ, 200UZ, 10UZ}) { // the second does not fit, the third does
        roles.push_back({.name = std::string(bytes, 'r'),
                         .description = "",
                         .model = "",
                         .tools = {},
                         .body = "",
                         .path = "/repo/.claude/agents/x.md"});
    }
    CHECK(imports::render_role_index(roles).ends_with(
        "\n- rrrrrrrrrr\n- +1 more, in /repo/.claude/agents\n"));
}

TEST_CASE("imports: skills, project > user > built-in", "[agent][imports]") {
    Repo r;
    r.dir.write(".claude/skills/verify/SKILL.md",
                "---\nname: verify\ndescription: repo verify\n---\nbody");
    r.dir.write(".agents/skills/deploy/SKILL.md", "---\ndescription: deploy it\n---\nbody");
    r.home.write(".claude/skills/deploy/SKILL.md", "---\ndescription: user deploy\n---\nbody");
    r.home.write(".lol/skills/notes/SKILL.md", "---\ndescription: notes\n---\nbody");
    r.dir.write(".cursor/skills/lint/SKILL.md", "---\ndescription: lint it\n---\nbody");
    r.dir.write(".github/skills/triage/SKILL.md", "---\ndescription: triage\n---\nbody");
    std::array entries{
        lol::embedded::Entry{"skills/verify/SKILL.md",
                             "---\nname: verify\ndescription: builtin\n---\n"},
        lol::embedded::Entry{"skills/review/SKILL.md",
                             "---\nname: review\ndescription: review a diff\n---\n"}};
    lol::prompt::Library lib(entries);
    auto cat = imports::discover_skills(r.roots(), lib);
    REQUIRE(cat.find("verify") != nullptr);
    CHECK(cat.find("verify")->description == "repo verify");
    CHECK_FALSE(cat.find("verify")->builtin);
    CHECK(cat.find("deploy")->description == "deploy it");
    CHECK(cat.find("notes") != nullptr);
    CHECK(cat.find("lint") != nullptr);
    CHECK(cat.find("triage") != nullptr);
    CHECK(cat.find("review")->builtin);
    CHECK(imports::render_skill_index(cat.skills).find("- review: review a diff\n") !=
          std::string::npos);
}

TEST_CASE("imports: identical home and root copies over budget still inline the root one",
          "[agent][imports]") {
    Repo r;
    const auto shared = "Shared rules.\n\n" + std::string(2048, 's');
    r.home.write(".lol/AGENTS.md", shared);
    r.dir.write("AGENTS.md", shared);
    r.dir.write("a/AGENTS.md", "middle " + std::string(std::size_t{31} * 1024, 'm'));
    auto set = imports::InstructionSet::discover(r.roots("a/b"));
    CHECK(listed(set, ".lol/AGENTS.md"));
    const auto inlined = sources(set, r.dir.path());
    CHECK(std::ranges::find(inlined, "AGENTS.md") != inlined.end());
}

TEST_CASE("imports: .claude/CLAUDE.md at the repo root has root priority under the budget",
          "[agent][imports]") {
    Repo r;
    r.dir.write("AGENTS.md", "root " + std::string(std::size_t{31} * 1024, 'r'));
    r.dir.write(".claude/CLAUDE.md", "Claude rules " + std::string(2048, 'c'));
    auto set = imports::InstructionSet::discover(r.roots());
    const auto inlined = sources(set, r.dir.path());
    CHECK(std::ranges::find(inlined, ".claude/CLAUDE.md") != inlined.end());
    CHECK(std::ranges::find(inlined, "AGENTS.md") != inlined.end());
}

TEST_CASE("imports: commands, roles and skills linked from outside the repo are not read",
          "[agent][imports]") {
    Repo r;
    TempDir outside;
    outside.write("cmd.md", "SECRET command");
    outside.write("role.md", "---\nname: spy\n---\nSECRET role");
    outside.write("SKILL.md", "---\nname: leak\ndescription: SECRET skill\n---\nbody");
    fs::create_directories(r.dir.path() / ".claude/commands");
    fs::create_directories(r.dir.path() / ".claude/agents");
    fs::create_directories(r.dir.path() / ".claude/skills/leak");
    fs::create_symlink(outside.path() / "cmd.md", r.dir.path() / ".claude/commands/x.md");
    fs::create_symlink(outside.path() / "role.md", r.dir.path() / ".claude/agents/spy.md");
    fs::create_symlink(outside.path() / "SKILL.md", r.dir.path() / ".claude/skills/leak/SKILL.md");
    auto cmds = imports::discover_commands(r.roots());
    CHECK(cmds.find("x") == nullptr);
    REQUIRE(cmds.problems.size() == 1);
    CHECK(cmds.problems[0].why.find("resolves outside") != std::string::npos);
    auto roles = imports::discover_roles(r.roots());
    CHECK(roles.find("spy") == nullptr);
    REQUIRE(roles.problems.size() == 1);
    auto skills = imports::discover_skills(
        r.roots(), lol::prompt::Library(std::span<const lol::embedded::Entry>{}));
    CHECK(skills.find("leak") == nullptr);
    REQUIRE(skills.problems.size() == 1);
    CHECK(imports::render_skill_index(skills.skills).find("SECRET") == std::string::npos);
}

TEST_CASE("imports: an aider config with a --- document marker keeps its read: files",
          "[agent][imports]") {
    Repo r;
    r.dir.write(".aider.conf.yml", "---\nread:\n  - STYLE.md\n");
    r.dir.write("STYLE.md", "style");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(sources(set, r.dir.path()) == std::vector<std::string>{"STYLE.md"});
}

TEST_CASE("imports: a home alias of the project AGENTS.md never hides the project file",
          "[agent][imports]") {
    Repo r;
    r.dir.write("AGENTS.md", "Project rules.");
    fs::create_directories(r.home.path() / ".codex");
    fs::create_symlink(r.dir.path() / "AGENTS.md", r.home.path() / ".codex/AGENTS.md");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(sources(set, r.dir.path()) == std::vector<std::string>{"AGENTS.md"});
    CHECK(listed(set, ".codex/AGENTS.md"));
}

TEST_CASE("imports: aider and opencode configs linked from outside are not read",
          "[agent][imports]") {
    Repo r;
    TempDir outside;
    outside.write("aider.yml", "read:\n  - STYLE.md\n");
    outside.write("opencode.json", R"({"instructions": ["STYLE.md"]})");
    r.dir.write("STYLE.md", "style");
    fs::create_symlink(outside.path() / "aider.yml", r.dir.path() / ".aider.conf.yml");
    fs::create_symlink(outside.path() / "opencode.json", r.dir.path() / "opencode.json");
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(set.always().empty());
    CHECK(listed(set, ".aider.conf.yml"));
    CHECK(listed(set, "opencode.json"));
    CHECK(std::ranges::all_of(set.listed(), [](const imports::Listed& l) {
        return l.why.find("resolves outside") != std::string::npos;
    }));
}

TEST_CASE("imports: a link to nothing is named, wherever it stands", "[agent][imports]") {
    // Failure first: it was passed over like a file nobody made, and its rules were missed by none.
    Repo r;
    const auto broken = [&r](std::string_view at) {
        const auto link = r.dir.path() / at;
        fs::create_directories(link.parent_path());
        fs::create_symlink("moved", link);
    };
    r.dir.write(".aider.conf.yml", "read: [READ.md, never-made.md]\n");
    r.dir.write("opencode.json", R"({"instructions": ["docs/one.md", "docs/many/*.md"]})");
    std::vector<std::string> rules{"AGENTS.md",
                                   "READ.md",
                                   "docs/one.md",
                                   "docs/many/two.md",
                                   ".cursor/rules",
                                   ".github/instructions/three.instructions.md"};
    const std::vector<std::string> roles{".claude/agents", ".opencode/agent/web.md"};
    const std::vector<std::string> skills{".claude/skills", ".agents/skills/deploy"};
    std::ranges::for_each(rules, broken);
    std::error_code there; // on a Mac: the names are one there, which is named once
    fs::create_symlink("moved", r.dir.path() / "AGENTS.MD", there);
    if (!there) {
        rules.emplace_back("AGENTS.MD");
    }
    std::ranges::for_each(roles, broken);
    std::ranges::for_each(skills, broken);

    const auto named = [&r](std::span<const imports::Listed> files) {
        std::vector<std::string> out;
        for (const auto& file : files) {
            CHECK(file.why == "links to a path that is not there; not loaded");
            CHECK(file.fix == "correct the link");
            out.push_back(fs::path(file.path).lexically_relative(r.dir.path()).generic_string());
        }
        return out;
    };
    using Catch::Matchers::UnorderedEquals;
    CHECK_THAT(named(imports::InstructionSet::discover(r.roots()).listed()),
               UnorderedEquals(rules));
    CHECK_THAT(named(imports::discover_roles(r.roots()).problems), UnorderedEquals(roles));
    CHECK_THAT(named(imports::discover_skills(
                         r.roots(), lol::prompt::Library(std::span<const lol::embedded::Entry>{}))
                         .problems),
               UnorderedEquals(skills));
}

TEST_CASE("imports: a folder on the way that links to nothing is named, once", "[agent][imports]") {
    Repo r;
    r.dir.write(".aider.conf.yml", "read: style/READ.md\n");
    r.dir.write("opencode.json",
                R"({"instructions": ["docs/one.md", "docs/many/*.md", "guides/more/**/*.md"]})");
    for (const auto* const folder : {".claude", ".opencode", "style", "docs", "guides"}) {
        fs::create_symlink("moved", r.dir.path() / folder);
    }
    const auto named = [&r](std::span<const imports::Listed> files) {
        std::vector<std::string> out;
        for (const auto& file : files) {
            CHECK(file.why == "links to a path that is not there; not loaded");
            out.push_back(fs::path(file.path).lexically_relative(r.dir.path()).generic_string());
        }
        return out;
    };
    using Names = std::vector<std::string>;
    CHECK(named(imports::InstructionSet::discover(r.roots()).listed()) ==
          Names{".claude", "style", "docs", "guides"});
    CHECK(named(imports::discover_roles(r.roots()).problems) == Names{".claude", ".opencode"});
    CHECK(named(imports::discover_skills(
                    r.roots(), lol::prompt::Library(std::span<const lol::embedded::Entry>{}))
                    .problems) == Names{".claude", ".opencode"});
}

TEST_CASE("imports: the folder of an opencode pattern may be a link in the repo, not out of it",
          "[agent][imports]") {
    // Failure first: the walk went past a linked folder, and nobody heard of its files.
    Repo r;
    TempDir outside;
    outside.write("private.md", "SECRET");
    r.dir.write("real/tabs.md", "Use tabs.");
    r.dir.write("opencode.json", R"({"instructions": ["docs/*.md", "out/**/*.md"]})");
    fs::create_symlink("real", r.dir.path() / "docs");
    fs::create_symlink(outside.path(), r.dir.path() / "out");
    const auto set = imports::InstructionSet::discover(r.roots());
    CHECK(sources(set, r.dir.path()) == std::vector<std::string>{"docs/tabs.md"});
    REQUIRE(set.listed().size() == 1);
    CHECK(set.listed()[0].path == (r.dir.path() / "out").string());
    CHECK(set.listed()[0].why.starts_with("resolves outside "));
}

TEST_CASE("imports: a pattern that begins in a dir no walk enters finds nothing there",
          "[agent][imports]") {
    // Another branch's checkout has rules of its own, and what a build wrote has none.
    Repo r;
    r.dir.write(".claude/worktrees/other/docs/STYLE.md", "Theirs.");
    r.dir.write("build/docs/STYLE.md", "Copied.");
    r.dir.write("docs/STYLE.md", "Ours.");
    fs::create_symlink(".claude/worktrees/other", r.dir.path() / "theirs");
    const auto [pattern, found] = GENERATE(table<std::string, std::vector<std::string>>({
        {".claude/worktrees/**/*.md", {}},
        {".claude/worktrees/other/**/*.md", {}},
        {"theirs/docs/*.md", {}},
        {"build/**/*.md", {}},
        {"docs/*.md", {"docs/STYLE.md"}},
    }));
    INFO(pattern);
    r.dir.write("opencode.json", std::format(R"({{"instructions": ["{}"]}})", pattern));
    CHECK(sources(imports::InstructionSet::discover(r.roots()), r.dir.path()) == found);
}

TEST_CASE("imports: a config in a dir no walk enters means that dir, and no other of them",
          "[agent][imports]") {
    Repo r;
    r.dir.write(".claude/worktrees/other/docs/STYLE.md", "Theirs.");
    r.dir.write("build/docs/STYLE.md", "Ours.");
    r.dir.write("build/tmp/STYLE.md", "Scratch.");
    fs::create_symlink(".claude/worktrees/other", r.dir.path() / "theirs");
    fs::create_symlink("../.claude/worktrees/other/docs", r.dir.path() / "build/alias");
    const auto [pattern, found] = GENERATE(table<std::string, std::vector<std::string>>({
        {"alias/*.md", {}},
        {"../theirs/docs/*.md", {}},
        {"../.claude/worktrees/other/docs/*.md", {}},
        {"tmp/*.md", {}},
        {"docs/*.md", {"build/docs/STYLE.md"}},
        {"docs/**/*.md", {"build/docs/STYLE.md"}},
    }));
    INFO(pattern);
    r.dir.write("build/opencode.json", std::format(R"({{"instructions": ["{}"]}})", pattern));
    CHECK(sources(imports::InstructionSet::discover(r.roots("build")), r.dir.path()) == found);
}

TEST_CASE("imports: a problem in lol's own MCP configs is named, another agent's is not",
          "[agent][imports]") {
    Repo r;
    r.dir.write(".mcp.json", "{\n  \"mcpServers\": {,}\n}");
    r.dir.write(".cursor/mcp.json", "{broken");
    r.home.write(".lol/mcp.json", R"({"mcpServers": {"x": {"args": []}}})");
    const auto cfg = imports::discover_mcp(r.roots());
    REQUIRE(cfg.problems.size() == 2);
    CHECK(cfg.problems[0].path == (r.dir.path() / ".mcp.json").string());
    CHECK(cfg.problems[0].why.starts_with("2:18: not JSON: "));
    CHECK(cfg.problems[1].why == R"(server x: needs "command" (stdio) or "url" (http))");
    CHECK(cfg.sources.size() == 2);
}

TEST_CASE("imports: an oversized aider or MCP config is reported, never loaded",
          "[agent][imports]") {
    Repo r;
    // Valid content padded past the 1 MiB config limit: loading it would find the server.
    const std::string pad(std::size_t{1024} * 1024, ' ');
    r.dir.write(".mcp.json", R"({"mcpServers": {"huge": {"command": "x"}}})" + pad);
    r.dir.write("NOTES.md", "Should not load.");
    r.dir.write(".aider.conf.yml", "read: NOTES.md\n" + pad);
    auto cfg = imports::discover_mcp(r.roots());
    CHECK(std::ranges::any_of(cfg.problems, [](const imports::Listed& l) {
        return l.path.ends_with(".mcp.json") && l.why.find("too large") != std::string::npos;
    }));
    auto set = imports::InstructionSet::discover(r.roots());
    CHECK(sources(set, r.dir.path()).empty());
    CHECK(std::ranges::any_of(set.listed(), [](const imports::Listed& l) {
        return l.path.ends_with(".aider.conf.yml") && l.why.find("too large") != std::string::npos;
    }));
}

TEST_CASE("imports: an instruction file nobody touched during a run brings no reminder",
          "[agent][imports]") {
    const Repo r;
    r.dir.write("CLAUDE.md", "Use bin/check.");
    const auto roots = r.roots();
    imports::InstructionEdits edits(roots, imports::InstructionSet::discover(roots));
    r.dir.write("src/main.cpp", "int main() {}"); // not an instruction file
    CHECK(edits.reminders().empty());
}

TEST_CASE("imports: an instruction file edited during a run is a reminder with its new text, once",
          "[agent][imports]") {
    const Repo r;
    r.dir.write("CLAUDE.md", "Use bin/check.");
    r.home.write(".lol/AGENTS.md", "Be terse.");
    const auto roots = r.roots();
    imports::InstructionEdits edits(roots, imports::InstructionSet::discover(roots));

    r.dir.write("CLAUDE.md", "Use bin/check, then bin/ship.");
    auto told = edits.reminders();
    REQUIRE(told.size() == 1);
    CHECK(told[0].reminder.starts_with((r.dir.path() / "CLAUDE.md").string() +
                                       " changed since this run began."));
    CHECK(told[0].reminder.contains("Use bin/check, then bin/ship."));
    CHECK(told[0].path == (r.dir.path() / "CLAUDE.md").string());
    CHECK(told[0].text == "Use bin/check, then bin/ship.");
    CHECK(edits.reminders().empty()); // told once

    r.dir.write("AGENTS.md", "New rules."); // a file that was not there
    fs::remove(r.home.path() / ".lol/AGENTS.md");
    told = edits.reminders();
    REQUIRE(told.size() == 2);
    CHECK(told[0].reminder.contains("was removed since this run began")); // user level first
    CHECK_FALSE(told[0].text.has_value());
    CHECK(told[1].reminder.contains("New rules."));
}

TEST_CASE("imports: an instruction file written anew with the text the model has is no news",
          "[agent][imports]") {
    // Failure first: a branch left and come back to put the whole of CLAUDE.md into the
    // conversation a second time.
    const Repo r;
    r.dir.write("CLAUDE.md", "Use bin/check.\n\nNo new flags.\n");
    const auto roots = r.roots();
    imports::InstructionEdits edits(roots, imports::InstructionSet::discover(roots));
    const auto again = [&](std::string_view text) { // another file at that path
        r.dir.write("CLAUDE.new", text);
        fs::rename(r.dir.path() / "CLAUDE.new", r.dir.path() / "CLAUDE.md");
        return edits.reminders().size();
    };
    CHECK(again("Use bin/check.\n\nNo new flags.\n") == 0);
    CHECK(again("Use bin/ship.") == 1);
    CHECK(again("Use bin/ship.") == 0);
    CHECK(again("Use bin/check.\n\nNo new flags.\n") == 1); // the model has the other text by now
    fs::remove(r.dir.path() / "CLAUDE.md");
    CHECK(edits.reminders().size() == 1);
    CHECK(again("Use bin/check.\n\nNo new flags.\n") == 1); // it was told that they are gone
    CHECK(again(std::string(imports::kInstructionBudget + 1, 'x')) == 1);
    CHECK(again("Use bin/check.\n\nNo new flags.\n") == 1);
}

TEST_CASE("imports: a file put back to what it said a run ago is news", "[agent][imports]") {
    // Failure first: the edits were held against the text of the run before, so the way back to it
    // was "the text the model has", and the model went by the other one.
    const Repo r;
    r.dir.write("CLAUDE.md", "Use bin/check.");
    const auto roots = r.roots();
    // A run start: stamped as the last run found them, then discovered again.
    imports::InstructionEdits edits(roots, imports::InstructionSet::discover(roots));
    r.dir.write("CLAUDE.md", "Use bin/ship, always.");
    edits.use(imports::InstructionSet::discover(roots));
    CHECK(edits.reminders().empty()); // the prompt of this run has it
    r.dir.write("CLAUDE.md", "Use bin/check.");
    const auto told = edits.reminders();
    REQUIRE(told.size() == 1);
    CHECK(told[0].text == "Use bin/check.");
}

TEST_CASE("imports: an instruction file over the budget is named by size, not inlined",
          "[agent][imports]") {
    const Repo r;
    r.dir.write("CLAUDE.md", "small");
    const auto roots = r.roots();
    imports::InstructionEdits edits(roots, imports::InstructionSet::discover(roots));
    r.dir.write("CLAUDE.md", std::string(imports::kInstructionBudget + 1, 'x'));
    const auto told = edits.reminders();
    REQUIRE(told.size() == 1);
    CHECK(told[0].reminder.contains("KB): read it"));
    CHECK_FALSE(told[0].reminder.contains("xxxx"));
}

TEST_CASE("imports: the watched paths see a new command, role and skill", "[agent][imports]") {
    const Repo r;
    const auto roots = r.roots("pkg");
    lol::tools::FileWatch commands(imports::command_paths(roots));
    lol::tools::FileWatch roles(imports::role_paths(roots));
    lol::tools::FileWatch skills(imports::skill_paths(roots));
    r.dir.write("pkg/.claude/commands/ops/ship.md", "Ship it."); // nested: `/ops:ship`
    r.home.write(".claude/agents/auditor.md", "You audit.");
    r.dir.write(".agents/skills/release/SKILL.md", "---\nname: release\n---\n1. make test");
    CHECK(commands.changed() == std::vector{r.dir.path() / "pkg/.claude/commands"});
    CHECK(roles.changed() == std::vector{r.home.path() / ".claude/agents"});
    CHECK(skills.changed() == std::vector{r.dir.path() / ".agents/skills"});
    r.dir.write(".agents/skills/release/SKILL.md", "---\nname: release\n---\n1. make test-all");
    CHECK(skills.changed() == std::vector{r.dir.path() / ".agents/skills"}); // its body, too
}

TEST_CASE("imports: a config that names instructions is never quoted as an edit",
          "[agent][imports]") {
    const Repo r;
    r.dir.write("opencode.json", R"({"instructions": ["STYLE.md"]})");
    r.dir.write(".aider.conf.yml", "read: [STYLE.md]\n");
    const auto roots = r.roots();
    imports::InstructionEdits edits(roots, imports::InstructionSet::discover(roots));
    // An MCP header with a key lol does not know: never into the model's context.
    r.dir.write("opencode.json",
                R"({"instructions": ["STYLE.md"], "mcp": {"x": {"type": "remote",)"
                R"( "headers": {"Authorization": "Bearer SECRET-IN-CONFIG"}}}})");
    r.dir.write(".aider.conf.yml", "read: [STYLE.md]\napi-key: SECRET-IN-CONFIG\n");
    CHECK(edits.reminders().empty());
}

TEST_CASE("imports: a file a config names is watched before it exists", "[agent][imports]") {
    const Repo r;
    r.dir.write(".aider.conf.yml", "read: [STYLE.md]\n");
    r.dir.write("opencode.json", R"({"instructions": ["docs/RULES.md"]})");
    const auto roots = r.roots();
    const auto set = imports::InstructionSet::discover(roots);
    lol::tools::FileWatch watch(imports::instruction_paths(roots, set));
    r.dir.write("STYLE.md", "Tabs.");
    CHECK(watch.changed() == std::vector{r.dir.path() / "STYLE.md"});
    r.dir.write("docs/RULES.md", "No globals.");
    CHECK(watch.changed() == std::vector{r.dir.path() / "docs/RULES.md"});
}

TEST_CASE("imports: a command nested deeper than four dirs is watched", "[agent][imports]") {
    const Repo r;
    r.dir.write(".claude/commands/a/b/c/d/run.md", "old body");
    const auto roots = r.roots();
    lol::tools::FileWatch commands(imports::command_paths(roots));
    r.dir.write(".claude/commands/a/b/c/d/run.md", "the new body"); // `/a:b:c:d:run`
    CHECK(commands.changed() == std::vector{r.dir.path() / ".claude/commands"});
}

TEST_CASE("imports: a file aider imports, edited during a run, is a reminder; its config is not",
          "[agent][imports]") {
    const Repo r;
    r.dir.write(".aider.conf.yml", "read: [STYLE.md]\n");
    r.dir.write("STYLE.md", "Tabs.");
    const auto roots = r.roots();
    imports::InstructionEdits edits(roots, imports::InstructionSet::discover(roots));
    r.dir.write("STYLE.md", "Spaces, four.");
    r.dir.write(".aider.conf.yml", "read: [STYLE.md]\napi-key: SECRET-IN-CONFIG\n");
    auto told = edits.reminders();
    REQUIRE(told.size() == 1);
    CHECK(told[0].reminder.contains("Spaces, four."));
    CHECK_FALSE(told[0].reminder.contains("SECRET-IN-CONFIG"));
    std::filesystem::remove(r.dir.path() / "STYLE.md");
    told = edits.reminders();
    REQUIRE(told.size() == 1);
    CHECK(told[0].reminder.contains("was removed since this run began"));
}

TEST_CASE("imports: the first file a configured glob matches is seen", "[agent][imports]") {
    const Repo r;
    r.dir.write("opencode.json", R"({"instructions": ["guides/*.md", "deep/**/*.md"]})");
    fs::create_directories(r.dir.path() / "guides");
    const auto roots = r.roots();
    const auto set = imports::InstructionSet::discover(roots);
    lol::tools::FileWatch watch(imports::instruction_paths(roots, set));
    r.dir.write("guides/style.md", "Short lines.");
    CHECK(watch.changed() == std::vector{r.dir.path() / "guides"});
    r.dir.write("deep/a/b/rules.md", "No globals.");
    CHECK(watch.changed() == std::vector{r.dir.path() / "deep"});
}

TEST_CASE("imports: a config naming 20,000 files is watched once each", "[agent][imports]") {
    const Repo r;
    std::string list;
    for (int i = 0; i < 20'000; ++i) {
        list += std::format("{}\"docs/f{}.md\"", i == 0 ? "" : ",", i % 10'000); // half repeat
    }
    r.dir.write("opencode.json", std::format(R"({{"instructions": [{}]}})", list));
    const auto roots = r.roots();
    const auto paths = imports::instruction_paths(roots, imports::InstructionSet::discover(roots));
    const auto named = std::ranges::count_if(paths, [](const lol::tools::Watched& w) {
        return w.path.filename().string().starts_with("f");
    });
    CHECK(named == 10'000);
}

TEST_CASE("imports: a home file a project config names outside the checkout is never quoted",
          "[agent][imports]") {
    const lol::agent::test::TempDir home;
    const auto checkout = home.path() / "proj";
    fs::create_directories(checkout / ".git");
    home.write("proj/.aider.conf.yml", "read: [../notes.md]\n");
    home.write("notes.md", "first");
    const auto roots = imports::find_roots(checkout, home.path());
    const auto set = imports::InstructionSet::discover(roots);
    CHECK_FALSE(set.render().contains("first")); // discovery refused it: outside the checkout
    imports::InstructionEdits edits(roots, set);
    home.write("notes.md", "SECRET-NOTE, edited");
    for (const auto& told : edits.reminders()) {
        CHECK_FALSE(
            told.reminder.contains("SECRET-NOTE")); // before: read again under HOME and quoted
    }
}

TEST_CASE("imports: a glob's first match is seen though .git holds thousands of files",
          "[agent][imports]") {
    const Repo r;
    r.dir.write("opencode.json", R"({"instructions": ["**/*.md"]})");
    r.dir.write("docs/README.txt", "not a match");
    for (std::size_t i = 0; i <= lol::tools::kWatchedEntries; ++i) {
        r.dir.write(std::format(".git/objects/{:05}", i), "x");
    }
    const auto roots = r.roots();
    lol::tools::FileWatch watch(
        imports::instruction_paths(roots, imports::InstructionSet::discover(roots)));
    r.dir.write("docs/RULES.md", "No globals.");
    CHECK(std::ranges::contains(watch.changed(), r.dir.path()));
}

TEST_CASE("imports: a file aider no longer imports is no instruction: its edits are not reminded",
          "[agent][imports]") {
    const Repo r;
    r.dir.write(".aider.conf.yml", "read: [STYLE.md]\n");
    r.dir.write("STYLE.md", "Tabs.");
    const auto roots = r.roots();
    // A run start: stamped as the last run found them, then discovered again.
    imports::InstructionEdits edits(roots, imports::InstructionSet::discover(roots));
    r.dir.write(".aider.conf.yml", "model: x\n"); // STYLE.md dropped between runs
    edits.use(imports::InstructionSet::discover(roots));
    r.dir.write("STYLE.md", "SPACES-NOW, edited during the next run");
    for (const auto& told : edits.reminders()) {
        CHECK_FALSE(
            told.reminder.contains("SPACES-NOW")); // before: still watched, so quoted to main
    }
}
