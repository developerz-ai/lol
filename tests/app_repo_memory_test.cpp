#include "lol/app/repo_memory.hpp"
#include "lol/store/kv.hpp"

#include "support/temp_dir.hpp"
#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace lol;
using namespace lol::app;
using namespace std::chrono_literals;
using Kind = RepoFact::Kind;
using lol::test::must;

namespace {

constexpr std::chrono::sys_seconds kDay = std::chrono::sys_days{std::chrono::December / 21 / 2026};

bool nowhere(std::string_view /*program*/) {
    return false;
}

RepoFact suite(std::string name, int exit = 0, std::chrono::milliseconds took = 65s) {
    return {.name = std::move(name),
            .exit = exit,
            .took = exit == 0 ? took : 0ms,
            .last = kDay,
            .greens = exit == 0 ? 1 : 0};
}

RepoFact flaky(std::string name) {
    return {
        .kind = Kind::test, .name = std::move(name), .exit = 0, .last = kDay, .both_ways = kDay};
}

RepoFacts noted(const std::vector<RepoFact>& seen) {
    RepoFacts out;
    for (const auto& fact : seen) {
        note(out, fact);
    }
    return out;
}

// What one run proves, its calls as RunFacts tells of them.
struct Run {
    RepoWatch watch{nowhere};
    std::uint64_t calls = 0;

    // `files`: the id of the tree it ran on.
    void bash(const std::string& line,
              int exit,
              std::string_view printed = "",
              std::chrono::milliseconds took = 3s,
              const std::string& files = "t1",
              bool beside = false) {
        ++calls;
        const auto result = std::format("exit={} ({} ms)\n{}", exit, took.count(), printed);
        provider::ToolCall call{.id = "1", .name = "bash"};
        call.args["command"] = line;
        EndedCall ended{.line = line, .result = result, .since = kDay, .beside = beside};
        ended.shown = [](const std::string& dir) {
            return dir == "/repo" ? "" : dir.starts_with("/repo/") ? dir.substr(6) : dir;
        };
        const TreePrint print{.top = "/repo", .tree = files};
        for (auto& check : check_facts(call, {.call_id = "1", .content = result}, ended.shown)) {
            ended.checks.emplace_back(std::move(check),
                                      CheckList::Ran{.looks = {{.before = print, .after = print}},
                                                     .beside = beside,
                                                     .as_of = calls});
        }
        watch.ended(ended);
    }

    [[nodiscard]] std::vector<std::string> names(Kind kind) const {
        std::vector<std::string> out;
        for (const auto& fact : watch.seen()) {
            if (fact.kind == kind) {
                out.push_back(fact.name);
            }
        }
        return out;
    }

    [[nodiscard]] bool flaky() const {
        return std::ranges::any_of(watch.seen(), [](const RepoFact& f) {
            return f.both_ways != std::chrono::sys_seconds{};
        });
    }
};

using Names = std::vector<std::string>;

} // namespace

TEST_CASE("repo memory: no key and no path of another project is kept", "[app]") {
    const std::string command = GENERATE("API_KEY=abc make test",
                                         "TOKEN=abc make test",
                                         "make test --token abc",
                                         "DB_PASSWORD=x make test",
                                         "make test PASS=hunter2",
                                         "GITHUB_PAT=abc make test",
                                         "make test AUTH=abc",
                                         "make test «redacted»",
                                         "make test --with 0a1b2c3d4e5f6a7b8c9d0e1f",
                                         "make test URL=https://user:pw@example.com/x",
                                         "cd ../other && make test",
                                         "cd /srv/dev/other && make test",
                                         "cd ~/other && make test",
                                         "make -C /srv/other test",
                                         "make test DIR=/srv/other",
                                         "make test DIR=$OTHER",
                                         "make test DIR=${OTHER}/x",
                                         "make test DIR=$(cat dir)",
                                         "make test DIR=`cat dir`",
                                         "pytest tmp/lol/x/test_a.py",
                                         "pytest /tmp/x/test_a.py",
                                         "make test\nmake lint",
                                         "make test\x1b[31m");
    CAPTURE(command);
    CHECK_FALSE(may_keep(command));

    Run run;
    run.bash(command, 0, "", 90s);
    for (const auto& fact : run.watch.seen()) {
        CHECK((fact.name == "make test" || fact.name == "make lint"));
    }
    // Nor out of a row that somebody else wrote.
    const auto row = to_json({suite(command)});
    CHECK(must(parse_facts(row)).empty());
}

