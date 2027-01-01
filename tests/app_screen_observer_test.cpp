#include "lol/agent/judge.hpp"
#include "lol/app/screen_observer.hpp"
#include "lol/tools/heavy.hpp"

#include "support/cpu_clock.hpp"
#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <string>
#include <string_view>
#include <vector>

using namespace lol;

namespace {

struct Scrollback {
    ui::test::VtSink sink{24, 60};
    ui::Screen screen{sink,
                      {.size = {.rows = 24, .cols = 60},
                       .style = {},
                       .sync = false,
                       .rest = std::chrono::milliseconds{0}}}; // no ticks here to wait for
    app::ScreenObserver out{screen, ui::Style{}, 60};

    Scrollback() { REQUIRE(screen.open()); }

    void starts(std::string_view agent, std::string_view command) {
        provider::ToolCall call;
        call.id = "c1";
        call.name = "bash";
        call.args["command"] = command;
        out.on_tool(agent, call);
    }

    void ends(std::string_view agent, std::string text = "exit=0 (3 ms)") {
        out.on_tool_result(agent, {.call_id = "c1", .content = std::move(text), .is_error = false});
    }

    [[nodiscard]] bool shows(std::string_view line) const {
        return std::ranges::any_of(sink.vt().transcript(),
                                   [&](const auto& row) { return row.contains(line); });
    }
};

} // namespace

TEST_CASE("app screen: a green command that changes nothing never prints", "[app]") {
    Scrollback s;
    s.starts("main", "make test");
    s.ends("main");
    s.starts("worker:a", "make test");
    s.ends("worker:a", "exit=2 (3 ms)");
    s.starts("main", "sleep 9");
    s.out.end_run();
    CHECK_FALSE(s.shows("bash"));
}

TEST_CASE("app screen: a command that deletes or restores prints its line", "[app]") {
    Scrollback s;
    s.starts("main", "git status; git restore calc.py; rm -rf old");
    s.ends("main");
    CHECK(s.shows("✓ bash git restore calc.py; rm -rf old"));
}

TEST_CASE("app screen: a subagent's deletion prints too, under its name", "[app]") {
    Scrollback s;
    s.starts("main", "rm mine"); // the same call id in both
    s.starts("worker:a", "rm theirs");
    s.ends("worker:a");
    s.ends("main");
    CHECK(s.shows("✓ worker:a bash rm theirs"));
    CHECK(s.shows("✓ bash rm mine"));
}

TEST_CASE("app screen: a deletion that was stopped may have happened, so it prints", "[app]") {
    Scrollback s;
    s.starts("worker:a", "rm -rf theirs");
    s.starts("main", "rm -rf mine");
    s.out.end_run();
    CHECK(s.shows("✗ bash rm -rf mine: stopped"));
    CHECK_FALSE(s.shows("theirs")); // still at work
    s.out.on_agent("worker:a", "worker", agent::AgentPhase::failed, "m", {});
    CHECK(s.shows("✗ worker:a bash rm -rf theirs: stopped"));
}

TEST_CASE("app screen: a long deletion wraps before it is cut", "[app]") {
    Scrollback s;
    s.starts("main", "rm -rf " + std::string(70, 'a') + " last " + std::string(300, 'b'));
    s.ends("main");
    CHECK(s.shows("last"));
    CHECK(s.shows("…"));
}

TEST_CASE("app screen: a 300 KB open code block streams in linear time, its tail in preview",
          "[app]") {
    Scrollback s;
    std::string block = "```cpp\n";
    for (int i = 0; block.size() < 300'000; ++i) {
        block += std::format("int line_{} = {};\n", i, i);
    }
    block += "int LAST_LINE = 0;";
    const auto t0 = test::ThreadCpuClock::now();
    for (std::size_t at = 0; at < block.size(); at += 24) {
        s.out.on_text("main", std::string_view{block}.substr(at, 24));
    }
    // Each delta used to hand the whole open block to the preview: about a minute at -O2.
    CHECK(test::ThreadCpuClock::now() - t0 < std::chrono::seconds{10});
    s.out.show_open();
    REQUIRE(s.screen.paint_now());
    CHECK(std::ranges::any_of(s.sink.vt().screen(),
                              [](const auto& row) { return row.contains("LAST_LINE"); }));
}

