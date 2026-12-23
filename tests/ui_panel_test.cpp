#include "lol/ui/format.hpp"
#include "lol/ui/panel.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <random>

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
               .model = "work.router/anthropic/claude-opus-5-5",
               .context_window = 1'000'000,
               .out_tps = 84,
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

TEST_CASE("ui panel: a name is cut only when the action needs the room", "[ui]") {
    std::vector<AgentRow> rows(2);
    rows[0] = {.name = "worker:checkout.py", .action = "read a.py", .model = "z/glm-5.4"};
    rows[1] = {.name = "worker:src/lol/provider/openai_chat.cpp", .model = "z/glm-5.4"};
    CHECK(panel(rows, kNow, 100, Style{}).front().starts_with(" ● worker:checkout.py  "));
    CHECK(panel(rows, kNow, 100, Style{}).back().starts_with(" ● worker:src/lol/provider/op…  "));
    CHECK(
        panel(rows, kNow, 60, Style{}).front().starts_with(" ● worker:checko…   z/glm-5.4   read"));
    // No room for the action: then what it would have had is the name's.
    CHECK(panel(rows, kNow, 48, Style{}).front() ==
          " ● worker:checkout.py     z/glm-5.4    0s      0");
    for (const std::size_t width : {60UZ, 72UZ, 100UZ, 200UZ}) {
        for (const auto& row : panel(rows, kNow, width, Style{})) {
            CHECK(text::width(row) <= width);
        }
    }
}

