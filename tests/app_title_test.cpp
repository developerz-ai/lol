#include "lol/app/title.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace lol::app;

TEST_CASE("app: osc_title strips control characters so a title cannot inject escapes", "[app]") {
    CHECK(osc_title("a\x1b]0;evil\x07z\n") == "\x1b]0;a]0;evilz\a");
}

TEST_CASE("app: title_text follows the fleet layout", "[app]") {
    TitleState s{.repo = "treasury",
                 .state = RunState::working,
                 .stage = "build",
                 .percent = 60,
                 .eta_s = 25 * 60,
                 .prs_left = 2,
                 .reason = {}};
    CHECK(title_text(s) == "lol · treasury · build 60% · ~25m · 2 PRs");
    s.prs_left = 1;
    s.eta_s = 2 * 3600 + 10;
    CHECK(title_text(s) == "lol · treasury · build 60% · ~2h · 1 PR");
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
    CHECK_FALSE(rings_bell(RunState::done, RunState::done));
}

TEST_CASE("app: TitleWriter writes only changes, and nothing when disabled", "[app]") {
    std::string out;
    TitleWriter off{[&](std::string_view s) { out += s; }, false};
    off.update(TitleState{.repo = "r",
                          .state = RunState::done,
                          .stage = {},
                          .percent = {},
                          .eta_s = {},
                          .prs_left = 0,
                          .reason = {}});
    CHECK(out.empty());

    TitleWriter on{[&](std::string_view s) { out += s; }, true};
    TitleState s{.repo = "r",
                 .state = RunState::working,
                 .stage = {},
                 .percent = {},
                 .eta_s = {},
                 .prs_left = 0,
                 .reason = {}};
    on.update(s);
    CHECK(out == "\x1b]0;lol · r\a");
    out.clear();
    on.update(s);
    CHECK(out.empty());
    s.state = RunState::done;
    on.update(s);
    CHECK(out == "\x1b]0;✓ lol · r · done\a\a");
    out.clear();
    on.reset();
    CHECK(out == "\x1b]0;lol\a");
}
