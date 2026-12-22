#include "lol/app/title.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>

using namespace lol::app;
using namespace std::chrono_literals;

TEST_CASE("app: title_text follows the fleet layout", "[app]") {
    TitleState s;
    s.repo = "treasury";
    s.state = RunState::working;
    CHECK(title_text(s) == "lol · treasury"); // nothing known yet: nothing made up
    s.stage = "build";
    s.percent = 60;
    s.eta = 25min;
    s.prs_open = 2;
    s.cost_usd = 3.1;
    CHECK(title_text(s) == "lol · treasury · build 60% · ~25m · 2 PRs · ~$3");
    s.prs_open = 1;
    s.eta = 2h;
    s.cost_usd.reset();
    CHECK(title_text(s) == "lol · treasury · build 60% · ~2h00m · 1 PR");
    s.state = RunState::paused;
    CHECK(title_text(s) == "⏸ lol · treasury · paused");
    s.state = RunState::parked;
    s.reason = "resumes 14:05";
    CHECK(title_text(s) == "⏸ lol · treasury · resumes 14:05");
    s.state = RunState::asking;
    s.reason = "2 picks";
    CHECK(title_text(s) == "? lol · treasury · 2 picks");
    s.state = RunState::done;
    CHECK(title_text(s) == "✓ lol · treasury · done");
    s.state = RunState::blocked;
    s.reason = "needs payment";
    CHECK(title_text(s) == "⏸ lol · treasury · needs payment");
    CHECK(title_text(TitleState{}) == "lol");
}

TEST_CASE("app: the bell rings once on entering a final state", "[app]") {
    CHECK_FALSE(rings_bell(RunState::idle, RunState::working));
    CHECK(rings_bell(RunState::working, RunState::done));
    CHECK(rings_bell(RunState::working, RunState::blocked));
    CHECK(rings_bell(RunState::working, RunState::stopped));
    CHECK(rings_bell(RunState::working, RunState::asking)); // someone has to look
    CHECK_FALSE(rings_bell(RunState::done, RunState::done));
}

TEST_CASE("app: a headless run's end sets the title, and rings only for a person", "[app]") {
    TitleState s;
    s.repo = "site";
    s.state = RunState::asking;
    s.reason = "2 questions";
    CHECK(end_signal(s) == "\x1b]2;? lol · site · 2 questions\a\a");
    s.state = RunState::blocked;
    s.reason = "needs \x1b]52;c;eA==\apayment"; // a provider's words
    CHECK(end_signal(s) == "\x1b]2;⏸ lol · site · needs payment\a\a");
    s.state = RunState::done;
    CHECK(end_signal(s) == "\x1b]2;✓ lol · site · done\a");
}
