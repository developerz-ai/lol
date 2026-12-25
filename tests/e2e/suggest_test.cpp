// The list of commands under the prompt, in the whole of lol (10-ui § The list under `/`).
#include "support/repl.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>

using namespace lol::e2e;

TEST_CASE("e2e: a command being typed shows what fits, and Enter runs the marked one", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const auto claude = repl.root() / ".claude";
    std::filesystem::create_directories(claude / "commands");
    std::filesystem::create_directories(claude / "skills/shape-up");
    std::ofstream(claude / "commands/ship-it.md")
        << "---\ndescription: Ships the shop. Use it on Fridays.\nargument-hint: <version>\n---\n"
           "Ship.\n";
    std::ofstream(claude / "skills/shape-up/SKILL.md")
        << "---\nname: shape-up\ndescription: Gets it in shape.\n---\nRun.\n";
    repl.start();
    REQUIRE(repl.shows("0 tok")); // the status line: by its first paint the files are known

    // No key but `/`: lol's own, the most used first, and how many more there are.
    repl.press("/");
    REQUIRE(repl.shows("▸ /goal <goal>"));
    CHECK(repl.shows("work until it is done: a judge checks before it ends"));
    CHECK(repl.shows("the same, straight to the build and the merged PR"));
    CHECK(repl.shows("↓ "));
    // The repo's own command before its skill, each with its first sentence.
    repl.press("sh");
    REQUIRE(repl.shows("/shape-up"));
    CHECK(repl.shows("▸ /ship-it <version>  Ships the shop\n"));
    CHECK(repl.shows("Gets it in shape."));
    repl.mark();
    repl.esc(); // clears the text, and the status line is back
    CHECK(repl.shows("0 tok"));

    // A part of a name and Enter: the marked one runs.
    repl.type("/stat");
    REQUIRE(repl.shows("idle · "));
    // One that needs a goal waits for it.
    repl.type("/go");
    repl.press("FIX-THE-BUILD\r");
    REQUIRE(repl.sends("FIX-THE-BUILD"));
    CHECK(repl.done());
    // The words a command knows, with the one that holds now.
    repl.mark();
    repl.press("/effort ");
    REQUIRE(repl.shows("▸ ✓ auto"));
    repl.press("\x1b[B\x1b[B"); // two down: low
    CHECK(repl.shows("▸   low"));
    repl.press("\r");
    CHECK(repl.shows("thinking: low until you leave lol"));
    repl.mark();
    repl.press("/effort ");
    CHECK(repl.shows("▸ ✓ low"));
    repl.esc();
    // Nothing fits: the line goes as it is.
    repl.type("/nosuch");
    CHECK(repl.shows("/nosuch: no such command"));
    // What other CLIs call /clear.
    for (const auto* line : {"/reset", "/new"}) {
        repl.mark();
        repl.type(line);
        CHECK(repl.shows("· session "));
    }
    CHECK(repl.quit());
}

TEST_CASE("e2e: a question stays on the screen while a command is typed under it", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main(
        {{Call{"t0", "ask", R"({"questions":[{"q":"Which one?","options":["left","right"]}]})"}},
         {Say{"WENT-RIGHT"}}});
    Repl repl{model};
    repl.start();
    repl.type("pick one");
    REQUIRE(repl.shows("1 pick"));
    repl.press_alone("\x1b[C"); // an arrow on the empty prompt is the question's
    repl.mark();
    repl.press("/usa");
    REQUIRE(repl.shows("▸ /usage"));
    // In a terminal that does not say where its cursor is, every step draws all of it again.
    CHECK(repl.shows("Which one?"));
    repl.press("\r"); // the list's: the question still waits
    CHECK(repl.shows("session  "));
    CHECK(repl.asked().size() == 1);
    repl.press("\r"); // and this one answers it
    CHECK(repl.shows("WENT-RIGHT"));
    CHECK(repl.asked_with("1. Which one?: right (chosen by the user)") > 0);
    CHECK(repl.quit());
}
