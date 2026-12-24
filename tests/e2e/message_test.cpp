// A line typed without a command is a message (decision 027): done and answered, no judge, and over
// however it ends. What is held to done is `/goal`, `/feature` and `lol -p`.
#include "support/repl.hpp"
#include "support/scripted_model.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr const char* kModel = "claude-e2e-1";
constexpr std::string_view kJudge = "You are the judge";
// How the prompt of `/goal` begins: the system prompt names it too, in backquotes.
constexpr std::string_view kRun = "# /goal\\n\\nA run:";
constexpr std::string_view kStillGoal = "Goal (still in force";

// Nothing goes to a model for a while.
bool stays_quiet(Repl& repl) {
    const auto asked = repl.asked().size();
    (void)repl.reads_until(1500ms, [] { return false; });
    return repl.asked().size() == asked;
}

} // namespace

TEST_CASE("e2e: a plain line is answered without a judge, and ends in one line", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"FIRST-ANSWER"}}, {Say{"SECOND-ANSWER"}}});
    Repl repl{model};
    std::ofstream(repl.root() / "notes.txt") << "NOTE-CONTENT\n";
    if (GENERATE(false, true)) {
        repl.start({"what is in @notes.txt?"}); // `lol "<text>"` is one as well
    } else {
        repl.start();
        repl.type("what is in @notes.txt?");
    }
    REQUIRE(repl.shows("done · "));
    CHECK(repl.done());
    CHECK(repl.out().contains("FIRST-ANSWER"));
    // As it was typed, with its file.
    CHECK(repl.asked_with(R"("text":"what is in @notes.txt?\n\n<file path=\"notes.txt\">)") == 1);
    repl.mark();
    repl.type("and now?");
    REQUIRE(repl.shows("SECOND-ANSWER"));
    REQUIRE(repl.done());
    for (const std::string_view of_a_run :
         {"ETA", "not proven", "judge", "paused", "Changed, not committed", "Verified"}) {
        INFO(of_a_run);
        CHECK_FALSE(repl.out().contains(of_a_run));
    }
    CHECK(repl.asked_with(kJudge) == 0);
    CHECK(repl.asked_with(kRun) == 0);
    INFO(model.misses_text());
    CHECK(model.misses().empty());
    CHECK(repl.quit());
}

TEST_CASE("e2e: /goal and lol -p are held to done, by goal.md and the judge", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    if (GENERATE(false, true)) {
        repl.start();
        repl.type("/goal THE-WORK");
        REQUIRE(repl.shows("judge: met"));
        CHECK(repl.quit());
    } else {
        const auto ran = repl.world().run(repl.root(), {"-p", "THE-WORK"});
        REQUIRE(ran.has_value());
        INFO(show(*ran));
        CHECK(ran->exit.code == 0);
    }
    CHECK(repl.asked_with(kJudge) == 1);
    const auto asked = repl.asked();
    CHECK(std::ranges::any_of(asked, [](const std::string& body) {
        return !body.contains(kJudge) && body.contains(kRun) &&
               body.contains(R"(## Request\nTHE-WORK\n)");
    }));
}

