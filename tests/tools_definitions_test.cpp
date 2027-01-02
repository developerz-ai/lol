// The definitions behind grep {def} and grep {refs}: the per-language table, the files it is fed
// from, and the tool end to end in a temp repo.

#include "lol/tools/builtin.hpp"
#include "lol/tools/definitions.hpp"
#include "lol/tools/index_git.hpp"

#include "support/tools_fakes.hpp"

#include <boost/asio/thread_pool.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

using lol::test::put;
using lol::test::TempDir;
using lol::test::ToolHarness;
using namespace lol::tools;
using symbols::Def;
using symbols::Lang;

namespace {

std::vector<std::string> names(const std::vector<Def>& defs) {
    std::vector<std::string> out;
    for (const auto& d : defs) {
        out.push_back(d.name);
    }
    return out;
}

boost::json::object cmd(std::string c) {
    return {{"command", std::move(c)}};
}

} // namespace

TEST_CASE("definitions: a line that only calls, declares or returns is no definition",
          "[tools][definitions]") {
    const auto defs = symbols::parse_defs(Lang::c_cpp,
                                          "int helper(int);\n"
                                          "  return helper(3);\n"
                                          "  if (x) {\n"
                                          "  auto v = make(1);\n"
                                          "TEST_CASE(\"x\", \"[y]\") {\n"
                                          "class Fwd;\n"
                                          "  } else if (y) {\n");
    CHECK(defs.empty());
}

TEST_CASE("definitions: C and C++ definitions", "[tools][definitions]") {
    const auto defs = symbols::parse_defs(Lang::c_cpp,
                                          "#define MAX_LEN 10\n"
                                          "namespace lol::tools {\n"
                                          "class Walker final : public Base {\n"
                                          "struct Item {\n"
                                          "enum class Lang : std::uint8_t {\n"
                                          "using Words = std::vector<std::string>;\n"
                                          "static int count_lines(std::string_view text) {\n"
                                          "WalkStats Walker::run() {\n"
                                          "Walker::Walker(const WalkOptions& o)\n"
                                          "    [[nodiscard]] bool empty() const noexcept {\n");
    CHECK(names(defs) == std::vector<std::string>{"MAX_LEN",
                                                  "lol::tools",
                                                  "Walker",
                                                  "Item",
                                                  "Lang",
                                                  "Words",
                                                  "count_lines",
                                                  "Walker::run",
                                                  "Walker::Walker",
                                                  "empty"});
    CHECK(defs[6].line == 7);
}

TEST_CASE("definitions: definitions in the other languages", "[tools][definitions]") {
    struct Row {
        Lang lang;
        const char* text;
        std::vector<std::string> want;
    };

    for (const auto& r : std::vector<Row>{
             {.lang = Lang::python,
              .text = "class Store(Base):\n    async def get(self):\nMAX = 3\nx = f()\n",
              .want = {"Store", "get", "MAX"}},
             {.lang = Lang::js_ts,
              .text = "export async function load() {\nexport class Api {\ninterface Opts {\n"
                      "const run = async (a) => {\n  render(props) {\n  if (x) {\n",
              .want = {"load", "Api", "Opts", "run", "render"}},
             {.lang = Lang::go,
              .text = "func (s *Server) Serve(l net.Listener) error {\ntype Server struct {\n",
              .want = {"Serve", "Server"}},
             {.lang = Lang::rust,
              .text = "pub(crate) async fn fetch() {\nimpl Foo {\npub struct Foo;\n",
              .want = {"fetch", "Foo"}},
             {.lang = Lang::jvm,
              .text = "public final class Main {\n    private static int add(int a) {\n"
                      "fun greet(name: String) {\n",
              .want = {"Main", "add", "greet"}},
             {.lang = Lang::ruby,
              .text = "module Billing\n  def self.charge!\n",
              .want = {"Billing", "charge!"}},
             {.lang = Lang::shell,
              .text = "build_all() {\nfunction clean {\n",
              .want = {"build_all", "clean"}},
         }) {
        INFO(r.text);
        CHECK(names(symbols::parse_defs(r.lang, r.text)) == r.want);
    }
}

