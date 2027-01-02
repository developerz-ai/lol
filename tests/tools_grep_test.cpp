#include "lol/simd/utf8.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/regex_guard.hpp"
#include "lol/tools/walk.hpp"

#include "support/tools_fakes.hpp"
#include <sys/stat.h>

#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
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

TEST_CASE("regex: an escaped quote loses its backslash, and nothing else does", "[tools][grep]") {
    CHECK(search::with_quotes_as_text(R"(\'a\`)") == "'a`");
    CHECK(search::with_quotes_as_text(R"([\'"]\b\\'\\\')") == R"(['"]\b\\'\\')");
    for (const std::string_view same : {R"(\Q\'\E)", R"(\\`)", "a'b", "\\", ""}) {
        CHECK(search::with_quotes_as_text(same) == same);
    }
}

TEST_CASE("regex: a carriage return is known by each of its names", "[tools][grep]") {
    for (const std::string_view named :
         {"\r", R"(;\r?\n)", R"([\r\n]+)", R"(\R)", R"(\x0D)", R"(\x{d})", R"(\x{0D})", R"(\cM)"}) {
        CAPTURE(named);
        CHECK(search::names_cr(named));
    }
    for (const std::string_view other : {R"(\n)", R"(\\r)", R"(\s+$)", "r", R"(\x0a)", ""}) {
        CAPTURE(other);
        CHECK_FALSE(search::names_cr(other));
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
    CHECK(search::render_grep(*found, 200) == "src/a.cpp\n2:  // needle one\n\n"
                                              "src/deep/c.cpp\n3:needle two\n6:needle three");
}

TEST_CASE("grep fallback: context, case, glob and the max cap", "[tools][grep]") {
    const TempDir t;
    fixture(t);
    auto q = query(t, "needle");
    q.context = 1;
    q.glob = "c.cpp";
    auto found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 200) ==
          "src/deep/c.cpp\n2-b\n3:needle two\n4-c\n5-d\n6:needle three\n7-e");

    q = query(t, "needle");
    q.case_insensitive = true;
    q.glob = "*.{hpp,cpp}";
    found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 2) ==
          "src/a.cpp\n2:  // needle one\n\n"
          "src/b.hpp\n2:// NEEDLE upper\n\n"
          "2+ matches: the first 2 in path order are shown, nothing after src/b.hpp; narrow the "
          "pattern or raise max");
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
        "f.txt\n1:hit\n2-hit\n3-after\n\n1+ matches: the first 1 in path order "
        "are shown, nothing after f.txt; narrow the pattern or raise max";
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
        CHECK(via_tool.content ==
              want + R"(: grep {"pattern":"hit","context":2,"max":2})"); // the call to get more
    }
}

TEST_CASE("grep fallback stops at the first match past max", "[tools][grep]") {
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
    CHECK(found->more);
    REQUIRE(found->files.size() == 1); // b.txt was never read
    CHECK(found->files[0].lines.size() == 4);
    CHECK(search::render_grep(*found, 3) ==
          "a.txt\n1:x\n2:x\n3:x\n\n3+ matches: the first 3 in path order are shown, nothing after "
          "a.txt; narrow the pattern or raise max");
}

TEST_CASE("rg's stream is cut once max matches and their context are in", "[tools][grep]") {
    auto event = [](std::string_view type, std::string_view path, int line, std::string_view text) {
        return std::format(
                   R"({{"type":"{}","data":{{"path":{{"text":"{}"}},"lines":{{"text":"{}\n"}},"line_number":{}}}}})",
                   type,
                   path,
                   text,
                   line) +
               "\n";
    };
    std::string out = R"({"type":"begin","data":{"path":{"text":"a.txt"}}})"
                      "\n";
    out += event("match", "a.txt", 1, "hit");
    out += event("match", "a.txt", 2, "hit");
    out += event("context", "a.txt", 3, "after");
    out += event("match", "a.txt", 4, "hit");
    out += event("context", "a.txt", 5, "tail");
    out += event("match", "b.txt", 1, "hit");
    for (const std::size_t step : {1UZ, 7UZ, 4096UZ}) {
        search::RgCollector c(2, 1, {});
        bool stopped = false;
        std::size_t used = 0;
        for (; used < out.size() && !stopped; used += step) {
            stopped = !c.feed(std::string_view(out).substr(used, step));
        }
        INFO(step);
        CHECK(stopped); // b.txt was never needed
        const auto f = std::move(c).finish();
        CHECK(f.more);
        CHECK(search::render_grep(f, 2) ==
              "a.txt\n1:hit\n2:hit\n3-after\n\n2+ matches: the first 2 in path order are shown, "
              "nothing after a.txt; narrow the pattern or raise max");
    }
}

TEST_CASE("grep: rg is stopped early and says how many it kept", "[tools][grep]") {
    if (find_program("rg").empty()) {
        SKIP("rg is not on PATH");
    }
    const TempDir t;
    std::string many;
    for (int i = 0; i < 20'000; ++i) {
        many += "needle\n";
    }
    for (int f = 0; f < 20; ++f) {
        (void)put(t, std::format("f{}.txt", f), many);
    }
    ToolHarness h;
    h.cwd = t.path();
    const auto r = h.call(grep_tool(), {{"pattern", "needle"}, {"max", 5}});
    CHECK_FALSE(r.is_error);
    CHECK(r.content.ends_with(
        R"(5+ matches: the first 5 in path order are shown, nothing after f0.txt; narrow the pattern or raise max: grep {"pattern":"needle","max":10})"));
    CHECK(std::ranges::count(r.content, '\n') == 7);
    // DZ2: rg's threads finish in any order, so a cut result was a random part, another each time.
    CHECK(r.content == h.call(grep_tool(), {{"pattern", "needle"}, {"max", 5}}).content);
}

TEST_CASE("grep: a glob narrows to its literal prefixes and basename patterns", "[tools][grep]") {
    using N = search::GlobFilter::Narrowing;
    auto narrow = [](std::string_view g) { return search::GlobFilter(g).narrowing(); };
    CHECK(narrow("").prefixes == std::vector<std::string>{""});
    CHECK(narrow("*.ts").names == std::vector<std::string>{"*.ts"});
    const N a = narrow("src/**/*.{c,h}");
    CHECK(a.prefixes == std::vector<std::string>{"src", "src"});
    CHECK(a.names == std::vector<std::string>{"*.c", "*.h"});
    const N b = narrow("/docs/*/x.md");
    CHECK(b.prefixes == std::vector<std::string>{"docs"});
    CHECK(b.names.empty()); // `*/x.md` is no basename pattern: no type can stand for it
    CHECK(narrow("!*.md").prefixes == std::vector<std::string>{""});
}

