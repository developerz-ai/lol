#include "lol/ui/panel.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>

using namespace lol::ui;
using namespace std::chrono_literals;

namespace {

constexpr auto kNow = std::chrono::steady_clock::time_point{10h};

std::vector<AgentRow> sample_rows() {
    std::vector<AgentRow> rows(5);
    rows[0] = {.name = "graph-lite",
               .action = "checking huge page grants",
               .elapsed = 27min,
               .tokens = 239'000,
               .model = "opus",
               .tokens_in = 200'000,
               .tokens_out = 39'000,
               .tokens_cached = 150'000,
               .cost_usd = 1.2};
    rows[1] = {.name = "engine",
               .action = "generating goldens for engine_mcp_tools_test",
               .elapsed = 26min,
               .tokens = 217'000,
               .model = "glm"};
    rows[2] = {.name = "mcp",
               .state = AgentState::waiting,
               .action = "waiting: build blocked on graph-lite/src/traversal.cpp",
               .elapsed = 23min,
               .tokens = 188'000,
               .model = "glm"};
    rows[3] = {.name = "analysis",
               .action = "running goldens and incremental-facts suite",
               .elapsed = 22min,
               .tokens = 187'000,
               .model = "glm"};
    rows[4] = {.name = "ci",
               .state = AgentState::done,
               .action = "done: ASan 6 shards, macOS nightly",
               .elapsed = 26min,
               .tokens = 201'000,
               .finished_at = kNow - 10s,
               .model = "glm"};
    return rows;
}

} // namespace

TEST_CASE("ui panel: no agents, no rows", "[ui]") {
    CHECK(panel({}, kNow, 100, Style{}).empty());
}

TEST_CASE("ui panel: done rows fold after 30 s; failed rows stay", "[ui]") {
    auto rows = sample_rows();
    CHECK(panel(rows, kNow, 100, Style{}).size() == 5);
    CHECK(panel(rows, kNow + 21s, 100, Style{}).size() == 4);
    rows[4].state = AgentState::failed;
    CHECK(panel(rows, kNow + 1h, 100, Style{}).size() == 5);
}

TEST_CASE("ui panel: at most 8 rows, then +N more", "[ui]") {
    std::vector<AgentRow> rows(11);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        rows[i].name = std::format("worker{}", i);
    }
    const auto lines = panel(rows, kNow, 80, Style{});
    REQUIRE(lines.size() == 9);
    CHECK(lines.back() == "   +3 more");
}

TEST_CASE("ui panel: golden rows and table at 200/100/60/30, plain and coloured", "[ui]") {
    const auto rows = sample_rows();
    std::string plain;
    std::string color;
    for (const std::size_t w : {200UZ, 100UZ, 60UZ, 30UZ}) {
        for (const auto& l : panel(rows, kNow, w, Style{})) {
            CHECK(text::width(l) <= w);
        }
        plain += std::format("width {}\n{}", w, test::joined(panel(rows, kNow, w, Style{})));
        plain += test::joined(agent_table(rows, w, Style{}));
        color += std::format(
            "width {}\n{}", w, test::joined(panel(rows, kNow, w, Style{.color = true})));
    }
    test::check_golden("panel_plain", plain);
    test::check_golden("panel_color", color);
}

TEST_CASE("ui panel: tool lines and the Ctrl-O expansion", "[ui]") {
    const ToolLine ok{.ok = true, .name = "edit", .summary = ".claude/commands/fix-ci.md +1 −1"};
    CHECK(tool_line(ok, 100, Style{}) == "  ✓ edit .claude/commands/fix-ci.md +1 −1");
    const ToolLine bad{.ok = false,
                       .name = "bash",
                       .summary = "make test (exit 2)",
                       .output = "a\nb\nc\nd\ne\nf\n\x1b[31mred\x1b[0m"};
    CHECK(tool_line(bad, 100, Style{}) == "  ✗ bash make test (exit 2)");
    CHECK(tool_line(bad, 12, Style{}) == "  ✗ bash ma…");
    using V = std::vector<std::string>;
    CHECK(tool_detail(bad, 100, 4, Style{}) == V{"  ✗ bash make test (exit 2)",
                                                 "    a",
                                                 "    b",
                                                 "    … 3 more lines",
                                                 "    f",
                                                 "    red"});
    CHECK(tool_detail(bad, 100, 10, Style{}).size() == 8);
}