TEST_CASE("app screen: a delta costs the same at the end of a reply as at its start", "[app]") {
    // Bytes to the terminal for each byte of a reply that comes a few words at a time, a frame for
    // each fifth delta, in ten parts.
    const auto written = [](std::string_view unit) {
        constexpr std::size_t kPart = 3'000;
        std::string reply;
        while (reply.size() < 10 * kPart) {
            reply += unit;
        }
        ui::test::VtSink sink{40, 100};
        ui::Screen screen{sink, {.size = {.rows = 40, .cols = 100}, .style = {}, .sync = false}};
        app::ScreenObserver out{screen, ui::Style{}, 100};
        REQUIRE(screen.open());
        std::vector<double> per_part;
        for (std::size_t part = 0; part < 10; ++part) {
            const auto before = sink.bytes().size();
            for (std::size_t at = 0; at < kPart; at += 24) {
                out.on_text("main", std::string_view{reply}.substr(part * kPart + at, 24));
                if (at % 120 == 0) {
                    out.show_open();
                    REQUIRE(screen.paint_now());
                }
            }
            per_part.push_back(static_cast<double>(sink.bytes().size() - before) / kPart);
        }
        return per_part;
    };
    // No part of it is written more than about twice.
    for (const std::string_view unit :
         {"A sentence of the reply that says what was done and why.\n\n",
          "- an item of a list that never ends, with some words in it\n",
          "```cpp\nint value = compute(first, second, third);\nreturn value;\n```\n"}) {
        INFO(unit);
        const auto parts = written(unit);
        CHECK(parts.back() < 3.0);
        CHECK(parts.back() < parts.front() * 1.2);
    }
    // A paragraph that does not end moves up through the half of the window it shows in: more, but
    // no more the longer it gets.
    const auto endless = written("some more words of a paragraph that never ends ");
    CHECK(endless.back() < 20.0);
    CHECK(endless.back() < endless.at(4) * 1.2);
}

TEST_CASE("app screen: what is open shows once a frame, and moves nothing when it is done",
          "[app]") {
    Scrollback s;
    REQUIRE(s.screen.print(std::vector<std::string>{"❯ go"}, ui::Voice::asked));
    s.out.on_text("main", "Two **things");
    CHECK_FALSE(s.shows("things")); // not before the next frame
    s.out.show_open();
    REQUIRE(s.screen.paint_now());
    const auto open = s.sink.vt().transcript();
    CHECK(open.at(1).empty());
    CHECK(open.at(2) == "Two things");
    const auto painted = s.sink.bytes().size();
    s.out.show_open(); // nothing came: nothing is rendered again
    REQUIRE(s.screen.paint_now());
    CHECK(s.sink.bytes().size() == painted);
    s.out.on_text("main", "**:\n\n");
    CHECK(s.sink.vt().transcript().at(2) == "Two things:");
    s.out.on_text("main", "- one\n- two");
    s.out.on_usage("main", "m", {});
    s.starts("main", "rm -rf old");
    s.ends("main");
    s.out.on_text("main", "Done.");
    s.out.end_run();
    s.out.show_all({"done · 3s"});
    auto rows = s.sink.vt().transcript();
    rows.resize(12);
    CHECK(rows == std::vector<std::string>{"❯ go",
                                           "",
                                           "Two things:",
                                           "",
                                           "• one",
                                           "• two",
                                           "",
                                           "  ✓ bash rm -rf old",
                                           "",
                                           "Done.",
                                           "",
                                           "done · 3s"});
}

TEST_CASE("app screen: last words that stood as the preview stay when the run ends", "[app]") {
    Scrollback s;
    s.out.on_text("main", "One.\nTwo.");
    s.out.show_open();
    REQUIRE(s.screen.paint_now());
    s.out.end_run();
    s.out.show_all({"verified  make test", "done · 3s"});
    for (const auto* const line : {"One.", "Two.", "verified  make test", "done · 3s"}) {
        CHECK(s.shows(line));
    }
}

TEST_CASE("app screen: replies wrap at the width the window has now", "[app]") {
    Scrollback s;
    s.sink.vt().resize(24, 30);
    std::string paragraph;
    for (int i = 0; i < 12; ++i) {
        paragraph += std::format("w{:05} ", i); // 7 columns: a cut at 30 falls inside a word
    }
    s.out.on_text("main", paragraph + "\n\n");
    s.out.end_run();
    for (int i = 0; i < 12; ++i) {
        CHECK(s.shows(std::format("w{:05}", i))); // wrapped between words, none cut
    }
}

