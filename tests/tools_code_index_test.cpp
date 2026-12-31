// ulsp behind grep {def} and grep {refs}: its answers as recorded, and the tool over a scripted
// one: what the model reads, and that lol's own index answers whenever ulsp does not.

#include "lol/config/scrub.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/code_index.hpp"
#include "lol/tools/mcp/manager.hpp"

#include "support/fake_key.hpp"
#include "support/tools_fakes.hpp"
#include "support/tools_mcp_fakes.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/json/object.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using lol::test::FakeUlsp;
using lol::test::must;
using lol::test::put;
using lol::test::ToolHarness;
using namespace lol::tools;
using namespace std::chrono_literals;
namespace json = boost::json;

namespace {

std::string recorded(std::string_view name) {
    const auto text = read_file(lol::test::mcp_fixture("ulsp") / name);
    REQUIRE(text);
    return *text;
}

std::string frame(std::string_view status,
                  std::string_view summary,
                  std::string_view body = {},
                  int pending = 0) {
    return std::format("status: {}\nsummary: {}\nindex: epoch 1 · pending {} files\n\n{}\n",
                       status,
                       summary,
                       pending,
                       body);
}

constexpr std::string_view kSubject =
    "subject: method shop::Ledger::upsert (src/ledger.cpp:4) #aa0001\n\n";

// `rows` uses of Ledger::upsert.
std::string uses(int rows, std::string_view body) {
    return frame(
        "ok", std::format("{} references within 1 hop", rows), std::format("{}{}", kSubject, body));
}

constexpr std::string_view kNone = "\nunexplained: none found in the indexed files\n";

// A repository with two classes that have an `upsert`, grep over it, and ulsp as a server.
struct Shop {
    ToolHarness h;
    FakeUlsp ulsp{h.pad.path()};
    mcp::Manager servers{h.io.get_executor(), options(ulsp.program()), nullptr, nullptr};
    std::vector<std::string> log;
    lol::config::Scrubber known{std::vector<std::string>{std::string(lol::test::kWideKey)}};
    mcp::Clock::time_point now = mcp::Clock::now();
    CodeIndex index;

    explicit Shop(std::chrono::milliseconds wait = 20s)
        : index(servers,
                {.wait = wait,
                 .log = [this](const std::string& why) { log.push_back(why); },
                 .scrubber = [this] { return &known; },
                 .now = [this] { return now; }}) {
        h.repo_root = h.dir.path();
        (void)put(h.dir,
                  "src/ledger.cpp",
                  "struct Ledger {\n  void upsert(int n);\n};\nvoid Ledger::upsert(int n) {}\n");
        (void)put(h.dir, "src/table.cpp", "struct Table {\n  void upsert(int n) {}\n};\n");
        (void)put(h.dir,
                  "src/use.cpp",
                  "void one(Ledger& ledger, Table& table) {\n"
                  "  ledger.upsert(1);\n"
                  "  table.upsert(2);\n"
                  "  ledger.upsert(3);\n"
                  "}\n"
                  "void two(auto& it) {\n"
                  "  it.upsert(4);\n"
                  "}\n");
        REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git init -q && git add src"}}).is_error);
        serve({ulsp.config()});
        h.services.code_index = &index;
    }

    void serve(std::vector<mcp::ServerConfig> configs) {
        servers.reconcile(std::move(configs));
        REQUIRE(lol::test::run_until(h.io, [this] { return servers.settled(); }));
    }

    std::string grep(json::object args) {
        const auto r = h.call(grep_tool(), std::move(args));
        INFO(r.content);
        CHECK_FALSE(r.is_error); // whatever ulsp does is no error of the model's call
        return r.content;
    }

    // As lol answers without ulsp.
    std::string own(const json::object& args) {
        auto* const graph = std::exchange(h.services.code_index, nullptr);
        auto out = grep(args);
        h.services.code_index = graph;
        return out;
    }

    static mcp::ManagerOptions options(std::filesystem::path program) {
        mcp::ManagerOptions o;
        o.ulsp = std::move(program);
        o.cwd = std::filesystem::current_path();
        o.cold_backoff = 1ms;
        o.backoff_min = 1ms;
        o.stdio = {.exit_wait = 300ms, .kill_grace = 300ms};
        return o;
    }
};

bool no_python() {
    return lol::test::python3().empty();
}

} // namespace

TEST_CASE("ulsp: a recorded list of uses, proven and guessed", "[tools][code_index]") {
    const auto text = recorded("relations.txt");
    const auto page = ulsp::parse_frame(text);
    CHECK(page.status == "ok");
    CHECK(page.fresh);
    CHECK(page.next.empty());
    const auto r = ulsp::parse_relations(page);
    REQUIRE(r);
    CHECK(must(r->subject) == ulsp::Symbol{.kind = "method",
                                           .name = "lol::agent::PrLedger::upsert",
                                           .path = "src/lol/agent/pr_ledger.hpp",
                                           .line = 67,
                                           .handle = "#818469"});
    CHECK(r->total == 17);
    REQUIRE(r->rows.size() == 17);
    CHECK(std::ranges::count_if(r->rows, &ulsp::Row::certain) == 8);
    const auto& cut = r->rows[4]; // a test, its title a sentence with a colon and a comma
    CHECK(cut.in.name == "ledger: upsert merges what each tool saw, and a merge is announced once");
    CHECK(cut.in.path == "tests/agent_pr_ledger_test.cpp");
    CHECK(cut.lines == std::vector<std::uint64_t>{21, 23, 24, 25, 26});
    CHECK(cut.more == 4);
    CHECK(r->rows.back().fits == 1);
    REQUIRE(r->hints.size() == 1);
    CHECK(r->hints[0].path == "tests/agent_hive_test.cpp");
    CHECK(r->namesakes.empty());
}