TEST_CASE("ui panel: queued messages under the prompt, newest last", "[ui]") {
    CHECK(queued_rows({}, 80, Style{}).empty());
    const std::vector<std::string> q{"one", "two\nlines", "three", "four"};
    using V = std::vector<std::string>;
    CHECK(queued_rows(q, 80, Style{}) ==
          V{"   +1 more queued", " ⧗ queued  two lines", " ⧗ queued  three", " ⧗ queued  four"});
    CHECK(queued_rows(V{"a long message"}, 20, Style{}) == V{" ⧗ queued  a long m…"});
}

TEST_CASE("ui panel: tool text cannot move the cursor; tabs count as drawn", "[ui]") {
    const ToolLine t{.ok = false,
                     .name = "bash\r",
                     .summary = "x\x1b[2Ky\ttab",
                     .output = "1\r2\n\x1b]2;t\a3\n"};
    CHECK(tool_line(t, 100, Style{}) == "  ✗ bash� xy    tab");
    using V = std::vector<std::string>;
    CHECK(tool_detail(t, 100, 10, Style{}) == V{"  ✗ bash� xy    tab", "    1�2", "    3"});
    CHECK(queued_rows(V{"a\tb"}, 80, Style{}) == V{" ⧗ queued  a    b"});
}

TEST_CASE("ui panel: the agent table drops token columns before it truncates", "[ui]") {
    std::vector<AgentRow> rows(1);
    rows[0].name = "an-agent-name!";
    rows[0].model = "provider/a-long-model-id";
    rows[0].cost_usd = 1.2;
    for (const std::size_t w : {100UZ, 60UZ, 40UZ, 1UZ}) {
        INFO("width " << w);
        for (const auto& l : agent_table(rows, w, Style{.color = true})) {
            CHECK(text::width(l) <= w);
        }
    }
    const auto at60 = agent_table(rows, 60, Style{});
    CHECK(at60[0].find("cost") != std::string::npos);
    CHECK(at60[1].find("$1.20") != std::string::npos);
    // 18 columns before the numbers: cost (8) and time (7) do not both fit in 30.
    rows[0].name = "an-agent";
    rows[0].model = "glm";
    const auto at30 = agent_table(rows, 30, Style{});
    CHECK(at30[0].ends_with(" time")); // cost went too; time stays whole
    CHECK(at30[0].find("cost") == std::string::npos);
    CHECK(text::width(at30[0]) <= 30);
}

TEST_CASE("ui panel: an expanded tool output keeps its blank lines", "[ui]") {
    const ToolLine t{.ok = true, .name = "bash", .summary = "", .output = "a\n\n"};
    using V = std::vector<std::string>;
    CHECK(tool_detail(t, 80, 4, Style{}) == V{"  ✓ bash", "    a", "    "});
}

TEST_CASE("ui panel: a huge tool output shows its head and tail", "[ui]") {
    std::string big;
    for (int i = 0; i < 100'000; ++i) {
        big += std::format("line {}\n", i);
    }
    const ToolLine t{.ok = true, .name = "bash", .summary = "", .output = big};
    using V = std::vector<std::string>;
    CHECK(tool_detail(t, 80, 4, Style{}) == V{"  ✓ bash",
                                              "    line 0",
                                              "    line 1",
                                              "    … 99996 more lines",
                                              "    line 99998",
                                              "    line 99999"});
}
