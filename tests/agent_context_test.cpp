#include "lol/agent/context.hpp"

#include "support/agent_fakes.hpp"
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>
#include <string>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;

constexpr std::array kEntries{
    lol::embedded::Entry{
        "prompts/system.md",
        "SYS scratch={{scratch_dir}}\n# Env\n{{environment}}\n# Proj\n{{project_instructions}}\n# "
        "Skills\n{{skills_index}}"},
    lol::embedded::Entry{"prompts/models/gpt.md", "GPT ADDON"},
    lol::embedded::Entry{"skills/verify/SKILL.md",
                         "---\nname: verify\ndescription: before any done\n---\n"},
};

} // namespace

TEST_CASE("system prompt: a library without system.md is an error", "[agent][context]") {
    lol::prompt::Library empty({});
    TempDir d;
    auto ctx = ProjectContext::discover(imports::find_roots(d.path(), {}), empty);
    auto r = system_prompt(empty, Environment{}, ctx, "tmp/lol");
    REQUIRE_FALSE(r);
    CHECK(r.error().message == "prompts/system.md is not embedded");
}

TEST_CASE("system prompt: lol prompt, environment, instructions, skills, add-on",
          "[agent][context]") {
    lol::prompt::Library lib(kEntries);
    TempDir d;
    fs::create_directories(d.path() / ".git");
    d.write("AGENTS.md", "Repo rule.");
    d.write(".claude/agents/broken.md", "");
    fs::permissions(d.path() / ".claude/agents/broken.md", fs::perms::none);
    auto ctx = ProjectContext::discover(imports::find_roots(d.path(), {}), lib);
    Environment env{d.path().string(),
                    "  a/\n",
                    "branch main, 0 changed, 0 untracked",
                    "Linux",
                    "2026-12-14",
                    "openai/gpt-6",
                    "gpt-6 + glm"};
    auto r = system_prompt(lib, env, ctx, "tmp/lol");
    REQUIRE(r);
    const auto& s = *r;
    CHECK(s.starts_with("SYS scratch=tmp/lol\n# Env\n- cwd: "));
    CHECK(s.find("- model: openai/gpt-6") != std::string::npos);
    CHECK(s.find("<instructions path=\"" + (d.path() / "AGENTS.md").string() +
                 "\">\nRepo rule.\n</instructions>") != std::string::npos);
    CHECK(s.find("- verify: before any done") != std::string::npos);
    CHECK(s.ends_with("\n\nGPT ADDON"));
    // An unreadable agent file is named for the model, not silently skipped (root can read it).
    if (::geteuid() != 0) {
        CHECK(s.find("Agent files lol could not load:") != std::string::npos);
    }
}

TEST_CASE("model family from ids", "[agent][context]") {
    CHECK(model_family("claude-opus-5-5") == "claude");
    CHECK(model_family("z-ai/glm-5.4") == "glm");
    CHECK(model_family("openai/GPT-6") == "gpt");
    CHECK(model_family("moonshotai/kimi-k3") == "kimi");
}

TEST_CASE("tree: two levels, opaque dirs named not entered, capped", "[agent][context]") {
    TempDir d;
    d.write("src/lol/agent/loop.cpp", "");
    d.write("src/main.cpp", "");
    d.write("node_modules/x/index.js", "");
    d.write("README.md", "");
    auto t = list_tree(d.path());
    CHECK(t == "  node_modules/\n  src/\n    lol/\n    main.cpp\n  README.md\n");
    auto capped = list_tree(d.path(), 2);
    CHECK(capped == "  node_modules/\n  src/\n  … 3 more entries (use glob)\n");
}

