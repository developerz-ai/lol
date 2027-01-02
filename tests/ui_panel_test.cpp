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
    CHECK(panel(rows, kNow, 100, Style{}).back().starts_with(" ● worker:src/lol/provider/ope…  "));
    CHECK(panel(rows, kNow, 48, Style{}).front() ==
          " ● worker:checko…   read a.py          0s      0");
    // No room for the action: then what it would have had is the name's.
    CHECK(panel(rows, kNow, 36, Style{}).front() == " ● worker:checkout.py      0s      0");
    for (const std::size_t width : {60UZ, 72UZ, 100UZ, 200UZ}) {
        for (const auto& row : panel(rows, kNow, width, Style{})) {
            CHECK(text::width(row) <= width);
        }
    }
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

TEST_CASE("ui panel: who works stands over who failed, and that over who is done", "[ui]") {
    // main, then seven that failed or are done, then three at work: none of these is cut.
    std::vector<AgentRow> rows(11);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        rows[i].name = i == 0 ? "main" : std::format("worker{}", i);
        rows[i].state = i == 0 || i > 7 ? AgentState::working
                        : i % 2 == 0    ? AgentState::failed
                                        : AgentState::done;
    }
    rows[9].state = AgentState::waiting;
    std::vector<std::string> names;
    for (const auto& line : panel(rows, kNow, 80, Style{})) {
        const auto cells =
            line.substr(line.starts_with("   ") ? 3 : std::string_view{" ● "}.size());
        names.push_back(cells.substr(0, cells.find(' ')));
    }
    CHECK(names == std::vector<std::string>{"main",
                                            "worker8",
                                            "worker9",
                                            "worker10",
                                            "worker2",
                                            "worker4",
                                            "worker6",
                                            "worker1",
                                            "+3"});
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

TEST_CASE("ui panel: a long queued line shows its first words and how much there is", "[ui]") {
    using V = std::vector<std::string>;
    const V lines{"also in ui, the name of .claude/agents\n\nand then:\n- one\n- two\n- three\n- "
                  "four\n"};
    CHECK(queued_rows(lines, 61, Style{}) ==
          V{" ⧗ queued  also in ui, the name of .claude/agents … (7 lines)"});
    CHECK(queued_rows(lines, 60, Style{}) == V{" ⧗ queued  also in ui, the name of … (7 lines)"});
    CHECK(queued_rows(lines, 200, Style{}) == // all of it fits: nothing is missing
          V{" ⧗ queued  also in ui, the name of .claude/agents and then: - one - two - three - "
            "four"});
    const V line{"\nmake the waiting animation move while the first token is not there yet"};
    CHECK(queued_rows(line, 60, Style{}) ==
          V{" ⧗ queued  make the waiting animation move … (13 words)"});
    // A long word is cut inside: more of it says more than a count of two words.
    CHECK(queued_rows(V{"see https://example.com/" + std::string(80, 'x')}, 40, Style{}) ==
          V{" ⧗ queued  see https://example.com/xxxx…"});
    CHECK(queued_rows(V{std::string(80, 'x') + "\ny"}, 40, Style{}) ==
          V{" ⧗ queued  " + std::string(18, 'x') + "… (2 lines)"});
    for (std::size_t w = 12; w <= 120; ++w) {
        INFO("width " << w);
        for (const auto& q : {lines, line, V{std::string(300, 'x') + "\ny"}, V{"界界界\n界界界"}}) {
            const auto rows = queued_rows(q, w, Style{.color = true});
            REQUIRE(rows.size() == 1);
            CHECK(text::width(rows[0]) <= w);
            CHECK_FALSE(rows[0].contains('\n'));
        }
    }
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
    CHECK(wide[0].starts_with(" ● worker:x   work/gpt-6.2-sol[400k]   edit a.cpp"));
    CHECK(wide[0].ends_with("27m   239k · 84 t/s"));
    CHECK(text::width(wide[0]) <= 100);
    rows[0].served_by = "sub"; // behind a router, whose accounts
    CHECK(panel(rows, kNow, 100, Style{})[0].contains("   work/sub/gpt-6.2-sol[400k]   edit"));
    rows[0].model = "tesserae.router/deepseek/deepseek-v4.1-flash-1214";
    rows[0].served_by = "openrouter";
    CHECK(panel(rows, kNow, 120, Style{})[0].contains(
        "   tesserae/openrouter/deepseek-v4.1-flash-1214[400k]   edit"));
    CHECK(panel(rows, kNow, 80, Style{})[0].contains("   deepseek-v4.1-flash-1214   edit"));
    rows[0].served_by.clear();
    rows[0].model = "anthropic/claude-opus-5-5";
    rows[0].context_window = 1'000'000;
    CHECK(panel(rows, kNow, 100, Style{})[0].find("anthropic/claude-opus-5-5[1m]   edit") !=
          std::string::npos);
}