TEST_CASE("ulsp: a page, its cursor, and what the name is besides", "[tools][code_index]") {
    const auto text = recorded("relations_page.txt");
    const auto page = ulsp::parse_frame(text);
    CHECK(page.next == "p6");
    const auto r = ulsp::parse_relations(page);
    REQUIRE(r);
    CHECK(r->total == 40);
    REQUIRE(r->rows.size() == 6);
    CHECK_FALSE(r->rows.back().certain);
    CHECK(r->rows.back().fits == 10);
    CHECK(r->hints.size() == 5);
    REQUIRE(r->namesakes.size() == 1);
    CHECK(r->namesakes[0].symbol.handle == "#e06625");

    const auto several = recorded("relations_namesakes.txt");
    const auto named = ulsp::parse_relations(ulsp::parse_frame(several));
    REQUIRE(named);
    CHECK(must(named->subject).path == "bench/harness.cpp");
    CHECK(named->namesakes.size() == 7);
}

TEST_CASE("ulsp: a use at the top level of a file, and one under an alias", "[tools][code_index]") {
    const auto text = recorded("relations_file.txt");
    const auto r = ulsp::parse_relations(ulsp::parse_frame(text));
    REQUIRE(r);
    REQUIRE(r->rows.size() == 3);
    CHECK(r->rows[0].more == 3);
    CHECK(r->rows[1].in.kind == "file");
    CHECK(r->rows[1].in.path == "src/main.ts");
    CHECK(r->rows[1].certain);
    CHECK(r->rows[1].lines == std::vector<std::uint64_t>{2});
    // `3 uses of the name: …; 1 import or export of it: …`
    CHECK(r->hints == std::vector<ulsp::Place>{{.path = "web/App.vue", .line = 1},
                                               {.path = "web/App.vue", .line = 3},
                                               {.path = "web/App.vue", .line = 4},
                                               {.path = "src/index.ts", .line = 1}});

    const auto guessed = frame(
        "ok",
        "3 references within 1 hop (1 certain, 2 uncertain)",
        std::string(kSubject) + "app/(shop)/page.tsx\n"
                                "  1 reads  file app/(shop)/page.tsx (any of its 3)  at line 9\n"
                                "  1 calls_candidate  file app/(shop)/page.tsx (candidate 1 of 2)"
                                "  at lines 1, 2, 3, 4, 5, +3 more\n"
                                "  1 reads  file app/(shop)/page.tsx (name_unique)  at line 7\n");
    const auto rows = ulsp::parse_relations(ulsp::parse_frame(guessed));
    REQUIRE(rows);
    REQUIRE(rows->rows.size() == 3);
    CHECK(rows->rows[0].certain); // one of the definitions the name has, and nothing else
    CHECK_FALSE(rows->rows[1].certain);
    CHECK(rows->rows[1].fits == 2);
    CHECK(rows->rows[1].more == 3);
    CHECK_FALSE(rows->rows[2].certain);
    CHECK(rows->rows[2].in.path == "app/(shop)/page.tsx");
}

TEST_CASE("ulsp: the places beside the uses, whatever it calls them", "[tools][code_index]") {
    const auto text = recorded("relations_import.txt"); // `none, but 1 import … ; 1 string …`
    const auto r = ulsp::parse_relations(ulsp::parse_frame(text));
    REQUIRE(r);
    CHECK(r->hints == std::vector<ulsp::Place>{{.path = "ts/index.ts", .line = 1},
                                               {.path = "ts/dyn.ts", .line = 1}});
    const auto counted = frame(
        "ok",
        "0 references proven within 1 hop",
        std::string(kSubject) + "unexplained: at least 20 uses of the name: a.cpp:3 (2 uses), "
                                "b.cpp:4, +15 more; 1 use by its name in another language: c.ts:5");
    const auto some = ulsp::parse_relations(ulsp::parse_frame(counted));
    REQUIRE(some);
    CHECK(some->hints == std::vector<ulsp::Place>{{.path = "a.cpp", .line = 3},
                                                  {.path = "b.cpp", .line = 4},
                                                  {.path = "c.ts", .line = 5}});
    // A namespace has places and no uses: nothing to answer with, and no fault.
    const auto module = recorded("relations_module.txt");
    const auto none = ulsp::parse_relations(ulsp::parse_frame(module));
    REQUIRE(none);
    CHECK_FALSE(none->subject);
    CHECK(none->rows.empty());
}

TEST_CASE("ulsp: a name of many definitions is refused with them", "[tools][code_index]") {
    const auto text = recorded("relations_refused.txt");
    const auto r = ulsp::parse_relations(ulsp::parse_frame(text));
    REQUIRE(r);
    CHECK_FALSE(r->subject);
    REQUIRE(r->namesakes.size() == 12);
    CHECK(r->namesakes[0].symbol.name == "lol::tools::OutputCapture::render");
    CHECK(r->namesakes[0].used == 23);
    CHECK(r->more_namesakes == 8);
}

TEST_CASE("ulsp: a recorded search", "[tools][code_index]") {
    const auto text = recorded("search.txt");
    const auto page = ulsp::parse_frame(text);
    CHECK(page.next == "p14");
    const auto found = ulsp::parse_search(page);
    REQUIRE(found.size() == 14);
    CHECK(found[0] == ulsp::Symbol{.kind = "class",
                                   .name = "lol::tools::mcp::Manager",
                                   .path = "src/lol/tools/mcp/manager.hpp",
                                   .line = 71,
                                   .handle = "#67418c"});
}

TEST_CASE("ulsp: an answer of another shape is an error, never a shorter list",
          "[tools][code_index]") {
    // A symbol without its place, a row that is none, a line that is no number, prose.
    for (const std::string_view body :
         {"subject: method shop::upsert\n",
          "subject: method upsert (a.cpp:1) #aa\n\na.cpp\n  calls f at a.cpp:3",
          "subject: method upsert (a.cpp:1) #aa\n\n  1 calls  function f (a.cpp:2) #ab  at lines x",
          "nothing of what it was asked"}) {
        INFO(body);
        const auto text = frame("ok", "1 references within 1 hop", body);
        CHECK_FALSE(ulsp::parse_relations(ulsp::parse_frame(text)));
    }
    CHECK_FALSE(ulsp::parse_frame("{\"rows\": []}").fresh);
    CHECK_FALSE(ulsp::parse_frame("index: epoch 5 · pending 10 files").fresh);
    CHECK_FALSE(
        ulsp::parse_frame("index: epoch 5 · pending 0 files · not reconciled with the disk yet")
            .fresh);
}