TEST_CASE("repo memory: a command that is long is not kept, an everyday one is", "[app]") {
    CHECK_FALSE(may_keep(""));
    CHECK(may_keep("pytest " + std::string(113, 'a')));
    CHECK_FALSE(may_keep("pytest " + std::string(114, 'a')));
    for (const std::string_view command : {"make -j$(nproc) test",
                                           "go test ./... -run '^TestOrder$' -count=1",
                                           "cd app && npm test",
                                           "/usr/bin/python3 -m pytest -q tests/test_a.py::test_b",
                                           "ctest --test-dir build -R 'net|store'",
                                           "CI=1 pytest -q tests/test_monkey.py"}) {
        CAPTURE(command);
        CHECK(may_keep(command));
    }
}

TEST_CASE("repo memory: flaky is only what ended both ways with nothing changed between", "[app]") {
    const std::string test = "pytest -q tests/test_race.py";
    Run run;
    run.bash(test, 1);
    SECTION("the files changed") {
        run.bash(test, 0, "", 3s, "t2");
    }
    SECTION("a command came between: it may have installed what was missing") {
        run.bash("pip install -r requirements.txt", 0);
        run.bash(test, 0);
    }
    SECTION("somebody else was at work") {
        run.bash(test, 0, "", 3s, "t1", true);
    }
    SECTION("the line did more") {
        run.bash("make deps && " + test, 0);
    }
    SECTION("it was cut off, which is no verdict") {
        run.bash(test, 143);
    }
    SECTION("it failed again") {
        run.bash(test, 1);
    }
    CHECK_FALSE(run.flaky());

    Run same;
    same.bash(test, 1);
    same.bash(test, 0);
    CHECK(same.flaky());
}

TEST_CASE("repo memory: flaky is said until it was steady for long", "[app]") {
    const std::string test = "pytest -q tests/test_race.py";
    Run run;
    run.bash(test, 1);
    run.bash(test, 0);
    auto known = noted(run.watch.seen());
    CHECK(render(known).ends_with("green, 3.0 s, flaky: ended both ways on the same files "
                                  "2026-12-21\n"));
    auto green = suite(test);
    green.kind = Kind::test;
    for (int i = 0; i < 19; ++i) {
        note(known, green);
    }
    CHECK(render(known).contains("2026-12-21 and green 19 in a row since"));
    note(known, green);
    CHECK_FALSE(render(known).contains("flaky"));
}

TEST_CASE("repo memory: a newer result takes the place of an older one", "[app]") {
    auto known = noted({suite("make test"), suite("make test", 2)});
    REQUIRE(known.size() == 1);
    CHECK(render(known).contains("`make test` red at its last run (exit 2), 65 s when green"));
    note(known, suite("make test", 0, 70s));
    CHECK(render(known).contains("`make test` green, 70 s\n"));

    SECTION("a line that timed more than the check leaves the time as it was") {
        Run run;
        run.bash("make deps && make test", 0, "", 300s);
        CHECK(run.names(Kind::suite) == Names{"make deps", "make test"});
        for (const auto& fact : run.watch.seen()) {
            note(known, fact);
        }
        CHECK(render(known).ends_with(": `make test` green, 70 s · `make deps` green\n"));
    }
    SECTION("one that was cut off is no word on the check") {
        note(known, {.kind = Kind::slow, .name = "make test", .exit = 143, .took = 303s});
        CHECK(render(known).contains("green, 70 s"));
    }
    SECTION("one that is not there any more goes") {
        note(known, suite("make test", 127));
        CHECK(known.empty());
    }
}

