// `kill -9` at every point of a run, then `lol -c`: the run is done as if nothing had happened, no
// message stands twice or without its other half, only the step that was cut may run again, and
// nothing in lol.db still counts for the lol that is gone.
#include "lol/store/db.hpp"

#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/long_run.hpp"
#include "support/scripted_model.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr std::size_t kSteps = 3;

Block step(std::size_t n, std::string_view first = {}) {
    return Call{std::format("step-{}-id", n),
                "bash",
                std::format(R"({{"command":"{}echo step-{} >> steps.log"}})", first, n)};
}

const Say kReport{"All steps ran.\nChanged: steps.log.\nVerified: read it.\nDeferred: "
                  "nothing.\nNext: nothing."};

std::size_t times(std::string_view text, std::string_view what) {
    std::size_t n = 0;
    for (auto at = text.find(what); at != text.npos; at = text.find(what, at + what.size())) {
        ++n;
    }
    return n;
}

int count(lol::store::Db& db, const std::string& query) {
    return db.raw().execAndGet(query).getInt();
}

// Goes on with the run lol was killed in; `cut` = the step that may have run twice, 0 = none.
void check_goes_on(const LolWorld& world,
                   const FixtureRepo& repo,
                   const ScriptedModel& model,
                   std::size_t cut) {
    const auto resumed = world.run(repo.root(), {"-c", "-p", "RESUMED-LINE go on"});
    REQUIRE(resumed.has_value());
    INFO(show(*resumed) << model.misses_text());
    CHECK(resumed->exit.code == 0);
    CHECK(model.misses().empty());

    auto db = lol::store::Db::open(world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    CHECK(count(*db, "SELECT COUNT(*) FROM sessions") == 1);
    CHECK(count(*db, "SELECT COUNT(*) FROM sessions WHERE status = 'done'") == 1);
    const auto holding = [&db](std::string_view text) {
        return count(
            *db, std::format("SELECT COUNT(*) FROM messages WHERE content_json LIKE '%{}%'", text));
    };
    for (std::size_t n = 1; n <= kSteps; ++n) {
        INFO("step " << n);
        CHECK(holding(std::format("step-{}-id", n)) == 2); // its call and its result
    }
    CHECK(holding("RESUMED-LINE") == 1);
    CHECK(count(*db,
                "SELECT COUNT(*) FROM messages a JOIN messages b ON b.session_id = a.session_id "
                "AND b.seq = a.seq + 1 AND b.role = a.role") == 0);
    CHECK(count(*db, "SELECT COUNT(*) FROM heavy_slots") == 0);
    CHECK(count(*db, "SELECT COUNT(*) FROM heavy_queue") == 0);
    CHECK(count(*db, "SELECT COUNT(*) FROM procs") == 0);

    const auto log = repo.read("steps.log").value_or("");
    for (std::size_t n = 1; n <= kSteps; ++n) {
        INFO("step " << n << "\n" << log);
        const auto ran = times(log, std::format("step-{}\n", n));
        CHECK(ran >= 1);
        CHECK(ran <= (n == cut ? 2U : 1U));
    }
}

} // namespace

TEST_CASE("e2e: lol killed while any request is out goes on where it was", "[e2e]") {
    // One for each step, the report, and the judge.
    for (std::size_t at = 1; at <= kSteps + 2; ++at) {
        INFO("killed at request " << at);
        ScriptedModel model{"claude-e2e-1"};
        model.main({{step(1)}, {step(2)}, {step(3)}, {kReport}});
        model.judge({ScriptedModel::met()});
        const auto asked = std::make_shared<std::atomic<std::size_t>>(0);
        const auto gone = std::make_shared<std::atomic<bool>>(false);
        auto provider = FakeProvider::start(
            [answer = model.responder(), asked, gone, at](const HttpRequest& request) {
                if (request.method == "POST" && ++*asked == at) {
                    while (!*gone) { // until lol is
                        std::this_thread::sleep_for(5ms);
                    }
                }
                return answer(request);
            });
        REQUIRE(provider.has_value());
        auto repo = FixtureRepo::create("calc", {.with_origin = false});
        REQUIRE(repo.has_value());
        const LolWorld world{(*provider)->base_url()};
        auto lol = world.start(repo->root(), {"-p", "FIRST-LINE run the three steps"}, false);
        REQUIRE(lol.has_value());
        const bool came = lol->read_until(30s, [&] { return *asked >= at; });
        lol->signal(SIGKILL);
        const auto ended = lol->wait(20s);
        *gone = true;
        REQUIRE(came);
        REQUIRE(ended.has_value());

        check_goes_on(world, *repo, model, 0);
    }
}