TEST_CASE("ulsp: a name is the end of a longer one, in any language's spelling",
          "[tools][code_index]") {
    constexpr std::string_view kUpsert = "lol::agent::PrLedger::upsert";
    for (const std::string_view asked : {"upsert",
                                         "PrLedger.upsert",
                                         "PrLedger::upsert",
                                         "PrLedger#upsert",
                                         "agent::PrLedger::upsert",
                                         "lol::agent::PrLedger::upsert"}) {
        INFO(asked);
        CHECK(ulsp::names(asked, kUpsert));
    }
    for (const std::string_view asked :
         {"sert", "Ledger.upsert", "Upsert", "PrLedger", "x::lol::agent::PrLedger::upsert", ""}) {
        INFO(asked);
        CHECK_FALSE(ulsp::names(asked, kUpsert));
    }
}

TEST_CASE("grep {refs}: the uses ulsp proves, then the uncertain ones, said so",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    s.ulsp.answers({{"relations Ledger::upsert",
                     uses(2,
                          "src/use.cpp\n"
                          "  1 calls  function one (src/use.cpp:1) #aa0002  at lines 2, 4\n"
                          "  1 calls_candidate  function two (src/use.cpp:6) #aa0003 "
                          "(candidate 1 of 2)  at line 7\n" +
                              std::string(kNone))}});
    CHECK(s.grep({{"refs", "Ledger::upsert"}}) ==
          "src/use.cpp\n2:  ledger.upsert(1);\n4:  ledger.upsert(3);\n\n"
          "uncertain (the name fits, the type is not known):\n\n"
          "src/use.cpp\n7:  it.upsert(4);\n"
          "[not told apart: 3 more lines with `upsert` (an import, a comment, another `upsert`, a "
          "file ulsp does not read): src/ledger.cpp:2, src/table.cpp:2, src/use.cpp:3; "
          R"(grep {"pattern":"\\bupsert\\b"}])");
    CHECK(s.log.empty());
    CHECK(s.ulsp.calls()[1] == "settle"); // first of all: no answer older than the disk
    CHECK(s.ulsp.repositories()[1] == s.h.dir.path().string());

    // Context, a path and a glob mean what they do without ulsp.
    CHECK(s.grep({{"refs", "Ledger::upsert"}, {"context", 1}, {"path", "src/use.cpp"}})
              .starts_with("src/use.cpp\n1-void one(Ledger& ledger, Table& table) {\n"
                           "2:  ledger.upsert(1);\n3-  table.upsert(2);\n4:"));
}

TEST_CASE("grep {refs}: `none` is for the word search to say, never for the graph",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    (void)put(s.h.dir, ".gitignore", "dist/\n");
    (void)put(s.h.dir, "dist/out.js", "upsert(99);\n");
    (void)put(s.h.dir, "docs/a.md", "Call `upsert` first.\n");
    s.ulsp.answers(
        {{"relations upsert",
          uses(1,
               "src/use.cpp\n  1 calls  function one (src/use.cpp:1) #aa0002  at line 2\n" +
                   std::string(kNone))},
         {"relations barrel",
          frame("ok",
                "0 references proven within 1 hop",
                std::string(kSubject) +
                    "unexplained: none, but 1 import or export of it: src/index.ts:1\n")}});
    // A directory git ignores, a page of text.
    for (const auto* path : {"dist", "docs"}) {
        const json::object refs{{"refs", "upsert"}, {"path", path}};
        INFO(path);
        CHECK(s.grep(refs) == s.own(refs));
        CHECK(s.grep(refs).contains("upsert"));
    }
    (void)put(s.h.dir, "src/index.ts", "export { barrel } from './foo';\n");
    CHECK(s.grep({{"refs", "barrel"}}) == "src/index.ts\n1:export { barrel } from './foo';");
}

TEST_CASE("grep {refs}: a use the graph names beside the proven, and files it does not read",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    std::string calls = "import ctypes\n";
    for (int i = 0; i < 7; ++i) {
        calls += std::format("lib.compute({})\n", i);
    }
    (void)put(s.h.dir, "py/a.py", calls);
    (void)put(s.h.dir, "web/page.ejs", "<%= compute(3) %>\n");
    (void)put(
        s.h.dir, "c/m.c", "int compute(int n) { return n; }\nint use() { return compute(1); }\n");
    s.ulsp.answers(
        {{"relations compute",
          frame("ok",
                "1 references within 1 hop; 7 unexplained uses of the name",
                "subject: function compute (c/m.c:1) #ee0001\n\nc/m.c\n"
                "  1 calls  function use (c/m.c:2) #ee0002  at line 2\n\n"
                "unexplained: 7 uses of the name: py/a.py:2, py/a.py:3, py/a.py:4, py/a.py:5, "
                "py/a.py:6, +2 more; 1 string spells the name: gone.ts:1\n")}});
    const auto r = s.grep({{"refs", "compute"}});
    CHECK(r.starts_with("c/m.c\n2:int use() { return compute(1); }\n\nuncertain ("));
    CHECK(r.contains("py/a.py\n2:lib.compute(0)\n"));
    CHECK(r.contains("\n6:lib.compute(4)\n"));
    CHECK_FALSE(r.contains("gone.ts")); // no such line: the answer is older than the tree
    CHECK(r.contains("[not told apart: 3 more lines with `compute` "));
    CHECK(r.contains(": py/a.py:7,8, web/page.ejs:1; grep "));
}