TEST_CASE("repo memory: a program is missing only when PATH says so, too", "[app]") {
    Run run;
    run.bash("python -m a", 127, "bash: line 2: python: command not found\n");
    run.bash("which ruff npx; command -v gh || true", 0, "");
    run.bash("bash format.sh", 1, "format.sh: line 13: pycodestyle: command not found\n");
    run.bash("make lint", 2, "make: eslint: No such file or directory\nmake: *** [lint] Error 127");
    run.bash("./x", 127, "/usr/bin/env: ‘node’: No such file or directory\n");
    run.bash("echo \"a `default` b\"", 0, "bash: line 7: default: command not found\n");
    run.bash("cat log", 0, "sh: 1: ../../x y: not found\nHTTP 404: not found\n");
    CHECK(run.names(Kind::missing) ==
          Names{"python", "ruff", "npx", "gh", "pycodestyle", "eslint", "node"});

    Run here;
    here.watch = RepoWatch{[](std::string_view name) { return name == "ruff"; }};
    here.bash("which ruff npx", 1);
    CHECK(here.names(Kind::missing) == Names{"npx"});
}

TEST_CASE("repo memory: a slow command that is no check, by its own time", "[app]") {
    Run run;
    run.bash("cd /repo && make deps 2>&1", 143, "", 303s);
    run.bash("npm ci", 0, "", 59s);
    run.bash("cd app && npm ci > /dev/null", 0, "", 60s);
    run.bash("sleep 90", 0, "", 90s);
    run.bash("curl -u me:hunter2 example.com", 0, "", 90s);
    run.bash("npm i a && npm i b", 0, "", 90s); // whose time it was nobody knows
    run.bash("make test", 0, "", 90s);
    CHECK(run.names(Kind::slow) == Names{"make deps", "cd app && npm ci"});
    CHECK(render(noted(run.watch.seen())).contains("`make deps` 303 s, exit 143"));
}

TEST_CASE("repo memory: a check of a worktree is one of the repository", "[app]") {
    Run run;
    run.bash("cd /repo/.claude/worktrees/tags && make test", 0);
    run.bash("cd .claude/worktrees/tags/app && make lint", 0);
    run.bash("make test 2>&1 | tail -3 || true", 0); // hidden: nobody knows how it ended
    CHECK(run.names(Kind::suite) == Names{"make test", "cd app && make lint"});
}

TEST_CASE("repo memory: one test out of a suite is no news to the next run", "[app]") {
    // Seen in real runs: the last word on a test the run wrote was the red one before its fix.
    Run run;
    run.bash("pytest -q tests/test_a.py::test_new", 1);
    run.bash("pytest -q", 0, "", 14s);
    run.bash("go test ./...", 0, "", 2s);
    run.bash("go test ./... -run '^(TestA|TestB)$' -count=100", 0);
    auto known = noted(run.watch.seen());
    expire(known, kDay);
    CHECK(render(known).ends_with(": `go test ./...` green, 2.0 s · `pytest -q` green, 14 s\n"));
}

TEST_CASE("repo memory: of several commands on a line each check counts, or none", "[app]") {
    Run run;
    SECTION("green: each of them is, and what is no check is left out") {
        run.bash("sed -i s/a/b/ x.py && go vet ./... && cd app && go test ./...", 0);
        CHECK(run.names(Kind::suite) == Names{"go vet ./...", "cd app && go test ./..."});
        CHECK(run.watch.seen().front().took == 0ms);
    }
    SECTION("red: nobody knows which") {
        run.bash("sed -i s/a/b/ x.py && go vet ./... && go test ./...", 1);
        CHECK(run.watch.seen().empty());
    }
}

