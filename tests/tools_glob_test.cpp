#include "lol/tools/builtin.hpp"

#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>

using lol::test::put;
using lol::test::ToolHarness;
using namespace lol::tools;

namespace {

void touch(const std::filesystem::path& p, int minutes_ago) {
    std::filesystem::last_write_time(
        p, std::filesystem::file_time_type::clock::now() - std::chrono::minutes(minutes_ago));
}

} // namespace

TEST_CASE("glob: a path that is not a directory is an error", "[tools][glob]") {
    ToolHarness h;
    (void)put(h.dir, "file.txt", "x");
    auto r = h.call(glob_tool(), {{"pattern", "*"}, {"path", "file.txt"}});
    CHECK(r.is_error);
    r = h.call(glob_tool(), {{"pattern", "*"}, {"path", "missing"}});
    CHECK(r.is_error);
}

TEST_CASE("glob: a brace pattern past the budget is an error", "[tools][glob]") {
    ToolHarness h;
    std::string pattern;
    for (int i = 0; i < 12; ++i) {
        pattern += "{a,b}";
    }
    const auto r = h.call(glob_tool(), {{"pattern", pattern}});
    CHECK(r.is_error);
    CHECK(r.content.find("brace alternatives") != std::string::npos);
}

TEST_CASE("glob: a literal prefix through a symlink is not followed", "[tools][glob]") {
    ToolHarness h;
    (void)put(h.dir, "src/real/x.ts", "x");
    std::filesystem::create_directory_symlink(h.dir / "src/real", h.dir / "src/link");
    CHECK(h.call(glob_tool(), {{"pattern", "src/link/*.ts"}}).content ==
          "no files match src/link/*.ts");
    CHECK(h.call(glob_tool(), {{"pattern", "src/**/*.ts"}}).content == "src/real/x.ts");
}

TEST_CASE("glob: a literal prefix inside an ignored directory matches nothing", "[tools][glob]") {
    ToolHarness h;
    std::filesystem::create_directories(h.dir / ".git");
    (void)put(h.dir, ".gitignore", "gen/\n");
    (void)put(h.dir, "gen/out.ts", "x");
    (void)put(h.dir, "src/a.ts", "x");
    CHECK(h.call(glob_tool(), {{"pattern", "gen/*.ts"}}).content == "no files match gen/*.ts");
    CHECK(h.call(glob_tool(), {{"pattern", "**/*.ts"}}).content == "src/a.ts");
}

TEST_CASE("glob: no match says so", "[tools][glob]") {
    ToolHarness h;
    const auto r = h.call(glob_tool(), {{"pattern", "**/*.nothing"}});
    CHECK_FALSE(r.is_error);
    CHECK(r.content == "no files match **/*.nothing");
}

TEST_CASE("glob: newest first, cwd-relative, gitignore and prunes honoured", "[tools][glob]") {
    ToolHarness h;
    touch(put(h.dir, "src/old.ts", "x"), 30);
    touch(put(h.dir, "src/api/new.ts", "x"), 1);
    touch(put(h.dir, "src/api/mid.tsx", "x"), 10);
    (void)put(h.dir, "src/api/skip.js", "x");
    (void)put(h.dir, "node_modules/dep/index.ts", "x");
    (void)put(h.dir, ".gitignore", "gen/\n");
    (void)put(h.dir, "gen/out.ts", "x");
    (void)put(h.dir, ".git/hooks/x.ts", "x");
    (void)put(h.dir, "tmp/lol/out/x.ts", "x");

    auto r = h.call(glob_tool(), {{"pattern", "**/*.{ts,tsx}"}});
    CHECK(r.content == "src/api/new.ts\nsrc/api/mid.tsx\nsrc/old.ts");

    // `*` stays in one directory; the walk starts at the literal prefix
    r = h.call(glob_tool(), {{"pattern", "src/api/*.ts"}});
    CHECK(r.content == "src/api/new.ts");
    r = h.call(glob_tool(), {{"pattern", "*.ts"}, {"path", "src"}});
    CHECK(r.content == "src/old.ts");

    // an explicit prefix inside a pruned dir is honoured
    r = h.call(glob_tool(), {{"pattern", "node_modules/dep/*.ts"}});
    CHECK(r.content == "node_modules/dep/index.ts");
}