TEST_CASE("grep: a tracked build/ is searched; an untracked one is pruned and said",
          "[tools][grep]") {
    ToolHarness h;
    (void)put(h.dir, "build/gen.cpp", "needle\n");
    (void)put(h.dir, "dist/out.cpp", "needle\n");
    (void)put(h.dir, "src/a.cpp", "needle\n");
    REQUIRE_FALSE(
        h.call(bash_tool(), {{"command", "git init -q && git add build/gen.cpp src/a.cpp"}})
            .is_error);
    // the fallback engine: a PATH that holds git (and sh) but no rg
    const lol::test::TempDir only_git;
    for (const auto* tool : {"git", "sh"}) {
        std::filesystem::create_symlink(find_program(tool), only_git / tool);
    }
    const std::string full_path = std::getenv("PATH"); // NOLINT(concurrency-mt-unsafe)
    for (const bool with_rg : {true, false}) {
        if (with_rg && find_program("rg").empty()) {
            continue;
        }
        const lol::test::ScopedEnv path(
            {{"PATH", with_rg ? full_path.c_str() : only_git.path().c_str()}});
        const auto r = h.call(grep_tool(), {{"pattern", "needle"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content.find("build/gen.cpp\n1:needle") != std::string::npos);
        CHECK(r.content.find("src/a.cpp\n1:needle") != std::string::npos);
        CHECK(r.content.find("dist/out.cpp") == std::string::npos);
        CHECK(r.content.ends_with("[1 dirs pruned: dist (untracked build output or vendored code; "
                                  "name one as the path to search it)]"));
    }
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
    CHECK(r.content == "public.txt\n1:needle");
    auto q = query(t, "needle");
    q.glob = "*.txt";
    const auto found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 200) == "public.txt\n1:needle");
}

TEST_CASE("grep: a file named - is searched, not stdin", "[tools][grep]") {
    const TempDir t;
    (void)put(t, "-", "needle\n");
    ToolHarness h;
    h.cwd = t.path();
    const auto r = h.call(grep_tool(), {{"pattern", "needle"}, {"path", "-"}});
    CHECK_FALSE(r.is_error);
    CHECK(r.content.ends_with("-\n1:needle"));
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
    CHECK(search::render_grep(f, 10) == "a.txt\n1-before\n2:hit\n\nb.bin\n7:hi\n\nc.bin\n1:yo");
}

TEST_CASE("grep: `--` separates context groups only when context was asked for", "[tools][grep]") {
    const TempDir t;
    (void)put(t, "f.txt", "x\nhit\nx\nx\nx\nx\nx\nhit\nx\n");
    auto q = query(t, "hit");
    auto found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 200) == "f.txt\n2:hit\n8:hit");

    q.context = 1;
    found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 200) == "f.txt\n1-x\n2:hit\n3-x\n--\n7-x\n8:hit\n9-x");
}

TEST_CASE("grep: a root-anchored glob matches the path from the search root", "[tools][grep]") {
    const TempDir t;
    fixture(t);
    auto q = query(t, "needle");
    q.glob = "/src/*.cpp";
    const auto found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 200) == "src/a.cpp\n2:  // needle one");
}

TEST_CASE("grep: max keeps the context after the last match it shows", "[tools][grep]") {
    const TempDir t;
    (void)put(t, "f.txt", "x\nhit\nafter\nx\nx\nx\nhit\nx\n");
    auto q = query(t, "hit");
    q.context = 1;
    const auto found = search::grep_fallback(q);
    REQUIRE(found.has_value());
    CHECK(search::render_grep(*found, 1) ==
          "f.txt\n1-x\n2:hit\n3-after\n\n1+ matches: the first 1 in path order are shown, nothing "
          "after f.txt; narrow the pattern or raise max");
}

TEST_CASE("grep: a missing path names the closest one", "[tools][grep]") {
    ToolHarness h;
    (void)put(h.dir, "src/tools/a.cpp", "x\n");
    const auto r = h.call(grep_tool(), {{"pattern", "x"}, {"path", "src/tool"}});
    CHECK(r.is_error);
    CHECK(r.content == "src/tool: no such file or directory; did you mean path \"src/tools\"?");
}

namespace {

// Both engines: rg when installed, then the fallback (a PATH holding git and sh but no rg).
template <class Check>
void with_each_engine(Check check) {
    const lol::test::TempDir only_git;
    for (const auto* tool : {"git", "sh"}) {
        std::filesystem::create_symlink(find_program(tool), only_git / tool);
    }
    const char* env_path = std::getenv("PATH"); // NOLINT(concurrency-mt-unsafe)
    const std::string full_path = env_path == nullptr ? "" : env_path;
    for (const bool with_rg : {true, false}) {
        if (with_rg && find_program("rg").empty()) {
            continue;
        }
        const lol::test::ScopedEnv path(
            {{"PATH", with_rg ? full_path.c_str() : only_git.path().c_str()}});
        check(with_rg);
    }
}

} // namespace

TEST_CASE("grep: a glob prefix a .gitignore hides is not searched, by either engine",
          "[tools][grep]") {
    ToolHarness h;
    (void)put(h.dir, ".gitignore", "gen/\n");
    (void)put(h.dir, "gen/x.txt", "needle\n");
    (void)put(h.dir, "src/y.txt", "needle\n");
    REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git init -q"}}).is_error);
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "needle"}, {"glob", "{gen,src}/*.txt"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content == "src/y.txt\n1:needle");
    });
}

TEST_CASE("grep: a prefix one alternative names is entered beside one that covers everything",
          "[tools][grep]") {
    ToolHarness h;
    (void)put(h.dir, "dist/out.cpp", "needle\n");
    (void)put(h.dir, "src/a.hpp", "needle\n");
    REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git init -q && git add src"}}).is_error);
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "needle"}, {"glob", "{dist/*.cpp,*.hpp}"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content.find("dist/out.cpp\n1:needle") != std::string::npos);
        CHECK(r.content.find("src/a.hpp\n1:needle") != std::string::npos);
    });
}

TEST_CASE("grep: a directory in brackets is searched by its name, by either engine",
          "[tools][grep]") {
    ToolHarness h;
    (void)put(h.dir, "app/[slug]/page.tsx", "needle\n");
    (void)put(h.dir, "app/s/page.tsx", "needle\n");
    (void)put(h.dir, "app/[id].tsx", "needle\n");
    with_each_engine([&](bool with_rg) {
        const auto found = [&](const char* glob) {
            return h.call(grep_tool(), {{"pattern", "needle"}, {"glob", glob}}).content;
        };
        INFO(with_rg);
        CHECK(found("app/[slug]/page.tsx") == "app/[slug]/page.tsx\n1:needle");
        CHECK(found("app/[slug]/**") == "app/[slug]/page.tsx\n1:needle");
        CHECK(found("[id].tsx") == "app/[id].tsx\n1:needle");
        CHECK(found("!app/[slug]/**") == "app/[id].tsx\n1:needle\n\napp/s/page.tsx\n1:needle");
    });
}

TEST_CASE("grep: a glob that excludes a directory excludes what is below it, by either engine",
          "[tools][grep]") {
    // Without rg `!test*` left out the files of that name alone, and `!src/*` what stood in src
    // itself.
    ToolHarness h;
    for (const auto* name :
         {"tests/deep/a.c", "src/b/c.c", "src/d.c", ".cfg/e.c", "out/f.c", "lib/out", "g.c"}) {
        (void)put(h.dir, name, "needle\n");
    }
    with_each_engine([&](bool with_rg) {
        const auto files = [&](const char* glob) {
            const auto r = h.call(grep_tool(), {{"pattern", "needle"}, {"glob", glob}});
            std::string out;
            for (const auto each : std::views::split(r.content, std::string_view("\n\n"))) {
                const std::string_view file(each);
                out += std::format("{}{}", out.empty() ? "" : " ", file.substr(0, file.find('\n')));
            }
            return out;
        };
        INFO(with_rg);
        CHECK(files("!test*") == ".cfg/e.c g.c lib/out out/f.c src/b/c.c src/d.c");
        CHECK(files("!src/*") == ".cfg/e.c g.c lib/out out/f.c tests/deep/a.c");
        CHECK(files("!.*") == "g.c lib/out out/f.c src/b/c.c src/d.c tests/deep/a.c");
        CHECK(files("!**/deep") == ".cfg/e.c g.c lib/out out/f.c src/b/c.c src/d.c");
        CHECK(files("!{o*,*b}/") == ".cfg/e.c g.c src/d.c tests/deep/a.c"); // no file of that name
    });
}

