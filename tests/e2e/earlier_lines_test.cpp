// ↑ in a new lol: the lines entered in this repository before, as they were typed.
#include "support/repl.hpp"
#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>

using namespace lol::e2e;

namespace {

constexpr std::string_view kUp = "\x1b[A";

} // namespace

TEST_CASE("e2e: up in a new lol brings back what was typed in earlier ones", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Say{report("one")}},
                {Say{report("two")}},
                {Say{report("three")}},
                {Say{report("four")}},
                {Say{report("five")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start({"ARGV-PROMPT say hello"});
    REQUIRE(repl.done());
    repl.mark();
    repl.type("/goal GOAL-LINE do it");
    REQUIRE(repl.done());
    repl.mark();
    std::string log;
    for (int i = 1; i <= 50; ++i) {
        log += std::format("row {} \r", i);
    }
    repl.press("PASTE-LINE why \x1b[200~" + log + "\x1b[201~ ?\r");
    REQUIRE(repl.done());
    repl.mark();
    repl.type("KEY-LINE e2e-not-a-real-key"); // LolWorld's ANTHROPIC_API_KEY
    REQUIRE(repl.done());
    CHECK(repl.quit());

    repl.start();
    repl.mark();
    repl.press(kUp);
    CHECK(repl.shows("KEY-LINE «redacted»"));
    repl.press(kUp);
    CHECK(repl.shows("PASTE-LINE why [pasted\u00a0#1:\u00a050\u00a0lines] ?"));
    repl.press(kUp);
    CHECK(repl.shows("/goal GOAL-LINE do it"));
    repl.press(kUp);
    CHECK(repl.shows("ARGV-PROMPT say hello"));
    // Down again to the paste, which goes out whole.
    REQUIRE(repl.asked_with("PASTE-LINE why\\n<pasted #1>\\nrow 1 \\n") > 0);
    const auto before = repl.asked().size();
    repl.mark();
    repl.press("\x1b[B\x1b[B\r");
    REQUIRE(repl.done());
    REQUIRE(repl.asked().size() > before);
    const auto sent = repl.asked()[before];
    CHECK(sent.contains("PASTE-LINE why"));
    CHECK(sent.contains("row 50 "));
    CHECK_FALSE(sent.contains("GOAL-LINE")); // a new session: only the prompt knows of the old one
    CHECK(repl.quit());
}

TEST_CASE("e2e: up in a new lol has the line whose lol was killed at work", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    const TempDir dir{"earlier"};
    const Gate gate{dir.path(), "busy"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("done")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start();
    repl.type("/goal KILLED-LINE start");
    REQUIRE(repl.reaches(gate));
    repl.kill();
    repl.start();
    repl.mark();
    repl.press(kUp);
    CHECK(repl.shows("/goal KILLED-LINE start"));
    CHECK(repl.quit());
}
