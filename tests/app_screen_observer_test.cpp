#include "lol/app/screen_observer.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <string>
#include <string_view>

using namespace lol;

namespace {

struct Scrollback {
    ui::test::VtSink sink{24, 60};
    ui::Screen screen{sink, {.size = {.rows = 24, .cols = 60}, .style = {}, .sync = false}};
    app::ScreenObserver out{screen, ui::Style{}, 60};

    Scrollback() { REQUIRE(screen.open(1)); }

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
    const auto t0 = std::chrono::steady_clock::now();
    for (std::size_t at = 0; at < block.size(); at += 24) {
        s.out.on_text("main", std::string_view{block}.substr(at, 24));
    }
    // Each delta used to hand the whole open block to the preview: about a minute at -O2.
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds{10});
    REQUIRE(s.screen.paint_now());
    CHECK(std::ranges::any_of(s.sink.vt().screen(),
                              [](const auto& row) { return row.contains("LAST_LINE"); }));
}

TEST_CASE("app screen: replies wrap at the width the window has now", "[app]") {
    Scrollback s;
    REQUIRE(s.screen.resize({.rows = 24, .cols = 30}));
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