TEST_CASE("grep {refs}: lines ulsp counts and does not name stay a count, whatever else fits",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    // Lines 3, 4 and 7 hold the name behind line 2: a Table's, a Ledger's, and one of nobody knows.
    s.ulsp.answers({{"relations upsert",
                     uses(1,
                          "src/use.cpp\n  1 calls  function one (src/use.cpp:1) #aa0002  at lines "
                          "2, +3 more\n" +
                              std::string(kNone))}});
    CHECK(s.grep({{"refs", "upsert"}}) ==
          "src/use.cpp\n2:  ledger.upsert(1);\n"
          "[more uses, not listed: 3 in function `one` (src/use.cpp:1)]\n"
          "[not told apart: 5 more lines with `upsert` (an import, a comment, another `upsert`, a "
          "file ulsp does not read): src/ledger.cpp:2, src/table.cpp:2, src/use.cpp:3,4,7; "
          R"(grep {"pattern":"\\bupsert\\b"}])");

    // One call under an alias is not named, and one comment holds the name.
    (void)put(s.h.dir,
              "src/alias.ts",
              "import { f as g } from './f';\nexport function six() {\n"
              "  g(1);\n  g(2);\n  g(3);\n  g(4);\n  g(5);\n  g(6);\n}\n// f is called above\n");
    s.ulsp.answers({{"relations f",
                     frame("ok",
                           "2 references within 1 hop",
                           "subject: function f (src/f.ts:1) #ff0001\n\nsrc/alias.ts\n"
                           "  1 calls  function six (src/alias.ts:2) #ff0002  at lines 3, 4, 5, 6, "
                           "7, +1 more\n"
                           "  1 reads  function six (src/alias.ts:2) #ff0002\n" +
                               std::string(kNone))}});
    const auto r = s.grep({{"refs", "f"}});
    CHECK(r.starts_with("src/alias.ts\n3:  g(1);\n"));
    CHECK_FALSE(r.contains("\n10:"));
    CHECK_FALSE(r.contains("\n2:")); // an edge without a line is no use at the function's first
    CHECK(
        r.contains("\n[more uses, not listed: 1 in function `six` (src/alias.ts:2), 1 in function "
                   "`six` (src/alias.ts:2)]\n[not told apart: 2 more lines with `f` "));
    CHECK(r.contains(": src/alias.ts:1,10; grep "));
}

TEST_CASE("grep {refs}: an answer about another symbol, or about lines that are gone, is none",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    const auto at_line = [](int line) {
        return std::format("src/use.cpp\n  1 calls  function one (src/use.cpp:1) #aa0002  at line "
                           "{}\n{}",
                           line,
                           kNone);
    };
    const auto of_table =
        frame("ok",
              "1 references within 1 hop",
              "subject: method shop::Table::upsert (src/table.cpp:2) #bb0001\n\n" + at_line(3));
    s.ulsp.answers({{"relations Ledger::upsert", of_table},
                    {"relations Table.upsert", of_table},
                    {"relations src/table.cpp:upsert", of_table},
                    {"relations upsert", uses(1, at_line(20))}});
    const json::object ledger{{"refs", "Ledger::upsert"}};
    CHECK(s.grep(ledger) == s.own(ledger));
    for (const auto* name : {"Table.upsert", "src/table.cpp:upsert"}) {
        CHECK(
            s.grep({{"refs", name}}).starts_with("src/use.cpp\n3:  table.upsert(2);\n[not told "));
    }
    // The file is shorter than the line it names: what else it says is as old.
    CHECK(s.grep({{"refs", "upsert"}}) == s.own({{"refs", "upsert"}}));
    s.ulsp.answers({{"relations upsert",
                     uses(2,
                          "src/use.cpp\n"
                          "  1 calls  function one (src/use.cpp:1) #aa0002  at lines 20, +3 more\n"
                          "  1 calls_candidate  function two (src/use.cpp:6) #aa0003 "
                          "(candidate 1 of 2)  at line 7\n" +
                              std::string(kNone))}});
    CHECK(s.grep({{"refs", "upsert"}}) == s.own({{"refs", "upsert"}}));
}

TEST_CASE("grep {refs}: a use without a line is told by the function it is in",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    (void)put(s.h.dir,
              "src/alias.ts",
              "import { f as g } from './f';\nexport function six() {\n  g(1);\n}\n");
    const auto answer = [](int rows, std::string_view more) {
        return frame("ok",
                     std::format("{} references within 1 hop", rows),
                     std::format("subject: function f (src/f.ts:1) #ff0001\n\nsrc/alias.ts\n"
                                 "  1 calls  function six (src/alias.ts:2) #ff0002\n{}{}",
                                 more,
                                 kNone));
    };
    const std::string told =
        "uses of `f` (src/f.ts:1), lines not known: 1 in function `six` (src/alias.ts:2)\n";
    s.ulsp.answers({{"relations f", answer(1, "")}});
    CHECK(s.grep({{"refs", "f"}}) ==
          told + "[not told apart: 1 more line with `f` (an import, a comment, another `f`, a file "
                 "ulsp does not read): src/alias.ts:1; "
                 R"(grep {"pattern":"\\bf\\b"}])");
    // Beside an uncertain one too: it is proven, so nothing says that no use is.
    s.ulsp.answers({{"relations f",
                     answer(2,
                            "  1 calls_candidate  function six (src/alias.ts:2) #ff0002 "
                            "(candidate 1 of 2)  at line 3\n")}});
    CHECK(s.grep({{"refs", "f"}})
              .starts_with(told + "\nuncertain (the name fits, the type is not known):\n\n"
                                  "src/alias.ts\n3:  g(1);\n"));
}

TEST_CASE("grep {refs}: a file whose name starts with two dots is in the tree",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    (void)put(s.h.dir, "..helpers.cpp", "void help(Ledger& l) { l.upsert(5); }\n");
    s.ulsp.answers({{"relations upsert",
                     uses(1,
                          "..helpers.cpp\n  1 calls  function help (..helpers.cpp:1) #aa0002  at "
                          "line 1\n" +
                              std::string(kNone))}});
    CHECK(s.grep({{"refs", "upsert"}})
              .starts_with("..helpers.cpp\n1:void help(Ledger& l) { l.upsert(5); }\n[not told "));
}

