#include "lol/agent/frontmatter.hpp"
#include "lol/agent/glob.hpp"
#include "lol/prompt/library.hpp"
#include "lol/prompt/render.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string>
#include <string_view>
#include <vector>

using lol::prompt::Var;

TEST_CASE("render: an unknown placeholder is an error, not a literal", "[agent][prompt]") {
    std::array vars{Var{"goal", "ship it"}};
    auto r = lol::prompt::render("Goal: {{goal}}\nItems: {{done_when}}", vars);
    REQUIRE_FALSE(r);
    CHECK(r.error().message.find("{{done_when}}") != std::string::npos);
}

TEST_CASE("render: fills every placeholder, leaves non-placeholders alone", "[agent][prompt]") {
    std::array vars{Var{"a", "1"}, Var{"b_2", "two"}};
    auto r = lol::prompt::render("{{a}}+{{b_2}}={{a}} {{ not }} {x} {{}} }}", vars);
    REQUIRE(r);
    CHECK(*r == "1+two=1 {{ not }} {x} {{}} }}");
}

TEST_CASE("placeholders: distinct names in order of first use", "[agent][prompt]") {
    auto names = lol::prompt::placeholders("{{b}} {{a}} {{b}} {{c_1}}");
    CHECK(names == std::vector<std::string_view>{"b", "a", "c_1"});
}

TEST_CASE("library: lookup by path and prefix", "[agent][prompt]") {
    std::array entries{lol::embedded::Entry{"prompts/system.md", "sys"},
                       lol::embedded::Entry{"skills/verify/SKILL.md", "v"},
                       lol::embedded::Entry{"skills/review/SKILL.md", "r"}};
    lol::prompt::Library lib(entries);
    CHECK(lib.get("prompts/system.md") == "sys");
    CHECK_FALSE(lib.get("prompts/missing.md"));
    CHECK(lib.under("skills/").size() == 2);
}

TEST_CASE("frontmatter: none, broken and BOM files are all body", "[agent][frontmatter]") {
    CHECK(lol::agent::parse_frontmatter("plain").body == "plain");
    auto unclosed = lol::agent::parse_frontmatter("---\nname: x\nno fence");
    CHECK(unclosed.fields.empty());
    CHECK(unclosed.body == "---\nname: x\nno fence");
    auto bom = lol::agent::parse_frontmatter("\xEF\xBB\xBF---\nname: y\n---\nbody");
    CHECK(bom.get("name") == "y");
    CHECK(bom.body == "body");
}

TEST_CASE("frontmatter: scalars, quoted, inline and block lists", "[agent][frontmatter]") {
    auto fm = lol::agent::parse_frontmatter("---\r\n"
                                            "description: \"Review a diff, then report\"\r\n"
                                            "model: 'opus'\r\n"
                                            "tools: read, grep\r\n"
                                            "globs: [\"src/**/*.ts\", lib/*.ts]\r\n"
                                            "alwaysApply: false\r\n"
                                            "applyTo:\r\n"
                                            "  - \"**/*.py\"\r\n"
                                            "  - docs/**\r\n"
                                            "---\r\n"
                                            "Body here.\n");
    CHECK(fm.get("description") == "Review a diff, then report");
    CHECK(fm.get("model") == "opus");
    CHECK(fm.list("tools") == std::vector<std::string>{"read", "grep"});
    CHECK(fm.list("globs") == std::vector<std::string>{"src/**/*.ts", "lib/*.ts"});
    CHECK(fm.list("applyTo") == std::vector<std::string>{"**/*.py", "docs/**"});
    CHECK(fm.get("alwaysApply") == "false");
    CHECK_FALSE(fm.get("missing"));
    CHECK(fm.body == "Body here.\n");
}

TEST_CASE("frontmatter: lists keep brace groups and quoted commas whole", "[agent][frontmatter]") {
    auto fm = lol::agent::parse_frontmatter("---\n"
                                            "applyTo: \"**/*.{ts,tsx}\"\n"
                                            "two: \"*.ts,*.py\"\n"
                                            "globs: [\"a,b.md\", '{x,y}/*', c]\n"
                                            "block:\n"
                                            "  - \"one, still one\"\n"
                                            "---\n");
    CHECK(fm.list("applyTo") == std::vector<std::string>{"**/*.{ts,tsx}"});
    CHECK(fm.list("two") == std::vector<std::string>{"*.ts", "*.py"});
    CHECK(fm.list("globs") == std::vector<std::string>{"a,b.md", "{x,y}/*", "c"});
    CHECK(fm.list("block") == std::vector<std::string>{"one, still one"});
}

TEST_CASE("frontmatter: a comma inside a [...] class never splits a glob", "[agent][frontmatter]") {
    auto fm = lol::agent::parse_frontmatter("---\n"
                                            "applyTo: \"src/file[ab,].ts\"\n"
                                            "two: \"a[,]b.ts,c.ts\"\n"
                                            "---\n");
    CHECK(fm.list("applyTo") == std::vector<std::string>{"src/file[ab,].ts"});
    CHECK(fm.list("two") == std::vector<std::string>{"a[,]b.ts", "c.ts"});
}

