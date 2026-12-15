// GCC 13-16 under -O2 -fsanitize=thread report two false positives in Asio code inlined into
// these tests: -Wnull-dereference in io_context/strand executor comparison, and
// -Wmismatched-new-delete on every awaitable frame (GCC PR 109224), at whichever test coroutine
// the inliner picks. Test code only; the production sources scope theirs per function.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wnull-dereference"
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
#include "lol/agent/commands.hpp"

#include "support/agent_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
using K = Invocation::Kind;

imports::CommandDef md(std::string name, std::string body) {
    imports::CommandDef d;
    d.name = std::move(name);
    d.body = std::move(body);
    return d;
}

std::expected<std::string, std::string>
expand(const imports::CommandDef& d, std::string_view args, Shell& sh, const fs::path& root) {
    return run_co(
        [](const imports::CommandDef& def, std::string_view a, Shell& shell, const fs::path& r)
            -> asio::awaitable<std::expected<std::string, std::string>> {
            co_return co_await expand_command(def, a, shell, r);
        },
        d,
        args,
        sh,
        root);
}

constexpr std::array kEntries{
    lol::embedded::Entry{"prompts/commands/feature.md", "FEATURE {{args}}"},
    lol::embedded::Entry{"prompts/commands/planx.md", "PLAN {{args}} in {{scratch_dir}}"},
    lol::embedded::Entry{"prompts/commands/init.md", "INIT {{args}} {{scratch_dir}}"},
};

std::expected<Prepared, std::string>
prep(const Invocation& inv, const imports::CommandCatalog& cat, Shell& sh, const fs::path& root) {
    lol::prompt::Library lib(kEntries);
    return run_co(
        [](const Invocation& i,
           const lol::prompt::Library& l,
           const imports::CommandCatalog& c,
           Shell& shell,
           const fs::path& r) -> asio::awaitable<std::expected<Prepared, std::string>> {
            co_return co_await prepare(i, l, c, shell, r, "tmp/lol");
        },
        inv,
        lib,
        cat,
        sh,
        root);
}

} // namespace

TEST_CASE("parse: plain goal, lol commands, housekeeping, repo, unknown", "[agent][commands]") {
    imports::CommandCatalog cat;
    cat.commands.push_back(md("fix-ci", "fix"));
    CHECK(parse_input("  add a dashboard  ", cat).kind == K::goal);
    CHECK(parse_input("add a dashboard", cat).args == "add a dashboard");
    auto goal = parse_input("/goal ship it", cat);
    CHECK(goal.kind == K::goal);
    CHECK(goal.args == "ship it");
    CHECK(parse_input("/feature docs/plans/x/", cat).kind == K::feature);
    CHECK(parse_input("/planx rate limits", cat).kind == K::planx);
    CHECK(parse_input("/init", cat).kind == K::init);
    CHECK(parse_input("/compact", cat).kind == K::compact);
    auto ac = parse_input("/autocompact 50%", cat);
    CHECK(ac.kind == K::autocompact);
    CHECK(ac.args == "50%");
    CHECK(parse_input("/fix-ci now", cat).kind == K::repo);
    auto unknown = parse_input("/model opus", cat);
    CHECK(unknown.kind == K::unknown);
    CHECK(unknown.name == "model");
}

TEST_CASE("prepare: empty goal and non-prompts are errors", "[agent][commands]") {
    imports::CommandCatalog cat;
    FakeShell sh;
    TempDir d;
    CHECK_FALSE(prep(parse_input("/goal", cat), cat, sh, d.path()));
    CHECK_FALSE(prep(parse_input("/compact", cat), cat, sh, d.path()));
    CHECK_FALSE(prep(parse_input("/model x", cat), cat, sh, d.path()));
}

TEST_CASE("prepare: built-in commands render, /feature and goals are judged", "[agent][commands]") {
    imports::CommandCatalog cat;
    FakeShell sh;
    TempDir d;
    auto f = prep(parse_input("/feature add retries", cat), cat, sh, d.path());
    REQUIRE(f);
    CHECK(f->prompt == "FEATURE add retries");
    CHECK(f->judged);
    CHECK(f->goal == "add retries");
    auto p = prep(parse_input("/planx caching", cat), cat, sh, d.path());
    REQUIRE(p);
    CHECK(p->prompt == "PLAN caching in tmp/lol");
    CHECK_FALSE(p->judged);
    auto g = prep(parse_input("why is it slow?", cat), cat, sh, d.path());
    REQUIRE(g);
    CHECK(g->judged);
    CHECK(g->prompt == "why is it slow?");
}

