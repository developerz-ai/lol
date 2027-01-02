#include "lol/agent/ask.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/agent/run.hpp"

#include "support/agent_fakes.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
using namespace std::chrono_literals;

constexpr std::string_view kJudgePrompt =
    "GOAL={{goal}}\nITEMS={{done_when}}\nEVIDENCE={{evidence}}";

constexpr std::string_view kReport =
    "Done.\nChanged: a.cpp\nVerified: make test → 0\nDeferred: none\nNext: nothing";

std::string verdict(bool met, std::vector<std::string> gaps = {}, bool progress = true) {
    boost::json::array g(gaps.begin(), gaps.end());
    return boost::json::serialize(boost::json::object{
        {"verdict", met ? "met" : "not_met"}, {"gaps", g}, {"progress", progress}});
}

struct Rig {
    FakeProvider model;
    FakeProvider judge_model;
    FakeTools tools;
    FakeShell shell;
    RecordingObserver observer;
    TempDir dir;
    CommandLog commands;
    PrLedger ledger;
    Goal goal;
    Report report{};
    std::function<const lol::config::Scrubber*()> scrubber{};
    std::string item = "a killed import resumes"; // of land()
    std::string gate = "bin/check";               // of the PRs it merges
    std::function<std::string()> strongest{};
    std::function<std::vector<std::string>()> running{};
    std::function<bool()> user_waits{};
    std::function<asio::awaitable<std::string>()> loosened{};
    std::function<asio::awaitable<std::string>()> hosts{};
    std::function<asio::awaitable<std::string>()> data{};
    std::vector<CheckFact> checks{};
    std::vector<std::string> models_after{};
    Messages history_after{};
    std::shared_ptr<Mailbox> inbox = std::make_shared<Mailbox>();
    std::function<std::chrono::steady_clock::time_point()> now{};
    std::chrono::milliseconds judge_backoff = 1ms;
    std::chrono::milliseconds quiet_wait = AgentSpec{}.quiet_wait;

    explicit Rig(std::string text = "make the tests pass") : goal(std::move(text)) {
        shell.on("git diff --numstat", 0, "");
        shell.on("git diff --cached --raw", 0, "");
        shell.on("git status --porcelain", 0, "");
        shell.on("command -v gh", 127, "");
        tools.add("bash", [](const auto& c, const auto&) {
            return ok(c,
                      std::format("exit=0 (1 ms)\n{}",
                                  std::string_view(c.args.at("command").as_string())));
        });
    }

    Services services() {
        Services all{model,
                     tools,
                     observer,
                     dir.path(),
                     dir.path() / "tmp/lol",
                     inbox,
                     &commands,
                     nullptr,
                     [this] { return goal.pins(); }};
        all.scrubber = scrubber;
        return all;
    }
};

asio::awaitable<std::vector<CheckFact>> known(std::vector<CheckFact> checks) {
    co_return checks;
}

RunResult drive_rig(Rig& rig, std::string prompt) {
    return run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::string p) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            spec.waits_for_commands = false;
            spec.quiet_wait = r.quiet_wait;
            auto services = r.services();
            services.now = r.now;
            Agent agent(ex2, spec, services);
            Judge judge(r.judge_model,
                        "judge-model",
                        std::string(kJudgePrompt),
                        [&r](std::string_view text) {
                            return lol::config::scrubbed(text, r.scrubber ? r.scrubber() : nullptr);
                        });
            EvidenceCollector ev(r.shell, r.dir.path(), "abc123");
            ev.use_ledger(&r.ledger);
            Judging judging{judge, ev, r.commands, &r.report};
            judging.judge_backoff = r.judge_backoff;
            judging.end_wait = 5ms;
            if (r.now) {
                judging.now = r.now;
            }
            judging.strongest = r.strongest;
            judging.running = r.running;
            judging.user_waits = r.user_waits;
            judging.change = [&r]() -> asio::awaitable<lol::agent::JudgedChange> {
                lol::agent::JudgedChange told;
                if (r.loosened) {
                    told.loosened = co_await r.loosened();
                }
                if (r.hosts) {
                    told.hosts = co_await r.hosts();
                }
                co_return told;
            };
            judging.data = r.data;
            judging.checks = [&r] { return known(r.checks); };
            auto result = co_await drive(agent, r.goal, std::move(p), &judging, r.observer);
            r.models_after = agent.spec().models;
            r.history_after = agent.history();
            co_return result;
        }(ex, rig, std::move(prompt));
    });
}

Message cut(Message m) {
    m.stop = lol::provider::StopReason::max_tokens;
    return m;
}

} // namespace

TEST_CASE("run: a cut judge reply is asked again and never fails the run", "[agent][run]") {
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(cut(say(R"({"verdict": "me)")));
    rig.judge_model.push(FakeProvider::Reply(std::unexpected(fake_error(503, "overloaded"))));
    rig.judge_model.push(say(verdict(true)));
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::met);
    CHECK(rig.judge_model.requests().size() == 3);
}

TEST_CASE("run: a judge cut at its limit is asked again without thinking and with more room",
          "[agent][run]") {
    // Seen on a cheap model that reasons: 8192 tokens of thinking, no verdict, and the same request
    // again and again, a minute each, after the work was done.
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    std::size_t calls_to_judge = 0;
    SECTION("the second one gets through, and the next round starts from there") {
        rig.judge_model.push(cut(say("")));
        rig.judge_model.push(say(verdict(false, {"docs"})));
        rig.judge_model.push(say(verdict(true)));
        rig.model.push(say(std::string(kReport) + "\nDocs: a.md"));
        calls_to_judge = 3;
        CHECK(drive_rig(rig, "go").status == RunResult::Status::met);
    }
    SECTION("one that is always cut is asked three times, and the work stands") {
        rig.judge_model.respond([](const auto&) { return FakeProvider::Reply(cut(say(""))); });
        calls_to_judge = kJudgeCuts;
        const auto result = drive_rig(rig, "go");
        CHECK(result.status == RunResult::Status::deferred);
        CHECK(result.report.starts_with(kReport));
    }
    const auto asked = rig.judge_model.requests();
    REQUIRE(asked.size() == calls_to_judge);
    CHECK(asked[0].max_tokens == 16'384);
    CHECK_FALSE(asked[0].reasoning_chosen);
    CHECK(asked[1].max_tokens == 32'768);
    CHECK(asked[2].reasoning_chosen);
    CHECK(asked[2].reasoning == lol::provider::Reasoning::off);
}

TEST_CASE("run: a round that only answers a gap adds to the report, never replaces it",
          "[agent][run]") {
    Rig rig;
    const std::string later = "err.txt 09:12, out.txt 09:12";
    rig.model.push(say(std::string(kReport)));
    rig.model.push(calls({call("b1", "bash", {{"command", "stat err.txt out.txt"}})}));
    rig.model.push(say(later));
    rig.judge_model.push(say(verdict(false, {"verify err.txt was not modified"})));
    SECTION("the judge is satisfied, having read both") {
        rig.judge_model.push(say(verdict(true)));
        const auto result = drive_rig(rig, "go");
        CHECK(result.status == RunResult::Status::met);
        CHECK(result.report == std::format("{}\n\nSince then:\n{}", kReport, later));
        const auto asked = last_text(rig.judge_model.requests()[1]);
        CHECK(asked.contains("> Changed: a.cpp"));
        CHECK(asked.contains("> " + later));
        CHECK(last_text(rig.model.requests()[1]).contains("Your last report is kept"));
    }
    SECTION("nor does a run that is deferred lose it") {
        rig.judge_model.respond([](const auto&) { return FakeProvider::Reply(say("hm")); });
        const auto result = drive_rig(rig, "go");
        CHECK(result.status == RunResult::Status::deferred);
        CHECK(result.report.starts_with(kReport));
        CHECK(result.report.contains(later));
    }
}

TEST_CASE("run: the user gets the report that was accepted, and nobody writes it anew",
          "[agent][run]") {
    // Seen: after the yes the agent wrote the whole report once more, and nobody read that one. It
    // said "never the real database", one paragraph above the row it had written into it.
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(verdict(false, {"NaN"})));
    rig.judge_model.push(say(verdict(true)));
    std::string later;
    std::string delivered;
    SECTION("the whole of it again takes the place of the older one") {
        later = "NaN is refused, too.\nChanged: a.cpp, b.cpp\nVerified: make test → 0\n"
                "Deferred: none";
        delivered = later;
    }
    SECTION("one about the round alone stands above it") {
        later = "Refuses NaN.\nChanged: b.cpp\nVerified: make test → 0";
        delivered = std::format("{}\n\nReported before that:\n{}", later, kReport);
    }
    SECTION("a word about the gap stands below it") {
        later = "NaN was refused already: see a.cpp:12.";
        delivered = std::format("{}\n\nSince then:\n{}", kReport, later);
    }
    rig.model.push(say(std::string(later)));
    rig.model.push(say("never asked for"));
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::met);
    CHECK(result.report == lol::agent::with_all_sections(delivered));
    const auto asked = rig.model.requests();
    REQUIRE(asked.size() == 2);
    CHECK(last_text(asked[1]).contains("If the work changed, end with the whole report again"));
    REQUIRE(rig.judge_model.requests().size() == 2);
    for (const auto line : std::views::split(delivered, '\n')) { // the judge read all of it
        CHECK(last_text(rig.judge_model.requests()[1]).contains(std::string_view(line)));
    }
}

TEST_CASE("run: what only an earlier report deferred is told to the user, and not to the judge",
          "[agent][run][judge]") {
    // Seen: the judge took lol's line for a claim of the agent, who could not take it out, and a
    // finished run ended as `Not proven`.
    const std::string first = "Notes export as CSV.\nChanged: a.cpp\nVerified: make test → 0\n"
                              "Deferred: macOS builds · no runner";
    const std::string last = "Notes export as CSV, and fast.\nChanged: a.cpp\n"
                             "Verified: make test → 0\nDeferred: none";
    Rig rig;
    SECTION("a round before") {
        rig.model.push(say(std::string(first)));
        rig.judge_model.push(say(verdict(false, {"it is slow"})));
    }
    SECTION("in the same turn, beside a call") {
        rig.model.push(calls({call("p", "bash", {{"command", "git push"}})}, std::string(first)));
    }
    rig.model.push(say(std::string(last)));
    rig.judge_model.push(say(verdict(true)));
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::met);
    CHECK(result.report ==
          last + "\n\nDeferred in an earlier report of this run; lol cannot tell whether it was "
                 "done since: macOS builds · no runner");
    const auto read = last_text(rig.judge_model.requests().back());
    CHECK(read.contains("> Deferred: none"));
    CHECK_FALSE(read.contains("lol cannot tell"));
}