TEST_CASE("definitions: languages by extension, bundles left out", "[tools][definitions]") {
    CHECK(symbols::language_of("src/a.cpp") == Lang::c_cpp);
    CHECK(symbols::language_of("x/y.tsx") == Lang::js_ts);
    CHECK(symbols::language_of("main.go") == Lang::go);
    CHECK_FALSE(symbols::language_of("README.md"));
    CHECK_FALSE(symbols::language_of("web/app.min.js"));
    CHECK_FALSE(symbols::language_of(".bashrc"));
}

TEST_CASE("definitions: a name finds its qualified definitions", "[tools][definitions]") {
    CHECK(symbols::name_matches("Walker::run", "run"));
    CHECK(symbols::name_matches("Walker::run", "Walker::run"));
    CHECK(symbols::name_matches("lol::Walker::run", "Walker::run"));
    CHECK(symbols::name_matches("api.load", "load"));
    CHECK_FALSE(symbols::name_matches("Walker::run", "Other::run"));
    CHECK_FALSE(symbols::name_matches("rerun", "run"));
}

TEST_CASE("definitions: a small tree in eleven languages, as v1.20's index found them",
          "[tools][definitions]") {
    // The files, then a line per name: what the index that lol kept until v1.20 said of it.
    std::ifstream fixture(std::filesystem::path(LOL_SOURCE_DIR) / "tests/fixtures/definitions.txt");
    constexpr std::string_view kFile = "=== ";
    ToolHarness h;
    symbols::Sources sources{.base = h.dir.path()};
    std::string path;
    for (std::string line; std::getline(fixture, line) && line != "=== index";) {
        if (line.starts_with(kFile)) {
            path = line.substr(kFile.size());
            sources.paths += path + '\0';
            (void)put(h.dir, path, "");
        } else {
            std::ofstream(h.dir / path, std::ios::app | std::ios::binary)
                << line << (path == "src/windows.c" ? "\r\n" : "\n");
        }
    }
    std::size_t asked = 0;
    for (std::string line; std::getline(fixture, line);) {
        const auto name = line.substr(0, line.find('\t'));
        auto got = name;
        for (const auto& hit :
             lol::test::run(h.io, symbols::find_definitions(sources, name, h.ctx()))) {
            got += std::format("\t{}:{} {}", hit.path, hit.line, hit.name);
        }
        CHECK(got == line);
        ++asked;
    }
    CHECK(asked == 136);
}

TEST_CASE("definitions: the names near one that is defined nowhere", "[tools][definitions]") {
    ToolHarness h;
    (void)put(h.dir, "a.py", "class Table:\n    pass\ndef crlf_open(a):\n    pass\n");
    (void)put(h.dir, "b.ts", "export class ApiClient {\nfunction get() {\n");
    const symbols::Sources sources{.base = h.dir.path(),
                                   .paths = std::string("a.py\0b.ts\0gone.py\0", 18)};
    const auto near = [&](std::string_view name) {
        return lol::test::run(h.io, symbols::near_names(sources, name, 3, h.ctx()));
    };
    using Names = std::vector<std::string>;
    CHECK(near("nothing_like_it").empty());
    CHECK(near("ge").empty()); // too short to tell
    CHECK(near("").empty());
    CHECK(near("ApiClent") == Names{"ApiClient"});
    CHECK(near("apiclient") == Names{"ApiClient"}); // another case
    CHECK(near("Api.ApiClinet") == Names{"ApiClient"});
    CHECK(near("crlf_opne") == Names{"crlf_open"});
    CHECK(near("Tabel") == Names{"Table"});
}

