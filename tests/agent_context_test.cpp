// GCC 13-16 under -O2 -fsanitize=thread report two false positives in Asio code inlined into
// these tests: -Wnull-dereference in io_context/strand executor comparison, and
// -Wmismatched-new-delete on every awaitable frame (GCC PR 109224), at whichever test coroutine
// the inliner picks. Test code only; the production sources scope theirs per function.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wnull-dereference"
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
#include "lol/agent/context.hpp"

#include "support/agent_fakes.hpp"
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <array>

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
    FakeShell git;
    git.on("git rev-parse --abbrev-ref HEAD", 0, "feat/x\n");
    git.on("git status --porcelain", 0, " M a.cpp\n?? b.cpp\n?? c.cpp\n");
    FakeShell none;
    none.on("git", 128, "fatal: not a git repository");
    const fs::path root = d.path();
    auto envs = run_co(
        [](FakeShell& with_git,
           FakeShell& without,
           const fs::path& r) -> asio::awaitable<std::pair<Environment, Environment>> {
            auto a = co_await probe_environment(with_git, r, "m", "m");
            auto b = co_await probe_environment(without, r, "m", "m");
            co_return std::pair{a, b};
        },
        git,
        none,
        root);
    CHECK(envs.first.git == "branch feat/x, 1 changed, 2 untracked");
    CHECK(envs.second.git == "not a git repository");
    CHECK(envs.first.date.size() == 10);
    CHECK(envs.first.render().find("- staff: m") != std::string::npos);
}