TEST_CASE("grep {refs}: a recorded answer on its own repository, alias and top level in it",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    (void)put(s.h.dir, "src/foo.ts", "export function makeThing(n: number) {\n  return n;\n}\n");
    std::string alias = "import { makeThing as mk } from './foo';\nexport function eight() {\n";
    for (int i = 1; i <= 8; ++i) {
        alias += std::format("  mk({});\n", i);
    }
    (void)put(s.h.dir, "src/alias.ts", alias + "}\n");
    (void)put(s.h.dir, "src/main.ts", "import { makeThing } from './foo';\nmakeThing(0);\n");
    (void)put(s.h.dir,
              "src/use.ts",
              "import { makeThing } from './foo';\nexport function one() {\n  return "
              "makeThing(1);\n}\n");
    s.ulsp.answers({{"relations makeThing", recorded("relations_file.txt")}});
    const auto r = s.grep({{"refs", "makeThing"}});
    CHECK(r.contains("src/alias.ts\n3:  mk(1);\n"));
    CHECK(r.contains("\n7:  mk(5);\n\nsrc/main.ts\n2:makeThing(0);\n"));
    CHECK(r.contains("\n[more uses, not listed: 3 in function `eight` (src/alias.ts:2)]\n"));
    CHECK(r.contains("not told apart: 3 more lines"));
    CHECK(r.contains(": src/alias.ts:1, src/main.ts:1, src/use.ts:1; grep "));
}

TEST_CASE("grep {refs}: of several definitions the one used most, the others named",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    const auto row = [](int line) {
        return uses(1,
                    std::format("src/use.cpp\n  1 calls  function one (src/use.cpp:1) #aa0002  at "
                                "line {}\n{}",
                                line,
                                kNone));
    };
    s.ulsp.answers(
        {{"relations upsert",
          frame("refused",
                "\"upsert\" names 7 symbols, and this is about one: ask again with its handle",
                "Candidates:\n"
                "- method shop::Table::upsert (src/table.cpp:2) #bb0001, used 1 time\n"
                "- method shop::Ledger::upsert (src/ledger.cpp:4) #aa0001, used 9 times (+1 "
                "uncertain)\n"
                "- method shop::Ledger::upsert (src/ledger.cpp:2) #aa0009, used 1 time\n"
                "- function upsert (src/a.py:1) #cc0001, used 0 times\n"
                "- function upsert (src/b.py:1) #cc0002, used 0 times\n"
                "- +2 more: name its class or its file too\n")},
         {"relations #aa0001", row(2)},
         {"relations #aa0009", row(4)}});
    CHECK(s.grep({{"refs", "upsert"}}) ==
          "src/use.cpp\n2:  ledger.upsert(1);\n4:  ledger.upsert(3);\n"
          "[of the definitions of `upsert`, these are the uses of `Ledger::upsert` "
          "(src/ledger.cpp:4); for another, refs with its name: `Table::upsert`, "
          "`src/a.py:upsert`, `src/b.py:upsert`, +2 more]\n"
          "[not told apart: 3 more lines with `upsert` (an import, a comment, another `upsert`, a "
          "file ulsp does not read): src/table.cpp:2, src/use.cpp:3,7; "
          R"(grep {"pattern":"\\bupsert\\b"}])");
    // The symbol it chose is gone when asked for.
    s.ulsp.answers(
        {{"relations upsert",
          frame("refused",
                "\"upsert\" names 2 symbols, and this is about one: ask again with its handle",
                "Candidates:\n"
                "- method shop::Ledger::upsert (src/ledger.cpp:4) #aa0001, used 9 times\n"
                "- method shop::Ledger::upsert (src/ledger.cpp:2) #aa0009, used 1 time\n")},
         {"relations #aa0001", row(2)}});
    CHECK(s.grep({{"refs", "upsert"}}) == s.own({{"refs", "upsert"}}));

    // The nearest names to one it does not know are other names.
    s.ulsp.answers(
        {{"relations Upsert",
          frame("refused",
                "\"Upsert\" names 2 symbols, and this is about one: ask again with its handle",
                "Candidates:\n"
                "- method shop::Table::upsert (src/table.cpp:2) #bb0001, used 1 time\n"
                "- method shop::Ledger::upsert (src/ledger.cpp:4) #aa0001, used 9 times\n")},
         {"relations #aa0001", row(2)}});
    CHECK(s.grep({{"refs", "Upsert"}}) == s.own({{"refs", "Upsert"}}));
}

TEST_CASE("grep {refs}: of the files asked for the graph may say nothing",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    s.ulsp.answers({{"relations upsert",
                     uses(1,
                          "src/use.cpp\n  1 calls  function one (src/use.cpp:1) #aa0002  at line "
                          "2\n" +
                              std::string(kNone))}});
    const json::object table{{"refs", "upsert"}, {"path", "src/table.cpp"}};
    CHECK(s.grep(table) == s.own(table));
}

TEST_CASE("grep {refs}: max bounds the proven, and a few uncertain are enough unasked",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    std::string file;
    std::string rows = "src/many.cpp\n";
    for (int i = 1; i <= 60; ++i) {
        file += std::format("void f{0}(auto& it) {{ it.upsert({0}); }}\n", i);
        rows += std::format("  1 calls{}  function f{} (src/many.cpp:{}) #dd{:04}{}  at line {}\n",
                            i <= 4 ? "" : "_candidate",
                            i,
                            i,
                            i,
                            i <= 4    ? ""
                            : i == 60 ? " (candidate 1 of 1)"
                                      : " (candidate 1 of 9)",
                            i);
    }
    (void)put(s.h.dir, "src/many.cpp", file);
    s.ulsp.answers({{"relations upsert", uses(60, rows + std::string(kNone))}});
    const auto r = s.grep({{"refs", "upsert"}});
    CHECK(r.contains("\n43:"));
    CHECK_FALSE(r.contains("\n44:"));
    CHECK(r.contains("\n60:")); // it fits one definition alone: shown before one that fits nine
    CHECK(r.contains("\n[16 more uncertain uses: grep {\"refs\":\"upsert\",\"max\":400}]\n"));
    CHECK_FALSE(s.grep({{"refs", "upsert"}, {"max", 400}}).contains("more uncertain"));
    const auto two = s.grep({{"refs", "upsert"}, {"max", 2}});
    CHECK(two.contains("2+ matches: the first 2 in path order"));
    CHECK_FALSE(two.contains("\n3:"));
    CHECK_FALSE(two.contains("not told apart")); // it says already that it is not all
}