TEST_CASE("repo memory: only so much, only so long", "[app]") {
    RepoFacts many;
    for (int i = 0; i < 12; ++i) {
        const auto n = std::to_string(i);
        note(many, suite("make s" + n));
        note(many, flaky("pytest t" + n));
        note(many, {.kind = Kind::slow, .name = "make d" + n, .took = 90s, .last = kDay});
        note(many, {.kind = Kind::missing, .name = "tool" + n, .last = kDay});
    }
    expire(many, kDay);
    const auto count = [&many](Kind kind) {
        return std::ranges::count(many, kind, &RepoFact::kind);
    };
    CHECK(count(Kind::suite) == 4);
    CHECK(count(Kind::test) == 2);
    CHECK(count(Kind::slow) == 4);
    CHECK(count(Kind::missing) == 8);
    CHECK(std::ranges::contains(many, "make s11", &RepoFact::name)); // the newest

    expire(many, kDay + std::chrono::days{14});
    CHECK(many.size() == 18);
    expire(many, kDay + std::chrono::days{14} + 1s);
    CHECK(many.size() == 6);
    expire(many, kDay + std::chrono::days{30} + 1s);
    CHECK(many.empty());
    CHECK(render(many).empty());
}

TEST_CASE("repo memory: the line of the prompt has 600 bytes at most", "[app]") {
    RepoFacts many;
    for (int i = 0; i < 8; ++i) {
        note(many, suite(std::format("make {}{}", std::string(100, 's'), i)));
    }
    note(many, {.kind = Kind::slow, .name = "make deps", .took = 90s, .last = kDay});
    note(many, flaky("pytest t"));
    note(many, {.kind = Kind::missing, .name = "ruff", .last = kDay});
    const auto line = render(many);
    CHECK(line.size() <= 600);
    CHECK(line.size() > 400);
    CHECK(std::ranges::count(line, '\n') == 1);
    CHECK(line.starts_with("- known here ("));
    CHECK(line.ends_with(" · not on PATH: ruff\n"));
    CHECK(line.contains("s7`"));       // the newest suite
    CHECK_FALSE(line.contains("s0`")); // the oldest
    CHECK_FALSE(line.contains("make deps"));
    CHECK_FALSE(line.contains("pytest"));

    many.resize(1);
    note(many, {.kind = Kind::slow, .name = "make deps", .took = 90s, .last = kDay});
    CHECK(render(many).ends_with("s0` green, 65 s · `make deps` 90 s\n"));
}

TEST_CASE("repo memory: the row comes back as it was written, a damaged one as nothing", "[app]") {
    const auto known = noted({suite("make test"),
                              suite("make lint", 2),
                              {.kind = Kind::slow, .name = "make deps", .took = 90s, .last = kDay},
                              {.kind = Kind::missing, .name = "ruff", .last = kDay}});
    CHECK(parse_facts(to_json(known)) == known);
    for (const std::string_view damaged : {"",
                                           "{",
                                           "[]",
                                           "1",
                                           R"({"v":1})",
                                           R"({"v":1,"facts":3})",
                                           R"({"v":1,"facts":[3,{},{"kind":"suite"}]})",
                                           R"({"v":1,"facts":[{"kind":"other","name":"x"}]})"}) {
        CAPTURE(damaged);
        CHECK(must(parse_facts(damaged)).empty());
    }
    CHECK_FALSE(parse_facts(R"({"v":2,"facts":[]})"));

    auto odd = must(parse_facts(
        R"({"v":1,"facts":[{"kind":"suite","name":"make test","exit":-7,"ms":-1,
        "last":-9223372036854775808,"greens":9223372036854775807,"both_ways":1e300}]})"));
    note(odd, suite("make test"));
    CHECK(render(odd).contains("`make test` green, 65 s\n"));
    expire(odd, kDay);
    CHECK(odd.size() == 1);
}