TEST_CASE("glob: segments, double star, classes, braces, basenames", "[agent][glob]") {
    using lol::agent::glob_match;
    CHECK_FALSE(glob_match("src/*.cpp", "src/net/a.cpp"));
    CHECK(glob_match("src/*.cpp", "src/a.cpp"));
    CHECK(glob_match("src/**", "src/net/deep/a.cpp"));
    CHECK_FALSE(glob_match("src/**", "srcx/a.cpp"));
    CHECK(glob_match("**/x/*.ts", "a/b/x/c.ts"));
    CHECK(glob_match("**/x/*.ts", "x/c.ts"));
    CHECK(glob_match("*.ts", "deep/dir/file.ts"));
    CHECK_FALSE(glob_match("*.ts", "deep/dir/file.tsx"));
    CHECK(glob_match("src/{net,store}/**", "src/store/db.cpp"));
    CHECK_FALSE(glob_match("src/{net,store}/**", "src/ui/x.cpp"));
    CHECK(glob_match("file[0-9].txt", "file7.txt"));
    CHECK_FALSE(glob_match("file[!0-9].txt", "file7.txt"));
    CHECK(glob_match("src/net", "src/net/a.cpp"));
    CHECK(glob_match("src/net/", "src/net/a.cpp"));
    CHECK(glob_match("./src/a.cpp", "src/a.cpp"));
    CHECK_FALSE(glob_match("src/ne?/a", "src/n/x/a"));
}

TEST_CASE("glob: brace groups match lazily, never multiplied out up front", "[agent][glob]") {
    using lol::agent::glob_match;
    // 4^12 = 16.7M alternatives if expanded first; lazily it is a few dozen steps.
    std::string pattern;
    std::string path;
    for (int i = 0; i < 12; ++i) {
        pattern += "{a,b,c,d}";
        path += "d";
    }
    CHECK(glob_match(pattern, path));
    CHECK_FALSE(glob_match(pattern, path + "x"));
    CHECK(glob_match("src/{net,{store,ui}}/*.cpp", "src/ui/a.cpp"));
    CHECK(glob_match("*.{ts,tsx}", "deep/main.tsx"));
    CHECK(glob_match("{src/net,src/ui}", "src/ui/a.cpp")); // literal alternatives own their dirs
    CHECK(glob_match("{unbalanced", "{unbalanced"));
}

// Found by the fuzzer: with a `**` between them each alternative settled the rest of the pattern
// anew, from each place in the path, so these 12 groups took longer than anybody waits.
TEST_CASE("glob: what lies behind a brace group is settled once for its alternatives",
          "[agent][glob]") {
    std::string pattern;
    for (int i = 0; i < 12; ++i) {
        pattern += "**{,,b}";
    }
    CHECK_FALSE(lol::agent::glob_match_anchored(pattern + "x", std::string(60, 'a')));
    CHECK(lol::agent::glob_match_anchored(pattern + "x", std::string(60, 'a') + "x"));
}

TEST_CASE("glob: what begins in an alternative can end behind its group", "[agent][glob]") {
    using lol::agent::glob_match_anchored;
    CHECK_FALSE(glob_match_anchored("{a,b}*", "x/y"));
    CHECK(glob_match_anchored("{*,b}*", "x/y")); // a `**`
    CHECK(glob_match_anchored("{a,**}/b", "x/y/b"));
    CHECK(glob_match_anchored("{[a,b}c]", "c")); // the class `[ac]`
    CHECK(glob_match_anchored("x{/,y}", "x/a")); // a directory owns what is below it
    CHECK(glob_match_anchored("{{a,b},c}/{d,{e,f}}", "b/f"));
    CHECK_FALSE(glob_match_anchored("{{a,b},c}/{d,{e,f}}", "b/c"));
}

TEST_CASE("glob: anchored matching has no basename rule", "[agent][glob]") {
    using lol::agent::glob_match_anchored;
    CHECK(glob_match_anchored("README.md", "README.md"));
    CHECK_FALSE(glob_match_anchored("README.md", "docs/README.md"));
    CHECK_FALSE(glob_match_anchored("*.ts", "src/a.ts"));
    CHECK(glob_match_anchored("*.ts", "a.ts"));
    CHECK(glob_match_anchored("src/net", "src/net/a.cpp"));
    CHECK(glob_match_anchored("src/net/", "src/net/a.cpp"));
    CHECK_FALSE(glob_match_anchored("src/net", "src/network/a.cpp"));
    CHECK(glob_match_anchored("./src/**", "src/a/b.cpp"));
}

TEST_CASE("frontmatter: YAML comments are dropped, quoted scalars decoded",
          "[agent][frontmatter]") {
    auto fm = lol::agent::parse_frontmatter("---\n"
                                            "applyTo: \"**/*.py\" # Python only\n"
                                            "title: \"say \\\"hi\\\" # not a comment\"\n"
                                            "note: 'it''s fine'\n"
                                            "issue: fix #42 # trailing\n"
                                            "globs:\n"
                                            "  - \"src/**\" # sources\n"
                                            "  - docs/** # docs\n"
                                            "---\n"
                                            "Body.\n");
    CHECK(fm.list("applyTo") == std::vector<std::string>{"**/*.py"});
    CHECK(fm.get("title") == "say \"hi\" # not a comment");
    CHECK(fm.get("note") == "it's fine");
    CHECK(fm.get("issue") == "fix");
    CHECK(fm.list("globs") == std::vector<std::string>{"src/**", "docs/**"});
}

TEST_CASE("glob: stacked ** segments never backtrack exponentially", "[agent][glob]") {
    using lol::agent::glob_match;
    std::string pattern;
    std::string path;
    for (int i = 0; i < 20; ++i) {
        pattern += "**/";
        path += "d/";
    }
    CHECK_FALSE(glob_match(pattern + "missing.txt", path + "x.txt")); // returns at once
    CHECK(glob_match(pattern + "x.txt", path + "x.txt"));
    CHECK(glob_match("**/**/*.ts", "a/b/c.ts"));
}
