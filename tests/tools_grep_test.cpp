#include "lol/tools/builtin.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/regex_guard.hpp"
#include "lol/tools/walk.hpp"

#include "support/tools_fakes.hpp"

#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using lol::test::put;
using lol::test::TempDir;
using lol::test::ToolHarness;
using namespace lol::tools;

namespace {

void fixture(const TempDir& t) {
    std::filesystem::create_directories(t / ".git");
    (void)put(t, ".git/HEAD", "needle in git\n");
    (void)put(t, ".gitignore", "*.log\n");
    (void)put(t, "src/a.cpp", "int main() {\n  // needle one\n  return 0;\n}\n");
    (void)put(t, "src/b.hpp", "#pragma once\n// NEEDLE upper\n");
    (void)put(t, "src/deep/c.cpp", "a\nb\nneedle two\nc\nd\nneedle three\ne\n");
    (void)put(t, "debug.log", "needle in a log\n");
    (void)put(t, "node_modules/x/index.js", "needle in deps\n");
    (void)put(t, "tmp/lol/bash/1.log", "needle in scratch\n");
    (void)put(t, "tmp/lol/out/2.txt", "needle in scratch\n");
    (void)put(t, "bin.dat", std::string("needle\0binary", 13));
}

search::GrepQuery query(const TempDir& t, std::string pattern) {
    return search::GrepQuery{.pattern = std::move(pattern),
                             .root = t.path(),
                             .glob = {},
                             .context = 0,
                             .case_insensitive = false,
                             .cwd = t.path(),
                             .scratch = t / "tmp/lol"};
}

} // namespace

TEST_CASE("regex guard refuses nested quantifiers and allows the rest", "[tools][grep]") {
    for (const auto* bad :
         {"(a+)+", "(\\w*)*", "(x+y?)+$", "((ab)*c)*", "(?:a*){2,}", "(a+){3,9}"}) {
        INFO(bad);
        const auto r = search::check_regex(bad);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().find("nested quantifier") != std::string::npos);
    }
    for (const auto* good : {"a+b+",
                             "(ab)+",
                             "(a|b)*",
                             "[(a+)+]",
                             "\\(a+\\)+",
                             "(?i)foo.*bar",
                             "(a+)?",
                             "x{2}",
                             "(a*){1}"}) {
        INFO(good);
        CHECK(search::check_regex(good).has_value());
    }
}

TEST_CASE("grep: a missing path and an empty pattern are errors", "[tools][grep]") {
    ToolHarness h;
    auto r = h.call(grep_tool(), {{"pattern", "x"}, {"path", "nope"}});
    CHECK(r.is_error);
    CHECK(r.content.find("no such file") != std::string::npos);
    r = h.call(grep_tool(), {{"pattern", ""}});
    CHECK(r.is_error);
}

TEST_CASE("grep fallback: refuses a catastrophic pattern and a broken one", "[tools][grep]") {
    const TempDir t;
    fixture(t);
    CHECK_FALSE(search::grep_fallback(query(t, "(a+)+$")).has_value());
    const auto broken = search::grep_fallback(query(t, "(unclosed"));
    REQUIRE_FALSE(broken.has_value());
    CHECK(broken.error().find("invalid regex") != std::string::npos);
}

TEST_CASE("grep fallback honours .gitignore, prunes, scratch, .git and binaries", "[tools][grep]") {
    const TempDir t;
    fixture(t);
    auto found = search::grep_fallback(query(t, "needle"));
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 200) == "src/a.cpp:2:  // needle one\n"
                                              "src/deep/c.cpp:3:needle two\n"
                                              "src/deep/c.cpp:6:needle three");
}