TEST_CASE("definitions: what is no source is not read, and a worker shares the files",
          "[tools][definitions][concurrency]") {
    ToolHarness h;
    boost::asio::thread_pool pool(4);
    h.services.blocking = pool.get_executor();
    symbols::Sources sources{.base = h.dir.path()};
    for (int i = 0; i < 600; ++i) {
        const auto path = std::format("f{:03}.py", i);
        (void)put(h.dir, path, std::format("x = 1\ndef fn_{}():\n    pass\ndef all():\n", i));
        sources.paths += path + '\0';
    }
    // an old blob's bytes, a line no one wrote by hand, and more text than a source has
    (void)put(h.dir, "nul.py", std::string("\0\ndef all():\n", 13));
    (void)put(h.dir, "min.js", "function all() {" + std::string(400, ' ') + "}\n");
    (void)put(h.dir, "big.py", "def all():\n" + std::string(2UZ * 1024 * 1024, '#'));
    sources.paths += std::string("nul.py\0min.js\0big.py\0gone.py\0notes.md\0", 38);
    const auto find = [&](std::string_view name) {
        return lol::test::run(h.io, symbols::find_definitions(sources, name, h.ctx()));
    };
    CHECK(find("fn_299") ==
          std::vector<symbols::Hit>{{.path = "f299.py", .line = 2, .name = "fn_299"}});
    const auto all = find("all");
    REQUIRE(all.size() == 600);
    CHECK(std::ranges::is_sorted(all, {}, &symbols::Hit::path));
    CHECK(all.back().line == 4);
}

TEST_CASE("grep {def}: what git tracks though .gitignore hides it, and nothing of lol's own",
          "[tools][definitions][grep]") {
    ToolHarness h;
    h.repo_root = h.dir.path();
    const std::string id = "-c user.name=t -c user.email=t@example.com";
    (void)put(h.dir, ".gitignore", "gen/\n*.skip.py\n");
    (void)put(h.dir, "gen/kept.py", "def kept():\n    pass\n");
    (void)put(h.dir, "a[1]/new.py", "def fresh():\n    pass\n");
    (void)put(h.dir, "b.py", "def both():\n    pass\n");
    REQUIRE_FALSE(h.call(bash_tool(),
                         cmd("git init -q && git add -f .gitignore gen b.py && git " + id +
                             " commit -qm base"))
                      .is_error);
    (void)put(h.dir, "gen/other.py", "def hidden():\n    pass\n");
    (void)put(h.dir, "tmp/lol/job.py", "def scratch():\n    pass\n");
    const auto def = [&h](std::string_view name, const std::string& in = ".") {
        return h.call(grep_tool(), {{"def", name}, {"path", in}}).content;
    };
    CHECK(def("hidden").starts_with("no definition of `hidden` found"));
    CHECK(def("scratch").starts_with("no definition of `scratch` found"));
    CHECK(def("kept") == "gen/kept.py\n1:def kept():");
    CHECK(def("kept", "gen") == "gen/kept.py\n1:def kept():");
    CHECK(def("kept", "a[1]").starts_with("no definition of `kept` found"));
    CHECK(def("fresh", "a[1]") == "a[1]/new.py\n1:def fresh():");
    CHECK(def("fresh", "a[1]/new.py") == "a[1]/new.py\n1:def fresh():");

    // a file in conflict is listed once for each side, and read once
    REQUIRE_FALSE(
        h.call(bash_tool(),
               cmd("b=$(git hash-object b.py) && git update-index --force-remove b.py && "
                   "for s in 1 2 3; do printf '100644 %s %s\\tb.py\\n' $b $s; done | "
                   "git update-index --index-info && test $(git ls-files -u | wc -l) = 3"))
            .is_error);
    CHECK(def("both") == "b.py\n1:def both():");
}

TEST_CASE("git's lists of prunable names parse", "[tools][definitions]") {
    using namespace std::string_literals;
    const auto tracked =
        gitq::parse_tracked("build/a.o\0src/vendor/x/y.c\0web/app.min.js\0src/build.cpp\0"s);
    CHECK(tracked.dirs == std::vector<std::string>{"build", "src/vendor"});
    CHECK(tracked.files == std::vector<std::string>{"web/app.min.js"});

    CHECK(gitq::parse_generated(
              "v/a.c\0linguist-generated\0unspecified\0"
              "v/a.c\0linguist-vendored\0set\0w.min.js\0linguist-generated\0true\0"s) ==
          std::vector<std::string>{"v/a.c", "w.min.js"});
}