TEST_CASE("grep {refs}: every page of an answer, or none of it",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    const auto page = [](int line, std::string_view next) {
        return uses(2,
                    std::format("src/use.cpp\n  1 calls  function one (src/use.cpp:1) #aa0002  at "
                                "line {}\n{}\n{}",
                                line,
                                kNone,
                                next));
    };
    const auto next = R"(next: relations {"handle":"upsert","cursor":"p1"})";
    s.ulsp.answers({{"relations upsert", page(2, next)}, {"relations upsert p1", page(4, "")}});
    CHECK(
        s.grep({{"refs", "upsert"}})
            .starts_with("src/use.cpp\n2:  ledger.upsert(1);\n4:  ledger.upsert(3);\n[not told "));
    s.ulsp.answers({{"relations upsert", page(2, "")}});
    CHECK(s.grep({{"refs", "upsert"}}) == s.own({{"refs", "upsert"}}));
    CHECK(s.log == std::vector<std::string>{"ulsp: 1 uses in an answer that counts 2; grep's def "
                                            "and refs come from lol's own index"});
    s.ulsp.answers({{"relations upsert", page(2, next)}});
    CHECK(s.grep({{"refs", "upsert"}}) == s.own({{"refs", "upsert"}}));
    REQUIRE(s.log.size() == 2);
    CHECK(s.log.back().contains("an answer without its next page"));
}

TEST_CASE("grep {refs}: the pages of one answer are of one index",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    // An edit above a use between two pages: the second one repeats the first one's row, and the
    // two still are as many as it counts.
    const auto page = [](int epoch, int line, std::string_view next) {
        return std::format("status: ok\nsummary: 2 references within 1 hop\nindex: epoch {} · "
                           "pending 0 files\n\n{}src/use.cpp\n  1 calls  function one "
                           "(src/use.cpp:1) #aa0002  at line {}\n{}\n{}",
                           epoch,
                           kSubject,
                           line,
                           kNone,
                           next);
    };
    const auto* const next = R"(next: relations {"handle":"upsert","cursor":"p1"})";
    s.ulsp.answers({{"relations upsert", json::array{page(1, 2, next), page(2, 2, next)}},
                    {"relations upsert p1", json::array{page(2, 3, ""), page(2, 4, "")}}});
    CHECK(
        s.grep({{"refs", "upsert"}})
            .starts_with("src/use.cpp\n2:  ledger.upsert(1);\n4:  ledger.upsert(3);\n[not told "));
    CHECK(std::ranges::count(s.ulsp.calls(), "settle") == 2);
    CHECK(s.log.empty());
}

TEST_CASE("grep {def}: where ulsp says it is, without what only announces it",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    (void)put(s.h.dir, "src/fwd.hpp", "struct Ledger;\n");
    s.ulsp.answers(
        {{"search Ledger",
          frame("ok",
                "5 matches",
                "#aa0004 struct shop::Ledger src/fwd.hpp:1  struct Ledger\n"
                "#aa0005 struct shop::Ledger src/ledger.cpp:1  struct Ledger\n"
                "#aa0006 module Ledger src/use.cpp:1  namespace Ledger\n"
                "#aa0007 function Ledger is closed src/use.cpp:6  TEST_CASE(\"Ledger is closed\")\n"
                "#aa0008 function ledgers src/use.cpp:6  ledgers()\n")},
         {"search upsert",
          frame("ok",
                "1 matches",
                "#aa0001 method shop::Ledger::upsert src/ledger.cpp:4  void "
                "Ledger::upsert(int n)\n")},
         {"search Ledger.upsert",
          frame("ok",
                "2 matches",
                "#aa0002 method shop::Ledger::upsert src/ledger.cpp:2  upsert(int n)\n"
                "#aa0001 method shop::Ledger::upsert src/ledger.cpp:4  void "
                "Ledger::upsert(int n)\n")}});
    CHECK(s.grep({{"def", "Ledger"}}) == "src/ledger.cpp\n1:struct Ledger {");
    CHECK(s.grep({{"def", "Ledger.upsert"}}) ==
          "src/ledger.cpp\n2:  void upsert(int n);\n4:void Ledger::upsert(int n) {}\n"
          "[1 more definition of `upsert`, not known to be this one: grep {\"def\":\"upsert\"}]");
    // What it leaves out, a file it does not read, lol's own index has.
    CHECK(s.grep({{"def", "upsert"}}) == s.own({{"def", "upsert"}}));
    // Of a name it does not know lol's own index says what it can.
    CHECK(s.grep({{"def", "Tabel"}}).starts_with("no definition of `Tabel` found; did you mean "));
    CHECK(s.log.empty());
}