TEST_CASE("grep fallback: context, case, glob and the max cap", "[tools][grep]") {
    const TempDir t;
    fixture(t);
    auto q = query(t, "needle");
    q.context = 1;
    q.glob = "c.cpp";
    auto found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 200) == "src/deep/c.cpp-2-b\n"
                                              "src/deep/c.cpp:3:needle two\n"
                                              "src/deep/c.cpp-4-c\n"
                                              "src/deep/c.cpp-5-d\n"
                                              "src/deep/c.cpp:6:needle three\n"
                                              "src/deep/c.cpp-7-e");

    q = query(t, "needle");
    q.case_insensitive = true;
    q.glob = "*.{hpp,cpp}";
    found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 2) == "src/a.cpp:2:  // needle one\n"
                                            "src/b.hpp:2:// NEEDLE upper\n"
                                            "2 more matches; narrow the pattern or raise max");
}

TEST_CASE("grep: rg and the fallback give the same result", "[tools][grep]") {
    if (find_program("rg").empty()) {
        SKIP("rg is not on PATH");
    }
    const TempDir t;
    fixture(t);
    ToolHarness h;
    h.cwd = t.path();
    for (const auto& [args, q] : std::vector<std::pair<boost::json::object, search::GrepQuery>>{
             {{{"pattern", "needle"}}, query(t, "needle")},
             {{{"pattern", "needle"}, {"context", 1}},
              [&] {
                  auto q = query(t, "needle");
                  q.context = 1;
                  return q;
              }()},
             {{{"pattern", "needle"}, {"case_insensitive", true}, {"glob", "*.hpp"}},
              [&] {
                  auto q = query(t, "needle");
                  q.case_insensitive = true;
                  q.glob = "*.hpp";
                  return q;
              }()},
             {{{"pattern", "needle"}, {"path", "src/deep"}},
              [&] {
                  auto q = query(t, "needle");
                  q.root = t / "src/deep";
                  return q;
              }()},
         }) {
        INFO(boost::json::serialize(args));
        auto c = h.ctx();
        c.scratch_dir = t / "tmp/lol";
        const auto via_tool = lol::test::run(h.io, grep_tool().run(args, c));
        auto fallback = search::grep_fallback(q);
        REQUIRE(fallback.has_value());
        CHECK_FALSE(via_tool.is_error);
        CHECK(via_tool.content == search::render_grep(*fallback, 200));
    }
}

TEST_CASE("grep: past max, a hit inside the kept context stays, as context", "[tools][grep]") {
    const TempDir t;
    (void)put(t, "f.txt", "hit\nhit\nafter\nx\n");
    auto q = query(t, "hit");
    q.context = 2;
    q.max = 1;
    const auto found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    const std::string want =
        "f.txt:1:hit\nf.txt-2-hit\nf.txt-3-after\n1 more matches; narrow the pattern or raise max";
    CHECK(search::render_grep(*found, 1) == want);
    if (!find_program("rg").empty()) { // the rg engine renders the same
        ToolHarness h;
        h.cwd = t.path();
        auto c = h.ctx();
        c.scratch_dir = t / "tmp/lol";
        const auto via_tool = lol::test::run(
            h.io,
            grep_tool().run(boost::json::object{{"pattern", "hit"}, {"context", 2}, {"max", 1}},
                            c));
        CHECK(via_tool.content == want);
    }
}

TEST_CASE("grep fallback keeps at most max matches and counts the rest", "[tools][grep]") {
    const TempDir t;
    std::string many;
    for (int i = 0; i < 1000; ++i) {
        many += "x\n";
    }
    (void)put(t, "a.txt", many);
    (void)put(t, "b.txt", many);
    auto q = query(t, "x");
    q.max = 3;
    const auto found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    std::size_t kept = 0;
    for (const auto& f : found->files) {
        kept += f.lines.size();
    }
    CHECK(kept == 3);
    CHECK(found->omitted == 1997);
    CHECK(search::render_grep(*found, 3).ends_with("1997 more matches; narrow the pattern or "
                                                   "raise max"));
}

