// `ask`: the picks at the start of a bigger run, through the real binary on a terminal.
#include "support/lol.hpp"
#include "support/repl.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr const char* kModel = "claude-e2e-1";

const std::string kTwo =
    R"({"questions":[{"q":"Pay for a plan?","options":["no, use the router","yes"],"why":"workers cost a third"},)"
    R"({"q":"Page style?","options":["match the docs","bold"]}]})";
const std::string kOther = R"({"questions":[{"q":"Again?","options":["no","yes"]}]})";

// A model that asks with `args` and then reports.
ScriptedModel asks(const std::string& args) {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "ask", args}}, {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    return model;
}

} // namespace

TEST_CASE("e2e: the picks at the start: Enter takes them as they stand", "[e2e]") {
    const auto model = asks(kTwo);
    Repl repl{model};
    repl.start();
    repl.type("/goal a bigger goal");
    REQUIRE(repl.shows("Before I start: 2 picks (defaults in 60 s)"));
    CHECK(repl.shows("why: workers cost a third"));
    CHECK(repl.shows("\x1b]2;? lol · "));
    CHECK(repl.out().contains('\a'));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.shows("decided   Pay for a plan? no, use the router · Page style? match the docs"));
    CHECK(repl.asked_with("1. Pay for a plan?: no, use the router (chosen by the user)") > 0);
    CHECK(repl.asked_with("2. Page style?: match the docs (chosen by the user)") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: the picks: a decision too long for its row ends in the sign of a cut", "[e2e]") {
    const std::string question =
        "Should the nightly export, which writes the archive of the whole "
        "day to the first bucket, also write it to the second one, and keep "
        "both for as long as the contract says that we have to?";
    const auto model =
        asks(R"({"questions":[{"q":")" + question + R"(","options":["no","yes"]}]})");
    Repl repl{model};
    repl.start();
    repl.type("/goal a bigger goal");
    REQUIRE(repl.shows("Before I start: 1 pick"));
    repl.mark();
    repl.press("\r");
    REQUIRE(repl.done());
    const auto cut = question.substr(150, 10) + "…";
    CHECK(repl.rows().contains(cut)); // `decided: …`, and the report's row
    const auto rows = repl.rows();
    CHECK(rows.find(cut, rows.find("decided   ")) != std::string::npos);
    CHECK(repl.quit());
}

TEST_CASE("e2e: the picks: an arrow changes one, a typed line is an answer of one's own", "[e2e]") {
    const auto model = asks(kTwo);
    Repl repl{model};
    repl.start({"/goal a bigger goal"});
    REQUIRE(repl.shows("2 picks"));
    repl.press("\x1b[C"); // →
    REQUIRE(repl.shows("accepting in"));
    repl.press("\x1b[B"); // ↓
    repl.type("like our blog");
    REQUIRE(repl.shows("▸ like our blog"));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with("1. Pay for a plan?: yes (chosen by the user)") > 0);
    CHECK(repl.asked_with("2. Page style?: like our blog (chosen by the user)") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: the picks: after a goal typed at the prompt, the next line is an answer", "[e2e]") {
    const auto model = asks(kTwo);
    Repl repl{model};
    repl.start();
    repl.type("/goal a bigger goal");
    REQUIRE(repl.shows("2 picks"));
    repl.press("\x1b[B"); // ↓
    repl.type("like our blog");
    REQUIRE(repl.shows("▸ like our blog"));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with("2. Page style?: like our blog (chosen by the user)") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: the picks: a slider that would hide them does not open, and says so", "[e2e]") {
    const auto model = asks(kTwo);
    Repl repl{model};
    repl.start();
    repl.type("/goal a bigger goal");
    REQUIRE(repl.shows("2 picks"));
    repl.type("/effort");
    CHECK(repl.shows("answer the question first, or type the value with the command"));
    repl.type("/effort high"); // which needs no slider
    CHECK(repl.shows("thinking: high until you leave lol"));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.quit());
}