TEST_CASE(
    "grep {refs}: whatever ulsp does wrong, lol's own index answers and the log says why once",
    "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    const json::object refs{{"refs", "upsert"}};
    const auto aside = s.h.pad.path() / "aside";
    std::string why;
    SECTION("an error") {
        s.ulsp.answers({{"relations upsert", frame("error", "unknown argument 'direction'")}});
        why = "relations failed: unknown argument 'direction'";
    }
    SECTION("no answer of ulsp's") {
        s.ulsp.answers({{"relations upsert", "[]"}});
        why = "relations failed: []";
    }
    SECTION("another shape") {
        s.ulsp.answers({{"relations upsert", frame("ok", "1 uses", "src/use.cpp:2 calls")}});
        why = "an answer lol cannot read: 1 uses";
    }
    SECTION("another shape, with a key at the end of what is said") {
        s.ulsp.answers(
            {{"relations upsert",
              frame("ok", std::string(110, 'x') + " sk-ABCD1234efgh5678IJKL9012", "x")}});
        why = "an answer lol cannot read: " + std::string(110, 'x') + " ";
    }
    SECTION("no answer of ulsp's, with a configured key where the quote ends") {
        s.ulsp.answers({{"relations upsert",
                         "[" + std::string(100, 'x') + std::string(lol::test::kWideKey) + "]"}});
        why = "relations failed: [" + std::string(100, 'x');
    }
    SECTION("another shape, with a line of a configured key") {
        s.ulsp.answers({{"relations upsert",
                         frame("ok", "1 references within 1 hop", "one-1111-of-it\n- two-2222")}});
        s.known = lol::config::Scrubber{std::vector<std::string>{"one-1111-of-it\n- two-2222"}};
        why = "an answer lol cannot read: " + std::string(lol::config::kRedacted);
    }
    SECTION("an error with a line of a configured key") {
        s.ulsp.answers({{"relations upsert", frame("error", "one-1111-of-it")}});
        s.known = lol::config::Scrubber{std::vector<std::string>{"error\nsummary: one-1111-of-it"}};
        why = "relations failed: " + std::string(lol::config::kRedacted);
    }
    SECTION("another version") {
        s.ulsp.say({{"old", true}});
        why = "another version than lol knows: its `relations` lists no references";
    }
    SECTION("it ends in the middle of a call") {
        s.ulsp.answers({{"relations upsert", json::object{{"die", true}}}});
        why = "server exited (3)";
    }
    SECTION("it does not start") {
        s.serve({});
        std::filesystem::rename(s.ulsp.program(), aside);
        std::ofstream(s.ulsp.program()) << "#!/bin/sh\nexit 1\n";
        std::filesystem::permissions(s.ulsp.program(), std::filesystem::perms::owner_all);
        s.serve({s.ulsp.config()});
        why = "down: ";
    }
    for (int i = 0; i < 2; ++i) {
        CHECK(s.grep(refs) == s.own(refs));
        s.now += 1h; // each asks again: what is said once is the reason
    }
    REQUIRE_FALSE(s.log.empty());
    INFO(s.log.front());
    CHECK(s.log.front().contains(why));
    CHECK_FALSE(s.log.front().contains("sk-"));
    CHECK_FALSE(lol::test::holds_part_of_wide(s.log.front()));
    CHECK((s.log.size() == 1 || why == "down: ")); // it counts its tries

    // And once it is well again it answers.
    if (std::filesystem::exists(aside)) {
        std::filesystem::rename(aside, s.ulsp.program());
    }
    s.serve({s.ulsp.config()});
    s.ulsp.answers({{"relations upsert",
                     uses(1,
                          "src/use.cpp\n  1 calls  function one (src/use.cpp:1) #aa0002  at line "
                          "2\n" +
                              std::string(kNone))}});
    if (why.starts_with("another version")) {
        s.serve({});
        s.serve({s.ulsp.config()});
    }
    CHECK(lol::test::run_until(s.h.io, [&s] {
        s.now += 1h;
        return s.grep({{"refs", "upsert"}})
            .starts_with("src/use.cpp\n2:  ledger.upsert(1);\n[not ");
    }));
}

TEST_CASE("grep {refs}: without ulsp, or with it switched off, nothing is asked or said",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    s.serve({});
    const json::object refs{{"refs", "Ledger::upsert"}};
    CHECK(s.grep(refs) == s.own(refs));
    CHECK(s.log.empty());
    CHECK(s.ulsp.calls().empty());
}

TEST_CASE("grep {refs}: one that is slow is not waited for, and answers the next time",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s(50ms);
    const json::object refs{{"refs", "upsert"}};
    const json::object answer{
        {"relations upsert",
         uses(1,
              "src/use.cpp\n  1 calls  function one (src/use.cpp:1) #aa0002  at line 2\n" +
                  std::string(kNone))}};
    s.ulsp.say({{"starting", 1}, {"answers", answer}});
    std::vector<std::string> news;
    s.servers.on_up([&news](std::string text) { news.push_back(std::move(text)); });
    CHECK(s.grep(refs) == s.own(refs));
    REQUIRE(s.log.size() == 1);
    CHECK(s.log[0].contains("still starting"));
    CHECK(s.ulsp.calls().size() <= 1); // it had said nothing yet

    // The dial went on; a caller that has the time gets the answer from the same process.
    CodeIndex patient(s.servers, {.wait = 20s});
    s.h.services.code_index = &patient;
    CHECK(s.grep(refs).starts_with("src/use.cpp\n2:  ledger.upsert(1);\n[not told apart: "));
    CHECK(std::ranges::count_if(s.ulsp.calls(), [](const std::string& call) {
              return call.starts_with("pid ");
          }) == 1);
    CHECK(news.empty()); // nobody was told to wait for it
}

TEST_CASE("grep {refs}: no answer pauses the lookups of that repository, for longer each time",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    (void)put(s.h.dir, "other/a.cpp", "int f();\n");
    (void)s.h.call(bash_tool(), {{"command", "git init -q other"}});
    const json::object dies{{"relations upsert", json::object{{"die", true}}}};
    s.ulsp.answers(dies);
    const auto asked = [&s] {
        (void)s.grep({{"refs", "upsert"}});
        return std::ranges::count(s.ulsp.calls(), "relations upsert");
    };
    CHECK(asked() == 1);
    CHECK(asked() == 1);
    // Another checkout, of another agent, asks all the same.
    CHECK_FALSE(std::ranges::contains(s.ulsp.calls(), "relations f"));
    (void)s.grep({{"refs", "f"}, {"path", "other"}});
    CHECK(std::ranges::contains(s.ulsp.calls(), "relations f"));
    CHECK(asked() == 1); // and what it got ends no pause here
    s.now += 2s;
    CHECK(asked() == 2);
    s.now += 2s;
    CHECK(asked() == 2);
    s.now += 2s;
    CHECK(asked() == 3);
    for (int i = 0; i < 9; ++i) {
        s.now += 1min; // the longest
        CHECK(asked() == 4 + i);
    }
    s.ulsp.answers({});
    s.now += 1min;
    (void)asked(); // not found is an answer: the pauses start over
    s.ulsp.answers(dies);
    CHECK(asked() == 14);
    s.now += 2s;
    CHECK(asked() == 15);
}