TEST_CASE("grep: a repository in the tree goes by its own ignore files, by either engine",
          "[tools][grep]") {
    ToolHarness h;
    (void)put(h.dir, ".gitignore", "*.gen.c\n");
    (void)put(h.dir, "a.gen.c", "needle\n");
    (void)put(h.dir, "top/b.c", "needle\n");
    (void)put(h.dir, "sub/b.gen.c", "needle\n");
    (void)put(h.dir, "sub/out.c", "needle\n");
    (void)put(h.dir, "sub/.gitignore", "out.c\n");
    REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git init -q sub"}}).is_error);
    const auto search = [&](std::string_view want) {
        with_each_engine([&](bool with_rg) {
            const auto r = h.call(grep_tool(), {{"pattern", "needle"}});
            INFO(with_rg << ": " << r.content);
            CHECK(r.content == want);
        });
    };
    search("sub/b.gen.c\n1:needle\n\ntop/b.c\n1:needle"); // around it, no repository
    REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git init -q"}}).is_error);
    search("sub/b.gen.c\n1:needle\n\ntop/b.c\n1:needle");
    h.cwd = h.dir / "sub";
    search("b.gen.c\n1:needle");
}

TEST_CASE("grep: a brace in an ignore file is a brace, by either engine", "[tools][grep]") {
    // To rg it is a group: `*.{c,h}` hid both, and git hides neither.
    ToolHarness h;
    (void)put(h.dir, ".gitignore", "*.{c,h}\n");
    (void)put(h.dir, "a.c", "needle\n");
    REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git init -q"}}).is_error);
    with_each_engine([&](bool with_rg) {
        INFO(with_rg);
        CHECK(h.call(grep_tool(), {{"pattern", "needle"}}).content == "a.c\n1:needle");
        CHECK(h.call(grep_tool(), {{"pattern", "needle"}, {"glob", "**/*.{c}"}}).content ==
              "a.c\n1:needle");
    });
}

TEST_CASE("grep: a tracked file that an ignore rule hides is named when nothing matches",
          "[tools][grep]") {
    ToolHarness h;
    (void)put(h.dir, ".gitignore", "conf/\n*.lock\n");
    (void)put(h.dir, "conf/app.yml", "needle: 1\n");
    (void)put(h.dir, "conf/other.yml", "hay\n");
    (void)put(h.dir, "conf/local.yml", "needle: 2\n"); // not tracked: hidden for a reason
    (void)put(h.dir, "src/a.c", "hay\n");
    REQUIRE_FALSE(
        h.call(bash_tool(), {{"command", "git init -q && git add -f conf/app.yml conf/other.yml"}})
            .is_error);
    with_each_engine([&](bool with_rg) {
        const auto grep = [&](boost::json::object args) {
            args["pattern"] = "needle";
            return h.call(grep_tool(), std::move(args)).content;
        };
        INFO(with_rg);
        CHECK(grep({}) == "no matches\n[not searched, .gitignore hides it though git tracks it: "
                          "conf/app.yml; name it as the path]");
        CHECK(grep({{"glob", "*.c"}}) == "no matches");
        CHECK(grep({{"path", "conf/app.yml"}}) == "conf/app.yml\n1:needle: 1");
    });
}

TEST_CASE("grep: an escaped quote is the quote, by either engine", "[tools][grep]") {
    // Boost reads \' and \` as the end and the start of the text.
    ToolHarness h;
    (void)put(h.dir, "a.js", "const a = 'x';\nconst b = `y`;\nz\n");
    with_each_engine([&](bool with_rg) {
        INFO(with_rg);
        CHECK(h.call(grep_tool(), {{"pattern", R"(\'x\')"}}).content == "a.js\n1:const a = 'x';");
        CHECK(h.call(grep_tool(), {{"pattern", R"(\`.\`)"}}).content == "a.js\n2:const b = `y`;");
    });
}

TEST_CASE("grep: max is bounded whatever the call asks", "[tools][grep]") {
    ToolHarness h;
    std::string many;
    for (int i = 0; i < 20'001; ++i) {
        many += "needle\n";
    }
    (void)put(h.dir, "many.txt", many);
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "needle"}, {"max", 1'000'000}});
        INFO(with_rg);
        CHECK(r.content.find("the first 20000 in path order") != std::string::npos);
    });
}

TEST_CASE("grep: an absolute glob below the searched directory finds its files", "[tools][grep]") {
    // Read as a path from that directory, it matched nothing and nothing said why.
    ToolHarness h;
    (void)put(h.dir, "src/a.ts", "needle\n");
    (void)put(h.dir, "b.ts", "needle\n");
    with_each_engine([&](bool with_rg) {
        const auto r =
            h.call(grep_tool(), {{"pattern", "needle"}, {"glob", (h.dir / "src/*.ts").string()}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content == "src/a.ts\n1:needle");
    });
}

TEST_CASE("grep: a line too long to hold is left out and named, the search goes on",
          "[tools][grep]") {
    if (find_program("rg").empty()) {
        SKIP("rg is not installed");
    }
    ToolHarness h;
    // one 1 MiB line of x: as rg JSON, one submatch record per byte, far past 32 MiB
    const std::string line = std::string(1024UZ * 1024, 'x') + "\n";
    (void)put(h.dir, "a.txt", "x\n");
    (void)put(h.dir, "m.dat", std::string(1, '\0') + line); // binary: not searched, not named
    (void)put(h.dir, "n.txt", line + "x after\n");
    (void)put(h.dir, "z.txt", "x\n");
    const auto r = h.call(grep_tool(), {{"pattern", "x"}});
    INFO(r.content.substr(0, 300));
    CHECK(r.content.contains("a.txt\n1:x"));
    CHECK(r.content.contains("n.txt\n2:x after"));
    CHECK(r.content.contains("z.txt\n1:x"));
    CHECK(r.content.contains("a matching line of n.txt"));
    CHECK_FALSE(r.content.contains("m.dat"));
}

TEST_CASE("grep {refs}: a qualified name keeps every name match and says they are candidates",
          "[tools][grep][index]") {
    ToolHarness h;
    h.repo_root = h.dir.path();
    (void)put(h.dir, "src/foo.cpp", "struct Foo {\n  void bar();\n};\nvoid Foo::bar() {}\n");
    (void)put(h.dir,
              "src/use.cpp",
              "using Alias = Foo;\nvoid a() { Alias::bar(); }\nvoid c() { Foo::bar(); }\n");
    REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git init -q && git add src"}}).is_error);
    const auto r = h.call(grep_tool(), {{"refs", "Foo::bar"}});
    INFO(r.content);
    // Alias::bar: the same function
    CHECK(r.content.find("use.cpp\n2:void a() { Alias::bar(); }\n3:") != std::string::npos);
    CHECK(r.content.find("candidate, not a resolved use") != std::string::npos);
}

TEST_CASE("grep: lol's own state dir is never searched, by either engine", "[tools][grep]") {
    // GX10: `grep sk-` in a dotfiles repo at $HOME handed lol's provider keys to the provider.
    ToolHarness h;
    const lol::test::ScopedEnv home({{"HOME", h.dir.path().c_str()}});
    (void)put(h.dir, ".lol/config.toml", "key = \"sk-test\"\n");
    (void)put(h.dir, ".profile", "export K=sk-mine\n");
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "sk-"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content == ".profile\n1:export K=sk-mine");
    });
}