TEST_CASE("grep {def}: an unstaged rename is found at once, the old name is gone",
          "[tools][definitions][grep]") {
    ToolHarness h;
    h.repo_root = h.dir.path();
    const std::string id = "-c user.name=t -c user.email=t@example.com";
    (void)put(h.dir, "src/shapes.cpp", "int area_of(int w) {\n  return w * w;\n}\n");
    (void)put(h.dir, "src/use.cpp", "int x = area_of(3);\n");
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git init -q && git add src")).is_error);
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git " + id + " commit -qm base")).is_error);
    auto r = h.call(grep_tool(), {{"def", "area_of"}});
    CHECK(r.content == "src/shapes.cpp\n1:int area_of(int w) {");
    r = h.call(grep_tool(), {{"refs", "area_of"}});
    CHECK(r.content == "src/use.cpp\n1:int x = area_of(3);");

    // rename the function and move the file on disk alone: git sees nothing staged
    REQUIRE_FALSE(h.call(bash_tool(),
                         cmd("mv src/shapes.cpp src/geo.cpp && "
                             "sed -i 's/area_of/surface_of/' src/geo.cpp"))
                      .is_error);
    const auto status = h.call(bash_tool(), cmd("git status --porcelain --untracked-files=all"));
    CHECK(status.content.find(" D src/shapes.cpp") != std::string::npos);
    CHECK(status.content.find("?? src/geo.cpp") != std::string::npos);
    r = h.call(grep_tool(), {{"def", "surface_of"}});
    CHECK(r.content == "src/geo.cpp\n1:int surface_of(int w) {");
    r = h.call(grep_tool(), {{"def", "area_of"}});
    CHECK(r.content.starts_with("no definition of `area_of` found"));
}

TEST_CASE("grep {def}: a worktree worker searches its own checkout, not the main one",
          "[tools][definitions][grep]") {
    ToolHarness h;
    const auto main = h.dir.path() / "main";
    const auto wt = h.dir.path() / "wt";
    const std::string id = "-c user.name=t -c user.email=t@example.com";
    (void)put(h.dir, "main/src/a.py", "def shared():\n    pass\n");
    h.cwd = main;
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git init -q && git add src")).is_error);
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git " + id + " commit -qm base")).is_error);
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git worktree add -q ../wt")).is_error);
    (void)put(h.dir, "wt/src/b.py", "def only_in_worker():\n    pass\n");
    h.repo_root = main; // the session's repo: the worker's cwd is its own worktree
    h.cwd = wt;
    auto r = h.call(grep_tool(), {{"def", "only_in_worker"}});
    CHECK(r.content == "src/b.py\n1:def only_in_worker():");
    r = h.call(grep_tool(), {{"def", "shared"}});
    CHECK(r.content == "src/a.py\n1:def shared():");
    h.cwd = main; // and the main checkout, still without the worker's file
    r = h.call(grep_tool(), {{"def", "only_in_worker"}});
    CHECK(r.content.starts_with("no definition of `only_in_worker` found"));
}

TEST_CASE("grep {def}: a tree outside a repo is searched under the path alone",
          "[tools][definitions][grep]") {
    ToolHarness h;
    (void)put(h.dir, "one/a.py", "def first():\n    pass\n");
    (void)put(h.dir, "two/b.py", "def second():\n    pass\n");
    auto r = h.call(grep_tool(), {{"def", "first"}, {"path", "one"}});
    CHECK(r.content == "one/a.py\n1:def first():");
    r = h.call(grep_tool(), {{"def", "second"}, {"path", "one"}});
    CHECK(r.content.starts_with("no definition of `second` found"));
    r = h.call(grep_tool(), {{"def", "second"}, {"path", "two/b.py"}});
    CHECK(r.content == "two/b.py\n1:def second():");
}

TEST_CASE("grep: a git that fails is an error, never taken for \"not a repo\"",
          "[tools][definitions][grep]") {
    ToolHarness h;
    (void)put(h.dir, "a.py", "def f():\n    pass\n");
    std::filesystem::create_directory(h.dir / ".git"); // outside a repo no git is asked
    const TempDir bin;
    const auto git = put(bin, "git", "#!/bin/sh\necho 'fatal: index file corrupt' >&2\nexit 128\n");
    std::filesystem::permissions(git, std::filesystem::perms::owner_all);
    const lol::test::ScopedEnv path({{"PATH", bin.path().c_str()}});
    for (const auto* key : {"def", "pattern"}) {
        const auto r = h.call(grep_tool(), {{key, "f"}});
        INFO(key);
        CHECK(r.is_error);
        CHECK(r.content.find("index file corrupt") != std::string::npos);
    }
    const auto r = h.call(glob_tool(), {{"pattern", "*.py"}});
    CHECK(r.is_error);
    CHECK(r.content.find("index file corrupt") != std::string::npos);
}

