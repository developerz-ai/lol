// The CLI's edges a user meets first: subcommand help and usage, `lol "/exit"`, the REPL without a
// terminal, a session another lol holds, --width, and the -p status line on stderr.
#include "support/repl.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr const char* kModel = "claude-e2e-1";

ScriptedModel answers(std::vector<std::string> turns) {
    ScriptedModel model{kModel};
    std::vector<ScriptedModel::Turn> script;
    for (auto& t : turns) {
        script.push_back({Say{report(t)}});
    }
    model.main(std::move(script));
    model.judge({ScriptedModel::met()});
    return model;
}

int code_of(const std::optional<Exit>& exit) {
    return exit.value_or(Exit{}).code; // Exit{} is -1: fails when missing
}

} // namespace

TEST_CASE("e2e: a subcommand's -h is its help with exit 0; an extra argument is exit 2 and usage",
          "[e2e]") {
    Repl world{answers({})};
    for (const auto* sub : {"init", "models", "update", "bug"}) {
        INFO(sub);
        const auto ran = world.world().run(world.root(), {sub, "-h"});
        REQUIRE(ran.has_value());
        INFO(show(*ran));
        CHECK(ran->exit.code == 0);
        CHECK(ran->out.starts_with(std::string{"usage: lol "} + sub));
    }
    for (const auto& args : {std::vector<std::string>{"init", "now", "then"},
                             std::vector<std::string>{"models", "work", "home"},
                             std::vector<std::string>{"update", "--beta"}}) {
        const auto ran = world.world().run(world.root(), args);
        REQUIRE(ran.has_value());
        INFO(show(*ran));
        CHECK(ran->exit.code == 2);
        CHECK(ran->err.contains("usage: lol " + args.front()));
        CHECK(ran->out.empty());
    }
    // One word is no address: refused before anything is looked up, as it may be a key.
    const auto word = world.world().run(world.root(), {"init", "now"});
    REQUIRE(word.has_value());
    INFO(show(*word));
    CHECK(word->exit.code == 2);
    CHECK(word->out.empty());
    CHECK(world.asked().empty()); // help and usage ask no model
}

TEST_CASE("e2e: lol \"/exit\" quits with 0 and asks no model", "[e2e]") {
    Repl world{answers({})};
    auto lol = world.world().start(world.root(), {"/exit"}, /*pty=*/true);
    REQUIRE(lol.has_value());
    const auto exit = lol->wait(30s);
    INFO(lol->out());
    CHECK(code_of(exit) == 0);
    CHECK(world.asked().empty());
}

TEST_CASE("e2e: the REPL without a terminal says to use -p and exits 2", "[e2e]") {
    Repl world{answers({})};
    const auto ran = world.world().run(world.root(), {}, "hello\n");
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 2);
    CHECK(ran->err.contains("the REPL needs a terminal"));
    CHECK(ran->err.contains("lol -p"));
    CHECK(world.asked().empty());
}

TEST_CASE("e2e: /resume of a session another lol holds open says so, and both go on", "[e2e]") {
    Repl first{answers({"FIRST-ANSWER", "SECOND-ANSWER"})};
    first.start();
    first.type("FIRST-GOAL say hello");
    REQUIRE(first.shows("FIRST-ANSWER"));

    auto second = first.world().start(first.root(), {}, /*pty=*/true);
    REQUIRE(second.has_value());
    REQUIRE(second->wait_for_output("❯", 60s, 2));
    REQUIRE(second->write("/resume 1\r"));
    const bool refused = second->wait_for_output("is open in another lol", 30s);
    INFO(second->out());
    CHECK(refused);
    CHECK(quit(*second).transform([](const Exit& e) { return e.code; }) == 0);

    // The first one never noticed: its session is still its own.
    first.mark();
    first.type("SECOND-GOAL go on");
    CHECK(first.shows("SECOND-ANSWER"));
    CHECK(first.quit());
}

TEST_CASE("e2e: --width 1 runs one subagent at a time; the default runs them side by side",
          "[e2e]") {
    for (const bool narrow : {true, false}) {
        INFO((narrow ? "--width 1" : "default width"));
        ScriptedModel model{kModel};
        model.main({{Call{"t0", "task", R"({"prompt":"AGENT-A work","background":true})"},
                     Call{"t1", "task", R"({"prompt":"AGENT-B work","background":true})"}},
                    {Say{report("both started")}},
                    {Say{report("one is in")}},
                    {Say{report("both are in")}},
                    {Say{report("all done")}}});
        const Gate a{"", "a"};
        const Gate b{"", "b"};
        model.agent("AGENT-A", {{Call{"a0", "bash", a.bash()}}, {Say{"Status: done A"}}});
        model.agent("AGENT-B", {{Call{"b0", "bash", b.bash()}}, {Say{"Status: done B"}}});
        model.judge({ScriptedModel::met()});
        Repl world{model};
        const Gate here_a{world.root(), "a"};
        const Gate here_b{world.root(), "b"};
        std::vector<std::string> args{"-p"};
        if (narrow) {
            args.insert(args.end(), {"--width", "1"});
        }
        args.emplace_back("go");
        auto lol = world.world().start(world.root(), args, /*pty=*/false);
        REQUIRE(lol.has_value());
        const auto reached = [](const Gate& g) { return std::filesystem::exists(g.reached()); };
        REQUIRE(lol->read_until(60s, [&] { return reached(here_a) || reached(here_b); }));
        if (narrow) {
            // The other one waits for a slot, however long the first takes.
            (void)lol->read_until(2s, [] { return false; });
            CHECK(reached(here_a) != reached(here_b));
            const auto& first = reached(here_a) ? here_a : here_b;
            const auto& second = reached(here_a) ? here_b : here_a;
            first.open();
            CHECK(lol->read_until(60s, [&] { return reached(second); }));
            second.open();
        } else {
            CHECK(lol->read_until(60s, [&] { return reached(here_a) && reached(here_b); }));
            here_a.open();
            here_b.open();
        }
        const auto exit = lol->wait(90s);
        INFO(lol->err());
        INFO(model.misses_text());
        CHECK(code_of(exit) == 0);
    }
}

TEST_CASE("e2e: lol -p on a terminal prints the status line on stderr every 30 s", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("REPORT-TEXT")}}});
    model.judge({ScriptedModel::met()});
    Repl world{model};
    const Gate here{world.root(), "step"};
    world.world().set("LOL_TEST_STATUS_S=2"); // 30 s in use
    const auto started = std::chrono::steady_clock::now();
    auto lol = world.world().start(world.root(), {"-p", "STATUS-GOAL go"}, /*pty=*/true);
    REQUIRE(lol.has_value());
    // On a terminal stderr and stdout are one stream: the status line is the one with an ETA.
    const bool shown = lol->wait_for_output(" · ETA ", 90s);
    const auto first_at = std::chrono::steady_clock::now() - started;
    INFO(lol->out());
    CHECK(shown);
    CHECK(first_at >= 2s); // not before its time
    CHECK(lol->out().contains("STATUS-GOAL"));
    CHECK(lol->out().contains(" tok"));
    here.open();
    CHECK(code_of(lol->wait(60s)) == 0);
    CHECK(lol->out().contains("REPORT-TEXT"));
}