TEST_CASE("grep: a linked config under any directory name is never searched, by either engine",
          "[tools][grep]") {
    // rg was told to skip it by glob: `[1]` is a class there, and a path starting `..profiles/`
    // was taken for one outside the root; either way the keys came back. Results are now
    // filtered by path, as the walk does.
    ToolHarness h;
    const lol::test::ScopedEnv home({{"HOME", h.dir.path().c_str()}});
    const auto real = put(h.dir, "..profile[1]/lol{a,b}.toml", "key = \"sk-test\"\n");
    (void)put(h.dir, "..profile[1]/lol{a,b}.toml.bak", "key = \"sk-old\"\n");
    (void)put(h.dir, ".profile", "export K=sk-mine\n");
    std::filesystem::create_directories(h.dir / ".lol");
    std::filesystem::create_symlink(real, h.dir / ".lol/config.toml");
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "sk-"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content == ".profile\n1:export K=sk-mine");
    });
}

TEST_CASE("grep: the first line of a file with a BOM starts behind it, by either engine",
          "[tools][grep]") {
    ToolHarness h;
    (void)put(h.dir, "a.cs", "\xEF\xBB\xBFusing A;\nusing B;\n");
    with_each_engine([&](bool with_rg) {
        for (const auto* pattern : {"^using", "using", "^using [A-Z];$"}) {
            const auto r = h.call(grep_tool(), {{"pattern", pattern}});
            INFO(with_rg << " " << pattern << ": " << r.content);
            CHECK(r.content == "a.cs\n1:using A;\n2:using B;");
        }
    });
}

TEST_CASE("grep: a pattern that cannot be answered truly is refused", "[tools][grep]") {
    ToolHarness h;
    (void)put(h.dir, "a.txt", "\u00e9\u00f6\nA2014\n\u0436\n");
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "(.)\\1"}});
        INFO(with_rg << ": " << r.content); // found line 1 without rg
        CHECK(r.is_error);
        CHECK(r.content.contains("backreferences are not supported; "));
        for (const auto* pattern : {"\\p{L}", "\\u2014", "[\\x80-\\xFF]", "x|(?i:\u00e9)"}) {
            const auto other = h.call(grep_tool(), {{"pattern", pattern}});
            INFO(with_rg << " " << pattern << ": " << other.content);
            CHECK(other.is_error != with_rg); // rg knows them
        }
    });
}

TEST_CASE("grep: any number of plain words outside ASCII", "[tools][grep]") {
    // Over 31 different characters in them were refused without rg.
    ToolHarness h;
    std::string words;
    for (char32_t c = 0; c < 40; ++c) { // U+0410 on, two a word
        words += c == 0 || c % 2 == 1 ? "" : "|";
        words += "\xD0";
        words += static_cast<char>(0x90 + c);
    }
    (void)put(h.dir, "a.txt", "\u0410\u0411\n\u0411\u0412\n\u0412\u0413 x\n");
    with_each_engine([&](bool with_rg) {
        auto r = h.call(grep_tool(), {{"pattern", words}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content == "a.txt\n1:\u0410\u0411\n3:\u0412\u0413 x");
        r = h.call(grep_tool(), {{"pattern", "^(?:" + words + ")$"}});
        CHECK(r.content == "a.txt\n1:\u0410\u0411");
        r = h.call(grep_tool(), {{"pattern", words + "."}}); // a character, not a byte
        CHECK(r.is_error != with_rg);
    });
}

TEST_CASE("grep: a line too long to look at by characters is said", "[tools][grep]") {
    // It took five times its size in memory: 1.3 GiB for a log of 256 MiB in one line.
    ToolHarness h;
    const std::string wide = "\u00e9" + std::string(6UZ * 1024 * 1024, 'a');
    (void)put(h.dir, "a.log", wide + "\nbb\n");
    (void)put(h.dir, "b.log", wide.substr(2) + "\nbb\n");
    with_each_engine([&](bool with_rg) {
        if (with_rg) {
            return;
        }
        auto r = h.call(grep_tool(), {{"pattern", "^[b]+$"}, {"path", "a.log"}});
        INFO(r.content);
        CHECK(r.content.starts_with("a.log\n2:bb\n[a.log has lines over 5 MiB "));
        r = h.call(grep_tool(), {{"pattern", "^[b]+$"}, {"path", "b.log"}});
        CHECK(r.content == "b.log\n2:bb"); // ASCII needs nothing beside it
        r = h.call(grep_tool(), {{"pattern", "bb"}, {"path", "a.log"}});
        CHECK(r.content == "a.log\n2:bb"); // nor does text without regex syntax
    });
}

TEST_CASE("grep: .rgignore and .ignore hide the same with rg and without", "[tools][grep]") {
    ToolHarness h;
    const auto hides = [&h](const char* path, std::string_view found) {
        with_each_engine([&](bool with_rg) {
            const auto r = h.call(grep_tool(), {{"pattern", "needle"}, {"path", path}});
            INFO(with_rg << " " << path << ": " << r.content);
            CHECK(r.content == found);
        });
    };
    for (const auto* name : {"a.txt", "b.txt", "c.txt"}) {
        (void)put(h.dir, std::format("repo/sub/{}", name), "needle\n");
    }
    // Outside a repository, from the directory the search runs in on.
    (void)put(h.dir, ".rgignore", "a.txt\n");
    (void)put(h.dir, "repo/.ignore", "b.txt\n");
    hides("repo/sub", "repo/sub/c.txt\n1:needle");
    hides(".", "repo/sub/c.txt\n1:needle");
    // In one, nothing above it counts; .rgignore wins over .ignore, that over .gitignore, wherever
    // each lies.
    REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git init -q repo"}}).is_error);
    hides("repo/sub", "repo/sub/a.txt\n1:needle\n\nrepo/sub/c.txt\n1:needle");
    hides("repo", "repo/sub/a.txt\n1:needle\n\nrepo/sub/c.txt\n1:needle");
    (void)put(h.dir, "repo/.rgignore", "c.txt\n!b.txt\n");
    (void)put(h.dir, "repo/sub/.ignore", "!c.txt\n");
    (void)put(h.dir, "repo/sub/.gitignore", "b.txt\n");
    hides("repo/sub", "repo/sub/a.txt\n1:needle\n\nrepo/sub/b.txt\n1:needle");
}

TEST_CASE("grep: a path that is not text is shown quoted, by either engine", "[tools][grep]") {
    // GX4: a name with a newline split one match line in two.
    ToolHarness h;
    (void)put(h.dir, "new\nline.txt", "needle\n");
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "needle"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content == "\"new\\nline.txt\"\n1:needle\n"
                           "[a quoted name holds bytes that are not text, written as C escapes: "
                           "bash reads it as $'new\\nline.txt']");
    });
}