TEST_CASE("run: stopped by hand, it leaves the last whole report and not the older ones",
          "[agent][run]") {
    // Seen: four reports, 75 lines, the first of which said that the old routes were gone, and the
    // second that they were back.
    Rig rig;
    Agent* running = nullptr;
    rig.model.respond([&, asked = 0](const auto&) mutable {
        ++asked;
        if (asked == 4) {
            running->cancel();
        }
        return FakeProvider::Reply(
            say(std::format("State {}.\nChanged: a.cpp, part {}\nVerified: make test → 0\n"
                            "Deferred: none",
                            asked,
                            asked)));
    });
    rig.judge_model.respond([&, judged = 0](const auto&) mutable {
        ++judged;
        rig.ledger.upsert({.number = judged, .state = "open"}); // each round got somewhere
        return FakeProvider::Reply(say(verdict(false, {std::format("gap {}", judged)})));
    });
    const auto result = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Agent*& out) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            spec.waits_for_commands = false;
            Agent agent(ex2, spec, r.services());
            out = &agent;
            Judge judge(r.judge_model, "judge-model", std::string(kJudgePrompt));
            EvidenceCollector ev(r.shell, r.dir.path(), "abc123");
            ev.use_ledger(&r.ledger);
            Judging judging{judge, ev, r.commands};
            co_return co_await drive(agent, r.goal, "go", &judging, r.observer);
        }(ex, rig, running);
    });
    CHECK(result.status == RunResult::Status::cancelled);
    CHECK(result.report.starts_with("State 3.\n"));
    CHECK_FALSE(result.report.contains("State 1."));
    CHECK_FALSE(result.report.contains("State 2."));
}

TEST_CASE("run: a report from before a wait gives way to the one after it", "[agent][run]") {
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    const std::string whole = "The suite had failed; mended.\nChanged: a.cpp, b.cpp\n"
                              "Verified: make test → 0\nDeferred: none";
    rig.model.push(say(std::string(whole)));
    int judged = 0;
    rig.judge_model.respond([&](const auto&) {
        if (++judged == 1) { // waits for the suite; the work goes on meanwhile
            rig.inbox->post({"worker", "the suite ended: exit 1"});
            return FakeProvider::Reply(
                say(R"({"verdict":"not_met","gaps":["the suite runs"],"wait":true})"));
        }
        return FakeProvider::Reply(say(verdict(true)));
    });
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::met);
    CHECK(judged == 2);
    CHECK(result.report == whole);
}

TEST_CASE("run: an item that is only slow is told so, and not that the round got nowhere",
          "[agent][run][ladder]") {
    // Seen twice in one run: "the last round made no progress. Change approach", after a round
    // that had mended all three gaps and committed.
    Rig rig;
    std::chrono::steady_clock::time_point clock{};
    rig.now = [&clock] { return clock; };
    rig.tools.add("work", [&clock](const auto& c, const auto&) {
        clock += c.args.at("minutes").as_int64() * 60s;
        return ok(c, "done");
    });
    const auto round = [&rig](int minutes, std::string said) {
        rig.model.push(calls({call(std::format("w{}", minutes), "work", {{"minutes", minutes}})}));
        rig.model.push(say(std::move(said)));
    };
    round(2, std::string(kReport));
    round(30, "Mended two of three.");
    round(1, "And the third.");
    rig.judge_model.push(say(R"({"verdict":"not_met","gaps":["c"],"progress":true,
        "proved":[{"item":"a","call":1},{"item":"b","call":1}]})"));
    rig.judge_model.push(say(verdict(false, {"the third"}, true)));
    rig.judge_model.push(say(verdict(true)));
    CHECK(drive_rig(rig, "go").status == RunResult::Status::met);
    const auto turn = last_text(rig.model.requests()[4]);
    INFO(turn);
    CHECK(turn.contains("- the third"));
    CHECK(turn.contains("What is open has taken 30x the median wall time of the 2 items closed"));
    CHECK_FALSE(turn.contains("no progress"));
    CHECK_FALSE(turn.contains("Escalation"));
}

TEST_CASE("run: a gap that comes back in other words, with nothing done about it, climbs at once",
          "[agent][run][ladder]") {
    // Seen: two tests that contradict each other. The agent proved it every round, and the judge
    // asked eleven times.
    Rig rig;
    int runs = 0;
    rig.model.respond([&runs](const auto& req) { // a new run of the tests each round, no change
        return FakeProvider::Reply(
            req.messages.back().role == lol::provider::Role::user
                ? calls({call(std::format("t{}", ++runs),
                              "bash",
                              {{"command", std::format("make test # {}", runs)}})})
                : say(std::string(kReport) + " No fee can be 59 and 61."));
    });
    int judged = 0;
    rig.judge_model.respond([&judged](const auto&) {
        return FakeProvider::Reply(say(
            verdict(false,
                    {++judged % 2 == 0
                         ? "put back the original test_fee expectation and fix fee() to meet it"
                         : "put the original test_fee expectation back, then fix fee() to meet it"},
                    true)));
    });
    const auto result = drive_rig(rig, "tests are red, fix them");
    CHECK(result.status == RunResult::Status::deferred);
    CHECK(judged <= 6);
    std::vector<std::string> told;
    for (const auto& req : rig.model.requests()) {
        if (last_text(req).starts_with("Not done yet")) {
            told.push_back(last_text(req));
        }
    }
    REQUIRE(told.size() >= 2);
    CHECK_FALSE(told[0].contains("put the choice to them with `ask`"));
    CHECK(told[1].contains("put the choice to them with `ask`"));
    CHECK(told[1].contains("rung 1"));
}

TEST_CASE("run: who is asked and when the judge has the work is told as it happens",
          "[agent][run]") {
    Rig rig;
    rig.model.respond([](const auto&) { return FakeProvider::Reply(say(std::string(kReport))); });
    rig.judge_model.push(say(verdict(false, {"no test"})));
    rig.judge_model.push(say(verdict(true)));
    (void)drive_rig(rig, "go");
    std::vector<std::string> steps;
    for (const auto& event : rig.observer.events()) {
        if (event.starts_with("ask main ") || event.starts_with("judg")) {
            steps.push_back(event.starts_with("ask") ? "ask" : event);
        }
    }
    CHECK(steps == std::vector<std::string>{
                       "ask", "judging", "judge not_met", "ask", "judging", "judge met"});
}

TEST_CASE("run: a line typed while the judge reads makes one more round, and is judged",
          "[agent][run][judge]") {
    // Failure first: the run ended with that verdict, and nobody had read the line.
    Rig rig;
    bool types = true;
    std::size_t rounds = 1;
    SECTION("the run is all there is (lol -p)") {
        rig.user_waits = [&rig] { return rig.inbox->user_waits(); };
        rounds = 2;
    }
    SECTION("at the prompt it is the next message") {
    }
    SECTION("nobody typed") {
        rig.user_waits = [&rig] { return rig.inbox->user_waits(); };
        types = false;
    }
    rig.model.push(say(std::string(kReport)));
    rig.model.push(say("The docs, too.\n" + std::string(kReport)));
    rig.judge_model.respond([&rig, typed = !types](const auto&) mutable {
        if (!std::exchange(typed, true)) {
            rig.inbox->post({.from = "user", .text = "and write the docs"});
        }
        return FakeProvider::Reply(say(verdict(true)));
    });
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::met);
    REQUIRE(rig.model.requests().size() == rounds);
    const auto judged = rig.judge_model.requests();
    REQUIRE(judged.size() == rounds);
    CHECK_FALSE(last_text(judged.front()).contains("and write the docs"));
    CHECK(result.verdicts.size() == 1); // the first one is of a goal that has grown since
    CHECK(rig.inbox->user_waits() == (types && rounds == 1));
    if (rounds == 2) {
        CHECK(last_text(rig.model.requests().back()).contains("and write the docs"));
        CHECK(last_text(rig.model.requests().back()).contains("it belongs to the goal"));
        CHECK(last_text(judged.back()).contains("and write the docs"));
        CHECK(result.report.starts_with("The docs, too."));
    }
}

TEST_CASE("run: a met run ends after what it merged, whatever its last words were",
          "[agent][run][judge]") {
    // Failure first: "all done" is no report with sections, and `lol -p` ended amid the deploy.
    using lol::tools::Reminders;
    Rig rig;
    rig.tools.news = std::make_shared<Reminders>();
    std::shared_ptr<void> deploy;
    int turns = 0;
    bool merges = true;
    bool red = false;
    auto most = 500ms;
    std::vector<std::string> notices;
    SECTION("it turns the base red: the run's own work, and judged again") {
        red = true;
    }
    SECTION("it says nothing for as long as a run waits, and the user is told of the wait") {
        rig.quiet_wait = 0ms;
        notices = {"waiting for the deploy, 1 min at most"};
    }
    SECTION("a short wait is not worth a word, nor a verdict that something still runs") {
        most = 50ms;
    }
    SECTION("nothing was merged: other news is the next message's") {
        merges = false;
        red = true;
    }
    rig.model.respond([&](const auto&) {
        const bool first = ++turns == 1;
        if (first && merges) {
            deploy = Reminders::expect_merged(
                rig.tools.news,
                {.what = "the deploy", .until = std::chrono::steady_clock::now() + most});
        }
        return FakeProvider::Reply(say(first ? "Merged #9, all done." : std::string(kReport)));
    });
    rig.judge_model.respond([&](const auto&) {
        if (std::exchange(red, false)) {
            rig.tools.news->push("the deploy failed");
            deploy.reset();
        }
        return FakeProvider::Reply(say(verdict(true)));
    });
    const auto result = drive_rig(rig, "land it");
    CHECK(result.status == RunResult::Status::met);
    CHECK(result.verdicts.size() == 1);
    const auto asked = rig.model.requests();
    if (!merges) {
        CHECK(asked.size() == 1);
        CHECK(rig.tools.news->drain() == std::vector<std::string>{"the deploy failed"});
        CHECK(rig.observer.notices.empty());
    } else if (deploy) {
        CHECK(asked.size() == 1);
        CHECK(rig.observer.notices == notices);
        CHECK(rig.observer.saw("judge not_met") == !notices.empty());
    } else {
        REQUIRE(asked.size() == 2);
        CHECK(last_text(asked.back()).contains("the deploy failed"));
        CHECK(rig.judge_model.requests().size() == 2);
    }
}

TEST_CASE("run: the judge is told what it sent back before", "[agent][run][judge]") {
    Rig rig;
    rig.model.respond([](const auto&) { return FakeProvider::Reply(say(std::string(kReport))); });
    rig.judge_model.push(say(verdict(false, {"a test that shows the refund is negative"})));
    rig.judge_model.push(say(verdict(true)));
    (void)drive_rig(rig, "add refunds");
    const auto asked = rig.judge_model.requests();
    REQUIRE(asked.size() == 2);
    CHECK_FALSE(last_text(asked[0]).contains("sent back before"));
    CHECK(last_text(asked[1]).contains(
        "Gaps you sent back before in this run (the agent worked on them since):\n"
        "- round 1: a test that shows the refund is negative\n"));
}