TEST_CASE("e2e: a /goal typed in a conversation asks with the tools and the prompt it has cached",
          "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"AN-ANSWER"}}, {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start();
    repl.type("what is this?");
    REQUIRE(repl.done());
    repl.type("/goal THE-WORK");
    REQUIRE(repl.shows("judge: met"));
    std::vector<std::string> prefixes; // of main's requests: what the provider has cached
    for (const auto& body : repl.asked()) {
        if (!body.contains(kJudge)) {
            const auto sent = boost::json::parse(body).as_object();
            prefixes.push_back(boost::json::serialize(sent.at("tools")) +
                               boost::json::serialize(sent.at("system")));
        }
    }
    REQUIRE(prefixes.size() == 2);
    CHECK(prefixes[0] == prefixes[1]);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a plain line that is cut off is over; the next is the next message", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{"NEXT-ANSWER"}}});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start();
    repl.type("FIRST-LINE");
    REQUIRE(repl.reaches(here));
    repl.mark();
    std::string note;
    std::size_t requests = 1; // for the next line
    SECTION("by Esc") {
        note = "The user stopped you here (Esc).";
        repl.esc();
        REQUIRE(repl.shows("stopped · "));
    }
    SECTION("by Esc, and lol was left then") {
        note = "The user stopped you here (Esc).";
        repl.esc();
        REQUIRE(repl.shows("stopped · "));
        REQUIRE(repl.quit());
        repl.start({"-c"});
    }
    bool queued = false;
    SECTION("by /exit, with a line still queued") {
        note = "lol was closed here, before you were done";
        repl.type("QUEUED-LINE");
        REQUIRE(repl.shows("⧗ queued  QUEUED-LINE"));
        queued = true; // kept for the next line, which it goes with
        REQUIRE(repl.quit());
        repl.start({"-c"});
    }
    SECTION("by a kill -9") {
        note = "lol was closed here, before you were done";
        repl.kill();
        // lol.db gets a call with its result: this one is not in it, and the script plays it again.
        std::filesystem::remove(here.reached());
        requests = 2;
        repl.start({"-c"});
    }
    CHECK(stays_quiet(repl)); // nothing goes on by itself
    for (const std::string_view of_a_run : {"paused", "going on with", "continues it"}) {
        INFO(of_a_run);
        CHECK_FALSE(repl.since().contains(of_a_run));
    }
    repl.type("NEXT-LINE");
    if (requests == 2) {
        REQUIRE(repl.reaches(here));
        here.open();
    }
    REQUIRE(repl.shows("NEXT-ANSWER"));
    CHECK(repl.done());
    CHECK(repl.asked_with(note) == requests);
    CHECK(repl.asked_with("NEXT-LINE") == requests);
    const auto last = repl.asked().back();
    CHECK(last.find("FIRST-LINE") < last.find(note));
    CHECK(last.find(note) < last.find("NEXT-LINE"));
    CHECK(last.find("FIRST-LINE") == last.rfind("FIRST-LINE")); // stored at once, and once
    CHECK(last.contains("QUEUED-LINE") == queued);
    CHECK_FALSE(last.contains("The goal stands"));
    CHECK_FALSE(last.contains("until the goal is met"));
    CHECK(repl.asked_with(kJudge) == 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a plain line that fails says why, and asks for no other line", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", R"({"command":"true"})"}}, {Say{"NEXT-ANSWER"}}});
    model.refuses_once(1, "no such plan for this key");
    Repl repl{model};
    repl.start();
    repl.type("FIRST-LINE");
    REQUIRE(repl.shows("no such plan for this key"));
    REQUIRE(repl.shows("stopped · "));
    CHECK_FALSE(repl.out().contains("not proven"));
    CHECK_FALSE(repl.out().contains("continues it"));
    repl.type("NEXT-LINE");
    REQUIRE(repl.shows("NEXT-ANSWER"));
    CHECK(repl.asked_with("This was cut off here, before you were done.") == 1);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a plain line may ask after its first change too", "[e2e]") {
    ScriptedModel model{kModel};
    model.main(
        {{Call{"t0", "write", R"({"path":"new.txt","content":"x"})"}},
         {Call{"t1", "ask", R"({"questions":[{"q":"Which one?","options":["left","right"]}]})"}},
         {Say{"WENT-LEFT"}}});
    Repl repl{model};
    repl.start();
    repl.type("make it");
    REQUIRE(repl.shows("1 pick"));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.out().contains("WENT-LEFT"));
    CHECK(repl.asked_with("1. Which one?: left (chosen by the user)") > 0);
    CHECK(repl.asked_with("not asked: the work has begun") == 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a command left at work does not hold a plain line; its news comes later", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "server"};
    model.main(
        {{Call{"t0", "bash", R"({"command":")" + gate.command() + R"(","background":true})"}},
         {Say{"IT-IS-UP"}},
         {Say{"IT-ENDED"}}});
    Repl repl{model};
    const Gate here{repl.root(), "server"};
    repl.start();
    repl.type("start the server");
    REQUIRE(repl.done()); // while it runs
    CHECK(repl.out().contains("IT-IS-UP"));
    REQUIRE(repl.reaches(here));
    here.open();
    CHECK(repl.shows("IT-ENDED"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: a summary gives a run its rules back, and a conversation its last line", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", R"({"command":"true"})"}},
                {Say{report("DONE-AFTER-IT")}},
                {Say{report("DONE-AFTER-IT")}},
                {Say{report("DONE-AFTER-IT")}}});
    model.judge({ScriptedModel::met()});
    model.cached(900'000); // past every threshold: main compacts before its second request
    Repl repl{model};
    const bool goal = GENERATE(false, true);
    repl.start();
    repl.type(goal ? "/goal THE-LINE" : "THE-LINE");
    REQUIRE(repl.done());
    std::string after;
    for (const auto& body : repl.asked()) {
        if (body.contains("Summary of the session so far") && !body.contains(kJudge) &&
            !body.contains("Summarise this session")) {
            after = body;
        }
    }
    INFO(after);
    REQUIRE_FALSE(after.empty());
    const auto summary = after.find("Summary of the session so far");
    const auto rule = after.find("## Until it is done", summary);
    const auto pinned = after.find(kStillGoal, summary);
    if (goal) {
        CHECK(rule < pinned);
        CHECK(after.contains("Goal (still in force after compaction):\\nTHE-LINE"));
        CHECK(after.find(kRun, summary) < rule); // it is still a run for the system prompt
    } else {
        CHECK(rule == std::string::npos);
        CHECK(pinned == std::string::npos);
        CHECK(after.contains("The user's last message, word for word:\\nTHE-LINE"));
    }
    CHECK(repl.quit());
}