TEST_CASE("grep: a checkout git refuses as another user's is searched, and said", "[tools][grep]") {
    // FT8: "dubious ownership" (a mounted checkout in a container) failed grep.
    ToolHarness h;
    REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git init -q"}}).is_error);
    (void)put(h.dir, ".gitignore", "gen/\n");
    (void)put(h.dir, "gen/x.txt", "needle\n");
    (void)put(h.dir, "src/y.txt", "needle\n");
    with_each_engine([&](bool with_rg) {
        // GIT_CONFIG_*: a machine-wide `safe.directory = *` (CI runners) would let git trust it.
        const lol::test::ScopedEnv other({{"GIT_TEST_ASSUME_DIFFERENT_OWNER", "1"},
                                          {"GIT_CONFIG_NOSYSTEM", "1"},
                                          {"GIT_CONFIG_GLOBAL", "/dev/null"}});
        const auto r = h.call(grep_tool(), {{"pattern", "needle"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content == "src/y.txt\n1:needle");
        const auto said = h.agent.reminders->drain();
        REQUIRE_FALSE(said.empty());
        CHECK(said.front().find("safe.directory") != std::string::npos);
    });
}

TEST_CASE("grep: files over 5 MiB are named as not searched, by either engine", "[tools][grep]") {
    // FT9: with rg, a 6 MB file was skipped without a word.
    ToolHarness h;
    (void)put(h.dir, "big.log", std::string(6UZ * 1024 * 1024, 'a') + "\nneedle\n");
    (void)put(h.dir, "src/y.txt", "needle\n");
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "needle"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content == "src/y.txt\n1:needle\n"
                           "[1 files over 5 MiB not searched: big.log (name one as the path to "
                           "search it)]");
        // Named, it is searched: without rg the note came again, with bash as the way out.
        const auto named = h.call(grep_tool(), {{"pattern", "needle"}, {"path", "big.log"}});
        CHECK(named.content == "big.log\n2:needle");
    });
}

TEST_CASE("grep: a search cut by max does not walk the rest of the tree, by either engine",
          "[tools][grep]") {
    // With rg, max:1 stopped the search at once, then a walk stat'ed every file of the tree for
    // the omission notes of a result that is already partial.
    ToolHarness h;
    (void)put(h.dir, "a/x.txt", "needle\nneedle\n");
    (void)put(h.dir, "z/big.log", std::string(6UZ * 1024 * 1024, 'a') + "\nneedle\n");
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "needle"}, {"max", 1}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content.starts_with("a/x.txt\n1:needle\n\n1+ matches"));
        CHECK(r.content.find("not searched") == std::string::npos);
    });
}

TEST_CASE("grep: a bad regex says why and what to do, by either engine", "[tools][grep]") {
    // FT10: rg's reason was lost ("rg failed: regex parse error:"); the fallback gave none.
    ToolHarness h;
    (void)put(h.dir, "a.txt", "foo(x)\n");
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "bar("}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.is_error);
        CHECK(r.content.starts_with("invalid regex `bar(`: "));
        CHECK(r.content.find("escape it") != std::string::npos);
    });
    if (find_program("rg").empty()) {
        return;
    }
    const auto r = h.call(grep_tool(), {{"pattern", "(?<=foo)\\("}});
    CHECK(r.is_error);
    CHECK(r.content.find("look-around, including look-ahead and look-behind, is not supported") !=
          std::string::npos);
    CHECK(r.content.find("rg -P") != std::string::npos);
}