TEST_CASE("environment: git summary from the shell, or why there is none", "[agent][context]") {
    TempDir d;
    const fs::path root = d.path();
    const auto probe = [&root](FakeShell& git) {
        return run_co(
            [](FakeShell& shell, const fs::path& dir) -> asio::awaitable<Environment> {
                co_return co_await probe_environment(shell, dir, "m", "m");
            },
            git,
            root);
    };
    FakeShell slow;
    slow.fail("git", "timed out");
    CHECK(probe(slow).git == "unknown (git status: timed out)");

    FakeShell none;
    none.on("git", 128, "fatal: not a git repository");
    CHECK(probe(none).git == "not a git repository");

    FakeShell git;
    git.on("git status --porcelain=v2 --branch",
           0,
           "# branch.oid 1234\n# branch.head feat/x\n# branch.ab +1 -0\n"
           "1 .M N... 100644 100644 100644 12 12 a.cpp\n"
           "2 R. N... 100644 100644 100644 12 12 R100 new.cpp\told.cpp\n"
           "u UU N... 100644 100644 100644 100644 12 12 12 c.cpp\n"
           "? d.cpp\n? e.cpp\nwarning: a line git prints on stderr\n");
    const auto env = probe(git);
    CHECK(env.git == "branch feat/x, 3 changed, 2 untracked");
    CHECK(env.date.size() == 10);
    CHECK(env.render().find("- staff: m") != std::string::npos);
    CHECK(git.commands().size() == 1); // the first request waits for each one

    FakeShell detached;
    detached.on("git status", 0, "# branch.oid 1234\n# branch.head (detached)\n");
    CHECK(probe(detached).git == "branch HEAD, 0 changed, 0 untracked");
}

TEST_CASE("tree: from git, ignored files never show, top level first, then round-robin",
          "[agent][context]") {
    // What `git ls-files -co --exclude-standard | cut -d/ -f1-3 | sort -u` prints: build/ and
    // .env are ignored, so they are not in it.
    const std::string paths = "README.md\n"
                              "big/a/x.c\nbig/b/y.c\nbig/c/z.c\nbig/d.txt\nbig/e.txt\n"
                              "docs/guide.md\n"
                              "src/lol/agent\nsrc/main.cpp\n"
                              "zz/only.txt\n";
    CHECK(tree_of_paths(paths) == "  big/\n    a/\n    b/\n    c/\n    d.txt\n    e.txt\n"
                                  "  docs/\n    guide.md\n"
                                  "  src/\n    lol/\n    main.cpp\n"
                                  "  zz/\n    only.txt\n"
                                  "  README.md\n");
    // 5 top-level names, then one entry per dir per round: big cannot crowd out the rest.
    CHECK(tree_of_paths(paths, 9) == "  big/\n    a/\n"
                                     "  docs/\n    guide.md\n"
                                     "  src/\n    lol/\n"
                                     "  zz/\n    only.txt\n"
                                     "  README.md\n"
                                     "  … 5 more entries (use glob)\n");
    // Even with less room than top-level names, the top level goes first.
    CHECK(tree_of_paths(paths, 3) == "  big/\n  docs/\n  src/\n  … 11 more entries (use glob)\n");
    CHECK(tree_of_paths("") == "");
}

TEST_CASE("environment: the tree comes from git when the probe lists it", "[agent][context]") {
    TempDir d;
    d.write("ignored-on-disk/x.txt", ""); // on disk, but git does not list it
    FakeShell git;
    git.on("git status",
           0,
           std::format("# branch.head main\n? new.txt\n{}\nnew.txt\nsrc/a.cpp\n", kTreeMarker));
    const auto env = run_co(
        [](FakeShell& shell, const fs::path& dir) -> asio::awaitable<Environment> {
            co_return co_await probe_environment(shell, dir, "m", "m");
        },
        git,
        d.path());
    CHECK(env.tree == "  src/\n    a.cpp\n  new.txt\n");
    CHECK(env.git == "branch main, 0 changed, 1 untracked");
    REQUIRE(git.commands().size() == 1);
    CHECK(git.commands()[0].contains("--exclude-standard"));
}