TEST_CASE("e2e: the picks: nobody answers, and the run goes on with the defaults", "[e2e]") {
    const auto model = asks(kTwo);
    Repl repl{model};
    repl.world().set("LOL_TEST_PICKS_S=1");
    repl.start({"/goal a bigger goal"});
    REQUIRE(repl.done());
    CHECK(repl.asked_with("1. Pay for a plan?: no, use the router (default, no answer)") > 0);
    CHECK(repl.shows("Page style? match the docs (default)"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: the picks: a line begun before they came is queued, not an answer", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "look"};
    model.main(
        {{Call{"t0", "bash", gate.bash()}}, {Call{"t1", "ask", kTwo}}, {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "look"};
    repl.start({"/goal a bigger goal"});
    REQUIRE(repl.reaches(here));
    repl.press("also in ");
    REQUIRE(repl.shows("also in"));
    here.open();
    REQUIRE(repl.shows("2 picks"));
    repl.press("German\r");
    REQUIRE(repl.shows("⧗ queued  also in German"));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with("1. Pay for a plan?: no, use the router (chosen by the user)") > 0);
    CHECK(repl.asked_with("also in German") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: the picks: Esc pauses, and the run that goes on may still ask", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "ask", kTwo}}, {Call{"t1", "ask", kOther}}, {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start({"/goal a bigger goal"});
    REQUIRE(repl.shows("2 picks"));
    const auto asked = repl.asked().size();
    repl.mark();
    repl.esc();
    REQUIRE(repl.shows("⏸ paused · a bigger goal"));
    CHECK(repl.asked().size() == asked);
    repl.mark();
    repl.type("go on");
    REQUIRE(repl.shows("1 pick")); // nothing changed yet: still the start phase
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with("1. Again?: no (chosen by the user)") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: the start phase stays over for the run in a later lol", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "work"};
    model.main({{Call{"t0", "ask", kTwo}},
                {Call{"t1", "write", R"({"path":"new.txt","content":"x"})"}},
                {Call{"t2", "bash", gate.bash()}},
                {Call{"t3", "ask", kOther}},
                {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "work"};
    repl.start({"/goal a bigger goal"});
    REQUIRE(repl.shows("2 picks"));
    repl.press("\x1b[C\r");
    REQUIRE(repl.reaches(here));
    repl.esc();
    REQUIRE(repl.shows("⏸ paused"));
    CHECK(repl.quit());
    repl.start({"-c"});
    repl.mark();
    repl.type("go on");
    REQUIRE(repl.done());
    CHECK_FALSE(repl.since().contains("Before I start"));
    CHECK(repl.shows("decided   Pay for a plan? yes"));
    CHECK(repl.asked_with("not asked: the work has begun") > 0);
    CHECK(repl.asked_with("Already decided:\\n1. Pay for a plan?: yes (chosen by the user)") > 0);
    CHECK(repl.quit());
}

namespace {

// The tool block of a model request, as sent.
std::string tools_of(const std::string& body) {
    return boost::json::serialize(boost::json::parse(body).as_object().at("tools"));
}

} // namespace

TEST_CASE("e2e: three rounds of picks reach the user; after a change ask is refused, the tool "
          "block unchanged",
          "[e2e]") {
    const std::string third = R"({"questions":[{"q":"Third?","options":["one","two"]}]})";
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "ask", kTwo}},
                {Call{"t1", "ask", kOther}},
                {Call{"t2", "ask", third}},
                {Call{"t3", "write", R"({"path":"new.txt","content":"x"})"}},
                {Call{"t4", "ask", kOther}},
                {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start({"/goal a bigger goal"});
    REQUIRE(repl.shows("2 picks"));
    repl.press("\r");
    REQUIRE(repl.shows("Again?"));
    repl.press("\r");
    REQUIRE(repl.shows("Third?"));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with("1. Pay for a plan?: no, use the router (chosen by the user)") > 0);
    CHECK(repl.asked_with("1. Again?: no (chosen by the user)") > 0);
    CHECK(repl.asked_with("1. Third?: one (chosen by the user)") > 0);
    CHECK(repl.asked_with("not asked: the work has begun") > 0);
    CHECK(
        repl.shows("Pay for a plan? no, use the router · Page style? match the docs · Again? no"));
    const auto bodies = repl.asked();
    std::vector<std::string> main_bodies;
    for (const auto& b : bodies) {
        if (b.contains(R"("name":"ask")")) {
            main_bodies.push_back(b);
        }
    }
    REQUIRE(main_bodies.size() >= 6);
    for (const auto& b : main_bodies) {
        CHECK(tools_of(b) == tools_of(main_bodies.front())); // the cached prefix never moves
    }
    CHECK(repl.quit());
}

TEST_CASE("e2e: a key typed as an answer reaches no model, no file and no report", "[e2e]") {
    const auto model = asks(kOther);
    Repl repl{model};
    repl.start({"a bigger goal"});
    REQUIRE(repl.shows("1 pick"));
    repl.type("use e2e-not-a-real-key");
    REQUIRE(repl.done());
    CHECK(repl.shows("decided   Again? use «redacted»"));
    CHECK(repl.asked_with("Again?: use «redacted» (chosen by the user)") > 0);
    CHECK(repl.asked_with("e2e-not-a-real-key") == 0);
    CHECK(repl.quit());
    std::string stored;
    for (const auto* name : {"lol.db", "lol.db-wal"}) {
        std::ifstream in(repl.world().home() / ".lol" / name, std::ios::binary);
        stored.append(std::istreambuf_iterator<char>(in), {});
    }
    CHECK(stored.contains("Again?: use"));
    CHECK_FALSE(stored.contains("e2e-not-a-real-key"));
}

TEST_CASE("e2e: lol -p stops to ask with exit 4, and -c -p goes on with the answers", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "ask", kTwo}}, {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    Repl world{model};
    const auto ran = world.world().run(world.root(), {"-p", "a bigger goal"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 4);
    CHECK(ran->out.contains("Needs input: lol stopped to ask.\n"
                            "1. Pay for a plan?\n"
                            "   options: no, use the router (recommended) · yes\n"
                            "   why: workers cost a third\n"
                            "2. Page style?\n"));
    CHECK(ran->out.contains("Answer and go on: lol -p --resume=id:1 -- '<answers>'"));
    CHECK(model.judge_calls() == 0); // never judged: the answers come first
    CHECK(world.asked_with("Pay for a plan?: no, use the router") == 0); // nothing was guessed

    const auto went_on = world.world().run(world.root(), {"-c", "-p", "yes, and bold"});
    REQUIRE(went_on.has_value());
    INFO(show(*went_on));
    CHECK(went_on->exit.code == 0);
    CHECK(went_on->out.contains("BUILT"));
    // One resumed request holds the questions, their options, the stop and the answers.
    const auto bodies = world.asked();
    const auto resumed = std::ranges::find_if(
        bodies, [](const std::string& body) { return body.contains("yes, and bold"); });
    REQUIRE(resumed != bodies.end());
    for (const std::string_view held : {R"("q":"Pay for a plan?")",
                                        R"("options":["no, use the router","yes"])",
                                        R"("q":"Page style?")",
                                        R"("options":["match the docs","bold"])",
                                        "the run stops after this step",
                                        "The user answers the questions you stopped to ask"}) {
        INFO(held);
        CHECK(resumed->contains(held));
    }
}

namespace {

// A typed run starts a background agent and ends (`open`: cut by a provider error, so it stays
// unfinished; else met); the agent's news wakes main, which asks with nobody at the screen. The
// next line typed at the REPL answers that woken run: the request it sends holds its questions,
// its goal and, with an older run open, that run's goal too (decision 017).
void woken_run_asks(bool open) {
    ScriptedModel model{kModel};
    const Gate gate{"", "news"};
    if (open) {
        // A background agent holds its run; a cut request ends that run unfinished instead.
        model.main(
            {{Call{"t0",
                   "task",
                   R"({"role":"worker","prompt":"AGENT-A","why":"test","background":true})"}},
             {Call{"t1", "ask", kTwo}}, // on A's news, with nobody at the screen
             {Say{report("BUILT")}}});
        model.refuses_once(1, "no such thing");
        model.agent("AGENT-A", {{Call{"a0", "bash", gate.bash()}}, {Say{"A-REPORT"}}});
    } else {
        // A background command does not hold a judged run: it is met and over, the command not.
        auto in_background = gate.bash();
        in_background.insert(in_background.size() - 1, R"(,"background":true)");
        model.main({{Call{"t0", "bash", in_background}},
                    {Say{report("STARTED")}},
                    {Call{"t2", "ask", kTwo}}, // on the command's end
                    {Say{report("BUILT")}}});
    }
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "news"};
    repl.start({"/goal a bigger goal"});
    REQUIRE(repl.shows(open ? "no such thing" : "STARTED"));
    REQUIRE(repl.reaches(here));
    if (!open) {
        // The report shows before the judge has answered: news that comes in between belongs to the
        // run, which then asks on the screen. Only a run that is over is woken.
        REQUIRE(repl.done());
        repl.mark();
    }
    here.open();
    REQUIRE(repl.shows("Needs input: lol stopped to ask."));
    CHECK(repl.shows("Your next line answers them and goes on."));
    CHECK_FALSE(repl.out().contains("Before I start")); // no screen: nobody was asked to be there
    repl.type("yes, and bold");
    REQUIRE(repl.done());
    const auto bodies = repl.asked();
    const auto resumed = std::ranges::find_if(
        bodies, [](const std::string& body) { return body.contains("yes, and bold"); });
    REQUIRE(resumed != bodies.end());
    std::vector<std::string_view> held{R"("q":"Pay for a plan?")",
                                       R"("options":["no, use the router","yes"])",
                                       R"("q":"Page style?")",
                                       "The user answers the questions you stopped to ask",
                                       "Act on what arrived from the background work"};
    if (open) {
        held.emplace_back("whose goal still stands:\\na bigger goal");
    }
    for (const auto text : held) {
        INFO(text);
        CHECK(resumed->contains(text));
    }
    CHECK(repl.quit());
}

} // namespace

TEST_CASE("e2e: a woken run stops to ask; the next line answers it, no other run open", "[e2e]") {
    woken_run_asks(false);
}

TEST_CASE("e2e: a woken run stops to ask beside an unfinished run; the next line answers it",
          "[e2e]") {
    woken_run_asks(true);
}

TEST_CASE("e2e: lol -p --json sends the questions as an ask event before done", "[e2e]") {
    const auto model = asks(kTwo);
    Repl world{model};
    const auto ran = world.world().run(world.root(), {"-p", "--json", "a bigger goal"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 4);
    std::vector<boost::json::object> events;
    std::istringstream lines(ran->out);
    for (std::string line; std::getline(lines, line);) {
        events.push_back(boost::json::parse(line).as_object());
    }
    REQUIRE(events.size() >= 2);
    const auto& ask = events[events.size() - 2];
    CHECK(ask.at("t").as_string() == "ask");
    CHECK(ask.at("continue").as_string() == "lol -p --resume=id:1 --json -- '<answers>'");
    REQUIRE(ask.at("questions").as_array().size() == 2);
    CHECK(ask.at("questions").as_array()[0].at("q").as_string() == "Pay for a plan?");
    CHECK(ask.at("questions").as_array()[0].at("why").as_string() == "workers cost a third");
    CHECK(events.back().at("t").as_string() == "done");
    CHECK(events.back().at("exit").as_int64() == 4);
}

namespace {

const std::string kBlocked = report("README.md is fixed. The deploy is blocked: no DEPLOY_TOKEN");
constexpr std::string_view kNobody = "Nobody is at the keyboard: an `ask` ends the run";

} // namespace

TEST_CASE("e2e: lol -p that reports a missing key as blocked is sent back, and ends with exit 4",
          "[e2e]") {
    ScriptedModel model{kModel};
    model.main(
        {{Say{kBlocked}},
         {Call{
             "t0",
             "ask",
             R"({"questions":[{"q":"Where is DEPLOY_TOKEN?","options":["I set it now","skip the deploy"]}]})"}},
         {Say{report("GUESSED")}}});
    model.judge(
        {ScriptedModel::not_met("end with `ask`, naming DEPLOY_TOKEN"), ScriptedModel::met()});
    Repl world{model};
    const auto ran = world.world().run(world.root(), {"-p", "fix the readme, then deploy"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    // Failure first: the judge took the report for done, as it could not know that an answer was
    // to be had, and a script read exit 0 for a deploy that never was.
    CHECK(world.asked_with(kNobody) == 1);
    CHECK(ran->exit.code == 4);
    CHECK(ran->out.contains("1. Where is DEPLOY_TOKEN?"));
    CHECK_FALSE(ran->out.contains("GUESSED"));
    CHECK(model.judge_calls() == 1); // the question is the end: no verdict on it
}

TEST_CASE("e2e: at the prompt a run that reports a missing key as blocked is over", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{kBlocked}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start();
    repl.type("/goal fix the readme, then deploy");
    REQUIRE(repl.done());
    CHECK(repl.shows("no DEPLOY_TOKEN"));
    // There `ask` is refused after the first change: a judge told otherwise would send it round.
    CHECK(repl.asked_with(kNobody) == 0);
    CHECK(model.judge_calls() == 1);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a worker's ask is refused: it reports the gap to main", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "task", R"({"prompt":"ASKING-WORKER","why":"test"})"}},
                {Say{report("BUILT")}}});
    model.agent("ASKING-WORKER",
                {{Call{"w0", "ask", kOther}}, {Say{"Status: blocked\nNot done: Again?"}}});
    model.judge({ScriptedModel::met()});
    Repl world{model};
    const auto ran = world.world().run(world.root(), {"-p", "a bigger goal"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    INFO(model.misses_text());
    CHECK(ran->exit.code == 0); // main decided: the run did not stop
    CHECK(world.asked_with("workers never ask the user: report the gap to main") > 0);
}

TEST_CASE("e2e: a question screen draws no escape codes", "[e2e]") {
    const auto evil =
        asks(R"({"questions":[{"q":"a\u001b]52;c;U0VDUkVU\u0007b","options":["x","y"]}]})");
    Repl repl{evil};
    repl.start({"a bigger goal"});
    REQUIRE(repl.shows("1 pick"));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with(R"("name":"ask")") > 0);
    CHECK_FALSE(repl.out().contains("\x1b]52"));
    CHECK(repl.quit());
}