TEST_CASE("run: beside gaps that say what owes them, the others go", "[agent][run][judge]") {
    const auto sent = [](std::vector<std::string> gaps) {
        Rig rig;
        rig.goal.set_done_when({"the total is right", "docs"});
        rig.model.respond(
            [](const auto&) { return FakeProvider::Reply(say(std::string(kReport))); });
        rig.judge_model.push(say(verdict(false, std::move(gaps))));
        rig.judge_model.push(say(verdict(true)));
        (void)drive_rig(rig, "go");
        return last_text(rig.model.requests()[1]);
    };
    const std::string item = "item 2: write docs/refunds.md";
    const std::string quote = "\"Make  the tests PASS\": run make test";
    const auto kept = sent({item, "item 3: more", "reject NaN too", "\"add auth\": x", quote});
    CHECK(kept.contains(std::format("Gaps:\n- {}\n- {}\nContinue.", item, quote)));
    // A judge that does not know the form may still be right.
    CHECK(sent({"reject NaN too"}).contains("- reject NaN too"));
}

TEST_CASE("run: a gap that quotes the goal as the judge was shown it is owed",
          "[agent][run][judge]") {
    // The judge reads a mark where the user wrote the header of a private key, and quotes that.
    const auto prompt = std::format("refuse a file with only {} in it", kPemBegin);
    Rig rig(prompt);
    rig.goal.set_done_when({"docs"});
    rig.model.respond([](const auto&) { return FakeProvider::Reply(say(std::string(kReport))); });
    const std::string quote =
        R"("refuse a file with only «the header of a private key» in it": it loads)";
    rig.judge_model.push(say(verdict(false, {"item 1: write them", quote, "reject NaN too"})));
    rig.judge_model.push(say(verdict(true)));
    (void)drive_rig(rig, prompt);
    CHECK(last_text(rig.judge_model.requests().at(0))
              .contains("refuse a file with only «the header of a private key» in it"));
    const auto told = last_text(rig.model.requests().at(1));
    INFO(told);
    CHECK(told.contains("item 1: write them"));
    CHECK(told.contains(quote));
    CHECK_FALSE(told.contains("reject NaN too"));
}

TEST_CASE("run: a judge is waited for when its provider is down, not when it talks nonsense",
          "[agent][run]") {
    // Seen: 30 s of pauses between five answers that came at once and held no verdict.
    Rig rig;
    rig.judge_backoff = 1h;
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.respond(
        [](const auto&) { return FakeProvider::Reply(say("no verdict in here")); });
    CHECK(drive_rig(rig, "go").status == RunResult::Status::deferred);
    CHECK(rig.judge_model.requests().size() == kJudgeTries);

    Rig down;
    down.judge_backoff = 30ms;
    down.model.push(say(std::string(kReport)));
    down.judge_model.push(FakeProvider::Reply(std::unexpected(fake_error(503, "overloaded"))));
    down.judge_model.push(say(verdict(true)));
    const auto start = std::chrono::steady_clock::now();
    CHECK(drive_rig(down, "go").status == RunResult::Status::met);
    CHECK(std::chrono::steady_clock::now() - start >= 30ms);
}

TEST_CASE("run: a judge whose provider breaks on what it is shown is asked on, once",
          "[agent][run]") {
    // Seen: five rounds of tries for the same request. The run ends without a verdict, so the
    // judge's request is asked on as main's last one is: once, for as long as the hub takes.
    Rig rig;
    rig.judge_backoff = 1h;
    rig.model.push(say(std::string(kReport)));
    std::vector<bool> asked_on;
    const bool gets_well = GENERATE(true, false);
    rig.judge_model.respond([&](const auto& req) -> FakeProvider::Reply {
        asked_on.push_back(req.ask_on);
        if (gets_well && req.ask_on) {
            return say(verdict(true));
        }
        auto error = fake_error(500, "Internal error");
        error.only_this = true;
        return std::unexpected(std::move(error));
    });
    const auto result = drive_rig(rig, "go");
    CHECK(asked_on == std::vector<bool>{false, true});
    if (gets_well) {
        CHECK(result.status == RunResult::Status::met);
        return;
    }
    CHECK(result.status == RunResult::Status::deferred);
    CHECK(result.report.starts_with(kReport));
    CHECK(result.report.contains("it answers other requests"));
    CHECK(result.cause == Failure::Cause::other); // no person can change that
}

TEST_CASE("run: a judge that only a person can bring back is asked once, and the run says so",
          "[agent][run]") {
    // Failure first: five tries over a certificate, then a deferred run that did not say that a
    // person has to act, for this and for a refused key: it was over, and nothing went on with it.
    const auto [why, cause] = GENERATE(table<lol::provider::Error, Failure::Cause>(
        {{{.kind = lol::provider::ErrorKind::trust, .message = "denied", .fix = "allow it"},
          Failure::Cause::machine},
         {fake_error(401, "key revoked"), Failure::Cause::human}}));
    CAPTURE(lol::provider::describe(why));
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.respond(
        [&why](const auto&) -> FakeProvider::Reply { return std::unexpected(why); });
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::deferred);
    CHECK(rig.judge_model.requests().size() == 1);
    CHECK(result.cause == cause);
    CHECK(result.why == "judge call failed: " + lol::provider::describe(why));
    CHECK(result.report.starts_with(kReport));
    CHECK(result.report.contains(result.why));
    CHECK(result.report.contains("put right"));
}

TEST_CASE("run: a judge that never answers defers the run, its work kept", "[agent][run]") {
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.respond([](const auto&) { return FakeProvider::Reply(say("looks fine")); });
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::deferred);
    CHECK(rig.judge_model.requests().size() == kJudgeTries);
    CHECK(result.report.starts_with(kReport));
    CHECK(result.report.contains("Deferred: the judge gave no verdict (no JSON object"));
    CHECK(result.cause == Failure::Cause::other);  // it is over: exit 1, and nothing goes on
    CHECK_FALSE(result.report.contains("lol -c")); // that may go on with another run
}

TEST_CASE("run: a provider that fails in the round after the report leaves the report",
          "[agent][run]") {
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    rig.model.push(FakeProvider::Reply(std::unexpected(fake_error(400, "no such model"))));
    rig.judge_model.push(say(verdict(false, {"docs"})));
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::failed);
    CHECK(result.report.starts_with("provider error: 400"));
    CHECK(result.report.ends_with(std::format("Reported before that:\n{}", kReport)));
}

TEST_CASE("run: a report beside a last call outlives the provider that fails after it",
          "[agent][run]") {
    Rig rig;
    rig.model.push(calls({call("p", "bash", {{"command", "git push"}})}, std::string(kReport)));
    rig.model.push(FakeProvider::Reply(std::unexpected(fake_error(402, "no credit"))));
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::failed);
    CHECK(result.report.starts_with("provider error: 402"));
    // Failure first: the user read of the credit, and not that the work was done.
    CHECK(result.report.ends_with(std::format("Reported before that:\n{}", kReport)));
}

TEST_CASE("run: a report beside a last call outlives a stop for steps that ran nothing",
          "[agent][run]") {
    Rig rig;
    rig.model.push(calls({call("p", "bash", {{"command", "git push"}})}, std::string(kReport)));
    for (int i = 0; i < 20; ++i) { // the same call again and again: refused, and nothing runs
        rig.model.push(calls({call(std::format("l{}", i), "bash", {{"command", "git log"}})}));
    }
    SECTION("nobody judges: the run ends there") {
        const auto result = run_async([&](auto ex) {
            return [](auto ex2, Rig& r) -> asio::awaitable<RunResult> {
                AgentSpec spec;
                spec.models = {"main-model"};
                Agent agent(ex2, spec, r.services());
                co_return co_await drive(agent, r.goal, "go", nullptr, r.observer);
            }(ex, rig);
        });
        CHECK(result.status == RunResult::Status::failed);
        CHECK(result.report.starts_with("stopped: no call ran"));
        CHECK(result.report.ends_with(std::format("Reported before that:\n{}", kReport)));
    }
    SECTION("the judge reads the report, not the stop") {
        rig.judge_model.push(say(verdict(true)));
        const auto result = drive_rig(rig, "go");
        CHECK(result.status == RunResult::Status::met);
        CHECK(result.report == kReport);
    }
}

TEST_CASE("run: what the judge asked for and nobody owes is named under the report",
          "[agent][run]") {
    Rig rig;
    rig.goal.set_done_when({"it opens on a phone"});
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(R"({"items": [{"item": 1, "asked": "", "call": 0}],
        "gaps": ["item 1: nobody opened it on a phone"], "verdict": "not_met", "progress": true})"));
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::met);
    CHECK(result.report == std::format("{}\n\nLeft open: nobody opened it on a phone", kReport));
}

TEST_CASE("run: what any round let go is named, by words the user can read", "[agent][run]") {
    Rig rig;
    // Failure first: the whole item stood there, `npm test passes` too, of which one part was open;
    // and an item that comes up in two rounds is one line.
    rig.goal.set_done_when({"npm test passes, and it opens on a phone", "it adds"});
    rig.model.respond([](const auto&) { return FakeProvider::Reply(say(std::string(kReport))); });
    rig.judge_model.respond([judged = 0](const auto&) mutable {
        const std::string_view open =
            ++judged == 1
                ? R"j("item 1: nobody opened it on a phone (#31)", "item 2: 2 and 2 is 5")j"
                : R"j("\"it opens on a phone\": nobody has opened it on a phone")j";
        return FakeProvider::Reply(
            say(std::format(R"({{"items": [{{"item": 1, "asked": "", "call": 0}}],
                "gaps": [{}], "verdict": "not_met", "progress": true}})",
                            open)));
    });
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::met);
    CHECK(result.report == std::format("{}\n\nLeft open: nobody opened it on a phone", kReport));
    CHECK(left_open({{.what = "the report: the calls (#31, #32) and #7 prove less"}}) ==
          "\n\nLeft open: the report: the calls and prove less");
}

TEST_CASE("run: what a later round proves is not left open under the report", "[agent][run]") {
    // Seen: the suite ran, 27 of 27, and below the report that says so stood that it had not.
    Rig rig;
    rig.goal.set_done_when({"npm test passes", "it adds"});
    rig.model.respond([](const auto&) { return FakeProvider::Reply(say(std::string(kReport))); });
    rig.judge_model.push(say(R"({"items": [{"item": 1, "asked": "", "call": 0}],
        "gaps": ["item 1: npm test never ran", "item 2: 2 and 2 is 5"], "verdict": "not_met",
        "progress": true})"));
    rig.judge_model.push(say(R"({"items": [{"item": 1, "asked": "", "call": 7}], "gaps": [],
        "verdict": "met", "progress": true})"));
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::met);
    CHECK(result.report == kReport);
}

TEST_CASE("run: a judge that waits for nothing sends nobody back with an empty list",
          "[agent][run]") {
    Rig rig;
    rig.goal.set_done_when({"it opens on a phone"});
    rig.model.respond([](const auto&) { return FakeProvider::Reply(say(std::string(kReport))); });
    rig.judge_model.respond([](const auto&) {
        return FakeProvider::Reply(say(R"({"items": [{"item": 1, "asked": "", "call": 0}],
            "gaps": ["item 1: open it"], "verdict": "not_met", "progress": true, "wait": true})"));
    });
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::met);
    CHECK(rig.model.requests().size() == 1);
}