TEST_CASE("app screen: the run's report shows whole when main's last words are not it", "[app]") {
    const std::string report = "Added auth.\nChanged: src/auth.cpp\nVerified: make test, exit 0";
    const std::string later = "The three files are from before the run.";
    const auto count = [](const Scrollback& s, std::string_view text) {
        return std::ranges::count_if(s.sink.vt().transcript(),
                                     [&](const auto& row) { return row.contains(text); });
    };
    agent::Verdict met;
    met.met = true;
    {
        Scrollback s; // the usual end: nothing is said twice
        s.out.on_text("main", report);
        s.out.on_judge(met);
        s.out.on_text("main", "\n\nChanged, not committed: a.txt.");
        s.out.end_run(report + "\nNext: not stated\n\nChanged, not committed: a.txt.");
        CHECK(count(s, "src/auth.cpp") == 1);
        CHECK(count(s, "not committed: a.txt") == 1);
        CHECK(count(s, "Next: not stated") == 1); // what the screen did not have
    }
    {
        Scrollback s; // the last reply said nothing: the report is of an earlier one
        s.out.on_text("main", report);
        s.out.on_judge({});
        s.out.on_judge(met);
        s.out.end_run(report);
        CHECK(count(s, "src/auth.cpp") == 2);
    }
    {
        Scrollback s; // it ended before main's first word
        s.out.end_run("The provider refused the key.\nNext: set another one, then `lol -c`");
        CHECK(count(s, "refused the key") == 1);
        CHECK(count(s, "Next: set another one") == 1);
        s.out.end_run(); // and one that has no report
        CHECK(count(s, "refused the key") == 1);
    }
    {
        Scrollback s; // what was said only starts the report's first word
        s.out.on_text("main", "Added auth");
        s.out.on_judge(met);
        s.out.end_run("Added authentication.\nVerified: make test, exit 0");
        CHECK(count(s, "Added authentication.") == 1);
    }
    Scrollback s;
    s.out.on_text("main", report);
    s.out.on_judge({}); // a gap
    s.starts("main", "stat a b c");
    s.ends("main");
    s.out.on_text("main", later);
    s.out.on_judge(met);
    s.out.end_run(report + "\n\nSince that report:\n\n" + later);
    CHECK(count(s, "src/auth.cpp") == 2);
    const auto rows = s.sink.vt().transcript();
    const auto last =
        std::ranges::find_last_if(rows, [](const auto& row) { return row.contains("judge: met"); });
    CHECK(std::ranges::any_of(
        last, [](const auto& row) { return row.contains("src/auth.cpp"); })); // below the verdict
}

TEST_CASE("app screen: an agent's end is one row, and says what it did", "[app]") {
    Scrollback s;
    s.out.on_mail(
        "worker:a",
        "main",
        "finished (worker:b still at work):\nagent worker:a · 23608 tok · 6s\nStatus: done\n\n"
        "Auth is in.\nMore.");
    s.out.on_mail("worker:b",
                  "main",
                  "stopped early (nobody else at work):\nagent worker:b · 9 tok · 1s\nfailed: no "
                  "model");
    s.out.on_mail("main", "worker:a", "use the pool\nand say so");
    CHECK(s.shows("✓ worker:a · Auth is in. · 23.6k tok · 6s"));
    CHECK(s.shows("✗ worker:b stopped early · failed: no model · 9 tok"));
    CHECK(s.shows("✉ main → worker:a: use the pool"));
    CHECK_FALSE(s.shows("More."));
    CHECK_FALSE(s.shows("still at work"));
}

TEST_CASE("app screen: mail is one row, and says when there is more of it", "[app]") {
    Scrollback s;
    const auto rows = [&s] { return s.sink.vt().transcript().size(); };
    const auto before = rows();
    s.out.on_mail("main",
                  "worker:a",
                  "Use std::chrono::steady_clock for the spinner, never the wall clock, which can "
                  "be set back while it turns; a frame is due every 100 ms and not more often than "
                  "that, whatever the terminal is");
    CHECK(rows() == before + 1);
    // 60 columns, all of them used, and the cut has its mark.
    CHECK(s.shows("✉ main → worker:a: Use std::chrono::steady_clock for the sp…"));
    s.out.on_mail("worker:a", "main", "\nIt turns.\nAnd more.");
    CHECK(s.shows("✉ worker:a → main: It turns. …"));
    s.out.on_mail("worker:a", "main", "It stands still.\n");
    CHECK(s.shows("✉ worker:a → main: It stands still."));
    CHECK_FALSE(s.shows("still. …")); // that was all
}

