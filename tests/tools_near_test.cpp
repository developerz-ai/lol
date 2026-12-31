// Near-miss suggestions: the closest names and paths to one a tool call got slightly wrong.

#include "lol/tools/near.hpp"

#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using lol::test::put;
using lol::test::TempDir;
using namespace lol::tools;

TEST_CASE("near: distance counts edits and a swap, ignores case, stops at the limit",
          "[tools][near]") {
    CHECK(near_distance("walker", "walker", 2) == 0U);
    CHECK(near_distance("walker", "Walker", 2) == 0U);
    CHECK(near_distance("walker", "wlaker", 2) == 1U); // one swap
    CHECK(near_distance("walk", "walker", 2) == 2U);
    CHECK_FALSE(near_distance("walk", "talker_long", 2));
    CHECK_FALSE(near_distance("abc", "xyz", 2));
}

TEST_CASE("near: closest first, typos before prefixes, exact left out", "[tools][near]") {
    const std::vector<std::string> names{
        "render_grep", "render_glob", "grep_rg", "render", "rendering_helper", "render_grep"};
    CHECK(nearest("rendr_grep", names) == std::vector<std::string>{"render_grep"});
    // `render` shares a prefix: after the typo match; `rendering_helper` shares too little
    CHECK(nearest("render_grep", names, 5) == std::vector<std::string>{"render_glob", "render"});
    CHECK(nearest("zzz", names).empty());
}

TEST_CASE("near: a missing path is mended one component at a time", "[tools][near]") {
    const TempDir t;
    (void)put(t, "src/tools/walk.cpp", "x");
    CHECK(nearest_path(t / "src/tool/walk.cpp", t.path()) == t / "src/tools/walk.cpp");
    CHECK(nearest_path(t / "src/tools/wlak.cpp", t.path()) == t / "src/tools/walk.cpp");
    CHECK_FALSE(nearest_path(t / "qqqqqq/x", t.path()));
    CHECK_FALSE(nearest_path(t / "src", t.path())); // it exists: nothing to mend
    // the right path from the wrong place: a `/` too many, or from the top after a `cd src`
    CHECK(nearest_path("/src/tools/walk.cpp", t.path()) == t / "src/tools/walk.cpp");
    CHECK(nearest_path(t / "src/src/tools/walk.cpp", t / "src") == t / "src/tools/walk.cpp");
}

TEST_CASE("near: a glob is taken as the search under its root means it", "[tools][near]") {
    const TempDir t;
    (void)put(t, "src/api/a.ts", "x");
    const auto root = t / "src";
    const auto meant = [&](std::string_view glob) { return meant_glob(glob, root, t.path()); };
    CHECK(meant("src/api/*.ts") == "api/*.ts"); // from the cwd, though the path is src already
    CHECK(meant("!src/api/**") == "!api/**");
    CHECK(meant("api") == "api/**"); // a directory: what is in it
    CHECK(meant("api/") == "api/**");
    CHECK(meant(".") == "**");
    CHECK(meant("*.ts,*.tsx") == "{*.ts,*.tsx}");
    CHECK(meant("*.ts, *.tsx") == "{*.ts,*.tsx}");
    CHECK(meant("my notes.md, b.ts") == "{my notes.md,b.ts}");
    CHECK(meant("report, final.txt") == "report, final.txt"); // one name with a comma in it
    (void)put(t, "src/a.b, c.d", "x");
    CHECK(meant("a.b, c.d") == "a.b, c.d"); // so is this one: it is there
    for (const std::string_view same :
         {"", "*.ts", "api/*.ts", "**/*.{ts,tsx}", "a.ts", "other/x.ts", "/api/*.ts"}) {
        CHECK(meant(same) == same);
    }
    // Segments that no path has: with them nothing matched, and nothing said why.
    CHECK(meant("./api/*.ts") == "api/*.ts");
    CHECK(meant("./src/api/*.ts") == "api/*.ts");
    CHECK(meant("api//*.ts") == "api/*.ts");
    CHECK(meant("api/./*.ts") == "api/*.ts");
    CHECK(meant("lib/../api/*.ts") == "api/*.ts");
    CHECK(meant("./**/*.ts") == "**/*.ts");
    CHECK(meant("./") == "**");
    CHECK(meant("!./api/**") == "!api/**");
    CHECK(meant("{./api/*.ts,*.md}") == "{api/*.ts,*.md}");
    CHECK(meant("{src/api,src/other/*.md}") == "{api/**,other/*.md}");
    CHECK(meant("{a,b/../c}.ts") == "{a.ts,c.ts}");
    CHECK(meant("*/../a.ts") == "*/../a.ts"); // of any directory: which, only the search knows
    // A leading `/` is the file system's, but in grep the search root's.
    const auto in_grep = [&](std::string_view glob) {
        return meant_glob(glob, root, t.path(), LeadingSlash::search_root);
    };
    CHECK(meant("/api") == "/api");
    CHECK(in_grep("/api") == "/api/**");
    CHECK(meant(root.string()) == root.string() + "/**");
    CHECK(in_grep((root / "api/*.ts").string()) == "/api/*.ts");
    CHECK(in_grep((root / "api").string()) == "/api/**");
    CHECK(in_grep("./api/*.ts") == "api/*.ts");
    CHECK(in_grep("./*.ts") == "/*.ts"); // here, where `*.ts` alone is anywhere
    CHECK(in_grep("{./*.ts,*.md}") == "{/*.ts,*.md}");
    (void)put(t, "src/src/b.ts", "x"); // there is a src in src: that one is meant
    CHECK(meant("src/*.ts") == "src/*.ts");
}
