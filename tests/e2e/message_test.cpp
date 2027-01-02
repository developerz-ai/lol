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
#include <format>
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
    CHECK(repl.stays_quiet(repl.asked().size())); // nothing goes on by itself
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

namespace {

// A repo command and a skill, neither of them one of lol's own.
void own_commands(const std::filesystem::path& root) {
    std::filesystem::create_directories(root / ".claude" / "commands");
    std::ofstream(root / ".claude" / "commands" / "serve.md") << "Start the server, say so.\n";
    std::filesystem::create_directories(root / ".claude" / "skills" / "up");
    std::ofstream(root / ".claude" / "skills" / "up" / "SKILL.md")
        << "---\nname: up\ndescription: Starts the server.\n---\nStart it, say so.\n";
}

std::string in_background(const Gate& gate) {
    return R"({"command":")" + gate.command() + R"(","background":true})";
}

} // namespace

TEST_CASE("e2e: a repo's command and a typed skill end when main has said its piece", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "server"};
    model.main({{Call{"t0", "bash", in_background(gate)}}, {Say{"IT-IS-UP"}}, {Say{"IT-ENDED"}}});
    Repl repl{model};
    own_commands(repl.root());
    const Gate here{repl.root(), "server"};
    const std::string line = GENERATE("/serve", "/up");
    INFO(line);
    SECTION("at the prompt") {
        repl.start();
        repl.type(line);
        REQUIRE(repl.shows("IT-IS-UP"));
        REQUIRE(repl.reads_until(20s, [&] { return repl.out().contains("\x1b]2;✓ lol"); }));
        REQUIRE(repl.reaches(here)); // the server still runs
        here.open();
        CHECK(repl.shows("IT-ENDED"));
        CHECK(repl.quit());
    }
    SECTION("headless") {
        const auto ran = repl.world().run(repl.root(), {"-p", line}, {}, 20s);
        REQUIRE(ran.has_value());
        INFO(show(*ran));
        CHECK(ran->exit.code == 0);
        CHECK(ran->out.contains("IT-IS-UP"));
    }
    CHECK(repl.asked_with(kJudge) == 0);
}

TEST_CASE("e2e: a repo's command is no more held when it goes on after an Esc or a kill -9",
          "[e2e]") {
    ScriptedModel model{kModel};
    const Gate step{"", "step"};
    const Gate server{"", "server"};
    model.main({{Call{"t0", "bash", step.bash()}},
                {Call{"t1", "bash", in_background(server)}},
                {Say{"IT-IS-UP"}}});
    Repl repl{model};
    own_commands(repl.root());
    const Gate step_here{repl.root(), "step"};
    const Gate server_here{repl.root(), "server"};
    repl.start();
    repl.type("/serve");
    REQUIRE(repl.reaches(step_here));
    if (GENERATE(false, true)) {
        repl.kill();
        std::filesystem::remove(step_here.reached());
        repl.start({"-c"});               // it goes on by itself
        REQUIRE(repl.reaches(step_here)); // the call that was cut off is made again
        step_here.open();
    } else {
        repl.esc();
        REQUIRE(repl.shows("⏸ paused"));
        repl.type("go on");
    }
    REQUIRE(repl.shows("IT-IS-UP"));
    REQUIRE(repl.reads_until(20s, [&] { return repl.out().contains("\x1b]2;✓ lol"); }));
    REQUIRE(repl.reaches(server_here));
    CHECK(repl.quit());
}

TEST_CASE("e2e: what news makes main start does not hold the prompt either", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate server{"", "server"};
    const Gate build{"", "build"};
    model.main({{Call{"t0", "bash", in_background(build)}},
                {Say{"IT-BUILDS"}},
                {Call{"t1", "bash", in_background(server)}}, // on the build's end
                {Say{"IT-IS-UP"}},
                {Say{"NEXT-ANSWER"}}});
    Repl repl{model};
    const Gate server_here{repl.root(), "server"};
    const Gate build_here{repl.root(), "build"};
    repl.start();
    repl.type("build it, then serve it");
    REQUIRE(repl.done());
    REQUIRE(repl.reaches(build_here));
    repl.mark();
    build_here.open();
    REQUIRE(repl.shows("IT-IS-UP"));
    REQUIRE(repl.reaches(server_here));
    REQUIRE(repl.reads_until(20s, [&] { return repl.since().contains("\x1b]2;✓ lol"); }));
    repl.mark();
    repl.type("thanks");
    CHECK(repl.shows("NEXT-ANSWER"));
    server_here.open();
    CHECK(repl.quit());
}