TEST_CASE("prepare: a repo feature.md overrides the built-in and gets the footer",
          "[agent][commands]") {
    imports::CommandCatalog cat;
    auto own = md("feature", "Repo feature: $ARGUMENTS. Gate: bun run verify.");
    own.model = "opus";
    cat.commands.push_back(own);
    FakeShell sh;
    TempDir d;
    auto f = prep(parse_input("/feature add retries", cat), cat, sh, d.path());
    REQUIRE(f);
    CHECK(f->prompt.starts_with(
        "Repo feature: add retries. Gate: bun run verify.\n\n---\nlol: never ask"));
    CHECK(f->prompt.find("Call done_when first") != std::string::npos);
    CHECK(f->model == "opus");
    CHECK(f->judged);
}

TEST_CASE("expand: a command that cannot run fails the command", "[agent][commands]") {
    FakeShell sh;
    sh.fail("git", "spawn failed");
    TempDir d;
    auto r = expand(md("ship", "Status: !`git status`"), "", sh, d.path());
    REQUIRE_FALSE(r);
    CHECK(r.error() == "ship: `git status` could not run: spawn failed");
}

TEST_CASE("expand: markdown $ARGUMENTS, $1..$9, !`cmd`, @path", "[agent][commands]") {
    FakeShell sh;
    sh.on("git branch --show-current", 0, "main\n");
    sh.on("false", 1, "boom");
    TempDir d;
    d.write("notes/todo.md", "- item");
    auto all = expand(md("a", "Do $ARGUMENTS now."), "fix the build", sh, d.path());
    CHECK(all == "Do fix the build now.");
    auto pos = expand(md("b", "PR $1 by $2, $3."), "42 \"Ada L\"", sh, d.path());
    CHECK(pos == "PR 42 by Ada L, .");
    auto appended = expand(md("c", "Review."), "src/a.cpp", sh, d.path());
    CHECK(appended == "Review.\n\nARGUMENTS: src/a.cpp");
    auto shelled =
        expand(md("d", "On !`git branch --show-current`; then !`false`"), "", sh, d.path());
    CHECK(shelled == "On main; then boom\n(exit 1)");
    auto at =
        expand(md("e", "See @notes/todo.md. Mail me@example.com or @missing.md"), "", sh, d.path());
    CHECK(at ==
          "See <file path=\"notes/todo.md\">\n- item\n</file>. Mail me@example.com or @missing.md");
}

TEST_CASE("expand: gemini toml {{args}}, !{cmd}, @{path}", "[agent][commands]") {
    FakeShell sh;
    sh.on("git diff --staged", 0, "diff text");
    TempDir d;
    d.write("CONTRIBUTING.md", "be nice");
    auto def = md("git:commit",
                  "Write a commit for {{args}}:\n!{git diff --staged}\nRules: @{CONTRIBUTING.md}");
    def.syntax = imports::CommandDef::Syntax::gemini_toml;
    CHECK(expand(def, "the parser", sh, d.path()) ==
          "Write a commit for the parser:\ndiff text\nRules: <file path=\"CONTRIBUTING.md\">\nbe "
          "nice\n</file>");
    auto noargs = md("x", "Explain.");
    noargs.syntax = imports::CommandDef::Syntax::gemini_toml;
    CHECK(expand(noargs, "retry.cpp", sh, d.path()) == "Explain.\n\nretry.cpp");
    auto missing = md("y", "@{nope.md}");
    missing.syntax = imports::CommandDef::Syntax::gemini_toml;
    CHECK_FALSE(expand(missing, "", sh, d.path()));
}

TEST_CASE("split_args: quotes and escapes", "[agent][commands]") {
    CHECK(split_args("a  'b c' \"d\\\"e\" f\\ g") ==
          std::vector<std::string>{"a", "b c", "d\"e", "f g"});
    CHECK(split_args("").empty());
    CHECK(split_args("''") == std::vector<std::string>{""});
}