TEST_CASE("grep {refs}: names that end or start on punctuation, by either engine",
          "[tools][grep]") {
    // FT19: `\bempty?\b` never matched `empty?`; `\b$x\b` never matched `$x`.
    ToolHarness h;
    (void)put(h.dir, "a.rb", "items.empty?\nnot_empty?\nrecord.save!\n");
    (void)put(h.dir, "b.php", "$x = 1;\n$xy = 2;\n");
    with_each_engine([&](bool with_rg) {
        auto r = h.call(grep_tool(), {{"refs", "empty?"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content == "a.rb\n1:items.empty?");
        r = h.call(grep_tool(), {{"refs", "save!"}});
        CHECK(r.content == "a.rb\n3:record.save!");
        r = h.call(grep_tool(), {{"refs", "$x"}});
        CHECK(r.content == "b.php\n1:$x = 1;");
    });
}

TEST_CASE("grep {refs}: a name that starts or ends on a non-ASCII letter is a whole word, by "
          "either engine",
          "[tools][grep]") {
    // `café` matched `caféteria`: the last byte of é is no ASCII word character, so no boundary
    // was asked for.
    ToolHarness h;
    (void)put(h.dir, "a.py", "caf\u00e9 = 1\ncaf\u00e9teria = 2\nprint(caf\u00e9)\n");
    (void)put(h.dir, "b.py", "\u00e9t\u00e9 = 1\nl\u00e9t\u00e9 = 2\n");
    with_each_engine([&](bool with_rg) {
        auto r = h.call(grep_tool(), {{"refs", "caf\u00e9"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content == "a.py\n1:caf\u00e9 = 1\n3:print(caf\u00e9)");
        r = h.call(grep_tool(), {{"refs", "\u00e9t\u00e9"}});
        CHECK(r.content == "b.py\n1:\u00e9t\u00e9 = 1");
    });
}

TEST_CASE("grep: a character is one, whatever its bytes, by either engine", "[tools][grep]") {
    // The fallback matched bytes: `f.o` did not find `f\u00e9o`, `\\w+` stopped at the accent,
    // `\\b` stood inside `caf\u00e9`, and `[\u0430-\u044f]` was no range.
    ToolHarness h;
    (void)put(h.dir, "a.txt", "f\u00e9o\nfoo\nf\u2014o\n");
    (void)put(h.dir, "b.txt", "\u043f\u0440\u0438\u0432\u0435\u0442 \u041c\u0418\u0420\n");
    (void)put(h.dir, "c.txt", std::string("caf\u00e9 \U0001F600 na\u00efve x\xFFy\n"));
    (void)put(h.dir, "d.txt", "fo\nf\u00e9\u00e9o\n");
    const std::vector<std::array<std::string, 2>> cases{
        {"f.o", "a.txt\n1:f\u00e9o\n2:foo\n3:f\u2014o"},
        {"f[^x]o", "a.txt\n1:f\u00e9o\n2:foo\n3:f\u2014o"},
        {"f\\wo", "a.txt\n1:f\u00e9o\n2:foo"},
        {"f\\Wo", "a.txt\n3:f\u2014o"},
        {"f[\\w]o", "a.txt\n1:f\u00e9o\n2:foo"},
        {"^.{3}$", "a.txt\n1:f\u00e9o\n2:foo\n3:f\u2014o"},
        {"f[\u00e8-\u00ea]o", "a.txt\n1:f\u00e9o"},
        // A quantifier is for the character, on a line of ASCII as well.
        {"^f\u00e9?o$", "a.txt\n1:f\u00e9o\n\nd.txt\n1:fo"},
        {"^f\u00e9*o$", "a.txt\n1:f\u00e9o\n\nd.txt\n1:fo\n2:f\u00e9\u00e9o"},
        {"^f\u00e9+o$", "a.txt\n1:f\u00e9o\n\nd.txt\n2:f\u00e9\u00e9o"},
        {"^f\u00e9{0,1}o$", "a.txt\n1:f\u00e9o\n\nd.txt\n1:fo"},
        {"^f\u00e9{2}o$", "d.txt\n2:f\u00e9\u00e9o"},
        {"^f[\u00e9]?o$", "a.txt\n1:f\u00e9o\n\nd.txt\n1:fo"},
        {"caf\\b", "no matches"},
        {"caf\\>", "no matches"},
        {"\\<caf\u00e9\\>", "c.txt\n1:caf\u00e9 \U0001F600 na\u00efve x\xFFy"},
        {"(?i)^F\u00c9O$", "a.txt\n1:f\u00e9o"},
        {"(?i)^f[^\u00c9]o$", "a.txt\n2:foo\n3:f\u2014o"},
        {"\\bcaf\u00e9\\b", "c.txt\n1:caf\u00e9 \U0001F600 na\u00efve x\xFFy"},
        {"^[\u0430-\u044f]+ [\u0410-\u042f]{3}$",
         "b.txt\n1:\u043f\u0440\u0438\u0432\u0435\u0442 \u041c\u0418\u0420"},
    };
    with_each_engine([&](bool with_rg) {
        for (const auto& [pattern, found] : cases) {
            const auto r = h.call(grep_tool(), {{"pattern", pattern}});
            INFO(with_rg << " " << pattern << ": " << r.content);
            CHECK(r.content == found);
        }
        const auto r = h.call(
            grep_tool(),
            {{"pattern", "\u041f\u0420\u0418.\u0415\u0422 \u043c"}, {"case_insensitive", true}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content.starts_with("b.txt\n1:"));
    });
}

TEST_CASE("grep: what is neither a file nor a directory is refused, not waited on",
          "[tools][grep]") {
    // rg read a FIFO until its minute of silence was over.
    ToolHarness h;
    const auto fifo = h.dir / "pipe";
    REQUIRE(::mkfifo(fifo.c_str(), 0600) == 0);
    const auto r = h.call(grep_tool(), {{"pattern", "x"}, {"path", "pipe"}});
    CHECK(r.is_error);
    CHECK(r.content == "pipe is neither a file nor a directory");
}

TEST_CASE("grep: `$` matches at the end of a CRLF line, by either engine", "[tools][grep]") {
    // FT25: `foo;$` missed every line of a CRLF file.
    ToolHarness h;
    (void)put(h.dir, "a.c", "foo;\r\nbar;\r\n");
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "foo;$"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content == "a.c\n1:foo;");
    });
}

TEST_CASE("grep: a long line is cut on a character boundary, by either engine", "[tools][grep]") {
    // FT1's door in grep: the cut at 500 bytes split `é`, and the result was not UTF-8. The second
    // line is one byte further on, so a cut that counts bytes splits an `é` in one of them, on both
    // sides of the match.
    ToolHarness h;
    std::string accents;
    for (int i = 0; i < 600; ++i) {
        accents += "\xC3\xA9";
    }
    const auto line = accents + " needle " + accents + "\n";
    (void)put(h.dir, "a.txt", line + "a" + line + accents + " needle  " + accents + "\n");
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "needle"}});
        INFO(with_rg);
        CHECK(r.content.contains("chars cut]"));
        CHECK(r.content.contains("[line cut]"));
        CHECK(lol::simd::valid_utf8(r.content) == r.content);
    });
}

TEST_CASE("grep: a long line is shown around its match, by either engine", "[tools][grep]") {
    // The first 500 bytes of a minified line were shown, whatever they said: the match was hidden.
    ToolHarness h;
    (void)put(h.dir, "min.js", std::string(3000, 'a') + " needle(1) " + std::string(3000, 'b'));
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "needle"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content.starts_with("min.js\n1:[2901 chars cut]… aaa"));
        CHECK(r.content.find("needle(1) bbb") != std::string::npos);
        CHECK(r.content.ends_with(" …[line cut]"));
        CHECK(r.content.size() < 600);
    });
}