TEST_CASE("grep {refs}: an answer of no use costs its own question alone",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    s.ulsp.answers({{"relations odd", frame("ok", "1 uses", "  what is this")},
                    {"relations wrong", frame("error", "out of order")},
                    {"relations Ledger::upsert",
                     uses(1,
                          "src/use.cpp\n  1 calls  function one (src/use.cpp:1) #aa0002  at line "
                          "2\n" +
                              std::string(kNone))}});
    for (int i = 0; i < 2; ++i) {
        for (const auto* name : {"odd", "wrong"}) {
            const json::object refs{{"refs", name}};
            CHECK(s.grep(refs) == s.own(refs));
        }
        CHECK(
            s.grep({{"refs", "Ledger::upsert"}}).starts_with("src/use.cpp\n2:  ledger.upsert(1);"));
    }
    CHECK(s.log.size() == 2); // each reason once
}

TEST_CASE("grep {refs}: an index behind the disk is asked again, and else not believed",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    const auto answer = [](int line, int pending) {
        return frame("ok",
                     "1 references within 1 hop",
                     std::format("{}src/use.cpp\n  1 calls  function one (src/use.cpp:1) #aa0002  "
                                 "at line {}\n{}",
                                 kSubject,
                                 line,
                                 kNone),
                     pending);
    };
    const json::object refs{{"refs", "upsert"}};
    SECTION("another agent writes while it answers") {
        Shop s;
        s.ulsp.answers({{"relations upsert", json::array{answer(2, 1), answer(4, 0)}}});
        CHECK(s.grep(refs).starts_with("src/use.cpp\n4:  ledger.upsert(3);\n[not told apart: "));
        CHECK(std::ranges::count(s.ulsp.calls(), "settle") == 2);
        CHECK(s.log.empty());
    }
    SECTION("an edit of a moment ago that it cannot take in within the wait") {
        Shop s(1500ms);
        s.ulsp.answers(
            {{"settle",
              json::object{{"after", 0.1}, {"text", frame("partial", "indexing 1 files", {}, 1)}}},
             {"relations upsert", answer(2, 0)}});
        (void)put(s.h.dir, "src/use.cpp", "\n\nvoid one(Ledger& l) { l.upsert(1); }\n");
        CHECK(s.grep(refs).contains("src/use.cpp\n3:void one(Ledger& l) { l.upsert(1); }"));
        CHECK(std::ranges::count(s.ulsp.calls(), "relations upsert") == 0);
        // Failure first: that the last call got no answer in time, as if it had said nothing.
        REQUIRE(s.log.size() == 1);
        CHECK(s.log.front().contains("its index is behind: indexing 1 files"));
    }
    SECTION("and what it says of that has a line of a configured key") {
        Shop s(1500ms);
        s.known =
            lol::config::Scrubber{std::vector<std::string>{"partial\nsummary: one-1111-of-it"}};
        s.ulsp.answers(
            {{"settle",
              json::object{{"after", 0.1}, {"text", frame("partial", "one-1111-of-it", {}, 1)}}}});
        CHECK(s.grep(refs) == s.own(refs));
        REQUIRE(s.log.size() == 1);
        CHECK(
            s.log.front().contains(std::format("its index is behind: {}", lol::config::kRedacted)));
        CHECK_FALSE(lol::test::holds_part_of_wide(s.log.front()));
    }
}

TEST_CASE("grep {refs}: each checkout is asked about by its own root",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    (void)put(s.h.dir, "other/a.cpp", "int f();\n");
    (void)s.h.call(bash_tool(), {{"command", "git init -q other"}});
    (void)s.grep({{"refs", "f"}, {"path", "other"}});
    CHECK(s.ulsp.repositories().back() == (s.h.dir / "other").string());
    // Outside a repository it would take in whatever lies there: never asked.
    const auto before = s.ulsp.calls().size();
    (void)put(s.h.pad, "loose/a.cpp", "int f();\n");
    (void)s.grep({{"def", "f"}, {"path", (s.h.pad / "loose").string()}});
    CHECK(s.ulsp.calls().size() == before);
}

TEST_CASE("grep {refs}: a lookup cancelled in the middle leaves no process behind",
          "[tools][code_index][grep][concurrency]") {
    if (no_python()) {
        SKIP("python3 not installed");
    }
    Shop s;
    s.ulsp.answers({{"relations upsert", json::object{{"after", 60}, {"text", "late"}}}});
    boost::asio::cancellation_signal cancel;
    bool returned = false;
    auto ctx = s.h.ctx();
    const auto tool = grep_tool();
    const json::object args{{"refs", "upsert"}};
    boost::asio::co_spawn(s.h.io,
                          tool.run(args, ctx),
                          boost::asio::bind_cancellation_slot(
                              cancel.slot(), [&returned](auto&&...) { returned = true; }));
    REQUIRE(lol::test::run_until(
        s.h.io, [&s] { return std::ranges::contains(s.ulsp.calls(), "relations upsert"); }));
    cancel.emit(boost::asio::cancellation_type::terminal);
    REQUIRE(lol::test::run_until(s.h.io, [&returned] { return returned; }));
    const auto pid = static_cast<pid_t>(
        std::strtol(s.ulsp.calls().front().substr(4).c_str(), nullptr, 10)); // `pid <n>`
    REQUIRE(pid > 0);
    lol::test::run(s.h.io, s.servers.shutdown());
    CHECK(lol::test::run_until(s.h.io, [pid] { return ::kill(pid, 0) != 0; }));
    CHECK(zombie_children().empty());
}