TEST_CASE("ui panel: a race shows how each entrant stands, until it is over", "[ui]") {
    using Is = RaceStand::Is;
    const auto entrant = [](std::string name, RaceStand stand) {
        AgentRow row{.name = std::move(name),
                     .action = "edit csv.py",
                     .elapsed = 4min,
                     .tokens = 212'000,
                     .model = "z/glm-5.4"};
        row.race = std::move(stand);
        return row;
    };
    std::vector<AgentRow> rows{entrant("p-1", {.is = Is::racing, .until = kNow + 102s}),
                               entrant("p-2", {.is = Is::green, .text = "0.21 s"}),
                               entrant("p-3", {.is = Is::grading}),
                               entrant("p-4", {.is = Is::red, .text = "exit 1"})};
    rows[1].state = AgentState::done;
    rows[1].finished_at = kNow - 5min; // long folded, were the race over
    auto lines = panel(rows, kNow, 80, Style{});
    REQUIRE(lines.size() == 4);
    CHECK(lines[0].starts_with(" ● p-1   z/glm-5.4   1:42 left · edit csv.py "));
    CHECK(lines[1].starts_with(" ✓ p-2   z/glm-5.4   green 0.21 s "));
    CHECK(lines[2].starts_with(" ◐ p-3   z/glm-5.4   grading "));
    CHECK(lines[3].starts_with(" ✗ p-4   z/glm-5.4   red exit 1 "));
    // The clock ticks, stands out at the end, and never goes below nothing.
    const Style color{.color = true};
    CHECK_FALSE(panel(rows, kNow, 80, color)[0].contains(color.paint(Tone::bold, "1:42 left")));
    CHECK(panel(rows, kNow + 73s, 80, color)[0].contains(color.paint(Tone::bold, "0:29 left")));
    CHECK(panel(rows, kNow + 10min, 80, Style{})[0].contains("0:00 left"));
    CHECK(panel(rows, kNow, 80, color)[1].contains(color.paint(Tone::green, "green 0.21 s")));
    // A narrow row keeps the standing and gives up the time and the tokens.
    lines = panel(rows, kNow, 32, Style{});
    CHECK(lines[0].starts_with(" ● p-1   z/glm-5.4 "));
    CHECK(lines[0].contains("1:42 left"));
    CHECK(lines[1].contains("green 0.21 s"));
    for (const auto& line : lines) {
        CHECK(text::width(line) <= 32);
        CHECK_FALSE(line.contains("212k"));
    }
    // Over: the places, for as long as any finished row.
    rows[0].race = RaceStand{.is = Is::out, .text = "out of time"};
    rows[0].state = AgentState::failed;
    rows[1].race = RaceStand{.is = Is::green, .text = "0.21 s", .place = 1};
    rows[1].finished_at = kNow;
    rows[2].race = RaceStand{.is = Is::green, .text = "1.90 s", .place = 2};
    rows[2].state = AgentState::done;
    rows[2].finished_at = kNow;
    lines = panel(rows, kNow + 29s, 80, Style{});
    REQUIRE(lines.size() == 4);
    CHECK(lines[0].contains("✗ p-1   z/glm-5.4   out: out of time"));
    CHECK(lines[1].contains("1st · green 0.21 s"));
    CHECK(lines[2].contains("2nd · green 1.90 s"));
    CHECK(panel(rows, kNow + 31s, 80, Style{}).size() == 2);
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

TEST_CASE("ui panel: the agent table never throws and never overflows, at any width", "[ui]") {
    // Seeded: a failure replays. Names mix ASCII, accents, CJK (2 columns) and emoji.
    std::mt19937 rng{20261215};
    const std::array<std::string_view, 7> parts{"a", "-", "Z", "é", "界", "🙂", "agent"};
    const auto random_text = [&](std::size_t max_parts) {
        std::string out;
        const auto n = std::uniform_int_distribution<std::size_t>{0, max_parts}(rng);
        for (std::size_t i = 0; i < n; ++i) {
            out += parts.at(std::uniform_int_distribution<std::size_t>{0, parts.size() - 1}(rng));
        }
        return out;
    };
    std::uniform_int_distribution<std::uint64_t> tokens{0, 5'000'000'000};
    for (std::size_t w = 0; w <= 200; ++w) {
        std::vector<AgentRow> rows(1 + (w % 3));
        for (auto& r : rows) {
            r.name = random_text(8);
            r.model = random_text(12);
            r.tokens_in = tokens(rng);
            r.tokens_out = tokens(rng);
            r.tokens_cached = tokens(rng);
            if (w % 2 == 0) {
                r.cost_usd = std::uniform_real_distribution<double>{0, 99}(rng);
            }
        }
        INFO("width " << w);
        std::vector<std::string> lines;
        REQUIRE_NOTHROW(lines = agent_table(rows, w, Style{.color = w % 4 == 0}));
        for (const auto& l : lines) {
            CHECK(text::width(l) <= w);
        }
        REQUIRE_NOTHROW(lines = panel(rows, kNow, w, Style{}));
        for (const auto& l : lines) {
            CHECK(text::width(l) <= w);
        }
        if (w >= 16) { // every cell but the model fits whole on a continuation row from here
            const auto all = test::joined(agent_table(rows, w, Style{}));
            for (const auto& r : rows) {
                CHECK(all.find(show::tokens(r.tokens_cached)) != std::string::npos);
                if (r.cost_usd) {
                    CHECK(all.find(show::money(*r.cost_usd)) != std::string::npos);
                }
            }
        }
    }
}

TEST_CASE("ui panel: a newline in a name or model never starts a new row", "[ui]") {
    std::vector<AgentRow> rows(1);
    rows[0] = {.name = "a\nb", .model = "foo\nbar", .cost_usd = 1.0};
    for (const std::size_t w : {120UZ, 30UZ, 12UZ}) {
        for (const auto& l : agent_table(rows, w, Style{})) {
            CHECK(l.find('\n') == std::string::npos);
        }
    }
}

TEST_CASE("ui panel: the +N more row fits a tiny panel", "[ui]") {
    std::vector<AgentRow> rows(11);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        rows[i].name = std::format("worker{}", i);
    }
    for (std::size_t w = 0; w <= 12; ++w) {
        INFO("width " << w);
        const auto lines = panel(rows, kNow, w, Style{.color = true});
        REQUIRE(lines.size() == 9);
        for (const auto& l : lines) {
            CHECK(text::width(l) <= w);
        }
    }
}

TEST_CASE("ui panel: columns that do not fit move to labelled continuation rows", "[ui]") {
    std::vector<AgentRow> rows(2);
    rows[0] = {.name = "an-agent-name!",
               .elapsed = 27min,
               .model = "provider/a-long-model-id",
               .tokens_in = 200'000,
               .tokens_out = 39'000,
               .tokens_cached = 150'000,
               .cost_usd = 1.2};
    rows[1] = {.name = "ci",
               .state = AgentState::done,
               .elapsed = 3min,
               .model = "glm",
               .tokens_in = 1'200,
               .tokens_out = 300};
    const auto at60 = agent_table(rows, 60, Style{});
    const auto all60 = test::joined(at60);
    CHECK(all60.find("cached 150k") != std::string::npos);
    CHECK(all60.find("cost $1.20") != std::string::npos);
    for (const auto& l : agent_table(rows, 1, Style{.color = true})) {
        CHECK(text::width(l) <= 1);
    }
    // At 12 the indent gives way before a value that fits on its own is cut.
    const auto at12 = agent_table(rows, 12, Style{.color = true});
    CHECK(std::ranges::find_if(at12, [](const std::string& l) {
              return text::strip_ansi(l) == "cached 150k";
          }) != at12.end());
    // The model is placed before the time: a short one stays on the agent row at 30.
    rows[0].model = "opus";
    rows[1].model = "glm";
    const auto at30 = agent_table(rows, 30, Style{});
    CHECK(at30[1].starts_with(" ● an-agent-name!  opus"));
    CHECK(test::joined(at30).rfind("model") == at30[0].find("model")); // only in the header
    rows[0].model = "provider/a-long-model-id";
    rows[1].model = "glm";
    std::string golden;
    for (const std::size_t w : {120UZ, 60UZ, 30UZ}) {
        golden += std::format("width {}\n{}", w, test::joined(agent_table(rows, w, Style{})));
    }
    test::check_golden("agent_table", golden);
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

TEST_CASE("ui panel: a long call is cut before how it went", "[ui]") {
    const ToolLine tool{
        .ok = false, .name = "bash", .summary = std::string(200, 'x'), .note = "(exit 2)"};
    const auto line = tool_line(tool, 40, Style{});
    CHECK(text::width(line) <= 40);
    CHECK(line.ends_with("… (exit 2)"));
    CHECK(text::width(tool_line(tool, 8, Style{})) <= 8);
}

TEST_CASE("ui panel: an unknown window has no brackets, an unknown speed no t/s", "[ui]") {
    const std::vector<AgentRow> rows{{.name = "worker:x",
                                      .action = "edit a.cpp",
                                      .elapsed = 27min,
                                      .tokens = 239'000,
                                      .model = "personal.zai/glm-5.4"}};
    const auto lines = panel(rows, kNow, 100, Style{});
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].find("zai/glm-5.4   edit a.cpp") != std::string::npos);
    CHECK(lines[0].find('[') == std::string::npos);
    CHECK(lines[0].find("personal") == std::string::npos);
    CHECK(lines[0].find("t/s") == std::string::npos);
    CHECK(lines[0].ends_with("27m   239k"));
}

