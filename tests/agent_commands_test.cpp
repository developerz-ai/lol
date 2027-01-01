#include "lol/agent/commands.hpp"
#include "lol/app/help.hpp"

#include "support/agent_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <vector>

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

constexpr std::string_view kGoalMd =
    "# /goal\n\nA run.\n\n## Request\n{{args}}\n\nUsually one line.\n\n## Until it is done\n- "
    "Ship.\n\n## The report\nEnd with it:\nChanged:\n";
constexpr std::array kEntries{
    lol::embedded::Entry{"prompts/commands/goal.md", kGoalMd},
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
            co_return co_await prepare(i, l, c, shell, r, "tmp/lol", "/tmp/lol-1000/scratchpad/1");
        },
        inv,
        lib,
        cat,
        sh,
        root);
}

} // namespace

TEST_CASE("parse: a plain line, lol commands, housekeeping, repo, unknown", "[agent][commands]") {
    imports::CommandCatalog cat;
    cat.commands.push_back(md("fix-ci", "fix"));
    CHECK(parse_input("  add a dashboard  ", cat).kind == K::plain);
    CHECK(parse_input("add a dashboard", cat).args == "add a dashboard");
    auto goal = parse_input("/goal ship it", cat);
    CHECK(goal.kind == K::goal);
    CHECK(goal.args == "ship it");
    CHECK(parse_input("/feature docs/plans/x/", cat).kind == K::feature);
    CHECK(parse_input("/planx rate limits", cat).kind == K::planx);
    CHECK(parse_input("/init", cat).kind == K::init);
    for (const auto name : kHousekeeping) {
        CHECK(parse_input(std::format("/{}", name), cat).kind == K::housekeeping);
    }
    auto ac = parse_input("/autocompact 50%", cat);
    CHECK(ac.kind == K::housekeeping);
    CHECK(ac.args == "50%");
    CHECK(parse_input("/fix-ci now", cat).kind == K::repo);
    auto unknown = parse_input("/nope opus", cat);
    CHECK(unknown.kind == K::unknown);
    CHECK(unknown.name == "nope");
}

TEST_CASE("prepare: an empty goal or line and non-prompts are errors", "[agent][commands]") {
    imports::CommandCatalog cat;
    FakeShell sh;
    TempDir d;
    CHECK_FALSE(prep(parse_input("/goal", cat), cat, sh, d.path()));
    CHECK_FALSE(prep(parse_input("  ", cat), cat, sh, d.path()));
    CHECK_FALSE(prep(parse_input("/compact", cat), cat, sh, d.path()));
    CHECK_FALSE(prep(parse_input("/model x", cat), cat, sh, d.path()));
}

TEST_CASE("prepare: what the REPL alone answers is told so, each command that /help lists",
          "[agent][commands]") {
    // Failure first: `lol -p "/help"` was told that there is no such command.
    imports::CommandCatalog cat;
    FakeShell sh;
    const TempDir d;
    std::vector<std::string> names{"new", "reset"};
    for (const auto& command : lol::app::command_list({})) {
        if (!std::ranges::contains(kRunCommands, command.name)) {
            names.push_back(command.name);
        }
    }
    CHECK(std::ranges::contains(names, "help"));
    for (const auto& name : names) {
        CAPTURE(name);
        const auto told = prep(parse_input("/" + name, cat), cat, sh, d.path());
        REQUIRE_FALSE(told);
        CHECK(told.error() ==
              std::format("/{} is answered by the REPL: start lol without -p", name));
    }
    CHECK(parse_input("/new dashboard", cat).kind == K::unknown); // as in the REPL
    cat.commands.push_back(md("help", "help me"));
    CHECK(parse_input("/help", cat).kind == K::repo); // the repo's own wins there, too
}

