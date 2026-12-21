// The facts behind auto staff, gathered from a fake provider and a fake score index.

#include "lol/app/auto_staff.hpp"

#include "support/provider_fakes.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace lol;
using namespace lol::provider::testing;

namespace {

std::string staff_file(std::string_view name) {
    return read_file(std::filesystem::path(LOL_SOURCE_DIR) / "tests/fixtures/staff" / name);
}

// Equal but for the last digit of a price: Boost.JSON reads numbers fast, not exactly.
bool same(const agent::StaffPicks& a, const agent::StaffPicks& b) {
    const auto pick = [](const agent::Pick& x, const agent::Pick& y) {
        return x.ref == y.ref && x.family == y.family && x.score == y.score &&
               std::abs(x.price - y.price) < 1e-9;
    };
    return a.main && b.main && pick(*a.main, *b.main) && a.plan == b.plan && a.worker == b.worker &&
           a.explore == b.explore && a.compact == b.compact &&
           std::ranges::equal(a.judges, b.judges, pick) &&
           std::ranges::equal(a.choices, b.choices, pick);
}

// OpenRouter's list for every provider, and Epoch's file.
class Web final : public provider::Transport {
public:
    std::vector<std::string> urls;
    unsigned scores_status = 200;
    std::string scores = staff_file("eci-scores-2026-12-16.csv");
    std::string list = staff_file("openrouter-2026-12-16.json");

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    request(net::Request request) override {
        urls.push_back(request.url);
        if (request.url.contains("epoch.ai")) {
            CHECK_FALSE(net::find_header(request.headers, "authorization").has_value());
            co_return response(scores_status, scores);
        }
        if (request.url.contains("models.dev")) {
            co_return response(200, "{}");
        }
        co_return response(200, list);
    }

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    stream(net::Request /*request*/, std::function<bool(std::span<const char>)> /*on*/) override {
        co_return response(500, "");
    }

    [[nodiscard]] auto asked(std::string_view host) const {
        return std::ranges::count_if(urls, [&](const auto& u) { return u.contains(host); });
    }
};

struct World {
    Web web;
    MemoryKv kv;
    FakeClock clock;
    provider::FuelGauge gauge;
    provider::Catalog catalog{web, kv, clock};
    config::KeyResolver keys{[](std::string_view) -> std::optional<std::string> { return {}; }, {}};
    std::vector<config::Provider> providers{
        {.name = "work", .profile = "job", .url = "https://one.example.test/v1", .key = "k"},
        {.name = "mine", .profile = "home", .url = "https://two.example.test/v1", .key = "k"}};
    app::ModelHub hub{
        providers,
        keys,
        {.transport = web, .cache = kv, .clock = clock, .gauge = gauge, .catalog = catalog}};
    boost::asio::io_context io;
    app::ListRefresher refresher{io.get_executor()};
    app::AutoStaff staff{
        {.hub = hub, .transport = web, .cache = kv, .clock = clock, .refresher = refresher}};

    agent::StaffPicks pick(const std::string& main) { return run(staff.pick(main)); }
};

} // namespace

TEST_CASE("auto staff: one model or an unknown main leaves everything on main", "[app][staff]") {
    World w;
    w.web.list = R"({"data":[{"id":"z-ai/glm-5.4"}]})"; // nothing to choose: nobody asks Epoch
    const auto picks = w.pick("work/z-ai/glm-5.4");
    CHECK_FALSE(picks.any());
    CHECK(picks.worker == "work/z-ai/glm-5.4");
    CHECK(w.web.asked("epoch.ai") == 0);
    CHECK_FALSE(w.pick("nobody/model").any());
}

