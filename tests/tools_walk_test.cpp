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
        {"*.log", "a/b.log", false}, // `*` never crosses '/'
        {"a?c", "a/c", false},
        {"[!a]x", "ax", false},
        {"a/**/b", "a/xb", false},
        {"[abc", "b", false}, // unterminated class is a literal '['
        {"*.log", "b.log", true},
        {"a/**/b", "a/b", true},
        {"a/**/b", "a/x/y/b", true},
        {"**/foo", "foo", true},
        {"**/foo", "x/y/foo", true},
        {"a/**", "a/x/y", true},
        {"[a-c]x", "bx", true},
        {"[!a]x", "bx", true},
        {"\\*x", "*x", true},
        {"[abc", "[abc", true},
        {"src/*.ts", "src/a.ts", true},
        {"x**y", "xaby", true}, // `**` not a whole segment acts as `*`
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
        {"src/main.cpp", false, std::nullopt},      // no rule
        {"build", false, std::nullopt},             // dir-only rule, a file named build
        {"sub/root-only.txt", false, std::nullopt}, // anchored to this dir
        {"docs/sub/a.md", false, std::nullopt},     // `*` stops at '/'
        {"a.log", false, true},
        {"deep/x/a.log", false, true}, // unanchored: any depth
        {"keep.log", false, false},    // negation re-includes
        {"build", true, true},
        {"x/build", true, true},
        {"root-only.txt", false, true},
        {"docs/a.md", false, true},
        {"a/gen/b/c.txt", false, true},
        {"#hash", false, true},
        {"trailing", false, true},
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