TEST_CASE("ui panel: a row shows provider/model[window] and its output speed", "[ui]") {
    std::vector<AgentRow> rows{{.name = "worker:x",
                                .action = "edit a.cpp",
                                .elapsed = 27min,
                                .tokens = 239'000,
                                .model = "work.router/openai/gpt-6.2-sol",
                                .context_window = 400'000,
                                .out_tps = 84.4}};
    const auto wide = panel(rows, kNow, 100, Style{});
    REQUIRE(wide.size() == 1);
    CHECK(wide[0].starts_with(" ● worker:x   router/gpt-6.2-sol[400k]   edit a.cpp"));
    CHECK(wide[0].ends_with("27m   239k · 84 t/s"));
    CHECK(text::width(wide[0]) <= 100);
    rows[0].model = "anthropic/claude-opus-5-5";
    rows[0].context_window = 1'000'000;
    CHECK(panel(rows, kNow, 100, Style{})[0].find("anthropic/claude-opus-5-5[1m]   edit") !=
          std::string::npos);
}

TEST_CASE("ui panel: a short row sheds the action, the speed, the time, the model; never the "
          "name",
          "[ui]") {
    const std::vector<AgentRow> rows{{.name = "worker:x",
                                      .action = "edit a.cpp",
                                      .elapsed = 27min,
                                      .tokens = 239'000,
                                      .model = "work.router/openai/gpt-6.2-sol",
                                      .context_window = 400'000,
                                      .out_tps = 84}};
    const auto at = [&](std::size_t w) {
        const auto lines = panel(rows, kNow, w, Style{});
        REQUIRE(lines.size() == 1);
        CHECK(text::width(lines[0]) <= w);
        return lines[0];
    };
    // ` ● worker:x   router/gpt-6.2-sol[400k]` is 38 columns; time and tokens 13, the speed 9.
    CHECK(at(60) == " ● worker:x   router/gpt-6.2-sol[400k]   27m   239k · 84 t/s");
    CHECK(at(51) == " ● worker:x   router/gpt-6.2-sol[400k]   27m   239k");
    CHECK(at(38) == " ● worker:x   router/gpt-6.2-sol[400k]");
    CHECK(at(20) == " ● worker:x");
    CHECK(at(8) == " ● work…");
}

