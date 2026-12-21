#include "lol/simd/utf8.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/regex_guard.hpp"
#include "lol/tools/walk.hpp"

#include "support/tools_fakes.hpp"

#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdlib>
#include <format>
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
    CHECK(search::render_grep(*found, 2) ==
          "src/a.cpp:2:  // needle one\n"
          "src/b.hpp:2:// NEEDLE upper\n"
          "2+ matches, the first 2 shown; narrow the pattern or raise max");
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
    const std::string want = "f.txt:1:hit\nf.txt-2-hit\nf.txt-3-after\n1+ matches, the first 1 "
                             "shown; narrow the pattern "
                             "or raise max";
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
          "a.txt:1:x\na.txt:2:x\na.txt:3:x\n3+ matches, the first 3 shown; narrow the pattern or "
          "raise max");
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
              "a.txt:1:hit\na.txt:2:hit\na.txt-3-after\n2+ matches, the first 2 shown; narrow "
              "the pattern or raise max");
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
        R"(5+ matches, the first 5 shown; narrow the pattern or raise max: grep {"pattern":"needle","max":10})"));
    CHECK(std::ranges::count(r.content, '\n') == 5);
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
        CHECK(r.content.find("build/gen.cpp:1:needle") != std::string::npos);
        CHECK(r.content.find("src/a.cpp:1:needle") != std::string::npos);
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
          "f.txt-1-x\nf.txt:2:hit\nf.txt-3-after\n1+ matches, the first 1 shown; narrow the "
          "pattern or raise max");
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
        CHECK(r.content == "src/y.txt:1:needle");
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
        CHECK(r.content.find("dist/out.cpp:1:needle") != std::string::npos);
        CHECK(r.content.find("src/a.hpp:1:needle") != std::string::npos);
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
        CHECK(r.content.find("the first 20000 shown") != std::string::npos);
    });
}

TEST_CASE("grep: an rg record past the cap says the result is incomplete", "[tools][grep]") {
    if (find_program("rg").empty()) {
        SKIP("rg is not installed");
    }
    ToolHarness h;
    // one line of 720,000 x: as rg JSON, one submatch record of ~50 bytes each, past 32 MiB
    (void)put(h.dir, "a.txt", "x\n");
    (void)put(h.dir, "z.txt", std::string(720'000, 'x') + "\n");
    const auto r = h.call(grep_tool(), {{"pattern", "x"}});
    INFO(r.content.substr(0, 300));
    CHECK(r.content.find("the search stopped early") != std::string::npos);
    CHECK(r.content.find("incomplete") != std::string::npos);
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
    CHECK(r.content.find("use.cpp:2:") != std::string::npos); // Alias::bar: the same function
    CHECK(r.content.find("use.cpp:3:") != std::string::npos);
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
        CHECK(r.content == ".profile:1:export K=sk-mine");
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
        CHECK(r.content == ".profile:1:export K=sk-mine");
    });
}

TEST_CASE("grep: a path that is not text is shown quoted, by either engine", "[tools][grep]") {
    // GX4: a name with a newline split one match line in two.
    ToolHarness h;
    (void)put(h.dir, "new\nline.txt", "needle\n");
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "needle"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content == "\"new\\nline.txt\":1:needle\n"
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
        CHECK(r.content == "src/y.txt:1:needle");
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
        CHECK(r.content == "src/y.txt:1:needle\n"
                           "[1 files over 5 MiB not searched: big.log (search one with bash: "
                           "`grep -n <pattern> <file>`)]");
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
        CHECK(r.content.starts_with("a/x.txt:1:needle\n1+ matches"));
        CHECK(r.content.find("not searched") == std::string::npos);
    });
}

TEST_CASE("grep: a bad regex says why and what to do, by either engine", "[tools][grep]") {
    // FT10: rg's reason was lost ("rg failed: regex parse error:"); the fallback gave none.
    ToolHarness h;
    (void)put(h.dir, "a.txt", "foo(x)\n");
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "foo("}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.is_error);
        CHECK(r.content.starts_with("invalid regex `foo(`: "));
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
        CHECK(r.content == "a.rb:1:items.empty?");
        r = h.call(grep_tool(), {{"refs", "save!"}});
        CHECK(r.content == "a.rb:3:record.save!");
        r = h.call(grep_tool(), {{"refs", "$x"}});
        CHECK(r.content == "b.php:1:$x = 1;");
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
        CHECK(r.content == "a.py:1:caf\u00e9 = 1\na.py:3:print(caf\u00e9)");
        r = h.call(grep_tool(), {{"refs", "\u00e9t\u00e9"}});
        CHECK(r.content == "b.py:1:\u00e9t\u00e9 = 1");
    });
}

TEST_CASE("grep: `$` matches at the end of a CRLF line, by either engine", "[tools][grep]") {
    // FT25: `foo;$` missed every line of a CRLF file.
    ToolHarness h;
    (void)put(h.dir, "a.c", "foo;\r\nbar;\r\n");
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "foo;$"}});
        INFO(with_rg << ": " << r.content);
        CHECK(r.content == "a.c:1:foo;");
    });
}

TEST_CASE("grep: a long line is cut on a character boundary, by either engine", "[tools][grep]") {
    // FT1's door in grep: the cut at 500 bytes split `é`, and the result was not UTF-8.
    ToolHarness h;
    std::string line(499, 'a');
    for (int i = 0; i < 10; ++i) {
        line += "\xC3\xA9";
    }
    (void)put(h.dir, "a.txt", line + " needle\n");
    with_each_engine([&](bool with_rg) {
        const auto r = h.call(grep_tool(), {{"pattern", "needle"}});
        INFO(with_rg);
        CHECK(r.content.find("[line cut]") != std::string::npos);
        CHECK(lol::simd::valid_utf8(r.content) == r.content);
    });
}