TEST_CASE("app screen: what lol says is told elsewhere, whole and without colours", "[app]") {
    Scrollback s;
    std::vector<std::string> told;
    s.out.tell([&told](std::string_view text) { told.emplace_back(text); });
    s.out.say("");
    s.out.show_all({"an event tells this"});
    s.out.on_text("main", "and this\n");
    s.out.on_notice("and that");
    CHECK(told.empty());
    s.out.say("\x1b[1mone\x1b[0m");
    s.out.say_all({"two", "", "rows"});
    const std::string more(100, 'x'); // wider than the window
    s.out.on_mail("main", "worker:a", more);
    CHECK(told == std::vector<std::string>{"one", "two\n\nrows", "✉ main → worker:a: " + more});
    CHECK(s.shows("an event tells this"));
}

TEST_CASE("app screen: what lol says breaks between words in a narrow window", "[app]") {
    ui::test::VtSink sink{24, 24};
    const ui::Style style{.color = true};
    ui::Screen screen{sink, {.size = {.rows = 24, .cols = 24}, .style = style, .sync = false}};
    app::ScreenObserver out{screen, style, 24};
    REQUIRE(screen.open());
    out.show("type what you want; / lists the commands");
    out.say("no model list from zai\nfix: lol connect it again");
    auto rows = sink.vt().transcript();
    rows.resize(5);
    CHECK(rows == std::vector<std::string>{"type what you want; /",
                                           "    lists the commands",
                                           "no model list from zai",
                                           "fix: lol connect it",
                                           "    again"});
}

TEST_CASE("app screen: a mail whose names fill the row is still one row", "[app]") {
    ui::test::VtSink sink{24, 24};
    const ui::Style style{.color = true};
    ui::Screen screen{sink, {.size = {.rows = 24, .cols = 24}, .style = style, .sync = false}};
    app::ScreenObserver out{screen, style, 24};
    REQUIRE(screen.open());
    out.on_mail("worker:src/lol/ui/panel.cpp", "main", "It turns.");
    out.say("next");
    const auto rows = sink.vt().transcript();
    REQUIRE(rows.size() >= 2);
    CHECK(rows[0] == "✉ worker:src/lol/ui/pan…");
    CHECK(rows[1] == "next");
}

TEST_CASE("app screen: a provider's long error shows as much as ever, with its mark", "[app]") {
    Scrollback s;
    const std::string why = "HTTP 429: " + std::string(140, 'x') + " tail";
    REQUIRE(why.size() == 155);
    const auto all = [&s] {
        std::string out;
        for (const auto& row : s.sink.vt().transcript()) {
            out += row;
        }
        return out;
    };
    s.out.on_notice(why); // it fits in what lol shows of one: no mark
    CHECK(all().contains("tail"));
    CHECK_FALSE(all().contains("…"));
    s.out.on_notice(why + " of a longer one");
    CHECK(all().contains("tail of a…"));
    s.out.on_wait("openrouter", std::chrono::system_clock::now(), "503 no server\n<html>");
    CHECK(s.shows("(503 no server …)"));
}

TEST_CASE("app screen: main's command that waits for a slot says so, a subagent's does not",
          "[app]") {
    Scrollback s;
    const tools::HeavyWait wait{.holder = "bin/check", .repo = "/home/me/api", .ahead = 0};
    s.out.on_queue("worker:a", "make lint", wait, true);
    CHECK_FALSE(s.shows("waits for a heavy slot"));
    s.out.on_queue("main", "make test", wait, true);
    CHECK(s.shows("⏸ `make test` waits for a heavy slot"));
    s.out.on_queue("main", "make test", wait, false);
    CHECK_FALSE(s.shows("▶"));
}

TEST_CASE("app screen: a judge's gaps are read one by one, and break between words", "[app]") {
    Scrollback s;
    agent::Verdict no;
    no.gaps = {"the server is still the synchronous HTTPServer, the goal asked for an async one",
               "no test covers /tags"};
    s.out.on_judge(no);
    CHECK(s.shows("✗ judge: not met"));
    CHECK(s.shows("  · the server is still"));
    CHECK(s.shows("HTTPServer")); // whole, on whichever row
    // The breaks are lol's, for this window: a copy has the sentence on one line.
    CHECK(std::ranges::any_of(s.sink.vt().copied(), [](const auto& line) {
        return line.contains("the server is still") && line.contains("for an async one");
    }));
    CHECK(s.shows("  · no test covers /tags"));
    agent::Verdict one;
    one.gaps = {"no test"};
    s.out.on_judge(one);
    CHECK(s.shows("✗ judge: not met · no test"));
}