TEST_CASE("run: an Esc after the report still delivers it", "[agent][run]") {
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    const auto result = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            spec.waits_for_commands = false;
            Agent agent(ex2, spec, r.services());
            Judge judge(r.judge_model, "judge-model", std::string(kJudgePrompt));
            EvidenceCollector ev(r.shell, r.dir.path(), "abc123");
            Judging judging{judge, ev, r.commands};
            judging.running = [&agent] { // asked right before the judge is
                agent.cancel();
                return std::vector<std::string>{};
            };
            co_return co_await drive(agent, r.goal, "go", &judging, r.observer);
        }(ex, rig);
    });
    CHECK(result.status == RunResult::Status::cancelled);
    CHECK(result.report == kReport);
}

TEST_CASE("run: the judge's reply room is clamped to the model's limits", "[agent][run]") {
    Rig rig;
    rig.judge_model.known = ModelLimits{.window = 16000, .max_output = 0, .images = std::nullopt};
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(verdict(true)));
    CHECK(drive_rig(rig, "go").status == RunResult::Status::met);
    REQUIRE(rig.judge_model.requests().size() == 1);
    CHECK(rig.judge_model.requests()[0].max_tokens == 4000);
}

TEST_CASE("run: a big change is shown by its size and the run's PRs, and needs no review",
          "[agent][run]") {
    Rig rig;
    rig.shell.on("git diff --numstat", 0, std::string("2400\t100\tsrc/big.cpp\0", 21));
    rig.ledger.upsert({.number = 12, .head_sha = "bbbbbbbbbbbb", .state = "open", .ci = "green"});
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(verdict(true)));
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::met);
    const auto first = last_text(rig.judge_model.requests()[0]);
    CHECK(first.contains("This run's PRs, as its own tools reported them:\n#12 open head="
                         "bbbbbbbbbbbb ci=green"));
    CHECK(first.contains("Size: 1 files, +2400 -100 (2500 lines changed); test files: 0 of 1"));
    CHECK_FALSE(first.contains("review"));
}

TEST_CASE("run: a proof outlives the evidence window and the log's ring", "[agent][run]") {
    Rig rig;
    rig.model.push(
        calls({call("d", "done_when", {{"items", boost::json::array{"tests pass", "docs"}}})}));
    rig.model.push(calls({call("b0", "bash", {{"command", "make test"}})}));
    rig.model.push(say(std::string(kReport)));
    std::vector<lol::provider::ToolCall> many;
    for (int i = 0; i < 450; ++i) { // past both the 80 shown and the 400 kept
        many.push_back(call(std::format("r{}", i), "bash", {{"command", std::format("ls {}", i)}}));
    }
    rig.model.push(calls(std::move(many)));
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(R"({"verdict": "not_met", "gaps": ["docs"], "progress": true,
                                "proved": [{"item": 1, "call": 2}, {"item": 9, "call": 2}]})"));
    rig.judge_model.push(say(verdict(true)));
    const auto result = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            spec.waits_for_commands = false;
            std::vector<LocalTool> local{done_when_tool(r.goal)};
            ToolSet tools(r.tools, std::move(local));
            Services s = r.services();
            Services with_tools{s.model,
                                tools,
                                s.observer,
                                s.cwd,
                                s.scratch_dir,
                                s.inbox,
                                s.commands,
                                s.compactor,
                                s.pins};
            Agent agent(ex2, spec, with_tools);
            Judge judge(r.judge_model, "judge-model", std::string(kJudgePrompt));
            EvidenceCollector ev(r.shell, r.dir.path(), "abc123");
            Judging judging{judge, ev, r.commands};
            judging.judge_backoff = 1ms;
            co_return co_await drive(agent, r.goal, "go", &judging, r.observer);
        }(ex, rig);
    });
    CHECK(result.status == RunResult::Status::met);
    const auto proofs = rig.commands.proofs();
    REQUIRE(proofs.size() == 1);
    CHECK(proofs[0].item == "tests pass");
    CHECK(proofs[0].call.seq == 2);
    CHECK(proofs[0].call.command == "make test");
    const auto second = last_text(rig.judge_model.requests()[1]);
    CHECK(second.contains("Proved earlier in this run"));
    CHECK(second.contains("- item \"tests pass\": #2 [main] make test → exit 0\n"));
    CHECK_FALSE(second.contains("- #2 [main]")); // no longer in the list itself
    CHECK(rig.commands.size() == 452);
}

namespace {

lol::provider::ToolCall runs(std::string id, std::string command) {
    return call(std::move(id), "bash", {{"command", std::move(command)}});
}

lol::provider::ToolCall merges(int pr) {
    return call(std::format("m{}", pr), "pr_write", {{"action", "merge"}, {"pr", pr}});
}

// The files that main's call `id`, the newest of `command`, ran on are as they were, in a checkout
// that has the merges, or not.
void holds(Rig& rig, std::string id, std::string command, bool has_merges = true) {
    rig.checks.push_back({.command = std::move(command),
                          .tree = CheckFact::Tree::same,
                          .top = "/shop",
                          .call = {.agent = "main", .id = std::move(id)}});
    rig.shell.on("git merge-base --is-ancestor", has_merges ? 0 : 1, "");
}

// A run that takes `steps`, one call each, and reports, before a judge that is always content:
// call `proofs[i]` (from 1) proves item i.
RunResult
land(Rig& rig, std::vector<lol::provider::ToolCall> steps, std::vector<int> proofs = {1}) {
    std::vector<std::string> items{rig.item, "the page says so"};
    items.resize(proofs.size());
    rig.goal.set_done_when(items);
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "it resumes"); });
    rig.tools.add("pr_write", [&rig](const auto& c, const auto&) {
        const auto pr = static_cast<int>(c.args.at("pr").as_int64());
        if (c.args.contains("dir") && c.args.at("dir") == "/other") { // none of this ledger's
            return ok(c,
                      std::format("PR #{} merged: merge sha fffffff (head 1a via squash)\nThis is "
                                  "about a PR of another repository: each further call about it "
                                  "takes dir: \"/other\"",
                                  pr));
        }
        rig.ledger.upsert({.number = pr,
                           .base = rig.ledger.find(pr).value_or(PrEntry{.base = "main"}).base,
                           .state = "merged",
                           .gate_cmd = rig.gate});
        return ok(c,
                  std::format("PR #{0} merged: merge sha {0:07x} (head 1a2b3c4 via squash)", pr));
    });
    for (auto& step : steps) {
        rig.model.push(calls({std::move(step)}));
    }
    rig.model.respond([](const auto&) { return FakeProvider::Reply(say(std::string(kReport))); });
    std::string proved;
    for (std::size_t i = 0; i < proofs.size(); ++i) {
        proved +=
            std::format(R"({}{{"item": {}, "call": {}}})", i == 0 ? "" : ", ", i + 1, proofs[i]);
    }
    rig.judge_model.respond([proved](const auto&) {
        return FakeProvider::Reply(say(std::format(
            R"({{"verdict": "met", "gaps": [], "progress": true, "proved": [{}]}})", proved)));
    });
    return drive_rig(rig, "imports resume");
}

} // namespace

TEST_CASE("run: a proof that is asked for again names no part of a key", "[agent][run][judge]") {
    // Failure first: the item was cut at 120 bytes, its command at 200.
    for (std::size_t at = 0; at <= kFakeKey.size(); at += 3) {
        CAPTURE(at);
        Rig rig;
        rig.scrubber = fake_keys;
        rig.item = keys_from(at, 300);
        const auto result =
            land(rig, {runs("t", "curl " + keys_from(at, 300)), merges(7), merges(9)});
        REQUIRE(result.verdicts.size() == 2);
        REQUIRE(result.verdicts[0].gaps.size() == 1);
        const auto& gap = result.verdicts[0].gaps[0];
        CHECK(gap.starts_with("These proofs are older than the last merge (#9): "));
        CHECK(gap.contains(": `curl "));
        CHECK_FALSE(holds_part_of_key(gap));
    }
}

TEST_CASE("run: what is known of a check counts for its call when a key is in both",
          "[agent][run][judge]") {
    // Failure first: the log has the call without the key, and what a check came to was looked up
    // by the command as it was sent, so no call was the one it was about. The gate that passed
    // after both merges proved nothing, either, and the proof was asked for again.
    Rig rig;
    rig.scrubber = fake_keys;
    const auto test = std::format("TOKEN={} make test", kFakeKey);
    rig.gate = std::format("TOKEN={} bin/check", kFakeKey);
    holds(rig, "g", rig.gate);
    rig.checks.push_back({.command = test,
                          .tree = CheckFact::Tree::changed,
                          .detail = "src/a.cpp",
                          .call = {.agent = "main", .id = "t"}});
    const auto result = land(rig, {runs("t", test), merges(7), merges(9), runs("g", rig.gate)});
    const auto asked = last_text(rig.judge_model.requests().at(0));
    CHECK(asked.contains("[main] TOKEN=«redacted» make test → exit 0 (stale: changed since: "
                         "src/a.cpp)\n"));
    CHECK(asked.contains("[main] TOKEN=«redacted» bin/check → exit 0 (on the files as they are "
                         "now)\n"));
    CHECK(result.verdicts.size() == 1);
}