TEST_CASE("grep: a text file with a stray NUL is searched, a binary one is not, by either engine",
          "[tools][grep]") {
    // rg drops a file with a NUL in what it has read, matches before it included, without a word:
    // a crash log cut short read as "no matches".
    ToolHarness h;
    std::string log;
    for (int i = 0; i < 1000; ++i) {
        log += "a line of log\n";
    }
    (void)put(
        h.dir, "app.log", "needle early\n" + log + std::string("cut\0here\n", 9) + "needle\n");
    (void)put(h.dir, "data.bin", std::string("\0\1", 2) + "needle\n");
    (void)put(h.dir, "pics.png/note.txt", "needle\n"); // a directory named like a picture
    (void)put(h.dir, "shot.PNG", "needle\n");
    (void)put(h.dir, "x.so", "needle\n");
    with_each_engine([&](bool with_rg) {
        auto r = h.call(grep_tool(), {{"pattern", "needle"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content == "app.log\n1:needle early\n1003:needle\n\npics.png/note.txt\n1:needle");
        r = h.call(grep_tool(), {{"pattern", "needle"}, {"path", "data.bin"}});
        INFO(r.content);
        CHECK(r.content ==
              "no matches\n[data.bin is a binary file: not searched (bash: `grep -a`)]");
    });
}

TEST_CASE("grep: a pattern across lines says what to do, by either engine", "[tools][grep]") {
    // The fallback said "no matches"; rg's error named flags the tool does not have.
    ToolHarness h;
    (void)put(h.dir, "a.txt", "foo(\nbar)\n");
    with_each_engine([&](bool with_rg) {
        auto r = h.call(grep_tool(), {{"pattern", R"(foo\(\nbar)"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.is_error);
        CHECK(r.content.find("a match cannot cross a line break; search for one of its lines, "
                             "with context") != std::string::npos);
        r = h.call(grep_tool(), {{"pattern", R"(foo[^\n]$)"}});
        CHECK(r.content == "a.txt\n1:foo(");
    });
}

TEST_CASE("grep: code pasted as a pattern is found as text, by either engine", "[tools][grep]") {
    // `run(int n)` is a group to a regex: "no matches" read as "never called".
    ToolHarness h;
    (void)put(h.dir, "a.c", "int run(int n);\nrow[i] = $x;\n");
    with_each_engine([&](bool with_rg) {
        const auto grep = [&h](std::string_view pattern) {
            return h.call(grep_tool(), {{"pattern", pattern}}).content;
        };
        INFO(with_rg);
        CHECK(grep("run(int n)") == "a.c\n1:int run(int n);\n"
                                    "[`run(int n)` matches nothing as a regex; these hold it as "
                                    "text]");
        CHECK(grep("row[i]").starts_with("a.c\n2:row[i] = $x;\n[`row[i]`"));
        CHECK(grep("run(").starts_with("a.c\n1:int run(int n);\n[")); // no regex at all
        CHECK(grep("$x").starts_with("a.c\n2:"));
        CHECK(grep("walk(int n)") == "no matches");
        CHECK(grep("run\\(int m\\)") == "no matches"); // a regex on purpose
    });
}

TEST_CASE("grep and glob: a glob from the cwd under a path, a directory, a list", "[tools][grep]") {
    // Each found nothing, and said "no matches" as if there were none.
    ToolHarness h;
    (void)put(h.dir, "src/api/a.ts", "needle\n");
    (void)put(h.dir, "src/b.tsx", "needle\n");
    (void)put(h.dir, "src/c.md", "needle\n");
    with_each_engine([&](bool with_rg) {
        const auto grep = [&h](std::string_view path, std::string_view glob) {
            return h.call(grep_tool(), {{"pattern", "needle"}, {"path", path}, {"glob", glob}})
                .content;
        };
        INFO(with_rg);
        CHECK(grep("src", "src/**/*.ts") == "src/api/a.ts\n1:needle");
        CHECK(grep(".", "src/api") == "src/api/a.ts\n1:needle");
        CHECK(grep("src", "!src/api/**") == "src/b.tsx\n1:needle\n\nsrc/c.md\n1:needle");
        CHECK(grep("src", "!api/**") == "src/b.tsx\n1:needle\n\nsrc/c.md\n1:needle");
        CHECK(grep(".", "*.ts,*.tsx") == "src/api/a.ts\n1:needle\n\nsrc/b.tsx\n1:needle");
    });
    const auto glob = [&h](std::string_view path, std::string_view pattern) {
        return h.call(glob_tool(), {{"path", path}, {"pattern", pattern}}).content;
    };
    CHECK(glob("src", "src/**/*.ts") == "src/api/a.ts");
    CHECK(glob(".", "src/api/") == "src/api/a.ts");
}

TEST_CASE("grep: a glob from `./`, or through a linked directory, finds its files, by either "
          "engine",
          "[tools][grep]") {
    // `./src/**` matched nothing and said "no matches"; the engine that runs without rg said so of
    // a linked directory as well.
    ToolHarness h;
    const lol::test::ScopedEnv home({{"HOME", h.dir.path().c_str()}});
    (void)put(h.dir, "src/a.ts", "needle\n");
    (void)put(h.dir, "top.ts", "needle\n");
    (void)put(h.dir, ".lol/config.toml", "needle = \"sk-test\"\n");
    std::filesystem::create_directory_symlink("src", h.dir / "lsrc");
    std::filesystem::create_directory_symlink("..", h.dir / "src/up");
    std::filesystem::create_directory_symlink(".lol", h.dir / "state");
    with_each_engine([&](bool with_rg) {
        const auto grep = [&h](std::string_view glob) {
            return h.call(grep_tool(), {{"pattern", "needle"}, {"glob", glob}}).content;
        };
        INFO(with_rg);
        CHECK(grep("./src/**") == "src/a.ts\n1:needle");
        CHECK(grep("src//*.ts") == "src/a.ts\n1:needle");
        CHECK(grep("{./src/*.ts,*.md}") == "src/a.ts\n1:needle");
        CHECK(grep("./*.ts") == "top.ts\n1:needle");
        CHECK(grep("!./src/**") == "top.ts\n1:needle");
        CHECK(grep("lsrc/**") == "lsrc/a.ts\n1:needle");
        CHECK(grep("lsrc/up/lsrc/*.ts") == "lsrc/up/lsrc/a.ts\n1:needle");
        CHECK(grep("state/**") == "no matches"); // lol's keys, whatever the link is called
    });
}

TEST_CASE("grep: `..` in a glob is the parent of what a link leads to, by either engine",
          "[tools][grep]") {
    // By its letters `alias/..` was the root; and `real/../*.ts`, once `*.ts`, was of any
    // directory.
    ToolHarness h;
    (void)put(h.dir, "a.ts", "needle\n");
    (void)put(h.dir, "real/b.ts", "needle\n");
    (void)put(h.dir, "real/sub/c.ts", "needle\n");
    std::filesystem::create_directory_symlink("real/sub", h.dir / "alias");
    with_each_engine([&](bool with_rg) {
        const auto grep = [&h](std::string_view glob, std::string_view path = ".") {
            return h.call(grep_tool(), {{"pattern", "needle"}, {"glob", glob}, {"path", path}})
                .content;
        };
        INFO(with_rg);
        CHECK(grep("alias/../*.ts") == "real/b.ts\n1:needle");
        CHECK(grep("{alias/../*.ts,*.md}") == "real/b.ts\n1:needle");
        CHECK(grep("real/../*.ts") == "a.ts\n1:needle");
        CHECK(grep("./real/../*.ts") == "a.ts\n1:needle");
        CHECK(grep("real/*.ts", "real") == "real/b.ts\n1:needle");
        CHECK(grep("../real/*.ts", "real") == "real/b.ts\n1:needle");
        CHECK(grep("none/../*.ts") == "no matches");
    });
}

TEST_CASE("grep: a line of .gitignore that is no pattern is skipped, as git does",
          "[tools][grep]") {
    // rg ends with 2 for it: "no matches" was the error "rg failed", every match had a note.
    ToolHarness h;
    REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git init -q"}}).is_error);
    (void)put(h.dir, ".gitignore", "foo/[a-\n*.log\n");
    (void)put(h.dir, "src/a.ts", "needle\n");
    (void)put(h.dir, "src/a.log", "needle\n");
    with_each_engine([&](bool with_rg) {
        INFO(with_rg);
        for (const auto* path : {"src", "."}) {
            const auto r = h.call(grep_tool(), {{"pattern", "needle"}, {"path", path}});
            CHECK(r.content == "src/a.ts\n1:needle");
            const auto none = h.call(grep_tool(), {{"pattern", "nothing"}, {"path", path}});
            CHECK_FALSE(none.is_error);
            CHECK(none.content == "no matches");
        }
    });
}

TEST_CASE(
    "grep: a line of an ignore file that rg reads its own way is read git's, by either engine",
    "[tools][grep]") {
    // To rg a lone `!` brings back every name, and `[[:digit:]]` is no class.
    for (const auto* ignore : {"*.log\n!\n", "*.log\nrun[[:digit:]].ts\n"}) {
        ToolHarness h;
        REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git init -q"}}).is_error);
        (void)put(h.dir, "src/.gitignore", ignore);
        (void)put(h.dir, "src/a.ts", "needle\n");
        (void)put(h.dir, "src/a.log", "needle\n");
        (void)put(
            h.dir, std::string(ignore).contains("run") ? "src/run1.ts" : "src/x.log", "needle\n");
        with_each_engine([&](bool with_rg) {
            for (const auto* path : {"src", "."}) {
                const auto r = h.call(grep_tool(), {{"pattern", "needle"}, {"path", path}});
                INFO(with_rg << " " << path << " " << ignore << r.content);
                CHECK(r.content == "src/a.ts\n1:needle");
            }
        });
    }
}

TEST_CASE("grep: outside a repo the cwd's .gitignore holds below a glob's directory too",
          "[tools][grep]") {
    ToolHarness h;
    (void)put(h.dir, ".gitignore", "*.log\n");
    (void)put(h.dir, "src/a.ts", "needle\n");
    (void)put(h.dir, "src/a.log", "needle\n");
    with_each_engine([&](bool with_rg) {
        INFO(with_rg);
        for (const auto* glob : {"src/**", "{src,lib}/**", "**"}) {
            CHECK(h.call(grep_tool(), {{"pattern", "needle"}, {"glob", glob}}).content ==
                  "src/a.ts\n1:needle");
        }
        CHECK(h.call(grep_tool(), {{"pattern", "needle"}, {"path", "src"}}).content ==
              "src/a.ts\n1:needle");
    });
}

TEST_CASE("grep: outside a repo a .gitignore between the cwd and the path holds, by either engine",
          "[tools][grep]") {
    ToolHarness h;
    (void)put(h.dir, "src/.gitignore", "*.log\n/deep/gen.ts\n");
    (void)put(h.dir, "src/deep/a.log", "needle\n");
    (void)put(h.dir, "src/deep/gen.ts", "needle\n");
    (void)put(h.dir, "src/deep/a.ts", "needle\n");
    with_each_engine([&](bool with_rg) {
        INFO(with_rg);
        CHECK(h.call(grep_tool(), {{"pattern", "needle"}, {"path", "src/deep"}}).content ==
              "src/deep/a.ts\n1:needle");
        CHECK(h.call(grep_tool(), {{"pattern", "needle"}, {"glob", "src/deep/**"}}).content ==
              "src/deep/a.ts\n1:needle");
    });
}

TEST_CASE("grep: two definitions on one line are that line, once", "[tools][grep]") {
    ToolHarness h;
    const auto file = put(h.dir, "a.js", "x\nfunction f() {} function f() {}\ny\n");
    CHECK(h.call(grep_tool(), {{"def", "f"}}).content == "a.js\n2:function f() {} function f() {}");
    const std::vector<search::Site> sites{
        {.path = file, .line = 2}, {.path = file, .line = 2}, {.path = file, .line = 3}};
    for (const int context : {0, 1}) {
        CAPTURE(context);
        search::GrepQuery q;
        q.context = context;
        q.cwd = h.dir.path();
        const auto found = search::findings_at(sites, q);
        REQUIRE(found.files.size() == 1);
        std::vector<std::uint64_t> matches;
        for (const auto& line : found.files[0].lines) {
            if (line.match) {
                matches.push_back(line.number);
            }
        }
        CHECK(matches == std::vector<std::uint64_t>{2, 3});
    }
}

TEST_CASE("grep: a directory named as the path is searched, whatever hides it, by either engine",
          "[tools][grep]") {
    // `grep Error in log/` of a Rails app (`/log/*` is ignored) said "no matches".
    ToolHarness h;
    REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git init -q"}}).is_error);
    (void)put(h.dir, ".gitignore", "/log/*\n!/log/.keep\ndist/\n*.map\n");
    (void)put(h.dir, "log/.keep", "");
    (void)put(h.dir, "log/dev.log", "needle\n");
    (void)put(h.dir, "dist/a.map", "needle\n");
    (void)put(h.dir, "src/a.map", "needle\n");
    (void)put(h.dir, "src/a.ts", "needle\n");
    with_each_engine([&](bool with_rg) {
        INFO(with_rg);
        const auto in = [&](const char* path) {
            return h.call(grep_tool(), {{"pattern", "needle"}, {"path", path}}).content;
        };
        CHECK(in("log") == "log/dev.log\n1:needle");
        CHECK(in("dist") == "dist/a.map\n1:needle");
        CHECK(in("src") == "src/a.ts\n1:needle"); // git does not ignore it: its rules hold
        CHECK(in(".") == "src/a.ts\n1:needle");
        CHECK(h.call(grep_tool(), {{"pattern", "needle"}, {"glob", "log/*.log"}}).content ==
              "no matches\n[log is not searched, .gitignore hides it: name it as the path]");
    });
}

TEST_CASE("grep: an ignore file above a directory that is no repository has no say, by either "
          "engine",
          "[tools][grep]") {
    // `*` in ~/.gitignore (dotfiles kept with a bare repository) hid every project under it.
    ToolHarness h;
    (void)put(h.dir, ".gitignore", "*\n");
    (void)put(h.dir, "project/.gitignore", "*.log\n");
    (void)put(h.dir, "project/src/a.ts", "needle\n");
    (void)put(h.dir, "project/src/a.log", "needle\n");
    h.cwd = h.dir / "project";
    with_each_engine([&](bool with_rg) {
        INFO(with_rg);
        CHECK(h.call(grep_tool(), {{"pattern", "needle"}}).content == "src/a.ts\n1:needle");
        CHECK(h.call(grep_tool(), {{"pattern", "needle"}, {"path", "src"}}).content ==
              "src/a.ts\n1:needle");
    });
}

TEST_CASE("grep: build output that git tracks from now on is searched from now on",
          "[tools][grep]") {
    // What git tracks is kept between calls while its index stands still.
    ToolHarness h;
    (void)put(h.dir, "build/a.txt", "needle\n");
    REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git init -q"}}).is_error);
    CHECK(h.call(grep_tool(), {{"pattern", "needle"}}).content.starts_with("no matches\n[1 dirs"));
    REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git add build"}}).is_error);
    CHECK(h.call(grep_tool(), {{"pattern", "needle"}}).content == "build/a.txt\n1:needle");
    REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git rm -q --cached build/a.txt"}}).is_error);
    CHECK(h.call(grep_tool(), {{"pattern", "needle"}}).content.starts_with("no matches\n[1 dirs"));
}

TEST_CASE("grep: past max, the first matches in path order are shown, by either engine",
          "[tools][grep]") {
    ToolHarness h;
    for (int i = 0; i < 40; ++i) {
        (void)put(h.dir, std::format("f{:02}.txt", i), "needle\nneedle\n");
    }
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "needle"}, {"max", 3}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content.starts_with(
            "f00.txt\n1:needle\n2:needle\n\nf01.txt\n1:needle\n\n3+ matches: "));
    });
}

TEST_CASE("required_literal: what every match holds, or nothing it is not sure of",
          "[tools][grep]") {
    const std::vector<std::pair<std::string, std::string>> rows{
        {"foo|bar", ""},
        {"(?i)foo", ""},
        {"(?!foo)bar", ""},
        {"[abc]", ""},
        {"\\w+", ""},
        {"\\Qa.b\\E", ""},
        {"fo?", "f"},
        {"foo{0,2}x", "fo"},
        {"foo", "foo"},
        {"^foo$", "foo"},
        {"a\\.b\\(", "a.b("},
        {"foo+bar", "foo"},
        {"x*foo.*bars", "bars"},
        {"(a|b)cde", "cde"},
        {"[[:alpha:]]foo", "foo"},
        {"[]x]foo", "foo"},
        {"\\bfoo\\b", "foo"},
        {"foo{2}", "fo"},
        {"a{b", ""},
        {"((a)b)", ""},
        {"caf\u00e9?x", "caf"}, // the `?` is for both bytes of the letter
        {"\u00e9t\u00e9", "\u00e9t\u00e9"},
    };
    for (const auto& [pattern, want] : rows) {
        INFO(pattern);
        CHECK(search::required_literal(pattern) == want);
    }
}