TEST_CASE("grep: a glob never brings back a gitignored file", "[tools][grep]") {
    const TempDir t;
    std::filesystem::create_directories(t / ".git");
    (void)put(t, ".gitignore", "private.txt\n");
    (void)put(t, "private.txt", "needle\n");
    (void)put(t, "public.txt", "needle\n");
    ToolHarness h;
    h.cwd = t.path();
    const auto r = h.call(grep_tool(), {{"pattern", "needle"}, {"glob", "*.txt"}});
    CHECK_FALSE(r.is_error);
    CHECK(r.content == "public.txt:1:needle");
    auto q = query(t, "needle");
    q.glob = "*.txt";
    const auto found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 200) == "public.txt:1:needle");
}

TEST_CASE("grep: a file named - is searched, not stdin", "[tools][grep]") {
    const TempDir t;
    (void)put(t, "-", "needle\n");
    ToolHarness h;
    h.cwd = t.path();
    const auto r = h.call(grep_tool(), {{"pattern", "needle"}, {"path", "-"}});
    CHECK_FALSE(r.is_error);
    CHECK(r.content.ends_with(":1:needle"));
}

TEST_CASE("grep: an over-budget brace glob is an error", "[tools][grep]") {
    const TempDir t;
    auto q = query(t, "x");
    for (int i = 0; i < 12; ++i) {
        q.glob += "{a,b}";
    }
    const auto found = search::grep_fallback(q);
    REQUIRE_FALSE(found.has_value());
    CHECK(found.error().find("brace alternatives") != std::string::npos);
}

TEST_CASE("grep: no matches is a result, not an error", "[tools][grep]") {
    const TempDir t;
    fixture(t);
    ToolHarness h;
    h.cwd = t.path();
    const auto r = h.call(grep_tool(), {{"pattern", "absent-string-xyz"}});
    CHECK_FALSE(r.is_error);
    CHECK(r.content == "no matches");
}

TEST_CASE("parse_rg_json reads matches, context and non-UTF-8 lines", "[tools][grep]") {
    const auto f = search::parse_rg_json(
        R"({"type":"begin","data":{"path":{"text":"./a.txt"}}})"
        "\n"
        R"({"type":"context","data":{"path":{"text":"./a.txt"},"lines":{"text":"before\n"},"line_number":1}})"
        "\n"
        R"({"type":"match","data":{"path":{"text":"./a.txt"},"lines":{"text":"hit\n"},"line_number":2}})"
        "\n"
        R"({"type":"match","data":{"path":{"text":"b.bin"},"lines":{"bytes":"aGk="},"line_number":7}})"
        "\n"
        R"({"type":"match","data":{"path":{"bytes":"Yy5iaW4="},"lines":{"text":"yo\n"},"line_number":1}})"
        "\n"
        R"({"type":"match","data":{"path":{"text":"cut")");
    CHECK(search::render_grep(f, 10) == "a.txt-1-before\na.txt:2:hit\nb.bin:7:hi\nc.bin:1:yo");
}

TEST_CASE("grep: `--` separates context groups only when context was asked for", "[tools][grep]") {
    const TempDir t;
    (void)put(t, "f.txt", "x\nhit\nx\nx\nx\nx\nx\nhit\nx\n");
    auto q = query(t, "hit");
    auto found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 200) == "f.txt:2:hit\nf.txt:8:hit");

    q.context = 1;
    found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 200) ==
          "f.txt-1-x\nf.txt:2:hit\nf.txt-3-x\n--\nf.txt-7-x\nf.txt:8:hit\nf.txt-9-x");
}

TEST_CASE("grep: a root-anchored glob matches the path from the search root", "[tools][grep]") {
    const TempDir t;
    fixture(t);
    auto q = query(t, "needle");
    q.glob = "/src/*.cpp";
    const auto found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 200) == "src/a.cpp:2:  // needle one");
}

TEST_CASE("grep: max keeps the context after the last match it shows", "[tools][grep]") {
    const TempDir t;
    (void)put(t, "f.txt", "x\nhit\nafter\nx\nx\nx\nhit\nx\n");
    auto q = query(t, "hit");
    q.context = 1;
    const auto found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 1) ==
          "f.txt-1-x\nf.txt:2:hit\nf.txt-3-after\n1 more matches; narrow the pattern or raise max");
}