TEST_CASE("e2e: lol killed while any of its commands runs goes on with that command", "[e2e]") {
    for (std::size_t at = 1; at <= kSteps; ++at) {
        INFO("killed in step " << at);
        ScriptedModel model{"claude-e2e-1"};
        std::vector<ScriptedModel::Turn> turns;
        for (std::size_t n = 1; n <= kSteps; ++n) {
            // Once: the same call is asked for again after the resume.
            turns.push_back({step(n,
                                  n == at ? "mkdir killed 2>/dev/null && { kill -9 $PPID; sleep "
                                            "30; }; "
                                          : "")});
        }
        turns.push_back({kReport});
        model.main(std::move(turns));
        model.judge({ScriptedModel::met()});
        auto provider = FakeProvider::start(model.responder());
        REQUIRE(provider.has_value());
        auto repo = FixtureRepo::create("calc", {.with_origin = false});
        REQUIRE(repo.has_value());
        const LolWorld world{(*provider)->base_url()};
        auto lol = world.start(repo->root(), {"-p", "FIRST-LINE run the three steps"}, false);
        REQUIRE(lol.has_value());
        const auto ended = lol->wait(30s);
        REQUIRE((ended.has_value() && ended->signal == SIGKILL));

        check_goes_on(world, *repo, model, at);
    }
}

TEST_CASE("e2e: the command lol was killed in is named to the model that goes on", "[e2e]") {
    // A step is stored once it is over: nothing said that `gh pr create` had run, and a model that
    // sent it again had two PRs. Not in the run's first change: that is saved as such anyway.
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Call{"first-id", "bash", R"({"command":"echo first > first.txt"})"}},
                {Call{"open-id",
                      "bash",
                      R"({"command":"mkdir killed 2>/dev/null && { gh pr create --title 'THE-PR' )"
                      R"(--body 'x'; kill -9 $PPID; sleep 30; }; echo went on"})"}},
                {kReport}});
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    LolWorld world{(*provider)->base_url()};
    const auto gh_log = with_fake_gh(world);
    auto lol = world.start(repo->root(), {"-p", "open the PR"}, false);
    REQUIRE(lol.has_value());
    const auto ended = lol->wait(30s);
    REQUIRE((ended.has_value() && ended->signal == SIGKILL));
    constexpr std::string_view kLost = "These calls were under way and their results are lost";
    REQUIRE((*provider)->posts_with(kLost) == 0);

    const auto resumed = world.run(repo->root(), {"-c", "-p", "go on"});
    REQUIRE(resumed.has_value());
    INFO(show(*resumed) << model.misses_text());
    CHECK(resumed->exit.code == 0);
    const auto asked = (*provider)->requests();
    CHECK(std::ranges::any_of(asked, [&](const HttpRequest& request) {
        const auto at = request.body.find(kLost);
        return at != std::string::npos &&
               request.body.substr(at, 1000).contains("gh pr create --title 'THE-PR'");
    }));
    std::ifstream calls(gh_log);
    CHECK(times(std::string{std::istreambuf_iterator<char>(calls), {}}, "pr create") == 1);
    auto db = lol::store::Db::open(world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    CHECK(count(*db, "SELECT COUNT(*) FROM sessions WHERE run_json LIKE '%under_way%'") == 0);
}