TEST_CASE("grep {def}: one of pattern, def or refs", "[tools][definitions][grep]") {
    ToolHarness h;
    CHECK(h.call(grep_tool(), {}).is_error);
    CHECK(h.call(grep_tool(), {{"def", "a"}, {"refs", "a"}}).is_error);
}

TEST_CASE("grep {def}/{refs} on this repository", "[tools][definitions][grep][slow]") {
    const std::filesystem::path root(LOL_SOURCE_DIR);
    REQUIRE(std::filesystem::exists(root / "src/lol/tools/walk.cpp"));
    ToolHarness h;
    h.cwd = root;
    h.repo_root = root;
    auto r = h.call(grep_tool(), {{"def", "Walker::run"}});
    INFO(r.content);
    CHECK(r.content.find("src/lol/tools/walk.cpp\n") != std::string::npos);
    r = h.call(grep_tool(), {{"refs", "expand_glob"}, {"path", "src"}});
    INFO(r.content);
    CHECK(r.content.find("src/lol/tools/glob.cpp\n") != std::string::npos);
    // the definition itself is no use of it
    CHECK(r.content.find("expand_glob(std::string_view pattern) {") == std::string::npos);
}

TEST_CASE("grep: a vendor dir with one handwritten file among generated ones is searched",
          "[tools][definitions][grep]") {
    ToolHarness h;
    h.repo_root = h.dir.path();
    const std::string id = "-c user.name=t -c user.email=t@example.com";
    (void)put(h.dir, "vendor/a.cpp", "int needle_a = 1;\n");
    (void)put(h.dir, "vendor/z.cpp", "int needle_z = 1;\n");
    (void)put(h.dir, ".gitattributes", "vendor/a.cpp linguist-generated\n");
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git init -q && git add -A")).is_error);
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git " + id + " commit -qm base")).is_error);
    const auto r = h.call(grep_tool(), {{"pattern", "needle_"}});
    // before: vendor/a.cpp alone was asked, and the whole of vendor/ was pruned
    CHECK(r.content.find("vendor/z.cpp") != std::string::npos);
}

TEST_CASE("grep: a .gitattributes counts from the next search on, wherever it is",
          "[tools][definitions][grep]") {
    ToolHarness h;
    h.repo_root = h.dir.path();
    (void)put(h.dir, "app/vendor/lib/a.cpp", "int needle_a = 1;\n");
    (void)put(h.dir, "app/vendor/lib/.gitattributes", "*.md text\n");
    (void)put(h.dir, "app/web/b.min.js", "var needle_b = 1;\n");
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git init -q && git add -A")).is_error);
    int gits = 0;
    h.services.on_spawn = [&gits](pid_t, std::string_view program) {
        gits += program == "git" ? 1 : 0;
        return std::uint64_t{1};
    };
    const auto found = [&h](std::string_view name, const std::string& in = ".") {
        return h.call(grep_tool(), {{"pattern", "needle_"}, {"path", in}}).content.contains(name);
    };
    CHECK(found("a.cpp"));
    CHECK(found("b.min.js"));
    gits = 0;
    CHECK(found("a.cpp"));
    CHECK(gits == 0); // nothing changed: git is not asked again
    // A new one beside the vendored directory, one on the way to a bundle, and the one git tracks
    // inside: before, each of them counted from the next `git add` on.
    (void)put(h.dir, "app/.gitattributes", "vendor/** linguist-generated\n");
    CHECK_FALSE(found("a.cpp"));
    CHECK_FALSE(found("a.cpp", "app")); // asked from below the top as well
    (void)put(h.dir, "app/web/.gitattributes", "*.min.js linguist-generated\n");
    CHECK_FALSE(found("b.min.js"));
    (void)put(h.dir, "app/vendor/lib/.gitattributes", "*.cpp -linguist-generated\n");
    CHECK(found("a.cpp"));
    std::filesystem::remove(h.dir / "app/web/.gitattributes");
    CHECK(found("b.min.js"));
    gits = 0;
    CHECK(found("b.min.js"));
    CHECK(gits == 0);
}