TEST_CASE("glob: caps at 500 and says how many more", "[tools][glob]") {
    ToolHarness h;
    for (int i = 0; i < 503; ++i) {
        (void)put(h.dir, "many/f" + std::to_string(i) + ".txt", "");
    }
    const auto r = h.call(glob_tool(), {{"pattern", "many/*.txt"}});
    CHECK(
        r.content.ends_with("\n3 more; narrow the pattern (a directory prefix, an extension) or "
                            "search inside one: glob {pattern: \"many/*.txt\", path: \"<dir>\"}"));
}

TEST_CASE("glob: a directory symlink loop is not followed", "[tools][glob]") {
    ToolHarness h;
    (void)put(h.dir, "a/x.txt", "x");
    std::filesystem::create_directory_symlink(h.dir.path(), h.dir / "a/loop");
    const auto r = h.call(glob_tool(), {{"pattern", "**/*.txt"}});
    CHECK(r.content == "a/x.txt");
}

TEST_CASE("glob: outside a repo, a literal prefix honours the base's .gitignore", "[tools][glob]") {
    ToolHarness h; // a temp dir: no .git above it
    (void)put(h.dir, ".gitignore", "gen/\n");
    (void)put(h.dir, "gen/out.ts", "x");
    (void)put(h.dir, "src/a.ts", "x");
    CHECK(h.call(glob_tool(), {{"pattern", "**/*.ts"}}).content == "src/a.ts");
    CHECK(h.call(glob_tool(), {{"pattern", "gen/*.ts"}}).content == "no files match gen/*.ts");
}

TEST_CASE("glob: brace alternatives share one walk that enters only their prefixes",
          "[tools][glob]") {
    ToolHarness h;
    touch(put(h.dir, "src/a.cpp", "x"), 3);
    touch(put(h.dir, "tests/b_test.cpp", "x"), 2);
    touch(put(h.dir, "docs/c.cpp", "x"), 1);
    touch(put(h.dir, "src/deep/d.hpp", "x"), 4);
    const auto r = h.call(glob_tool(), {{"pattern", "{src/**/*.{cpp,hpp},tests/*_test.cpp}"}});
    CHECK(r.content == "tests/b_test.cpp\nsrc/a.cpp\nsrc/deep/d.hpp");
    // the same file named by two alternatives is listed once
    CHECK(h.call(glob_tool(), {{"pattern", "{src/a.cpp,**/a.cpp}"}}).content == "src/a.cpp");
}

TEST_CASE("glob: a tracked build/ is listed, an untracked dist/ is pruned and said",
          "[tools][glob]") {
    ToolHarness h;
    (void)put(h.dir, "build/gen.cpp", "x");
    (void)put(h.dir, "dist/out.cpp", "x");
    (void)put(h.dir, "src/a.cpp", "x");
    REQUIRE_FALSE(
        h.call(bash_tool(), {{"command", "git init -q && git add build/gen.cpp src/a.cpp"}})
            .is_error);
    const auto r = h.call(glob_tool(), {{"pattern", "**/*.cpp"}});
    INFO(r.content);
    CHECK(r.content.find("build/gen.cpp") != std::string::npos);
    CHECK(r.content.find("dist/out.cpp") == std::string::npos);
    CHECK(r.content.find("[1 dirs pruned: dist") != std::string::npos);
    // named as the prefix, the untracked dir is walked
    CHECK(h.call(glob_tool(), {{"pattern", "dist/*.cpp"}}).content == "dist/out.cpp");
    // ... also beside an alternative that covers everything
    const auto mixed = h.call(glob_tool(), {{"pattern", "{dist/*.cpp,*.hpp}"}});
    INFO(mixed.content);
    CHECK(mixed.content.find("dist/out.cpp") != std::string::npos);
}

TEST_CASE("glob: errors and empty results name the call to try next", "[tools][glob]") {
    ToolHarness h;
    (void)put(h.dir, "src/deep/a.ts", "x");
    auto r = h.call(glob_tool(), {{"pattern", "*.ts"}, {"path", "srx"}});
    CHECK(r.is_error);
    CHECK(r.content == "srx: not a directory; did you mean path \"src\"?");
    r = h.call(glob_tool(), {{"pattern", "*.ts"}});
    CHECK(r.content == "no files match *.ts\n[in subdirectories too: glob {pattern: \"**/*.ts\"}]");
}