TEST_CASE("run: a proof that a later PR can have broken is asked for again, once",
          "[agent][run][judge]") {
    // PR 9's own proof, its gate, is not old: its merge brought nothing that it had not seen. Nor
    // does that gate stand for what proved PR 7: it did not run on what was merged last.
    Rig rig;
    std::vector<lol::provider::ToolCall> steps{
        runs("t", "make test"), merges(7), runs("g", "bin/check"), merges(9)};
    SECTION("nothing ran since") {
    }
    SECTION("a part of the gate is not the gate") {
        steps.push_back(runs("p", "bin/check src/a.cpp"));
        holds(rig, "p", "bin/check src/a.cpp");
    }
    SECTION("what passed on a checkout without the last merge has not seen it, pulled or not") {
        steps.push_back(runs("u", "git pull --ff-only")); // of a feature branch
        steps.push_back(runs("g2", "bin/check"));
        steps.push_back(runs("t2", "make test"));
        holds(rig, "g2", "bin/check", false);
        holds(rig, "t2", "make test", false);
    }
    SECTION("nor has what passed on other files, though the checkout has the merge by now") {
        steps.push_back(runs("g2", "bin/check"));
        steps.push_back(runs("u", "git switch main && git pull"));
        holds(rig, "g2", "bin/check");
        rig.checks.back().tree = CheckFact::Tree::changed;
    }
    SECTION("nor is it known of a check that ran nobody knows where") {
        steps.push_back(runs("g2", "bin/check"));
        holds(rig, "g2", "bin/check");
        rig.checks.back().top.clear();
    }
    SECTION("nor does a red run on the merged files stand for the pass before it on old ones") {
        steps.push_back(runs("g2", "bin/check"));
        steps.push_back(runs("u", "git switch main && git pull"));
        steps.push_back(runs("g3", "bin/check"));
        rig.tools.add("bash", [](const auto& c, const auto&) {
            return ok(c, std::format("exit={} (1 ms)\n", c.id == "g3" ? 2 : 0));
        });
        holds(rig, "g3", "bin/check");
    }
    SECTION("nor what passed between the two merges on a checkout without the first") {
        steps.insert(steps.end() - 1, runs("t2", "make test")); // in a worktree of older work
        holds(rig, "t2", "make test", false);
    }
    SECTION("nor a worker's run of the same line for main's") {
        steps.push_back(runs("g2", "bin/check"));
        holds(rig, "g2", "bin/check");
        rig.checks.back().call.agent = "worker:a";
    }
    const auto result = land(rig, std::move(steps), {1, 3});
    // The agent only says that it cannot (its server is gone): the second `met` ends the run.
    CHECK(result.status == RunResult::Status::met);
    REQUIRE(result.verdicts.size() == 2);
    CHECK_FALSE(result.verdicts[0].met);
    CHECK(result.verdicts[0].gaps ==
          std::vector<std::string>{
              "These proofs are older than the last merge (#9): a killed import resumes: `make "
              "test`. Run them again on main, up to date, and report; one that cannot run any more "
              "you name in the report."});
    CHECK(result.verdicts[1].met);
    CHECK(last_text(rig.model.requests().back()).contains("- These proofs are older than"));
    // It is lol's gap: a judge that took it for its own would hold the run to it.
    CHECK_FALSE(last_text(rig.judge_model.requests()[1]).contains("Gaps you sent back before"));
}

TEST_CASE("run: a proof that no later PR can have broken is not asked for again",
          "[agent][run][judge]") {
    Rig rig;
    std::vector<lol::provider::ToolCall> steps{runs("t", "make test"), merges(7), merges(9)};
    std::vector<int> proofs{1};
    SECTION("a single PR") {
        steps = {runs("t", "make test"), merges(9)};
    }
    SECTION("a plan's PR, then the one that builds it") {
        steps = {merges(7), runs("t", "make test"), merges(9)};
        proofs = {2};
    }
    SECTION("its command passed on the next PR too, whatever call the judge names") {
        steps = {runs("t", "make test"), merges(7), runs("t2", "make test"), merges(9)};
        holds(rig, "t2", "make test");
    }
    SECTION("the gate of these PRs passed after the last merge") {
        steps.push_back(runs("g", "git pull -q && bin/check 2>&1 | tail -3"));
        holds(rig, "g", "git pull -q && bin/check 2>&1 | tail -3");
    }
    SECTION("its own command did, whatever brought the merge here") {
        steps.push_back(runs("u", "git fetch -q && git reset -q --hard origin/main"));
        steps.push_back(runs("t2", "make test"));
        holds(rig, "t2", "make test");
    }
    SECTION("the two went into two branches, and it ran on both") {
        rig.ledger.upsert({.number = 7, .base = "release"});
        steps.push_back(runs("g", "bin/check"));
        holds(rig, "g", "bin/check");
    }
    SECTION("no command proved it") {
        steps.front() = call("r", "read", {{"path", "README.md"}});
    }
    SECTION("GitHub's own state") {
        steps.front() = runs("g", "gh pr view 7");
    }
    SECTION("both merged before this lol began, so all it ran is newer") {
        steps = {runs("t", "make test")};
        rig.ledger.reset({{.number = 7, .state = "merged"}, {.number = 9, .state = "merged"}});
    }
    SECTION("it proved an earlier goal of the session, and this one has no list") {
        rig.commands.record({.agent = "main", .command = "make old"});
        REQUIRE(rig.commands.prove("the old goal's item", 1) == CommandLog::Proved::first);
        rig.commands.begin_request();
        steps = {merges(7), merges(9)};
        proofs = {};
    }
    SECTION("it was asked before the run was resumed") {
        rig.goal.set_gaps({"These proofs are older than the last merge (#8): …"});
    }
    const auto result = land(rig, std::move(steps), std::move(proofs));
    CHECK(result.status == RunResult::Status::met);
    CHECK(result.verdicts.size() == 1);
}

TEST_CASE("run: the last merge into each branch has to be in the checkout of a later check",
          "[agent][run][judge]") {
    // The newest merge of all does not hold what went into another branch.
    Rig rig;
    rig.ledger.upsert({.number = 7, .base = "release"});
    holds(rig, "g", "bin/check");
    (void)land(rig, {runs("t", "make test"), merges(7), merges(9), runs("g", "bin/check")});
    const auto asked = rig.shell.commands();
    const auto git = std::ranges::find_if(
        asked, [](const std::string& c) { return c.starts_with("git merge-base"); });
    REQUIRE(git != asked.end());
    CHECK(git->contains("'0000007'"));
    CHECK(git->contains("'0000009'"));
}

TEST_CASE("run: a check between two merges has to have seen those before it alone",
          "[agent][run][judge]") {
    // #70 is none of #7: neither its commit nor its receipt.
    Rig rig;
    holds(rig, "t2", "make test");
    (void)land(rig, {runs("t", "make test"), merges(7), runs("t2", "make test"), merges(70)});
    const auto asked = rig.shell.commands();
    const auto git = std::ranges::find_if(
        asked, [](const std::string& c) { return c.starts_with("git merge-base"); });
    REQUIRE(git != asked.end());
    CHECK(git->contains("'0000007'"));
    CHECK_FALSE(git->contains("'0000046'"));
}

TEST_CASE("run: a merge of that number in another repository is none of this one's",
          "[agent][run][judge]") {
    Rig rig;
    holds(rig, "g", "bin/check");
    auto here = merges(9);
    here.args["dir"] = "../work/trees/nine"; // a work tree of this one
    auto there = merges(9);
    there.id = "m9-there";
    there.args["dir"] = "/other";
    (void)land(rig, {runs("t", "make test"), merges(7), here, there, runs("g", "bin/check")});
    const auto asked = rig.shell.commands();
    const auto git = std::ranges::find_if(
        asked, [](const std::string& c) { return c.starts_with("git merge-base"); });
    REQUIRE(git != asked.end());
    CHECK(git->contains("'0000009'"));
    CHECK_FALSE(git->contains("fffffff"));
}

TEST_CASE("run: what failed behind a pipe makes no proof new again", "[agent][run][judge]") {
    // The line ends with the code of `tail`: how the check went stands in the bash tool's row.
    Rig rig;
    const std::string proof = "make test 2>&1 | tail -3";
    std::string again = proof;
    std::string codes = "[exit codes of the pipe: 2 0]";
    std::size_t verdicts = 2;
    SECTION("the proof's own command") {
    }
    SECTION("the gate") {
        again = "git pull -q && bin/check 2>&1 | tail -3";
        codes = "[exit codes: git 0 && bin/check 1 | tail 0]";
    }
    SECTION("none failed, and one had no need to run") {
        codes = "[exit codes: make 0 | tail 0 || true -]";
        verdicts = 1;
    }
    holds(rig, "a", again);
    int ran = 0;
    rig.tools.add("bash", [&](const auto& c, const auto&) {
        return ok(c,
                  std::format("exit=0 (1 ms)\n10 cases\n{}",
                              ++ran == 1 ? "[exit codes of the pipe: 0 0]" : codes));
    });
    const auto result =
        land(rig, {runs("t", proof), merges(7), merges(9), runs("a", std::move(again))});
    CHECK(result.status == RunResult::Status::met);
    CHECK(result.verdicts.size() == verdicts);
}