TEST_CASE("e2e: a repo's command may ask after its first change, one of lol's runs may not",
          "[e2e]") {
    ScriptedModel model{kModel};
    model.main(
        {{Call{"t0", "write", R"({"path":"new.txt","content":"x"})"}},
         {Call{"t1", "ask", R"({"questions":[{"q":"Which one?","options":["left","right"]}]})"}},
         {Say{report("WENT-ON")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    own_commands(repl.root());
    const bool own = GENERATE(true, false);
    repl.start();
    repl.type(own ? "/serve" : "/goal serve");
    if (own) {
        REQUIRE(repl.shows("1 pick", 20s));
        repl.press("\r");
    }
    REQUIRE(repl.done());
    CHECK((repl.asked_with("1. Which one?: left (chosen by the user)") > 0) == own);
    CHECK((repl.asked_with("not asked: the work has begun") > 0) == !own);
    CHECK(repl.quit());
}

TEST_CASE("e2e: what a plain line asks waits for the user, however long", "[e2e]") {
    ScriptedModel model{kModel};
    model.main(
        {{Call{"t1", "ask", R"({"questions":[{"q":"Which one?","options":["left","right"]}]})"}},
         {Say{"WENT-ON"}}});
    Repl repl{model};
    repl.world().set("LOL_TEST_PICKS_S=1");
    repl.start();
    repl.type("make it");
    REQUIRE(repl.shows("Which one?"));
    // Longer than the picks of a run would wait; so is the next one.
    CHECK_FALSE(repl.reads_until(1500ms, [&] { return repl.asked().size() > 1; }));
    CHECK_FALSE(repl.out().contains("defaults in"));
    CHECK_FALSE(repl.out().contains("accepting in"));
    CHECK_FALSE(repl.out().contains("Esc pauses")); // it stops a plain line
    repl.press("\x1b[C");                           // →
    CHECK_FALSE(repl.reads_until(1500ms, [&] { return repl.asked().size() > 1; }));
    CHECK_FALSE(repl.out().contains("accepting in"));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with("1. Which one?: right (chosen by the user)") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a plain line that loads /feature's prompt is a run after a summary, too", "[e2e]") {
    ScriptedModel model{kModel};
    const std::string skill = GENERATE("feature", "planx", "verify");
    INFO(skill);
    model.main({{Call{"t0", "skill", std::format(R"({{"name":"{} THE-REST"}})", skill)}},
                {Say{report("DONE-AFTER-IT")}},
                {Say{report("DONE-AFTER-IT")}}});
    model.cached(900'000); // past every threshold: main compacts before its second request
    Repl repl{model};
    repl.start();
    repl.type("like /" + skill + ": THE-LINE");
    REQUIRE(repl.done());
    std::string after;
    for (const auto& body : repl.asked()) {
        if (body.contains("Summary of the session so far") &&
            !body.contains("Summarise this session")) {
            after = body;
        }
    }
    INFO(after);
    REQUIRE_FALSE(after.empty());
    const auto summary = after.find("Summary of the session so far");
    const bool run = skill != "verify";
    CHECK((after.find(kStillGoal, summary) != std::string::npos) == run);
    CHECK((after.find("The user's last message, word for word:", summary) != std::string::npos) ==
          !run);
    // The rules are those of a run to done: a plan ends with its plan.
    CHECK((after.find("## Until it is done", summary) != std::string::npos) ==
          (skill == "feature"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: under a plain line stands no word of what is not committed or not pushed",
          "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "write", R"({"path":"new.txt","content":"x"})"}},
                {Call{"t1",
                      "bash",
                      R"({"command":"echo x > two.txt; git add two.txt; git commit -qm two"})"}},
                {Say{report("MADE")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    REQUIRE(repl.repo().git({"init", "-q", "--bare", "../origin.git"}));
    REQUIRE(repl.repo().git({"remote", "add", "origin", "../origin.git"}));
    REQUIRE(repl.repo().git({"push", "-qu", "origin", "HEAD"}));
    const bool goal = GENERATE(true, false);
    repl.start();
    repl.type(goal ? "/goal make both" : "make both");
    REQUIRE(repl.done());
    CHECK(repl.shows("changed   new.txt")); // told of both
    CHECK(repl.out().contains("Changed, not committed: new.txt") == goal);
    CHECK(repl.out().contains("Committed, not pushed: ") == goal);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a name in a line of lol's own comes out as it is", "[e2e]") {
    // `Changed, not committed: init.py, pkg/main.py.`: the line goes through markdown, as main's
    // text does.
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "write", R"({"path":"__init__.py","content":"x = 1\n"})"},
                 Call{"t1", "write", R"({"path":"pkg/__main__.py","content":"x = 1\n"})"}},
                {Say{report("MADE")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start();
    repl.type("/goal make both");
    REQUIRE(repl.done());
    INFO(repl.rows());
    const auto rows = repl.rows();
    constexpr std::string_view kLine = "Changed, not committed: __init__.py, pkg/__main__.py.";
    CHECK(rows.contains(kLine));
    CHECK(rows.find("not committed") == rows.rfind("not committed")); // once
    CHECK(repl.quit());
}

TEST_CASE("e2e: where nothing renders markdown a name has no marks around it", "[e2e]") {
    // `Changed, not committed: `__init__.py`.` in a pipe: a script that takes the names from there
    // took the backticks with them.
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "write", R"({"path":"__init__.py","content":"x = 1\n"})"},
                 Call{"t1", "write", R"({"path":"pkg/__main__.py","content":"x = 1\n"})"}},
                {Say{report("MADE")}}});
    model.judge({ScriptedModel::met()});
    const auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    LolWorld world{(*provider)->base_url()};
    const auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const TempDir link{"link"};
    world.set("LOL_LINK=" + link.path().string());
    constexpr std::string_view kLine = "\nChanged, not committed: __init__.py, pkg/__main__.py.";
    const bool json = GENERATE(false, true);
    CAPTURE(json);
    const auto ran = world.run(repo->root(),
                               json ? std::vector<std::string>{"-p", "--json", "make both"}
                                    : std::vector<std::string>{"-p", "make both"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    if (!json) {
        CHECK(ran->out.contains(kLine));
    }
    // The last event of a kind, main's.
    const auto last = [](std::istream&& events, std::string_view kind, const char* field) {
        std::string found;
        for (std::string line; std::getline(events, line);) {
            const auto event = boost::json::parse(line).as_object();
            if (event.at("t").as_string() == kind) {
                found = event.at(field).as_string();
            }
        }
        return found;
    };
    if (json) {
        CHECK(last(std::istringstream{ran->out}, "text", "delta").contains(kLine));
        CHECK(last(std::istringstream{ran->out}, "done", "report").contains(kLine));
    }
    // The page that reads the link renders both, and shows what is the same once.
    constexpr std::string_view kMarked =
        "\nChanged, not committed: `__init__.py`, `pkg/__main__.py`.";
    const auto page = link.path() / "events.jsonl";
    CHECK(last(std::ifstream{page}, "text", "delta").contains(kMarked));
    CHECK(last(std::ifstream{page}, "done", "report").contains(kMarked));
}

TEST_CASE("e2e: a run that is taken up again has its rules once", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", R"({"command":"true"})"}},
                {Call{"t1", "bash", gate.bash()}},
                {Say{report("DONE")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start({"/goal THE-WORK"});
    REQUIRE(repl.reaches(here));
    repl.kill();
    std::filesystem::remove(here.reached());
    repl.start({"-c"}); // it goes on by itself
    REQUIRE(repl.reaches(here));
    here.open();
    REQUIRE(repl.done());
    std::string last;
    for (const auto& body : repl.asked()) {
        last = body.contains(kJudge) ? last : body;
    }
    CHECK(last.contains("lol was closed before this run was done"));
    REQUIRE(last.contains("## Until it is done"));
    CHECK(last.find("## Until it is done") == last.rfind("## Until it is done"));
    CHECK(repl.quit());
}