TEST_CASE("app screen: a report that came with a call shows once", "[app]") {
    Scrollback s;
    s.out.on_text("main", "Let me look.");
    s.starts("main", "ls");
    s.ends("main");
    s.out.on_text("main", "Added auth.");
    s.starts("main", "true"); // the todo list, ticked off in the same reply
    s.ends("main");
    s.out.end_run("Added auth.");
    CHECK(std::ranges::count_if(s.sink.vt().transcript(),
                                [](const auto& row) { return row.contains("Added auth."); }) == 1);
}

TEST_CASE("app screen: a finished reply stands above what comes after it", "[app]") {
    Scrollback s;
    s.out.on_text("main", "Two workers build it"); // no newline: it may go on
    s.out.on_usage("main", "m", {});               // the reply is over
    s.out.on_mail("worker:a", "main", "finished");
    const auto rows = s.sink.vt().transcript();
    const auto at = [&](std::string_view text) {
        return std::ranges::find_if(rows, [&](const auto& row) { return row.contains(text); }) -
               rows.begin();
    };
    CHECK(at("Two workers") < at("finished"));
}

TEST_CASE("app screen: the end of a run stands off from what main said, its marks coloured",
          "[app]") {
    ui::test::VtSink sink{24, 40};
    const ui::Style style{.color = true};
    ui::Screen screen{sink, {.size = {.rows = 24, .cols = 40}, .style = style, .sync = false}};
    app::ScreenObserver out{screen, style, 40};
    REQUIRE(screen.open());
    // Too long for its row: the text is cut, the colours of what stays are not.
    out.on_mail("worker:a",
                "main",
                "finished (nobody else at work):\nagent worker:a · 9 tok · 1s\nStatus: done\n\n" +
                    std::string(60, 'x'));
    out.on_text("main", "Tags are in.\n");
    out.on_judge({.met = true, .gaps = {}});
    const auto rows = sink.vt().transcript();
    REQUIRE(rows.size() >= 5);
    CHECK(rows[0] == "✓ worker:a · " + std::string(26, 'x') + "…");
    CHECK(rows[1].empty());
    CHECK(rows[2] == "Tags are in.");
    CHECK(rows[3].empty());
    CHECK(rows[4] == "✓ judge: met");
    CHECK(sink.bytes().contains("\x1b[32m✓\x1b[39m judge: met"));
    CHECK(sink.bytes().contains("\x1b[32m✓\x1b[39m \x1b["));
    out.on_judge({.met = false, .gaps = {"no test"}});
    CHECK(sink.bytes().contains("\x1b[31m✗\x1b[39m judge: not met · no test"));
}

TEST_CASE("app screen: a PR's number leads to it once lol saw it opened", "[app]") {
    ui::test::VtSink sink{24, 60};
    ui::Screen screen{sink,
                      {.size = {.rows = 24, .cols = 60},
                       .style = {},
                       .sync = false,
                       .links = ui::Links{{.urls = true}, "."}}};
    app::ScreenObserver out{screen, ui::Style{}, 60};
    REQUIRE(screen.open());
    out.say("before #12");
    CHECK(sink.vt().links().empty()); // a number alone is no PR
    provider::ToolCall call;
    call.id = "c1";
    call.name = "bash";
    call.args["command"] = "gh pr create --fill";
    out.on_tool("main", call);
    const std::string url = "https://github.com/acme/shop/pull/12";
    out.on_tool_result(
        "main", {.call_id = "c1", .content = "exit=0 (3 ms)\n" + url + "\n", .is_error = false});
    out.say("CI runs on #12.");
    REQUIRE_FALSE(sink.vt().links().empty());
    CHECK(sink.vt().links().back() == std::pair{std::string{"#12"}, url});
    // Another repo's PR is not this one's.
    call.args["command"] = "gh -R acme/docs pr create --fill";
    out.on_tool("main", call);
    out.on_tool_result("main",
                       {.call_id = "c1",
                        .content = "exit=0 (3 ms)\nhttps://github.com/acme/docs/pull/13\n",
                        .is_error = false});
    const auto known = sink.vt().links().size();
    out.say("and #13");
    CHECK(sink.vt().links().size() == known);
}