TEST_CASE("ui panel: the speed is a whole number under 1000, then compact", "[ui]") {
    std::vector<AgentRow> rows{{.name = "w", .tokens = 1'000, .model = "p/m"}};
    const auto speed = [&](double tps) {
        rows[0].out_tps = tps;
        return panel(rows, kNow, 100, Style{})[0];
    };
    CHECK(speed(84.4).ends_with("1k · 84 t/s"));
    CHECK(speed(999.4).ends_with(" · 999 t/s"));
    CHECK(speed(999.6).ends_with(" · 1k t/s"));
    CHECK(speed(1'449).ends_with(" · 1.4k t/s"));
    CHECK(speed(9'960).ends_with(" · 10k t/s"));
    CHECK(speed(12'345).ends_with(" · 12k t/s"));
}

TEST_CASE("ui panel: a coloured row strips back to the plain one; plain has no escapes", "[ui]") {
    const std::vector<AgentRow> rows{{.name = "worker:x",
                                      .action = "edit a.cpp",
                                      .elapsed = 27min,
                                      .tokens = 239'000,
                                      .model = "work.router/openai/gpt-6.2-sol",
                                      .context_window = 400'000,
                                      .out_tps = 84},
                                     {.name = "worker:slow",
                                      .action = "read b.cpp",
                                      .elapsed = 3min,
                                      .tokens = 12'000,
                                      .model = "personal.zai/glm-5.4",
                                      .out_tps = 12},
                                     {.name = "worker:new", .model = "p/m"}};
    for (const std::size_t w : {120UZ, 70UZ, 45UZ, 20UZ, 8UZ}) {
        INFO("width " << w);
        const auto plain = panel(rows, kNow, w, Style{});
        const auto color = panel(rows, kNow, w, Style{.color = true});
        REQUIRE(plain.size() == color.size());
        for (std::size_t i = 0; i < plain.size(); ++i) {
            CHECK(plain[i].find('\x1b') == std::string::npos);
            CHECK(text::strip_ansi(color[i]) == plain[i]);
        }
    }
    // Name 11 wide (worker:slow), model 24, the action 54: what is left of 120.
    CHECK(panel(rows, kNow, 120, Style{})[0] ==
          " ● worker:x      router/gpt-6.2-sol[400k]   edit a.cpp" + std::string(47, ' ') +
              "27m   239k · 84 t/s");
    const auto color = panel(rows, kNow, 120, Style{.color = true});
    const Style s{.color = true};
    CHECK(color[0].find(s.paint(Tone::magenta, "gpt-6.2-sol")) != std::string::npos);
    CHECK(color[0].find(s.paint(Tone::dim, "[400k]")) != std::string::npos);
    CHECK(color[0].find(s.paint(Tone::green, "84 t/s")) != std::string::npos);
    CHECK(color[1].find(s.paint(Tone::yellow, "12 t/s")) != std::string::npos);
}

TEST_CASE("ui panel: a replacement shows as the lines only one side has", "[ui]") {
    CHECK(change_lines("a\nb\nc\nd\n", "a\nb\nx\ny\nd\n") == " b\n-c\n+x\n+y\n");
    CHECK(change_lines("a", "a\nb") == " a\n+b\n");
    CHECK(change_lines("a\nb", "b") == "-a\n");
    CHECK(change_lines("", "new\n\nfile\n") == "+new\n+\n+file\n");
    CHECK(change_lines("a\na", "a\na\na") == " a\n+a\n"); // no line counted twice
    CHECK(change_lines("same", "same") == " same\n");
}

TEST_CASE("ui panel: Ctrl-O shows an edit's diff and a command's in colour, other output dim",
          "[ui]") {
    using V = std::vector<std::string>;
    const Style color{.color = true};
    const auto body = [&](const ToolLine& tool, std::size_t width, std::size_t most) {
        auto lines = tool_detail(tool, width, most, color);
        lines.erase(lines.begin());
        std::ranges::transform(
            lines, lines.begin(), [](const auto& l) { return test::visible(l); });
        return lines;
    };
    const ToolLine edit{.name = "edit",
                        .summary = "x.cpp",
                        .note = "+1 −1",
                        .output = "ok: 1 edits, +1 −1",
                        .diff = change_lines("int f() {\nreturn 1;", "int f() {\nreturn 0;")};
    CHECK(body(edit, 80, 10) == V{"    \\e[2m int f() {\\e[22m",
                                  "    \\e[31m-return 1;\\e[39m",
                                  "    \\e[32m+return 0;\\e[39m"});
    CHECK(body(edit, 12, 10).at(2) == "    \\e[32m+return…\\e[39m");
    CHECK(body({.name = "bash", .output = "exit=0\n@@ -1 +1 @@\n-a\n+b\n"}, 80, 10) ==
          V{"    \\e[2mexit=0\\e[22m",
            "    \\e[2m@@ -1 +1 @@\\e[22m",
            "    \\e[31m-a\\e[39m",
            "    \\e[32m+b\\e[39m"});
    CHECK(body({.name = "bash", .output = "- a\n+ b"}, 80, 10) ==
          V{"    \\e[2m- a\\e[22m", "    \\e[2m+ b\\e[22m"});
}

TEST_CASE("ui panel: a long path keeps its file's name in rows and tool lines", "[ui]") {
    const std::vector<AgentRow> rows{
        {.name = "engine", .action = "edit src/lol/provider/dialects/openai_chat.cpp"}};
    CHECK(panel(rows, kNow, 60, Style{}).at(0).contains("edit …/dialects/openai_chat.cpp"));
    const ToolLine tool{
        .name = "edit", .summary = "src/lol/provider/dialects/openai_chat.cpp", .note = "+12 −3"};
    CHECK(tool_line(tool, 40, Style{}) == "  ✓ edit …/openai_chat.cpp +12 −3");
}