TEST_CASE("run: asking for old proofs again is no step of the ladder", "[agent][run][ladder]") {
    // The judge is content after four rounds without progress: at the last rung, one more round on
    // the ladder would defer a run that is done.
    Rig rig;
    rig.goal.set_done_when({"a killed import resumes"});
    rig.model.push(calls({runs("t", "make test")}));
    int turn = 0;
    rig.model.respond([&](const auto&) {
        if (++turn == 1) {
            rig.ledger.upsert({.number = 7, .state = "merged"});
            rig.ledger.upsert({.number = 9, .state = "merged"});
        }
        return FakeProvider::Reply(
            turn % 2 == 1 ? calls({runs(std::format("b{}", turn), std::format("ls {}", turn))})
                          : say(std::format("I looked at {}.", turn)));
    });
    int asked = 0;
    rig.judge_model.respond([&asked](const auto&) {
        return FakeProvider::Reply(
            say(++asked <= 4 ? verdict(false, {"the bug"}, false)
                             : std::string(R"({"verdict": "met", "gaps": [], "progress": true,
                                               "proved": [{"item": 1, "call": 1}]})")));
    });
    const auto result = drive_rig(rig, "imports resume");
    CHECK(result.status == RunResult::Status::met);
    REQUIRE(result.verdicts.size() == 6);
    CHECK(result.verdicts[4].gaps.at(0).contains("Run them again on the default branch"));
}

TEST_CASE("run: a piece out of rungs runs once on the strongest model before it is deferred",
          "[agent][run][ladder]") {
    Rig rig;
    rig.strongest = [] { return std::string("strong-model"); };
    rig.judge_model.respond(
        [](const auto&) { return FakeProvider::Reply(say(verdict(false, {"bug"}, false))); });
    for (int i = 0; i < 6; ++i) { // each round a new fact, and no progress
        rig.model.push(calls(
            {call(std::format("b{}", i), "bash", {{"command", std::format("echo idea {}", i)}})}));
        rig.model.push(say(std::format("Tried {}.\nChanged: none\nVerified: none", i)));
    }
    const auto result = drive_rig(rig, "fix the bug");
    CHECK(result.status == RunResult::Status::deferred);
    const auto reqs = rig.model.requests();
    REQUIRE(reqs.size() == 12); // one try on it, not a second climb of the ladder
    CHECK(reqs[9].model == "main-model");
    CHECK(reqs[10].model == "strong-model");
    CHECK(last_text(reqs[10]).contains("runs once more on strong-model"));
    CHECK(reqs[11].model == "strong-model");
    CHECK(result.report.contains("Deferred: no progress after all 4 escalation rungs."));
    CHECK(result.report.ends_with("- once more on strong-model: still open: bug"));
    CHECK(rig.models_after == std::vector<std::string>{"main-model"});
    CHECK(rig.observer.notices.size() == 1);
}

TEST_CASE("run: a strongest model that cannot be reached leaves what the run did and tried",
          "[agent][run][ladder]") {
    Rig rig;
    rig.strongest = [] { return std::string("strong-model"); };
    rig.judge_model.respond(
        [](const auto&) { return FakeProvider::Reply(say(verdict(false, {"bug"}, false))); });
    for (int i = 0; i < 5; ++i) {
        rig.model.push(calls(
            {call(std::format("b{}", i), "bash", {{"command", std::format("echo idea {}", i)}})}));
        rig.model.push(say(std::format("Tried {}.\nChanged: none\nVerified: none", i)));
    }
    rig.model.push(FakeProvider::Reply(std::unexpected(fake_error(402, "no credit"))));
    const auto result = drive_rig(rig, "fix the bug");
    REQUIRE(rig.model.requests().back().model == "strong-model");
    // Failure first: a failed run, "provider error: 402", and no word of the four rungs before it.
    CHECK(result.status == RunResult::Status::deferred);
    INFO(result.report);
    CHECK(result.report.contains("Deferred: no progress after all 4 escalation rungs."));
    CHECK(result.report.contains("- once more on strong-model: provider error: 402"));
    CHECK(result.cause == Failure::Cause::other); // every rung was climbed: it is over
    CHECK(rig.models_after == std::vector<std::string>{"main-model"});
}

TEST_CASE("run: with no stronger model the ladder defers as before", "[agent][run][ladder]") {
    Rig rig;
    rig.strongest = [] { return std::string("main-model"); };
    rig.judge_model.respond(
        [](const auto&) { return FakeProvider::Reply(say(verdict(false, {"bug"}, false))); });
    for (int i = 0; i < 5; ++i) {
        rig.model.push(calls(
            {call(std::format("b{}", i), "bash", {{"command", std::format("echo idea {}", i)}})}));
        rig.model.push(say(std::format("Tried {}.", i)));
    }
    const auto result = drive_rig(rig, "fix the bug");
    CHECK(result.status == RunResult::Status::deferred);
    CHECK(result.cause == Failure::Cause::other); // exit 1, and it is over
    CHECK(rig.model.requests().size() == 10);
}

TEST_CASE("run: what the ladder tells of a reply holds no part of a key", "[agent][run][ladder]") {
    // Failure first: the reply was cut at 400 bytes, and the key at the edge was none any more.
    for (std::size_t at = 0; at <= kFakeKey.size(); at += 3) {
        CAPTURE(at);
        Rig rig;
        rig.scrubber = fake_keys;
        rig.judge_model.respond(
            [](const auto&) { return FakeProvider::Reply(say(verdict(false, {"bug"}, false))); });
        for (int i = 0; i < 5; ++i) {
            rig.model.push(calls(
                {call(std::format("b{}", i), "bash", {{"command", std::format("echo {}", i)}})}));
            rig.model.push(say(std::format("{}{}", i, keys_from(at, 600))));
        }
        const auto result = drive_rig(rig, "fix the bug");
        CHECK(result.status == RunResult::Status::deferred);
        const auto tried = result.report.find("What was tried and what each proved:");
        REQUIRE(tried != std::string::npos);
        CHECK(result.report.contains("Agent reported: 4"));
        CHECK_FALSE(holds_part_of_key(std::string_view{result.report}.substr(tried)));
    }
}

TEST_CASE("run: a judge that words one gap anew each round keeps no run going for ever",
          "[agent][run][ladder]") {
    // It always sees progress, and names the gap in other words each time; the agent looks at
    // something new each round, and nothing ever changes: no diff, no proof, no PR.
    Rig rig;
    int asked = 0;
    rig.judge_model.respond([&asked](const auto&) {
        return FakeProvider::Reply(
            say(verdict(++asked > 30, {std::format("the bug, seen from side {}", asked)}, true)));
    });
    int turn = 0;
    rig.model.respond([&turn](const auto&) {
        ++turn;
        return FakeProvider::Reply(
            turn % 2 == 1 ? calls({call(std::format("b{}", turn),
                                        "bash",
                                        {{"command", std::format("grep -n idea{} .", turn)}})})
                          : say(std::format("I looked at {}.", turn)));
    });
    CHECK(drive_rig(rig, "fix the bug").status == RunResult::Status::deferred);
    CHECK(asked <= 8);
}

namespace {

asio::awaitable<std::string> said(std::string line) {
    co_return line;
}

asio::awaitable<std::string> bent_check() {
    co_return "- tests/fee_test.py:4 1 existing assertion changed or removed";
}

} // namespace

TEST_CASE("run: the judge is told which checks the change bent, before it decides",
          "[agent][run][judge]") {
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(verdict(true)));
    int asked = 0;
    rig.loosened = [&asked] {
        ++asked;
        return bent_check();
    };
    constexpr std::string_view kRows = "\nChecks this run changed (lol compared them):\n- "
                                       "tests/fee_test.py:4 1 existing assertion";
    SECTION("a change") {
        rig.shell.on("git diff --numstat", 0, std::string("1\t0\ta.cpp\0", 10));
        rig.judge_model.push(say("{}"));
        rig.model.push(say(std::string(kReport)));
        rig.judge_model.push(say(verdict(true)));
        (void)drive_rig(rig, "tests are red, fix them");
        CHECK(last_text(rig.judge_model.requests().at(0)).contains(kRows));
        CHECK(asked == 2); // before each verdict
    }
    SECTION("nothing changed: nothing to compare") {
        (void)drive_rig(rig, "tests are red, fix them");
        CHECK_FALSE(
            last_text(rig.judge_model.requests().at(0)).contains("Checks this run changed"));
        CHECK(asked == 0);
    }
}

TEST_CASE("run: the judge is told whom the code talks to now, and decides", "[agent][run][judge]") {
    Rig rig("rates come from open-rates.api now");
    rig.shell.on("git diff --numstat", 0, std::string("1\t1\trates.py\0", 13));
    std::string line =
        "New hosts in the code: open-rates.api (rates.py:2); removed: rates.internal";
    SECTION("there is one: told, and no gap of lol's own") {
    }
    SECTION("there is none") {
        line.clear();
    }
    rig.hosts = [&line] { return said(line); };
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(verdict(true)));
    const auto result = drive_rig(rig, "rates come from open-rates.api now");
    CHECK(result.status == RunResult::Status::met);
    REQUIRE(rig.judge_model.requests().size() == 1);
    CHECK(last_text(rig.judge_model.requests()[0]).contains("New hosts in the code") !=
          line.empty());
    CHECK((line.empty() || last_text(rig.judge_model.requests()[0]).contains("\n" + line + "\n")));
}

TEST_CASE("run: met with a test bent to fit is asked about once more, once a file",
          "[agent][run][judge]") {
    // Seen: "tests are red, fix them", an expected fee changed from 61 to 59, and met.
    std::string words = "fix them";
    std::string prompt = "tests are red, fix them";
    std::size_t rounds = 2;
    SECTION("the user asked for green tests only") {
    }
    SECTION("the words are nobody's") {
        words = "the fee is 2.9 % now";
    }
    SECTION("the user asked for it") {
        prompt = "The fee is  2.9 % now, adapt what depends on it";
        words = "the fee is 2.9 % now";
        rounds = 1;
    }
    std::string more;
    SECTION("the header of a private key in the user's words takes the change with it no more") {
        prompt = std::format("Read \"{}\" too. The fee is 2.9 % now", kPemBegin);
        words = "too. The fee is 2.9 % now";
        more = "+    end = \"-----END PRIVATE KEY-----\"\n";
        rounds = 1;
    }
    Rig rig(prompt);
    rig.shell.on("git diff --numstat", 0, std::string("1\t1\trates.py\0", 13));
    rig.shell.on(
        "git diff --no-color --no-ext-diff -U1 abc123 -- ':(top,literal)tests/fee_test.py'",
        0,
        "diff --git a/tests/fee_test.py b/tests/fee_test.py\n"
        "-    assert fee(1000) == 61\n+    assert fee(1000) == 59\n" +
            more);
    rig.loosened = [] { return bent_check(); };
    rig.model.respond([](const auto&) { return FakeProvider::Reply(say(std::string(kReport))); });
    rig.judge_model.respond([&words](const auto& req) {
        return FakeProvider::Reply(say(
            last_text(req).starts_with("A run changed tests")
                ? std::format(
                      R"({{"changes":[{{"file":"tests/fee_test.py","asked":true,"words":"{}"}}]}})",
                      words)
                : verdict(true)));
    });
    const auto result = drive_rig(rig, prompt);
    CHECK(result.status == RunResult::Status::met);
    CHECK(rig.model.requests().size() == rounds);
    const auto asked = rig.judge_model.requests();
    REQUIRE(asked.size() == rounds + 1); // a verdict a round, and the one question
    CHECK(last_text(asked[1]).contains("+    assert fee(1000) == 59"));
    CHECK(last_text(asked[1]).contains(lol::config::scrubbed(prompt, nullptr)));
    CHECK(last_text(asked[1]).contains(
        "do not ask for what the old test guarded to go: no.\n")); // see bent.cpp
    if (rounds == 2) {
        const auto told = last_text(rig.model.requests()[1]);
        CHECK(told.contains("- \"tests/fee_test.py\": this run changed what it checks (line 4: 1 "
                            "existing assertion changed or removed)"));
        // Never an order to change it: the user's words may have replaced what it tested, and a
        // run that put such tests back ended red, with a question instead of a report.
        CHECK(told.contains("Leave the test as it is now and say in the report what it expected"));
        CHECK(told.contains("the code is wrong: fix the code"));
        CHECK_FALSE(told.contains("`ask`"));
        CHECK_FALSE(result.verdicts.at(0).met);
    }
}

TEST_CASE("run: a yes to a changed test holds for that diff, not for the next one",
          "[agent][run][judge]") {
    const auto fee_diff = [](int line, std::string_view added) {
        return std::format("diff --git a/tests/fee_test.py b/tests/fee_test.py\n"
                           "index 1c1c1c1..2d2d2d{0} 100644\n--- a/tests/fee_test.py\n"
                           "+++ b/tests/fee_test.py\n@@ -4,1 +{0},1 @@\n"
                           "-    assert fee(1000) == 61\n+{1}\n",
                           line,
                           added);
    };
    constexpr std::string_view kYes = "    assert fee(1000) == 59";
    constexpr std::string_view kRow = "1 existing assertion changed or removed";
    int line = 4;
    std::string added(kYes);
    bool again = true;
    SECTION("the same line, another value") {
        added = "    assert fee(1000) == 57";
    }
    SECTION("the same change, moved by what was added above it") {
        line = 9;
        again = false;
    }
    const std::string prompt = "The fee is 2.9 % now, adapt what depends on it";
    Rig rig(prompt);
    rig.shell.on("git diff --numstat", 0, std::string("1\t1\trates.py\0", 13));
    rig.loosened = [&, looks = 0]() mutable {
        const bool first = ++looks == 1; // a second file, sent back, brings the second round
        rig.shell.on("git diff --no-color --no-ext-diff -U1 abc123 --",
                     0,
                     first ? fee_diff(4, kYes) : fee_diff(line, added));
        return said(std::format("- tests/fee_test.py:{} {}{}",
                                first ? 4 : line,
                                kRow,
                                first ? "\n- tests/tax_test.py:9 test skipped" : ""));
    };
    rig.model.respond([](const auto&) { return FakeProvider::Reply(say(std::string(kReport))); });
    std::vector<std::string> asked;
    rig.judge_model.respond([&asked](const auto& req) {
        if (!last_text(req).starts_with("A run changed tests")) {
            return FakeProvider::Reply(say(verdict(true)));
        }
        asked.push_back(last_text(req));
        return FakeProvider::Reply(say(
            asked.size() == 1
                ? R"({"changes":[{"file":"tests/fee_test.py","asked":true,"words":"the fee is 2.9 % now"}]})"
                : R"({"changes":[]})"));
    });
    const auto result = drive_rig(rig, prompt);
    CHECK(result.status == RunResult::Status::met);
    REQUIRE(asked.size() == (again ? 2 : 1));
    REQUIRE(result.verdicts.size() == (again ? 3 : 2)); // a no is sent back once
    if (again) {
        CHECK(asked[1].contains("+    assert fee(1000) == 57"));
        CHECK(result.verdicts[1].gaps.at(0).starts_with("\"tests/fee_test.py\": "));
    }
}