TEST_CASE("repo memory: two lols in one repository keep each other's facts", "[app]") {
    constexpr int kEach = 15;
    lol::test::TempDir dir;
    auto one = store::Db::open(dir.path() / "lol.db");
    auto two = store::Db::open(dir.path() / "lol.db");
    REQUIRE(one);
    REQUIRE(two);
    const auto many = [](store::Db& db, const std::string& name) {
        for (int i = 0; i < kEach; ++i) {
            const RepoFact fact = suite(name);
            for (auto ok = remember(db, "repo:/r", {&fact, 1}, kDay); !ok;
                 ok = remember(db, "repo:/r", {&fact, 1}, kDay)) {
            }
        }
    };
    {
        const std::jthread a([&] { many(*one, "make a"); });
        const std::jthread b([&] { many(*two, "make b"); });
    }
    const auto known = must(parse_facts(must(store::kv::get(*one, "repo:/r").value())));
    REQUIRE(known.size() == 2);
    CHECK(known[0].greens == kEach);
    CHECK(known[1].greens == kEach);
}

TEST_CASE("repo memory: a newer lol's row is not read and not written over", "[app]") {
    lol::test::TempDir dir;
    auto db = store::Db::open(dir.path() / "lol.db");
    REQUIRE(db);
    const std::string newer = R"({"v":2,"facts":[{"kind":"suite","name":"make test"}]})";
    REQUIRE(store::kv::set(*db, "repo:/r", newer));
    const RepoFact fact = suite("make test");
    CHECK(remember(*db, "repo:/r", {&fact, 1}, kDay));
    CHECK(store::kv::get(*db, "repo:/r").value() == newer);
    CHECK(recall(*db, "repo:/r", kDay, nowhere).value().empty());
}

TEST_CASE("repo memory: a program that is on PATH by now is told no more", "[app]") {
    lol::test::TempDir dir;
    auto db = store::Db::open(dir.path() / "lol.db");
    REQUIRE(db);
    CHECK(recall(*db, "repo:/r", kDay, nowhere).value().empty());
    const RepoFacts seen{{.kind = Kind::missing, .name = "ruff", .last = kDay},
                         {.kind = Kind::missing, .name = "npx", .last = kDay}};
    REQUIRE(remember(*db, "repo:/r", seen, kDay));
    CHECK(recall(*db, "repo:/r", kDay, nowhere).value().ends_with("not on PATH: npx, ruff\n"));
    const auto ruff = [](std::string_view name) { return name == "ruff"; };
    CHECK(recall(*db, "repo:/r", kDay, ruff).value().ends_with("not on PATH: npx\n"));
}

TEST_CASE("repo memory: a linked worktree has the row of its main checkout", "[app]") {
    lol::test::TempDir dir;
    const auto main = dir.path() / "shop";
    const auto put = [](const std::filesystem::path& file, std::string_view text) {
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file) << text;
    };
    const auto linked = [&](const std::filesystem::path& at, std::string_view gitdir) {
        put(at / ".git", std::format("gitdir: {}\n", gitdir));
        put(at / gitdir / "commondir", "../..\n"); // git's own mark of a linked worktree
    };
    std::filesystem::create_directories(main / ".git");
    linked(main / ".claude/worktrees/tags", (main / ".git/worktrees/tags").string());
    linked(dir.path() / "shop-fix", "../shop/.git/worktrees/shop-fix");
    CHECK(facts_key(main) == "repo:" + main.string());
    CHECK(facts_key(main / ".claude/worktrees/tags") == facts_key(main));
    CHECK(facts_key(dir.path() / "shop-fix") == facts_key(main));

    // A submodule is a repository of its own, wherever its git directory lies.
    const auto fix = dir.path() / "shop-fix";
    const auto one = dir.path() / "worktrees/one"; // a clone in a folder of that name
    put(main / "lib/.git", "gitdir: ../.git/modules/lib\n");
    put(main / "worktrees/lib/.git", "gitdir: ../../.git/modules/worktrees/lib\n");
    put(fix / "lib/.git", "gitdir: ../../shop/.git/worktrees/shop-fix/modules/lib\n");
    put(one / "lib/.git", "gitdir: ../.git/modules/lib\n");
    for (const auto& lib : {main / "lib", main / "worktrees/lib", fix / "lib", one / "lib"}) {
        CHECK(facts_key(lib) == "repo:" + lib.string());
    }
}