TEST_CASE("attach_files: only a file inside the root is attached", "[agent][commands]") {
    TempDir d;
    const TempDir elsewhere;
    elsewhere.write("secret.txt", "SECRET");
    d.write("notes.txt", "NOTES");
    d.write("TODO", "ITEMS");
    for (const std::string text : {"mail me@TODO",
                                   "ask @someone about @missing.txt",
                                   "a lone @ sign",
                                   "review this\n\n<stdin>\nsee @notes.txt\n</stdin>"}) {
        const auto out = attach_files(text, d.path());
        REQUIRE(out);
        CHECK(*out == text);
    }
    const auto out = attach_files("read @" + (elsewhere.path() / "secret.txt").string(), d.path());
    REQUIRE(out);
    CHECK_FALSE(out->contains("SECRET"));
}

TEST_CASE("attach_files: a picture is named, not poured into the prompt", "[agent][commands]") {
    TempDir d;
    d.write("shot.png",
            std::string("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16) + std::string(4000, '\xff'));
    const auto out = attach_files("what is wrong in @shot.png?", d.path());
    REQUIRE(out);
    CHECK_FALSE(out->contains("IHDR"));
    CHECK(out->ends_with(
        "[@shot.png is a binary file of 4016 bytes, not included: `read` opens it]"));
}

TEST_CASE("attach_files: @path brings the file along, once", "[agent][commands]") {
    TempDir d;
    d.write("src/a.txt", "ALPHA");
    const auto out = attach_files("compare @src/a.txt. Then @src/a.txt again", d.path());
    REQUIRE(out);
    CHECK(out->starts_with("compare @src/a.txt. Then @src/a.txt again\n"));
    CHECK(out->contains("<file path=\"src/a.txt\">\nALPHA\n</file>"));
    CHECK(out->find("ALPHA") == out->rfind("ALPHA"));
    // Any name without a space in it, whatever punctuation the sentence puts after it.
    for (const std::string name : {"[id].tsx", "+page.svelte", "(group)/x.ts", "caf\u00e9.txt"}) {
        d.write(name, "INSIDE");
        for (const auto* const after : {"", ", please", ")", "?"}) {
            const auto got = attach_files("read @" + name + after, d.path());
            REQUIRE(got);
            CHECK(got->contains("<file path=\"" + name + "\">\nINSIDE"));
        }
    }
    CHECK(attach_files("what is @src/a.txt's use", d.path())->contains("ALPHA"));
    imports::CommandCatalog cat;
    FakeShell sh;
    const auto goal = prep(parse_input("/goal explain @src/a.txt", cat), cat, sh, d.path());
    REQUIRE(goal);
    CHECK(goal->prompt.contains("ALPHA"));
    CHECK(goal->goal == "explain @src/a.txt"); // the judge reads the goal, not the file
    const auto feature = prep(parse_input("/feature build @src/a.txt", cat), cat, sh, d.path());
    REQUIRE(feature);
    CHECK(feature->prompt.contains("ALPHA"));
}

TEST_CASE("prepare: a plain line goes as it was typed, with its files, and nobody judges it",
          "[agent][commands]") {
    const imports::CommandCatalog cat;
    FakeShell sh;
    TempDir d;
    const auto line = prep(parse_input("why is it slow?", cat), cat, sh, d.path());
    REQUIRE(line);
    CHECK(line->prompt == "why is it slow?");
    CHECK_FALSE(line->judged);
    d.write("a.txt", "ALPHA");
    const auto with_file = prep(parse_input("explain @a.txt", cat), cat, sh, d.path());
    REQUIRE(with_file);
    CHECK(with_file->prompt == "explain @a.txt\n\n<file path=\"a.txt\">\nALPHA\n</file>");
    CHECK_FALSE(with_file->judged);
}

TEST_CASE("prepare: built-in commands render, /feature and /goal are judged", "[agent][commands]") {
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
    auto g = prep(parse_input("/goal why is it slow?", cat), cat, sh, d.path());
    REQUIRE(g);
    CHECK(g->judged);
    CHECK(g->prompt.starts_with("# /goal\n\nA run.\n\n## Request\nwhy is it slow?\n"));
    CHECK(g->goal == "why is it slow?"); // the judge holds it to the words, not to the prompt
}

TEST_CASE("prepare: a run without a goal is refused, as the name of its command is none",
          "[agent][commands]") {
    FakeShell sh;
    const TempDir d;
    for (const std::string_view line : {"/goal", "/planx", "/planx  ", "/feature"}) {
        INFO(line);
        const auto p = prep(parse_input(line, {}), {}, sh, d.path());
        REQUIRE_FALSE(p);
        CHECK(p.error().starts_with("nothing to do: type a goal"));
        CHECK(p.error().contains("this session wrote no plan") == (line == "/feature"));
    }
}

TEST_CASE("prepare: lol's own runs and a repo's version of one are held, any other is a message",
          "[agent][commands]") {
    imports::CommandCatalog cat;
    for (const char* name : {"serve", "lgoal", "lfeature", "lplanx", "linit", "land"}) {
        cat.commands.push_back(md(name, "Do it."));
    }
    FakeShell sh;
    const TempDir d;
    for (const std::string_view run : {"/goal x",
                                       "/feature x",
                                       "/planx x",
                                       "/init",
                                       "/lgoal",
                                       "/lfeature",
                                       "/lplanx",
                                       "/linit"}) {
        INFO(run);
        const auto p = prep(parse_input(run, cat), cat, sh, d.path());
        CHECK((p && p->run));
    }
    for (const std::string_view message : {"why?", "/serve", "/land"}) {
        INFO(message);
        const auto p = prep(parse_input(message, cat), cat, sh, d.path());
        CHECK((p && !p->run));
    }
}

TEST_CASE("run_rules: goal.md without its request, the same each time", "[agent][commands]") {
    CHECK(run_rules(lol::prompt::Library(kEntries)) ==
          "# /goal\n\nA run.\n\n## Until it is done\n- Ship.\n\n## The report\nEnd with "
          "it:\nChanged:");
    const auto real = run_rules(lol::prompt::Library::builtin());
    CHECK(real.starts_with("# /goal\n"));
    CHECK(real.contains("## Before the first change\n"));
    CHECK(real.contains("## Until it is done\n"));
    CHECK(real.contains("Next:"));
    CHECK_FALSE(real.contains("{{")); // it is never rendered
    CHECK_FALSE(real.contains("## Request"));
    CHECK(real == run_rules(lol::prompt::Library::builtin()));
}

TEST_CASE("run_rules: what a /feature run was told of its plan and its diff outlives a summary",
          "[agent][commands]") {
    // A summary replaces /feature's prompt and pins these rules, beside a plan that "is right"
    // where the two disagree: one nobody kept true then beats what the summary knows. Until then
    // the run has only its own prompt, so both files say it.
    const auto library = lol::prompt::Library::builtin();
    const auto pinned = run_rules(library);
    const auto feature = std::string(library.get("prompts/commands/feature.md").value_or(""));
    for (const auto& text : {pinned, feature}) {
        CHECK(text.contains("`works`, `tried_failed`"));
        CHECK(text.contains("`next_step`"));
        CHECK(text.contains("read its diff as a stranger"));
        CHECK_FALSE(text.contains("Gate again")); // the full gate runs once; a cut gets its check
        CHECK(text.contains("a last pass misses most")); // the pass is each slice's
    }
}

TEST_CASE("prepare: a repo feature.md is /lfeature, gets the footer, and /feature stays lol's",
          "[agent][commands]") {
    imports::CommandCatalog cat;
    auto own = md("lfeature", "Repo feature: $ARGUMENTS. Gate: bun run verify.");
    own.model = "opus";
    cat.commands.push_back(own);
    FakeShell sh;
    TempDir d;
    auto builtin = prep(parse_input("/feature add retries", cat), cat, sh, d.path());
    REQUIRE(builtin);
    CHECK(builtin->prompt == "FEATURE add retries");
    auto f = prep(parse_input("/lfeature add retries", cat), cat, sh, d.path());
    REQUIRE(f);
    CHECK(f->prompt.starts_with(
        "Repo feature: add retries. Gate: bun run verify.\n\n---\nlol: this is a run: "));
    CHECK(f->prompt.contains("Questions go through `ask`, before your first change"));
    // The shape of the report is goal.md's own: the system prompt has none.
    CHECK(f->prompt.contains("\n\n## The report\nEnd with it:\nChanged:\n\nRecord the done-when"));
    // Recorded after a look at the repo, not before it: a list made blind is a wrong list.
    CHECK(f->prompt.find("once you have looked at the repo, before the first change") !=
          std::string::npos);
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

TEST_CASE("expand: argument text is data, never a command, an include or a placeholder",
          "[agent][commands]") {
    FakeShell sh;
    sh.on("cat log", 0, "see @notes/todo.md and !`rm -rf x`");
    TempDir d;
    d.write("notes/todo.md", "- item");
    auto plain = expand(md("a", "Fix: $ARGUMENTS"), "!`rm -rf x` @notes/todo.md $1", sh, d.path());
    CHECK(plain == "Fix: !`rm -rf x` @notes/todo.md $1");
    CHECK(sh.commands().empty());
    auto once = expand(md("b", "$1 $2"), "one '$1'", sh, d.path());
    CHECK(once == "one $1");
    auto quoted = expand(md("c", "Log: !`git log $1`"), "\"it's; rm -rf x\"", sh, d.path());
    CHECK(quoted);
    REQUIRE(sh.commands().size() == 1);
    CHECK(sh.commands()[0].starts_with("set -- "));
    CHECK(sh.commands()[0].ends_with("; git log \"${2}\""));
    auto output = expand(md("d", "Out: !`cat log`"), "", sh, d.path());
    CHECK(output == "Out: see @notes/todo.md and !`rm -rf x`");
    CHECK(sh.commands().size() == 2);
    auto gem = md("e", "Grep: !{grep {{args}} src}");
    gem.syntax = imports::CommandDef::Syntax::gemini_toml;
    CHECK(expand(gem, "a; rm x !{id}", sh, d.path()));
    REQUIRE(sh.commands().size() == 3);
    CHECK(sh.commands()[2].ends_with("; grep \"${1}\" src"));
    auto gem_text = md("f", "Topic: {{args}}");
    gem_text.syntax = imports::CommandDef::Syntax::gemini_toml;
    CHECK(expand(gem_text, "@{notes/todo.md} !{id}", sh, d.path()) ==
          "Topic: @{notes/todo.md} !{id}");
    CHECK(sh.commands().size() == 3);
}

TEST_CASE("expand: an @ include is capped per file and per command", "[agent][commands]") {
    FakeShell sh;
    TempDir d;
    constexpr std::size_t kKib = 1024;
    d.write("big.txt", std::string(300 * kKib, 'b'));
    auto big = expand(md("a", "@big.txt"), "", sh, d.path());
    REQUIRE(big);
    CHECK(big->size() < 260 * kKib);
    CHECK(big->find("[truncated: big.txt is 307200 bytes; only the first 262144 are included") !=
          std::string::npos);
    std::string tmpl;
    for (int i = 0; i < 5; ++i) {
        d.write(std::format("f{}.txt", i), std::string(256 * kKib, 'x'));
        tmpl += std::format("@f{}.txt\n", i);
    }
    auto many = expand(md("b", tmpl), "", sh, d.path());
    REQUIRE(many);
    CHECK(many->size() < 1040 * kKib);
    CHECK(many->find("[truncated: f4.txt is 262144 bytes; only the first 0 are included") !=
          std::string::npos);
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

TEST_CASE("expand: an argument is data in every quoting context of a shell span",
          "[agent][commands]") {
    RealShell sh;
    TempDir d;
    // Unquoted, inside "…" and inside '…': each must print the argument, never run it.
    auto out = expand(md("q", "Got: !`printf '[%s]' $1 \"a $1 b\" '$1' $ARGUMENTS`"),
                      "'$(touch pwned)'",
                      sh,
                      d.path());
    CHECK(out == "Got: [$(touch pwned)][a $(touch pwned) b][$(touch pwned)]['$(touch pwned)']");
    CHECK_FALSE(fs::exists(d.path() / "pwned"));
}

TEST_CASE("expand: an @ include that resolves outside the repo is not read", "[agent][commands]") {
    FakeShell sh;
    TempDir d;
    d.write("secret.txt", "TOKEN");
    d.write("repo/README.md", "hi");
    fs::create_symlink(d.path() / "secret.txt", d.path() / "repo/link.md");
    const auto root = d.path() / "repo";
    auto dotdot = expand(md("a", "See @../secret.txt"), "", sh, root);
    CHECK(dotdot == "See [@../secret.txt resolves outside the repository; not included]");
    auto linked = expand(md("b", "See @link.md"), "", sh, root);
    CHECK(linked == "See [@link.md resolves outside the repository; not included]");
    auto inside = expand(md("c", "See @README.md"), "", sh, root);
    CHECK(inside == "See <file path=\"README.md\">\nhi\n</file>");
}

TEST_CASE("expand: a failing span names the span as written, never the bound arguments",
          "[agent][commands]") {
    FakeShell sh;
    sh.fail("set --", "spawn failed for set -- 'hunter2' '' ...");
    TempDir d;
    auto r = expand(md("ship", "!`deploy $1`"), "hunter2", sh, d.path());
    REQUIRE_FALSE(r);
    CHECK(r.error().starts_with("ship: `deploy $1` could not run: "));
    CHECK(r.error().find("hunter2") == std::string::npos);
}

TEST_CASE("expand: a placeholder inside $(…) or ${…} in a span is refused, not guessed",
          "[agent][commands]") {
    FakeShell sh;
    TempDir d;
    auto sub =
        expand(md("p", "!`printf '%s' \"$(printf '[%s]' $1)\"`"), "\"two words\"", sh, d.path());
    REQUIRE_FALSE(sub);
    CHECK(sub.error().find("a placeholder inside $(…), ${…} or `…`") != std::string::npos);
    auto param = expand(md("p", "!`echo ${X:-$1}`"), "a", sh, d.path());
    CHECK_FALSE(param);
    CHECK(sh.commands().empty()); // nothing ran
}

TEST_CASE("expand: a gemini span honours shell quoting around braces", "[agent][commands]") {
    RealShell sh;
    TempDir d;
    imports::CommandDef g;
    g.name = "g";
    g.syntax = imports::CommandDef::Syntax::gemini_toml;
    g.body = "Got: !{printf '%s' '}'} done";
    auto out = expand(g, "", sh, d.path());
    CHECK(out == "Got: } done");
}

TEST_CASE("expand: an @ref to a file an earlier span creates is included", "[agent][commands]") {
    RealShell sh;
    TempDir d;
    auto out = expand(
        md("r", "!`printf 'ok' > report.txt` See @report.txt and @absent.txt"), "", sh, d.path());
    CHECK(out == " See <file path=\"report.txt\">\nok\n</file> and @absent.txt");
}

TEST_CASE("parse: a line that starts with a path is a line, not an unknown command",
          "[agent][commands]") {
    imports::CommandCatalog cat;
    const auto inv = parse_input("/home/me/app/src/main.cpp crashes on start; fix it", cat);
    CHECK(inv.kind == Invocation::Kind::plain);
    CHECK(inv.args == "/home/me/app/src/main.cpp crashes on start; fix it");
    CHECK(parse_input("/main.cpp crashes", cat).kind == Invocation::Kind::plain);
    CHECK(parse_input("/nosuch thing", cat).kind == Invocation::Kind::unknown);
}

namespace {
struct DottedSkills final : lol::tools::SkillSource {
    [[nodiscard]] std::optional<lol::tools::SkillBody>
    find(std::string_view /*name*/) const override {
        return std::nullopt;
    }

    [[nodiscard]] std::vector<std::string> names() const override { return {"lint.fast"}; }
};
} // namespace

TEST_CASE("parse: a known command or skill with a dot in its name is that, not a path",
          "[agent][commands]") {
    imports::CommandCatalog cat;
    cat.commands.push_back(md("release.v2", "Release."));
    const DottedSkills skills;
    const auto inv = parse_input("/release.v2 now", cat, &skills);
    CHECK(inv.kind == Invocation::Kind::repo);
    CHECK(inv.name == "release.v2");
    CHECK(inv.args == "now");
    CHECK(parse_input("/lint.fast", cat, &skills).kind == Invocation::Kind::skill);
    CHECK(parse_input("/main.cpp crashes", cat, &skills).kind == Invocation::Kind::plain);
}
