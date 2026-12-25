// What the prompt's desk does around a run, on lol's real screen: which names it takes for
// commands, and what the title, the bell and the rows under the prompt say (10-ui).
#include "support/repl.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::e2e;

namespace {

constexpr const char* kModel = "claude-e2e-1";

void add_command(Repl& repl, const std::string& name, std::string_view text) {
    const auto dir = repl.root() / ".claude" / "commands";
    std::filesystem::create_directories(dir);
    std::ofstream(dir / (name + ".md")) << text;
}

// How often the terminal rang. The end of a title is no bell.
int bells(Repl& repl) {
    lol::ui::test::Vt terminal{static_cast<std::size_t>(kTerminalRows),
                               static_cast<std::size_t>(kTerminalCols)};
    terminal.feed(repl.out());
    return terminal.bells();
}

} // namespace

TEST_CASE("e2e: what the list offers runs, whatever is in its name", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"FIRST"}}, {Say{"SECOND"}}, {Say{"THIRD"}}});
    Repl repl{model};
    add_command(repl, "prüfen", "PRUEFEN-BODY $ARGUMENTS");
    add_command(repl, "release.v2", "RELEASE-BODY $ARGUMENTS");
    repl.start({"/release.v2 at-once"}); // `lol "/…"` as well
    REQUIRE(repl.shows("FIRST"));
    REQUIRE(repl.done());
    CHECK(repl.asked_with("RELEASE-BODY at-once") == 1);
    repl.type("/prü"); // the marked one
    REQUIRE(repl.shows("SECOND"));
    REQUIRE(repl.done());
    CHECK(repl.asked_with("PRUEFEN-BODY") == 1);
    // A path is no command.
    repl.type("/src/main.cpp crashes");
    REQUIRE(repl.shows("THIRD"));
    CHECK(repl.asked_with("/src/main.cpp crashes") == 1);
    CHECK_FALSE(repl.out().contains("no such command"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: Esc on a plain line leaves the window idle, and rings no bell", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start();
    repl.type("FIRST-LINE");
    REQUIRE(repl.reaches(here));
    repl.mark();
    repl.esc();
    REQUIRE(repl.shows("stopped · "));
    REQUIRE(repl.shows(std::format("\n {} · ", kModel))); // the idle line; the title comes first
    CHECK_FALSE(repl.since().contains("\x1b]2;✗"));
    CHECK_FALSE(repl.since().contains("\x1b]2;⏸"));
    CHECK(bells(repl) == 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a key in a command's file is not shown in the list", "[e2e]") {
    Repl repl{ScriptedModel{kModel}};
    constexpr std::string_view kKey = "e2e-not-a-real-key"; // lol's own here
    add_command(repl,
                "deploy",
                std::format("---\ndescription: Deploys with {}.\nargument-hint: <{}>\n---\nGo.\n",
                            kKey,
                            kKey));
    repl.start();
    REQUIRE(repl.shows("0 tok"));
    repl.press("/depl");
    REQUIRE(repl.shows("▸ /deploy <"));
    CHECK(repl.shows("Deploys with "));
    CHECK_FALSE(repl.out().contains(kKey));
    repl.esc();
    CHECK(repl.quit());
}

TEST_CASE("e2e: the rows under the prompt are never those of the line before", "[e2e]") {
    constexpr int kLines = 12;
    ScriptedModel model{kModel};
    std::vector<ScriptedModel::Turn> turns;
    for (int i = 0; i < kLines; ++i) {
        turns.push_back({Say{std::format("ANSWER-{}.", i)}});
    }
    model.main(std::move(turns));
    Repl repl{model};
    repl.start();
    // The idle line as last drawn. With a new total the run is over: one shorter than a frame has
    // no title and no rows of its own to wait for.
    const auto idle = [&repl] {
        const auto rows = repl.since();
        const auto at = rows.rfind(std::format("\n {} · ", kModel));
        const auto row = at == std::string::npos
                             ? std::string{}
                             : rows.substr(at, rows.find_first_of("\n\x1b", at + 1) - at);
        return row.ends_with(" tok") ? row : std::string{};
    };
    REQUIRE(repl.shows("0 tok"));
    auto total = idle();
    std::string before = "ETA"; // what an unset board says
    for (int i = 0; i < kLines; ++i) {
        INFO("line " << i);
        repl.mark();
        repl.type(std::format("LINE-{}.", i));
        REQUIRE(repl.reads_until(std::chrono::seconds{60},
                                 [&] { return !idle().empty() && idle() != total; }));
        CHECK_FALSE(repl.since().contains(before));
        total = idle();
        before = std::format("LINE-{}. · ", i);
    }
    CHECK(repl.quit());
}

TEST_CASE("e2e: a command typed before the prompt is there finds the list", "[e2e]") {
    Repl repl{ScriptedModel{kModel}};
    for (int i = 0; i < 200; ++i) { // files take their time to read
        add_command(repl, std::format("other-{}", i), "Do it.\n");
    }
    repl.start({}, "/stat\r");
    CHECK(repl.shows("idle · "));
    CHECK_FALSE(repl.out().contains("no such command"));
    CHECK(repl.quit());
}
