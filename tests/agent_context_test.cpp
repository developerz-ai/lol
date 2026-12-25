#include "lol/agent/context.hpp"
#include "lol/simd/utf8.hpp"

#include "support/agent_fakes.hpp"
#include "support/process_state.hpp"
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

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

TEST_CASE("system prompt: main is told the repo's roles, and nothing where there are none",
          "[agent][context]") {
    // Failure first: a repo with 16 specialists, and main started plain workers all day: only the
    // error of an unknown role named them.
    const auto lib = lol::prompt::Library::builtin();
    TempDir d;
    fs::create_directories(d.path() / ".git");
    const auto prompt = [&] {
        const auto project = ProjectContext::discover(imports::find_roots(d.path(), {}), lib);
        return split_volatile(system_prompt(lib, Environment{}, project, "tmp/lol").value_or(""));
    };
    CHECK_FALSE(prompt().stable.contains("\n# Roles\n"));
    d.write(".claude/agents/ui-terminal.md",
            "---\nname: ui-terminal\ndescription: \"Owns the REPL and the panel. Use for repl, "
            "ansi.\"\n---\nYou draw.");
    const auto told = prompt();
    INFO(told.stable.substr(told.stable.find("\n# Skills\n")));
    // In the cached block, and it says when a role is the one to take.
    CHECK(told.stable.ends_with(
        "\n\n# Roles\nAgents this repo or the user made, for `task {role}`. A slice in the area of "
        "one goes to it, before a plain worker, because its file holds the rules of that area.\n"
        "- ui-terminal: Owns the REPL and the panel.\n\n"));
    CHECK(prompt().stable == told.stable); // byte for byte: the cache stays warm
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

namespace {

// A checkout with its own home, and a LiveProject over it whose reads can be interrupted.
struct LiveRig {
    TempDir repo;
    TempDir home;
    lol::prompt::Library library = lol::prompt::Library::builtin();
    std::function<void()> during_read; // runs once, while discovery has read and not published

    LiveRig() { std::filesystem::create_directories(repo.path() / ".git"); }

    [[nodiscard]] std::unique_ptr<LiveProject> open() {
        return std::make_unique<LiveProject>(
            imports::find_roots(repo.path(), home.path()), library, [this] {
                if (auto edit = std::exchange(during_read, nullptr)) {
                    edit();
                }
            });
    }
};

bool says(const ProjectContext& project, std::string_view text) {
    return project.instructions.render().contains(text);
}

} // namespace

TEST_CASE("live project: an edit made while the first discovery reads is read at the next look",
          "[agent]") {
    LiveRig r;
    r.repo.write("CLAUDE.md", "RULE-ONE");
    r.during_read = [&] { r.repo.write("CLAUDE.md", "RULE-TWO, longer"); };
    const auto live = r.open();
    CHECK(says(*live->now(), "RULE-ONE")); // what it read, before the edit
    const auto next = live->reload();
    REQUIRE(next != nullptr); // before: the stamp was taken after the read, so this was null
    CHECK(says(*next, "RULE-TWO, longer"));
}

TEST_CASE("live project: an edit made while a rediscovery reads is read at the next look",
          "[agent]") {
    LiveRig r;
    r.repo.write("CLAUDE.md", "RULE-ONE");
    const auto live = r.open();
    r.repo.write("CLAUDE.md", "RULE-TWO, longer");
    r.during_read = [&] { r.repo.write("CLAUDE.md", "RULE-THREE, longer still"); };
    const auto second = live->reload();
    REQUIRE(second != nullptr);
    CHECK(says(*second, "RULE-TWO, longer"));
    const auto third = live->reload();
    REQUIRE(third != nullptr);
    CHECK(says(*third, "RULE-THREE, longer still"));
    CHECK(live->reload() == nullptr); // nothing since
}

TEST_CASE("live project: a rediscovery never puts back a command body older than now()'s",
          "[agent]") {
    LiveRig r;
    r.repo.write("CLAUDE.md", "RULE-ONE");
    r.repo.write(".claude/commands/ship.md", "OLD-BODY");
    const auto live = r.open();
    r.repo.write("CLAUDE.md", "RULE-TWO, longer"); // what makes the run start read again
    // While it reads (the old body), the command is saved and the ticker's now() takes it.
    r.during_read = [&] {
        r.repo.write(".claude/commands/ship.md", "NEW-BODY, longer");
        CHECK(live->now()->commands.find("ship")->body.contains("NEW-BODY"));
    };
    REQUIRE(live->reload() != nullptr);
    const auto* ship = live->now()->commands.find("ship");
    REQUIRE(ship != nullptr);
    CHECK(ship->body.contains("NEW-BODY")); // before: OLD-BODY, with both watches caught up
}

TEST_CASE("live project: a glob that reads deeper is watched as deep", "[agent]") {
    LiveRig r;
    r.repo.write("opencode.json", R"({"instructions": ["guides/*.md"]})");
    std::filesystem::create_directories(r.repo.path() / "guides/team");
    const auto live = r.open();
    r.repo.write("opencode.json", R"({"instructions": ["guides/*/*.md"]})");
    REQUIRE(live->reload() != nullptr);
    (void)live->reload(); // what that read named first has no baseline: read once more
    r.repo.write("guides/team/rules.md", "TEAM-RULE"); // in a dir that was there: depth 2
    const auto next = live->reload();
    REQUIRE(next != nullptr); // before: `guides` kept depth 1, and the match was never seen
    CHECK(says(*next, "TEAM-RULE"));
}

TEST_CASE("live project: a glob's old dir is watched no more", "[agent]") {
    LiveRig r;
    r.repo.write("opencode.json", R"({"instructions": ["old/*.md"]})");
    r.repo.write("old/a.md", "OLD-RULE");
    const auto live = r.open();
    r.repo.write("opencode.json", R"({"instructions": ["new/*.md"]})");
    REQUIRE(live->reload() != nullptr);
    (void)live->reload();
    r.repo.write("old/b.md", "nobody reads this");
    CHECK(live->reload() == nullptr); // before: `old` stayed scanned, and read all again
}

TEST_CASE("system prompt: a Latin-1 byte in CLAUDE.md, a skill or the branch is made valid",
          "[agent][context]") {
    // One bad byte anywhere in the system prompt and every request is refused as invalid JSON.
    constexpr std::array kBare{lol::embedded::Entry{"prompts/system.md", kEntries[0].content}};
    lol::prompt::Library lib(kBare);
    TempDir d;
    fs::create_directories(d.path() / ".git");
    d.write("CLAUDE.md", "caf\xe9 rule.");
    d.write(".claude/skills/menu/SKILL.md",
            "---\nname: menu\ndescription: the caf\xe9 menu\n---\nbody\n");
    auto ctx = ProjectContext::discover(imports::find_roots(d.path(), {}), lib);
    Environment env;
    env.git = "branch caf\xe9, 0 changed";
    auto r = system_prompt(lib, env, ctx, "tmp/lol");
    REQUIRE(r);
    CHECK(lol::simd::valid_utf8(*r) == *r);
    CHECK(r->contains("caf\xef\xbf\xbd rule.")); // U+FFFD where the byte was
    CHECK(r->contains("branch caf\xef\xbf\xbd"));
}

TEST_CASE("environment: the one name python goes by here is said", "[agent][context]") {
    // Seen in 3 of 19 real runs: a turn spent on `python: command not found`.
    TempDir d;
    TempDir bin;
    const auto install = [&bin](const char* name) {
        bin.write(name, "#!/bin/sh\n");
        fs::permissions(bin.path() / name, fs::perms::owner_all);
    };
    std::string said;
    SECTION("python3 alone") {
        install("python3");
        said = " (python3, no python)";
    }
    SECTION("python alone") {
        install("python");
        said = " (python, no python3)";
    }
    SECTION("both") {
        install("python");
        install("python3");
    }
    SECTION("neither") {
    }
    const auto dirs = bin.path().string();
    const lol::test::ScopedEnv path{{"PATH", dirs.c_str()}};
    FakeShell none;
    none.on("git", 128, "fatal: not a git repository");
    const auto env = run_co(
        [](FakeShell& shell, const fs::path& dir) -> asio::awaitable<Environment> {
            co_return co_await probe_environment(shell, dir, "m", "m");
        },
        none,
        d.path());
    CHECK(env.os.contains("python") == !said.empty());
    CHECK(env.os.ends_with(said));
}

TEST_CASE("environment: the date is the user's, not UTC's", "[agent][context]") {
    // UTC+14 (POSIX TZ: the sign is reversed): from 10:00 UTC on, it is already tomorrow there.
    struct Retzset {
        Retzset() = default;
        Retzset(const Retzset&) = delete;
        Retzset& operator=(const Retzset&) = delete;
        Retzset(Retzset&&) = delete;
        Retzset& operator=(Retzset&&) = delete;

        ~Retzset() { ::tzset(); }
    } const retzset; // declared before the guard: re-reads TZ after the guard puts it back

    const lol::test::ScopedEnv tz{{"TZ", "LOL-14"}};
    ::tzset();
    TempDir d;
    FakeShell none;
    none.on("git", 128, "fatal: not a git repository");
    const auto env = run_co(
        [](FakeShell& shell, const fs::path& dir) -> asio::awaitable<Environment> {
            co_return co_await probe_environment(shell, dir, "m", "m");
        },
        none,
        d.path());
    const auto there = std::time(nullptr) + (static_cast<std::time_t>(14) * 3600);
    std::tm tm{};
    ::gmtime_r(&there, &tm);
    std::array<char, 16> want{};
    (void)std::strftime(want.data(), want.size(), "%Y-%m-%d", &tm);
    CHECK(env.date == std::string(want.data()));
}

TEST_CASE("system prompt: the environment is the volatile tail, the rest a stable block",
          "[agent][context]") {
    const std::string full = "SYS\n# Project instructions\nrules\n# Environment\n- date: "
                             "2026-12-20\n- staff: a + b\n\nGPT ADDON";
    const auto split = split_volatile(full);
    CHECK(split.stable == "SYS\n# Project instructions\nrules");
    CHECK(split.tail == "# Environment\n- date: 2026-12-20\n- staff: a + b\n\nGPT ADDON");
    // A resume a day later, with another staff: the stable block is byte for byte the same.
    const auto later = split_volatile("SYS\n# Project instructions\nrules\n# Environment\n- date: "
                                      "2026-12-21\n- staff: c\n\nGPT ADDON");
    CHECK(later.stable == split.stable);
    // No environment heading: all of it is stable.
    const auto plain = split_volatile("just a prompt");
    CHECK(plain.stable == "just a prompt");
    CHECK(plain.tail.empty());
}

TEST_CASE("environment: the remote, and whether PRs work there", "[agent][context]") {
    struct Row {
        std::string_view listing; // of `git remote -v`
        std::optional<bool> prs;
        std::string_view line;
    };

    static const std::vector<Row> kRows{
        {"", false, "none"},
        {"origin\t/srv/git/calc.git (fetch)\norigin\t/srv/git/calc.git (push)\n",
         false,
         "origin, a repository by path: no GitHub, so no PRs, and no login changes that"},
        {"origin\tfile:///srv/git/calc.git (fetch)\n",
         false,
         "origin, a repository by path: no GitHub, so no PRs, and no login changes that"},
        {"origin\t./odd:name/calc (fetch)\n",
         false,
         "origin, a repository by path: no GitHub, so no PRs, and no login changes that"},
        {"fork\thttps://github.com/me/calc (fetch)\norigin\t"
         "git@github.com:team/calc.git (fetch)\n",
         true,
         "origin on github.com: PRs work"},
        {"upstream\tssh://git@Git.Example.org:2222/team/calc.git (fetch)\n",
         false,
         "upstream on git.example.org: no GitHub that gh knows, so no PRs from here"},
        {"origin\thttps://github.com/team/calc.git (fetch)\n",
         false,
         "origin on github.com, but no PRs from here: gh is missing or not logged in (`gh auth "
         "login` is the user's to run)"},
        // An alias from the user's ssh config: no host to log in to by that name.
        {"origin\tgithub-work:team/calc.git (fetch)\n",
         false,
         "origin on github-work, but no PRs from here: gh is missing or not logged in (`gh auth "
         "login` is the user's to run)"},
        {"origin\thttps://acme.ghe.com/team/calc.git (fetch)\n",
         false,
         "origin on acme.ghe.com, but no PRs from here: gh is missing or not logged in (`gh auth "
         "login --hostname acme.ghe.com` is the user's to run)"},
        {"origin\thttps://git.example.org/team/calc.git (fetch)\n",
         std::nullopt,
         "origin on git.example.org"},
        // A credential never shows, whatever is odd about the URL.
        {"origin\thttps://bot:s3cr3t@git.example.org/team/calc.git (fetch)\n",
         true,
         "origin on git.example.org: PRs work"},
        {"origin\thttps://s3cr3t/more@git.example.org/team/calc.git (fetch)\n",
         std::nullopt,
         "origin on a host lol cannot tell"},
        {"origin\thttps://[2001:db8::1]:8443/team/calc.git (fetch)\n",
         std::nullopt,
         "origin on [2001:db8::1]"},
    };
    TempDir d;
    for (const auto& row : kRows) {
        CAPTURE(row.listing);
        FakeShell git;
        git.on("git status",
               0,
               std::format("# branch.head main\n? new.txt\n{}\n{}{}\nnew.txt\n",
                           kRemotesMarker,
                           row.listing,
                           kTreeMarker));
        auto env = run_co(
            [](FakeShell& shell, const fs::path& dir) -> asio::awaitable<Environment> {
                co_return co_await probe_environment(shell, dir, "m", "m");
            },
            git,
            d.path());
        CHECK(env.git == "branch main, 0 changed, 1 untracked");
        CHECK(env.tree == "  new.txt\n");
        env.prs = row.prs;
        const auto text = env.render();
        CHECK(text.contains(std::format("untracked\n- remote: {}\n- tree", row.line)));
        CHECK_FALSE(text.contains("s3cr3t"));
    }
    // Outside a repository, and where git did not say, nothing is claimed.
    CHECK_FALSE(Environment{}.render().contains("- remote:"));
}

// Seen: rows added to and deleted from the project's own database, which git ignores, "to test".
TEST_CASE("environment: the user's data files are named before anything can touch them",
          "[agent][context]") {
    Environment env;
    CHECK_FALSE(env.render().contains("data files"));
    env.data_files = {"data/todo.db"};
    CHECK(env.render().contains("- data files (the user's: try things on a copy): data/todo.db\n"));
    env.data_files = {"a.db", "b.db", "c.db", "d.db", "e.db", "f\ng.db", "h.db"};
    CHECK(env.render().contains("a copy): a.db, b.db, c.db, d.db, e.db and 2 more\n"));
    env.data_files = {"f\n- user: x.db"}; // a name is one line, whatever it holds
    CHECK(env.render().contains("a copy): f\\n- user: x.db\n"));
}

TEST_CASE("environment: where the user is, only when it is known to matter", "[agent][context]") {
    Environment env;
    env.staff = "main: m";
    CHECK_FALSE(env.render().contains("- user:"));
    env.user = "away (`lol -p`): `ask` ends the run";
    CHECK(env.render().contains("- staff: main: m\n- user: away (`lol -p`): `ask` ends the run\n"
                                "- git: "));
}

TEST_CASE("system prompt: the scratchpad and its rule are in the volatile environment block",
          "[agent][context][prompt]") {
    Environment env;
    env.cwd = "/work/repo";
    auto without = system_prompt(lol::prompt::Library::builtin(), env, ProjectContext{}, "tmp/lol");
    REQUIRE(without);
    CHECK_FALSE(without->contains("- scratchpad:")); // none could be made: no line, no dead path
    CHECK(without->contains("scripts, temp files: the scratchpad"));

    env.scratchpad = "/tmp/lol-1000/scratchpad/7";
    auto with = system_prompt(lol::prompt::Library::builtin(), env, ProjectContext{}, "tmp/lol");
    REQUIRE(with);
    const auto split = split_volatile(*with);
    CHECK_FALSE(split.stable.contains("/tmp/lol-1000")); // the cached part is the same per session
    CHECK(split.tail.contains("- cwd: /work/repo\n- scratchpad: /tmp/lol-1000/scratchpad/7 ("));
    CHECK(split.tail.contains("`python3 /tmp/lol-1000/scratchpad/7/x.py`"));
    CHECK(split.tail.contains("deleted when lol exits"));
}
