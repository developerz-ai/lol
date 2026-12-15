#include "lol/tools/walk.hpp"

#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using lol::test::put;
using lol::test::TempDir;
using namespace lol::tools::search;

namespace {

std::vector<std::string> walked(const std::filesystem::path& root,
                                std::vector<std::filesystem::path> skip = {}) {
    std::vector<std::string> out;
    (void)walk(WalkOptions{.root = root, .skip = std::move(skip), .gitignore = true},
               [&](const WalkEntry& e) {
                   out.push_back(e.rel);
                   return true;
               });
    return out;
}

} // namespace

TEST_CASE("wildmatch refuses what git refuses", "[tools][walk]") {
    struct Row {
        const char* pattern;
        const char* path;
        bool match;
    };

    const std::vector<Row> rows{
        {.pattern = "*.log", .path = "a/b.log", .match = false}, // `*` never crosses '/'
        {.pattern = "a?c", .path = "a/c", .match = false},
        {.pattern = "[!a]x", .path = "ax", .match = false},
        {.pattern = "a/**/b", .path = "a/xb", .match = false},
        {.pattern = "[abc", .path = "b", .match = false}, // unterminated class is a literal '['
        {.pattern = "*.log", .path = "b.log", .match = true},
        {.pattern = "a/**/b", .path = "a/b", .match = true},
        {.pattern = "a/**/b", .path = "a/x/y/b", .match = true},
        {.pattern = "**/foo", .path = "foo", .match = true},
        {.pattern = "**/foo", .path = "x/y/foo", .match = true},
        {.pattern = "a/**", .path = "a/x/y", .match = true},
        {.pattern = "[a-c]x", .path = "bx", .match = true},
        {.pattern = "[!a]x", .path = "bx", .match = true},
        {.pattern = "\\*x", .path = "*x", .match = true},
        {.pattern = "[abc", .path = "[abc", .match = true},
        {.pattern = "src/*.ts", .path = "src/a.ts", .match = true},
        {.pattern = "x**y", .path = "xaby", .match = true}, // `**` not a whole segment acts as `*`
    };
    for (const auto& r : rows) {
        INFO(r.pattern << " vs " << r.path);
        CHECK(wildmatch(r.pattern, r.path) == r.match);
    }
}

TEST_CASE("expand_braces and split_glob", "[tools][walk]") {
    CHECK(expand_braces("x{y}") == std::vector<std::string>{"x{y}"});
    CHECK(expand_braces("*.{ts,tsx}") == std::vector<std::string>{"*.ts", "*.tsx"});
    CHECK(expand_braces("{a,b}/{c,d}") == std::vector<std::string>{"a/c", "a/d", "b/c", "b/d"});
    CHECK(expand_braces("{a,{b,c}}") == std::vector<std::string>{"a", "b", "c"});

    CHECK(split_glob("*.ts").prefix.empty());
    CHECK(split_glob("src/api/**/*.ts").prefix == "src/api");
    CHECK(split_glob("src/api/**/*.ts").rest == "**/*.ts");
    CHECK(split_glob("src/a.ts").prefix == "src");
    CHECK(split_glob("src/a.ts").rest == "a.ts");
    CHECK(split_glob("/abs/dir/*.c").prefix == "/abs/dir");
}