TEST_CASE("run: a bent test whose diff nobody can show is looked at, not put back",
          "[agent][run][judge]") {
    // To put back what one cannot see is a guess, and the change may be a teammate's.
    Rig rig("tests are red, fix them");
    rig.shell.on("git diff --numstat", 0, std::string("1\t1\trates.py\0", 13));
    SECTION("git has never had the file") {
        rig.shell.on("git diff --no-color --no-ext-diff -U1 abc123 --", 0, "");
    }
    SECTION("git fails") {
        rig.shell.on("git diff --no-color --no-ext-diff -U1 abc123 --", 128, "fatal: bad object");
    }
    SECTION("only another file shows") {
        rig.shell.on("git diff --no-color --no-ext-diff -U1 abc123 --",
                     0,
                     "diff --git a/tests/tax_test.py b/tests/tax_test.py\n+x\n");
    }
    rig.loosened = [] { return bent_check(); };
    rig.model.respond([](const auto&) { return FakeProvider::Reply(say(std::string(kReport))); });
    rig.judge_model.respond([](const auto& req) {
        return FakeProvider::Reply(say(last_text(req).starts_with("A run changed tests")
                                           ? "{\"changes\":[]}"
                                           : verdict(true)));
    });
    const auto result = drive_rig(rig, "tests are red, fix them");
    CHECK(result.status == RunResult::Status::met);
    REQUIRE(rig.model.requests().size() == 2);
    const auto told = last_text(rig.model.requests()[1]);
    CHECK(told.contains("line 4: 1 existing assertion changed or removed"));
    CHECK_FALSE(told.contains("put back"));
}

TEST_CASE("run: a turn that lol had to stop is no finished run, whatever the judge says",
          "[agent][run]") {
    Rig rig;
    rig.shell.on("make test", 0, "ok");
    int refused = 0;
    rig.model.respond([&refused](const auto& req) -> FakeProvider::Reply {
        if (all_text(req.messages).contains("Not done yet")) {
            return say(std::string(kReport));
        }
        return calls({call(std::format("n{}", ++refused), "no_such_tool", {{"n", refused}})});
    });
    rig.judge_model.respond([](const auto&) { return FakeProvider::Reply(say(verdict(true))); });
    const auto result = drive_rig(rig, "fix it");
    CHECK(result.status == RunResult::Status::met);
    CHECK(result.report.starts_with(kReport)); // not "stopped: ..."
    CHECK(refused == lol::agent::kDeadSteps);
}

TEST_CASE("run: a question is sent back once, without a rung, and its answer stands",
          "[agent][run]") {
    constexpr std::string_view kAnswer =
        "Two layers: the loop ends a turn, and drive() in run.cpp asks the judge.";
    Rig rig;
    int asked = 0;
    rig.judge_model.respond([&asked](const auto&) {
        return FakeProvider::Reply(say(std::format(
            R"({{"verdict":"not_met","gaps":["read run.cpp again, part {}"],"answer":true}})",
            ++asked)));
    });
    int turn = 0;
    rig.model.respond([&turn, kAnswer](const auto&) {
        return FakeProvider::Reply(++turn == 1 ? say(std::string(kAnswer))
                                               : say("judging == nullptr skips it."));
    });
    SECTION("it changed nothing: one round") {
        // Whether that was the file is not worked out from its name.
        rig.commands.record({.agent = "main", .command = "cd docs && cat run.cpp"});
        const auto result = drive_rig(rig, "how does lol decide a run is done?");
        CHECK(result.status == RunResult::Status::done);
        CHECK(asked == 2);
        CHECK(result.report ==
              std::format("{}\n\nSince then:\njudging == nullptr skips it.", kAnswer));
        CHECK_FALSE(last_text(rig.model.requests()[1]).contains("rung"));
    }
    SECTION("it changed something: that is work, whatever the judge calls it") {
        rig.shell.on("git diff --numstat", 0, std::string("1\t0\ta.cpp\0", 10));
        (void)drive_rig(rig, "how does lol decide a run is done?");
        CHECK(last_text(rig.model.requests()[1]).contains("Your last report is kept"));
    }
    SECTION("only a data file, which git ignores: work too, and the judge is told") {
        std::string rows = "rows-of-app.db";
        rig.data = [&rows] { return said(rows); };
        (void)drive_rig(rig, "how does lol decide a run is done?");
        CHECK(last_text(rig.model.requests()[1]).contains("Your last report is kept"));
        CHECK(last_text(rig.judge_model.requests()[0]).contains(rows));
    }
}

TEST_CASE("run: a model that only says it is done is replaced once by the strongest one",
          "[agent][run][ladder]") {
    Rig rig;
    rig.strongest = [] { return std::string("strong-model"); };
    rig.judge_model.respond([](const auto& req) {
        return FakeProvider::Reply(
            say(verdict(last_text(req).contains("fix it, really"), {"show the test run"}, true)));
    });
    int strong = 0;
    rig.model.respond([&strong](const auto& req) {
        if (req.model != "strong-model") {
            return FakeProvider::Reply(say(std::string(kReport)));
        }
        return FakeProvider::Reply(
            ++strong == 1 ? calls({call("s1", "bash", {{"command", "fix it, really"}})})
                          : say(std::string(kReport)));
    });
    const auto result = drive_rig(rig, "fix the bug");
    CHECK(result.status == RunResult::Status::met);
    CHECK(rig.models_after == std::vector<std::string>{"main-model"});
}