TEST_CASE("ui panel: a short row sheds the speed, the provider, the model, the action; never the "
          "name",
          "[ui]") {
    const std::vector<AgentRow> rows{{.name = "worker:x",
                                      .action = "bash heavy bin/check",
                                      .step = 3min,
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
    CHECK(at(80) == " ● worker:x   work/gpt-6.2-sol[400k]   bash heavy bi… · 3m   27m   239k · "
                    "84 t/s");
    CHECK(at(79) ==
          " ● worker:x   work/gpt-6.2-sol[400k]   bash heavy bin/check · 3m     27m   239k");
    CHECK(at(70) == " ● worker:x   gpt-6.2-sol   bash heavy bin/check · 3m       27m   239k");
    CHECK(at(59) == " ● worker:x   bash heavy bin/check · 3m          27m   239k");
    CHECK(at(40) == " ● worker:x   bash he… · 3m   27m   239k");
    CHECK(at(30) == " ● worker:x         27m   239k");
    CHECK(at(20) == " ● worker:x");
    CHECK(at(8) == " ● work…");
}

TEST_CASE("ui panel: an action that takes long says how long, and is cut before that is", "[ui]") {
    std::vector<AgentRow> rows{{.name = "main",
                                .action = "bash heavy bin/check",
                                .step = 9s,
                                .elapsed = 27min,
                                .tokens = 239'000,
                                .model = "p/m"}};
    const auto at = [&](std::size_t w) { return panel(rows, kNow, w, Style{}).at(0); };
    CHECK_FALSE(at(100).contains(" · ")); // the first seconds say nothing
    rows[0].step = 10s;
    CHECK(at(100).starts_with(" ● main   p/m   bash heavy bin/check · 10s   "));
    CHECK(at(100).ends_with("27m   239k"));
    rows[0].step = 3min;
    CHECK(at(50) == " ● main   p/m   bash heavy bin/… · 3m   27m   239k");
    CHECK(at(32) == " ● main   bas… · 3m   27m   239k"); // whole, or not there at all
    CHECK(at(31) == " ● main   bash he…   27m   239k");
    rows[0].action = "edit src/lol/provider/dialects/openai_chat.cpp";
    CHECK(at(60).contains("edit …/openai_chat.cpp · 3m"));
    rows[0].action.clear();
    CHECK_FALSE(at(100).contains(" · "));
}

TEST_CASE("ui panel: rows whose actions take long fit at every width, in line", "[ui]") {
    std::vector<AgentRow> rows(4);
    rows[0] = {.name = "main",
               .action = "bash heavy bin/check",
               .step = 3min,
               .elapsed = 27min,
               .tokens = 239'000,
               .model = "anthropic/claude-opus-5-5",
               .context_window = 1'000'000,
               .out_tps = 84};
    rows[1] = {.name = "prompt-skill-curation",
               .action = "界界界界 edit prompts/system.md",
               .step = 26h + 3min,
               .elapsed = 27h,
               .model = "zai/glm-5.4"};
    rows[2] = {.name = "worker:a", .action = "thinking", .step = 0s, .model = "zai/glm-5.4"};
    rows[3] = {.name = "ci", .state = AgentState::done, .action = "done", .model = "zai/glm-5.4"};
    const Style color{.color = true};
    for (std::size_t w = 0; w <= 200; ++w) {
        INFO("width " << w);
        const auto plain = panel(rows, kNow, w, Style{});
        const auto painted = panel(rows, kNow, w, color);
        REQUIRE(plain.size() == rows.size());
        REQUIRE(painted.size() == rows.size());
        for (std::size_t i = 0; i < plain.size(); ++i) {
            CHECK(text::width(plain[i]) <= w);
            CHECK(text::strip_ansi(painted[i]) == plain[i]);
            // A time that is cut would be another time.
            CHECK_FALSE(plain[i].contains(" · 3…"));
            CHECK_FALSE(plain[i].contains(" · 1d…"));
        }
        if (plain[0].contains("bas")) { // the columns behind the action stand under each other
            const auto times = [](const std::string& row, std::string_view time) {
                return text::width(std::string_view{row}.substr(0, row.rfind(time)));
            };
            CHECK(times(plain[0], "27m") == times(plain[1], "1d03h") + 2);
        }
    }
}

TEST_CASE("ui panel: a specialist's name reads whole beside main's row from 100 columns", "[ui]") {
    std::vector<AgentRow> rows(2);
    rows[0] = {.name = "main",
               .action = "waiting for 2 agents",
               .step = 3min,
               .model = "work.anthropic/claude-opus-5-5",
               .context_window = 1'000'000,
               .out_tps = 84};
    rows[1] = {.name = "provider-dialects", .action = "thinking", .model = "zai/glm-5.4"};
    CHECK(panel(rows, kNow, 99, Style{}).at(1).starts_with(" ● provider-dialects   zai/"));
    rows.push_back({.name = "prompt-skill-curation", .action = "thinking", .model = "zai/glm-5.4"});
    CHECK(panel(rows, kNow, 100, Style{}).at(2).starts_with(" ● prompt-skill-curation   zai/"));
    rows.back().name += ":2";
    const auto wide = panel(rows, kNow, 105, Style{});
    CHECK(wide.at(2).starts_with(" ● prompt-skill-curation:2   zai/"));
    CHECK(wide.at(0).contains("waiting for 2 ag… · 3m"));
}

TEST_CASE("ui panel: 80 columns keep what main does now, not who serves its model", "[ui]") {
    std::vector<AgentRow> rows{{.name = "main",
                                .action = "bash heavy bin/check",
                                .step = 3min,
                                .elapsed = 27min,
                                .tokens = 239'000,
                                .model = "anthropic/claude-opus-5-5",
                                .context_window = 1'000'000,
                                .out_tps = 84},
                               {.name = "provider-dialects", .model = "zai/glm-5.4"}};
    CHECK(panel(rows, kNow, 80, Style{}).at(0) ==
          " ● main                claude-opus-5-5   bash heavy bin/check · 3m    27m   239k");
    CHECK(panel(rows, kNow, 93, Style{})
              .at(0)
              .contains("[1m]   bash heavy bi… · 3m   27m   239k · 84 t/s")); // room for all
    CHECK(panel(rows, kNow, 60, Style{}).at(0) ==
          " ● main                bash heavy bin/che… · 3m   27m   239k");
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
    // Name 11 wide (worker:slow), model 22, the action 56: what is left of 120.
    CHECK(panel(rows, kNow, 120, Style{})[0] ==
          " ● worker:x      work/gpt-6.2-sol[400k]   edit a.cpp" + std::string(49, ' ') +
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