TEST_CASE("IgnoreRules: git's matching table", "[tools][walk]") {
    const auto rules = IgnoreRules::parse("# comment\n"
                                          "\n"
                                          "*.log\n"
                                          "!keep.log\n"
                                          "build/\n"
                                          "/root-only.txt\n"
                                          "docs/*.md\n"
                                          "**/gen/**\n"
                                          "\\#hash\n"
                                          "trailing   \n");

    struct Row {
        const char* rel;
        bool is_dir;
        std::optional<bool> want;
    };

    const std::vector<Row> rows{
        {.rel = "src/main.cpp", .is_dir = false, .want = std::nullopt}, // no rule
        {.rel = "build",
         .is_dir = false,
         .want = std::nullopt}, // dir-only rule, a file named build
        {.rel = "sub/root-only.txt", .is_dir = false, .want = std::nullopt}, // anchored to this dir
        {.rel = "docs/sub/a.md", .is_dir = false, .want = std::nullopt},     // `*` stops at '/'
        {.rel = "a.log", .is_dir = false, .want = true},
        {.rel = "deep/x/a.log", .is_dir = false, .want = true}, // unanchored: any depth
        {.rel = "keep.log", .is_dir = false, .want = false},    // negation re-includes
        {.rel = "build", .is_dir = true, .want = true},
        {.rel = "x/build", .is_dir = true, .want = true},
        {.rel = "root-only.txt", .is_dir = false, .want = true},
        {.rel = "docs/a.md", .is_dir = false, .want = true},
        {.rel = "a/gen/b/c.txt", .is_dir = false, .want = true},
        {.rel = "#hash", .is_dir = false, .want = true},
        {.rel = "trailing", .is_dir = false, .want = true},
    };
    for (const auto& r : rows) {
        INFO(r.rel);
        CHECK(rules.match(r.rel, r.is_dir) == r.want);
    }
}

TEST_CASE("walk never enters .git, pruned dirs, ignored dirs or symlinks", "[tools][walk]") {
    const TempDir t;
    (void)put(t, ".git/config", "x");
    (void)put(t, "node_modules/pkg/index.js", "x");
    (void)put(t, "src/ok.cpp", "x");
    (void)put(t, "ignored_dir/x.cpp", "x");
    (void)put(t, ".gitignore", "ignored_dir/\n*.tmp\n");
    (void)put(t, "src/a.tmp", "x");
    (void)put(t, "tmp/lol/bash/1.log", "x");
    std::filesystem::create_directory_symlink(t.path(), t / "src/loop");
    std::filesystem::create_symlink(t / "src/ok.cpp", t / "src/link.cpp");

    const auto files = walked(t.path(), {t / "tmp/lol"});
    CHECK(files == std::vector<std::string>{".gitignore", "src/ok.cpp"});
}

TEST_CASE("walk: deeper .gitignore beats shallower, info/exclude is the weakest", "[tools][walk]") {
    const TempDir t;
    (void)put(t, ".git/info/exclude", "*.secret\nexcluded.txt\n");
    (void)put(t, ".gitignore", "*.gen\n!excluded.txt\n");
    (void)put(t, "a/.gitignore", "!keep.gen\n");
    (void)put(t, "a/keep.gen", "x");
    (void)put(t, "a/drop.gen", "x");
    (void)put(t, "b/drop.gen", "x");
    (void)put(t, "k.secret", "x");
    (void)put(t, "excluded.txt", "x");

    const auto files = walked(t.path());
    CHECK(files ==
          std::vector<std::string>{".gitignore", "a/.gitignore", "a/keep.gen", "excluded.txt"});
}

TEST_CASE("walk of a subdirectory still honours the repo root's rules", "[tools][walk]") {
    const TempDir t;
    std::filesystem::create_directories(t / ".git");
    (void)put(t, ".gitignore", "*.log\nsrc/gen/\n");
    (void)put(t, "src/a.cpp", "x");
    (void)put(t, "src/a.log", "x");
    (void)put(t, "src/gen/b.cpp", "x");

    CHECK(walked(t / "src") == std::vector<std::string>{"a.cpp"});
}

TEST_CASE("walk stops when the callback says so", "[tools][walk]") {
    const TempDir t;
    (void)put(t, "a.txt", "x");
    (void)put(t, "b.txt", "x");
    int seen = 0;
    (void)walk(WalkOptions{.root = t.path(), .skip = {}, .gitignore = true}, [&](const WalkEntry&) {
        ++seen;
        return false;
    });
    CHECK(seen == 1);
}

TEST_CASE("display_path is cwd-relative inside the cwd, absolute outside", "[tools][walk]") {
    CHECK(display_path("/r/src/a.cpp", "/r") == "src/a.cpp");
    CHECK(display_path("/other/a.cpp", "/r") == "/other/a.cpp");
}