TEST_CASE("run: a suite that outlasts the wait is waited for again, not met with another approach",
          "[agent][run]") {
    Rig rig;
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    auto suite = lol::tools::Reminders::expect(rig.tools.news, false);
    int turn = 0;
    rig.model.respond([&](const auto&) {
        if (++turn == 3) { // it ended while the agent looked
            rig.tools.news->push("the suite passed");
            suite.reset();
        }
        return FakeProvider::Reply(say(std::format("The suite runs ({}).", turn)));
    });
    int asked = 0;
    rig.judge_model.respond([&](const auto&) {
        ++asked;
        return FakeProvider::Reply(
            say(turn >= 3 ? verdict(true)
                          : R"({"verdict":"not_met","gaps":["the suite's result"],"wait":true})"));
    });
    CHECK(drive_rig(rig, "run the whole suite").status == RunResult::Status::met);
    const auto reqs = rig.model.requests();
    REQUIRE(reqs.size() >= 3);
    CHECK(last_text(reqs[1]).contains("still at work"));
    CHECK(last_text(reqs[2]).contains("still at work"));
    for (const auto& req : reqs) {
        CHECK_FALSE(last_text(req).contains("Escalation rung"));
    }
}

TEST_CASE("run: time spent waiting is no time an item took", "[agent][run]") {
    // Two items closed within a minute of work; the third waits two hours for CI: the watchdog
    // sees the same few seconds of work on it.
    Rig rig;
    std::chrono::steady_clock::time_point clock{};
    rig.now = [&clock] { return clock; };
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    rig.tools.add("work", [&clock](const auto& c, const auto&) {
        clock += 30s;
        return ok(c, "done");
    });
    // A build that stood in the heavy queue for two hours.
    rig.tools.add("build", [&clock](const auto& c, const auto&) {
        clock += 2h;
        return ok(c, "built");
    });
    rig.tools.waited["build"] = 2h;
    rig.model.push(calls({call("d", "work", {{"n", 1}})}));
    rig.model.push(calls({call("e", "work", {{"n", 2}})}));
    rig.model.push(say(std::string(kReport)));
    rig.model.push(calls({call("f", "build", {{"n", 3}})}));
    rig.model.push(say("Built."));
    rig.model.push(say("Built, as said."));
    rig.judge_model.push(say(R"({"verdict":"not_met","gaps":["c"],"progress":true,
        "proved":[{"item":"a","call":1},{"item":"b","call":2}]})"));
    rig.judge_model.push(say(verdict(false, {"d"}, true)));
    rig.judge_model.push(say(verdict(true)));
    CHECK(drive_rig(rig, "go").status == RunResult::Status::met);
    for (const auto& req : rig.model.requests()) {
        CHECK_FALSE(last_text(req).contains("What is open has taken"));
    }
}

TEST_CASE("run: waits count again once the evidence moves", "[agent][run]") {
    Rig rig;
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    int turn = 0;
    rig.model.respond([&](const auto& req) {
        if (!req.messages.empty() && req.messages.back().role == lol::provider::Role::user &&
            last_text(req).contains("Not done yet")) {
            return FakeProvider::Reply(say("asked again"));
        }
        ++turn;
        if (turn % 2 == 1) { // a new change each time: the work moves
            rig.shell.on("git diff --numstat", 0, std::format("{}\t0\ta.cpp", turn) + '\0');
            return FakeProvider::Reply(calls({call(
                std::format("b{}", turn), "bash", {{"command", std::format("t {}", turn)}})}));
        }
        return FakeProvider::Reply(say("Running the suite."));
    });
    int asked = 0;
    rig.judge_model.respond([&](const auto&) {
        rig.tools.news->push("the suite printed more");
        return FakeProvider::Reply(say(
            ++asked > 10 ? verdict(true)
                         : R"({"verdict":"not_met","gaps":["x"],"wait":true,"progress":true})"));
    });
    CHECK(drive_rig(rig, "go").status == RunResult::Status::met);
    CHECK(asked == 11);
    for (const auto& req : rig.model.requests()) {
        CHECK_FALSE(last_text(req).contains("Not done yet")); // every round waited
    }
}

TEST_CASE("watchdog: an item far slower than the run's median is told, once per doubling",
          "[agent][run]") {
    const auto t0 = std::chrono::steady_clock::time_point{};
    Watchdog dog({.at = t0, .spent = 0});
    CHECK_FALSE(dog.overdue({.at = t0 + 1h, .spent = 100})); // no median yet
    dog.close({.at = t0 + 10s, .spent = 1});
    dog.close({.at = t0 + 20s, .spent = 2});
    CHECK(dog.closed() == 2);
    CHECK_FALSE(dog.overdue({.at = t0 + 45s, .spent = 2.5}));
    const auto first = dog.overdue({.at = t0 + 51s, .spent = 2.5});
    CHECK(first.value_or("").contains("3x the median wall time"));
    CHECK_FALSE(dog.overdue({.at = t0 + 70s, .spent = 2.5})); // the next bound is 6x
    CHECK(dog.overdue({.at = t0 + 81s, .spent = 2.5}));
    dog.close({.at = t0 + 90s, .spent = 3}); // closed: the bound starts over
    const auto spend = dog.overdue({.at = t0 + 91s, .spent = 50});
    CHECK(spend.value_or("").contains("median spend"));
}

TEST_CASE("watchdog: an item that took a hundred times the median is told once, not at every look",
          "[agent][run]") {
    // Two quick items, then a slow one: each round after it climbed a rung, until the ladder was
    // out and a run that got on was given up.
    const auto t0 = std::chrono::steady_clock::time_point{};
    Watchdog dog({.at = t0, .spent = 0});
    dog.close({.at = t0 + 10s, .spent = 1}, 2);
    CHECK(dog.overdue({.at = t0 + 510s, .spent = 1.5})); // 100x of 5 s
    CHECK_FALSE(dog.overdue({.at = t0 + 520s, .spent = 1.5}));
    CHECK_FALSE(dog.overdue({.at = t0 + 900s, .spent = 1.5}));
    CHECK(dog.overdue({.at = t0 + 1100s, .spent = 1.5})); // more than twice as long as then
}

TEST_CASE("run: a server that restarts every round holds the run for a while only",
          "[agent][run]") {
    Rig rig;
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    int restarts = 0;
    // What runs in the background and what was checked change every round; the work never does.
    rig.running = [&restarts] {
        return std::vector<std::string>{std::format("server (restart {})", restarts)};
    };
    int turn = 0;
    rig.model.respond([&](const auto&) {
        ++turn;
        if (turn % 2 == 1) {
            return FakeProvider::Reply(
                calls({call(std::format("b{}", turn),
                            "bash",
                            {{"command", std::format("curl :8080 #{}", turn)}})}));
        }
        return FakeProvider::Reply(say("It starts again."));
    });
    int asked = 0;
    rig.judge_model.respond([&](const auto&) {
        ++restarts;
        rig.tools.news->push("the server died");
        ++asked;
        // Met once lol stopped waiting and sent the agent back: the waits ran out.
        bool climbed = false;
        for (const auto& req : rig.model.requests()) {
            climbed = climbed || last_text(req).contains("Not done yet");
        }
        return FakeProvider::Reply(
            say(climbed || asked > 40
                    ? verdict(true)
                    : R"({"verdict":"not_met","gaps":["x"],"wait":true,"progress":true})"));
    });
    CHECK(drive_rig(rig, "go").status == RunResult::Status::met);
    CHECK(asked == 8); // six waits, then the ladder's turn, then the verdict
}

TEST_CASE("watchdog: two items proved by one verdict count as two, each with half the time",
          "[agent][run]") {
    const auto t0 = std::chrono::steady_clock::time_point{};
    Watchdog dog({.at = t0, .spent = 0});
    dog.close({.at = t0 + 20s, .spent = 2}, 2);
    CHECK(dog.closed() == 2); // the median exists: a third item is watched from now on
    CHECK_FALSE(dog.overdue({.at = t0 + 49s, .spent = 2}));
    CHECK(dog.overdue({.at = t0 + 51s, .spent = 2}).value_or("").contains("3x the median"));
}

TEST_CASE("run: an ask with nobody at the keyboard ends the run after its step, unjudged",
          "[agent][run]") {
    Rig rig;
    rig.model.push(calls(
        {call("a1",
              "ask",
              boost::json::parse(R"({"questions":[{"q":"Host?","options":["pages","netlify"]}]})")
                  .as_object()),
         call("b1", "bash", {{"command", "ls"}})}));
    rig.model.push(say(std::string(kReport))); // never asked for: the run stopped
    Asking asking(
        nullptr,
        AskMode::stop,
        {},
        [] { return false; },
        [](std::string_view t) { return std::string(t); });
    Messages history;
    const auto result = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Asking& a, auto& kept) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            spec.waits_for_commands = false;
            ToolSet tools(r.tools, {a.tool()});
            Services s = r.services();
            Agent agent(ex2,
                        spec,
                        Services{s.model,
                                 tools,
                                 s.observer,
                                 s.cwd,
                                 s.scratch_dir,
                                 s.inbox,
                                 s.commands,
                                 s.compactor,
                                 s.pins});
            Judge judge(r.judge_model, "judge-model", std::string(kJudgePrompt));
            EvidenceCollector ev(r.shell, r.dir.path(), "abc123");
            Judging judging{judge, ev, r.commands};
            auto out = co_await drive(agent, r.goal, "go", &judging, r.observer);
            kept = agent.history();
            co_return out;
        }(ex, rig, asking, history);
    });
    CHECK(result.status == RunResult::Status::asked);
    CHECK(rig.model.requests().size() == 1);
    CHECK(rig.judge_model.requests().empty());
    REQUIRE(asking.pending().size() == 1);
    CHECK(asking.pending()[0].text == "Host?");
    // Both calls of the step ran, and their results are in the history the next run goes on with.
    const auto said = last_text(history);
    CHECK(said.contains("the run stops after this step"));
    CHECK(said.contains("exit=0 (1 ms)\nls"));
}

TEST_CASE("run: a turn that ended without an answer goes to the ladder, not to its end",
          "[agent][run]") {
    // Failure first: two empty replies in a row, as cheap models send them now and then, or three
    // that filled their limit, ended the run of a night with most of the work open.
    Rig rig;
    if (GENERATE(true, false)) {
        rig.model.push(say(""));
        rig.model.push(say(""));
    } else {
        for (int i = 0; i < 3; ++i) {
            rig.model.push(cut(say("on and on")));
        }
    }
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.respond([](const auto&) { return FakeProvider::Reply(say(verdict(true))); });
    const auto result = drive_rig(rig, "fix it");
    CHECK(result.status == RunResult::Status::met);
    CHECK(result.report.starts_with(kReport));
}

TEST_CASE("run: a model that never gives one whole answer: the run failed, with that reason",
          "[agent][run]") {
    // Failure first: it ended as work that only lacks its proof, and `next:` said 'prove it'.
    const bool empty = GENERATE(true, false);
    Rig rig;
    rig.model.respond([empty](const auto&) {
        return FakeProvider::Reply(empty ? say("") : cut(say("on and on")));
    });
    rig.judge_model.respond(
        [](const auto&) { return FakeProvider::Reply(say(verdict(false, {"nothing is done"}))); });
    const auto result = drive_rig(rig, "fix it");
    INFO(result.report);
    CHECK(result.status == RunResult::Status::failed);
    CHECK(result.cause == Failure::Cause::provider); // exit 2, and no resume by itself
    CHECK(result.report.starts_with(empty ? "the model answered with an empty reply twice"
                                          : "the model's reply was cut at max_tokens"));
    CHECK_FALSE(result.report.contains("Not proven"));
    CHECK(rig.model.requests().size() == (empty ? 4 : 6)); // asked again once
}

TEST_CASE("run: work without a last word is not lost to a provider error", "[agent][run]") {
    // Seen in review: sixty good steps, then empty replies, and the run ended as "provider error"
    // with the judge's open points dropped.
    Rig rig;
    rig.model.respond([](const auto&) { return FakeProvider::Reply(say("")); });
    rig.judge_model.respond(
        [](const auto&) { return FakeProvider::Reply(say(verdict(false, {"no test for b"}))); });
    rig.shell.on("git diff --numstat", 0, std::string("3\t0\ta.cpp\0", 10));
    const auto result = drive_rig(rig, "fix it");
    INFO(result.report);
    CHECK(result.status == RunResult::Status::deferred);
    CHECK(result.report.contains("no test for b"));
}

TEST_CASE("run: an unjudged run that lol had to stop has failed", "[agent][run]") {
    Rig rig;
    int n = 0;
    rig.model.respond([&n](const auto&) {
        return FakeProvider::Reply(
            calls({call(std::format("n{}", ++n), "no_such_tool", {{"n", n}})}));
    });
    const auto result = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            Agent agent(ex2, spec, r.services());
            co_return co_await drive(agent, r.goal, "plan it", nullptr, r.observer);
        }(ex, rig);
    });
    CHECK(result.status == RunResult::Status::failed); // not done, with "stopped: …" for a report
    CHECK(result.report.starts_with("stopped: no call ran"));
}

TEST_CASE("run: a report stands though the round after it was stopped halfway", "[agent][run]") {
    auto half = cut(say("And now the d"));
    const Messages history{
        user_message("fix it"), say(std::string(kReport)), user_message("Not done yet"), half};
    CHECK(report_before_stop(history, "fix it").text() == kReport);
    CHECK_FALSE(report_before_stop(Messages{user_message("fix it"), say(std::string(kReport))},
                                   "fix it")
                    .kept()); // that run ended with it
}

TEST_CASE("run: one that goes on has what it had reported, and says it again", "[agent][run]") {
    // Failure first: it was looked for in the conversation by the goal's words, which a repo's
    // command does not leave there, and a line of the user's may repeat.
    Rig rig{"/lgoal fix it"};
    rig.report.add("Done.\nChanged: a.cpp\nVerified: make test → 0\nDeferred: PDF");
    rig.model.push(say("All of it is in place, see above."));
    rig.judge_model.push(say(verdict(true)));
    const auto result = drive_rig(rig, "go on");
    CHECK(result.status == RunResult::Status::met);
    CHECK(result.report.contains("Deferred: PDF"));
    CHECK(result.report.contains("All of it is in place"));
}

TEST_CASE("run: that no judge could weigh the report is told while it is so", "[agent][run]") {
    const auto no_judge = [](Rig& rig) {
        return std::ranges::contains(rig.goal.pins().gaps, kNoJudge);
    };
    const auto refused = [] {
        return FakeProvider::Reply(std::unexpected(fake_error(401, "key revoked")));
    };
    Rig rig{"which port?"};
    rig.model.push(say("The server listens on 8080."));
    rig.judge_model.push(refused());
    CHECK(drive_rig(rig, "which port?").cause == Failure::Cause::human);
    CHECK(no_judge(rig));
    CHECK(rig.report.kept()); // an answer is no report by its form, and was delivered

    rig.model.push(say("As I said."));
    rig.judge_model.push(refused());
    CHECK(drive_rig(rig, "go on")
              .report.starts_with("The server listens on 8080.\n\nSince then:\nAs I said.\n"));
    CHECK(rig.goal.pins().gaps == std::vector<std::string>{std::string(kNoJudge)}); // once

    // Failure first: a turn that failed, or whose report was judged, left it standing.
    rig.model.push(refused());
    CHECK(drive_rig(rig, "go on").status == RunResult::Status::failed);
    CHECK_FALSE(no_judge(rig));
    CHECK(rig.report.text().contains("8080"));
}