TEST_CASE("auto staff: without the score index, prices stand for strength", "[app][staff]") {
    World w;
    SECTION("the index is gone") {
        w.web.scores_status = 404;
    }
    SECTION("the index has other columns") {
        w.web.scores = "model,points\nGLM,3\n";
    }
    const auto picks = w.pick("work/z-ai/glm-5.4");
    CHECK(w.web.asked("epoch.ai") == 1);
    CHECK(picks.any()); // pick_staff by price (agent/staffing.cpp), not all on main
    for (const auto* ref : {&picks.plan, &picks.worker, &picks.explore}) {
        CHECK(ref->starts_with("work/")); // never another profile
    }
}

TEST_CASE("auto staff: picks from main's profile only, and asks for the scores once",
          "[app][staff]") {
    World w;
    const auto picks = w.pick("work/z-ai/glm-5.4");
    CHECK(picks.plan == "work/anthropic/claude-fable-5.2");
    CHECK(picks.worker == "work/meta/muse-ember-1.1");
    for (const auto& p : picks.choices) {
        CHECK(p.ref.starts_with("work/"));
    }
    CHECK(w.web.asked("two.example.test") == 0); // a work model never asks a personal account
    CHECK(w.pick("work/z-ai/glm-5.3").any());
    CHECK(w.web.asked("epoch.ai") == 1);

    // Old scores still answer; asking again is the refresher's, in the background.
    w.clock.advance(provider::Catalog::kTtl);
    w.web.scores_status = 503;
    CHECK(same(w.pick("work/z-ai/glm-5.4"), picks));
    CHECK(w.web.asked("epoch.ai") == 1);
    w.io.run();
    CHECK(w.web.asked("epoch.ai") == 2);
    CHECK(same(w.pick("work/z-ai/glm-5.4"), picks));
    w.io.restart();
    w.io.run(); // still too old, so that pick asked once more: the refresher waits for its job
}

TEST_CASE("auto staff: a resumed session has the staff it was saved with", "[app][staff]") {
    World w;
    const auto picks = w.pick("work/z-ai/glm-5.4");
    const auto saved = boost::json::serialize(app::to_json(picks));
    const auto back = app::picks_from_json(boost::json::parse(saved));
    REQUIRE(back);
    CHECK(same(back.value_or(agent::StaffPicks{}), picks));
    for (const auto* old : {"[]", "{}", R"({"main":{"ref":"x"}})", "null"}) {
        CHECK_FALSE(app::picks_from_json(boost::json::parse(old)).has_value());
    }
}

TEST_CASE("auto staff: on unless LOL_AUTO_STAFF=0", "[app][staff]") {
    const auto env = [](std::optional<std::string> value) {
        return [value](std::string_view name) -> std::optional<std::string> {
            return name == "LOL_AUTO_STAFF" ? value : std::nullopt;
        };
    };
    CHECK(lol::app::auto_staff_on(env(std::nullopt)));
    CHECK(lol::app::auto_staff_on(env("1")));
    CHECK(lol::app::auto_staff_on(env("yes")));
    CHECK_FALSE(lol::app::auto_staff_on(env("0")));
}

TEST_CASE("auto staff: saved picks are kept only while every one is in main's profile",
          "[app][staff]") {
    const std::vector<lol::config::Provider> providers{
        {.name = "work", .profile = "", .url = "https://w.test", .key = "k"},
        {.name = "work2", .profile = "", .url = "https://w2.test", .key = "k"},
        {.name = "personal.or", .profile = "personal", .url = "https://p.test", .key = "k"}};
    lol::agent::StaffPicks picks;
    picks.main = lol::agent::Pick{.ref = "work/a", .family = "a", .score = {}, .price = 1};
    picks.plan = "work2/b";
    picks.worker = "work/a";
    CHECK(lol::app::picks_in_profile(picks, providers));
    picks.judges.push_back({.ref = "personal.or/c", .family = "c", .score = {}, .price = 1});
    CHECK_FALSE(lol::app::picks_in_profile(picks, providers)); // moved to a personal account
    picks.judges.clear();
    picks.explore = "gone/d";
    CHECK_FALSE(lol::app::picks_in_profile(picks, providers)); // its provider left the config
}
