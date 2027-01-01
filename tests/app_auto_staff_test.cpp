// The facts behind auto staff, gathered from a fake provider and a fake score index.

#include "lol/app/auto_staff.hpp"

#include "support/provider_fakes.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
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
           std::abs(a.plan_price - b.plan_price) < 1e-9 &&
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
    std::set<std::string> hanging;                             // hosts that never answer
    std::function<void()> on_hang;                             // when one of them is asked
    std::function<boost::asio::awaitable<void>()> before_list; // each answer waits for it

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    request(net::Request request) override {
        urls.push_back(request.url);
        if (std::ranges::any_of(hanging, [&](const auto& h) { return request.url.contains(h); })) {
            if (on_hang) {
                on_hang();
            }
            boost::asio::steady_timer forever(co_await boost::asio::this_coro::executor,
                                              boost::asio::steady_timer::time_point::max());
            co_await forever.async_wait(boost::asio::use_awaitable);
        }
        if (request.url.contains("epoch.ai")) {
            CHECK_FALSE(net::find_header(request.headers, "authorization").has_value());
            co_return response(scores_status, scores);
        }
        if (request.url.contains("models.dev")) {
            co_return response(200, "{}");
        }
        if (before_list) {
            co_await before_list();
        }
        co_return response(200, list);
    }

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    stream(net::Request /*request*/, net::OnChunk /*on*/) override {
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
    std::string third; // the profile of `more`; "job": main's own
    std::string mains = "https://one.example.test/v1";
    std::string mores = "https://three.example.test/v1";
    std::vector<config::Provider> providers{
        {.name = "work", .profile = "job", .url = mains, .key = "k"},
        {.name = "mine", .profile = "home", .url = "https://two.example.test/v1", .key = "k"},
        {.name = "more", .profile = third, .url = mores, .key = "k"}};
    std::chrono::milliseconds first_use = std::chrono::minutes{5}; // a wait by accident shows
    app::ModelHub hub{
        providers,
        keys,
        {.transport = web, .cache = kv, .clock = clock, .gauge = gauge, .catalog = catalog}};
    boost::asio::io_context io;
    app::ListRefresher refresher{io.get_executor()};

    app::AutoStaff staff() {
        return app::AutoStaff{{.hub = hub,
                               .transport = web,
                               .cache = kv,
                               .clock = clock,
                               .refresher = refresher,
                               .first_use = first_use}};
    }

    agent::StaffPicks pick(const std::string& main) { return run(staff().pick(main)); }

    explicit World(std::string profile_of_more = "home") : third(std::move(profile_of_more)) {}

    World(std::string profile_of_more, std::string url_of_main, std::string url_of_more)
        : third(std::move(profile_of_more))
        , mains(std::move(url_of_main))
        , mores(std::move(url_of_more)) {}
};

boost::asio::awaitable<void>
once_both_are_asked(const Web& web,
                    std::vector<std::shared_ptr<boost::asio::steady_timer>>& waiting) {
    if (web.asked("one.example.test") > 0 && web.asked("three.example.test") > 0) {
        for (const auto& timer : waiting) {
            timer->cancel();
        }
        waiting.clear(); // none outlives the io_context it is on; who waits holds its own
        co_return;
    }
    auto both = std::make_shared<boost::asio::steady_timer>(
        co_await boost::asio::this_coro::executor, boost::asio::steady_timer::time_point::max());
    waiting.push_back(both);
    (void)co_await both->async_wait(boost::asio::as_tuple(boost::asio::use_awaitable));
}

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

TEST_CASE("auto staff: main on its fastest host is staffed as on any", "[app][staff]") {
    World w;
    const auto plain = w.pick("work/z-ai/glm-5.4");
    const auto fastest = w.pick("work/z-ai/glm-5.4:nitro");
    CHECK(fastest.main.value_or(agent::Pick{}).ref == "work/z-ai/glm-5.4:nitro");
    CHECK(fastest.plan == plain.plan);
    CHECK(fastest.worker == plain.worker);
}

TEST_CASE("auto staff: a coding plan is not left for an API key beside it", "[app][staff]") {
    // Neither list says how it is paid; the urls do.
    const std::string plan = "https://api.z.ai/api/coding/paas/v4";
    const std::string api = "https://openrouter.ai/api/v1";
    World w{"job", plan, api};
    const auto picks = w.pick("work/z-ai/glm-5.4");
    for (const auto* ref : {&picks.plan, &picks.worker, &picks.explore, &picks.compact}) {
        CHECK(ref->starts_with("work/"));
    }
    for (const auto& p : picks.choices) {
        CHECK(p.ref.starts_with("work/"));
    }
}

TEST_CASE("auto staff: picks from main's profile only, and asks for the scores once",
          "[app][staff]") {
    World w;
    const auto picks = w.pick("work/z-ai/glm-5.4");
    CHECK(picks.plan == "work/anthropic/claude-fable-5.2");
    CHECK(picks.worker == "work/deepseek/deepseek-v4.1-flash-1017");
    for (const auto& p : picks.choices) {
        CHECK(p.ref.starts_with("work/"));
    }
    CHECK(w.web.asked("two.example.test") == 0); // a work model never asks a personal account
    CHECK(w.web.asked("three.example.test") == 0);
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

TEST_CASE("auto staff: a provider that hangs on its first list is passed over, the others count",
          "[app][staff]") {
    // Failure first: its timeout ended the whole pick, so every role stayed on main.
    World w{"job"};
    w.first_use = std::chrono::milliseconds{50};
    w.web.hanging = {"three.example.test"};
    const auto picks = w.pick("work/z-ai/glm-5.4");
    CHECK(w.web.asked("three.example.test") > 0);
    CHECK(picks.plan == "work/anthropic/claude-fable-5.2");
    CHECK(picks.worker == "work/deepseek/deepseek-v4.1-flash-1017");
}

TEST_CASE("auto staff: a score index that hangs is no index: prices stand for strength",
          "[app][staff]") {
    World w{"job"};
    w.first_use = std::chrono::milliseconds{50};
    w.web.hanging = {"epoch.ai"};
    CHECK(w.pick("work/z-ai/glm-5.4").any());
    CHECK(w.web.asked("epoch.ai") == 1);
}

TEST_CASE("auto staff: when every provider hangs, main does it all", "[app][staff]") {
    World w{"job"};
    w.first_use = std::chrono::milliseconds{50};
    w.web.hanging = {"one.example.test", "three.example.test"};
    const auto picks = w.pick("work/z-ai/glm-5.4");
    CHECK_FALSE(picks.any());
    CHECK(picks.worker == "work/z-ai/glm-5.4");
    CHECK(w.web.asked("one.example.test") == 1);
    CHECK(w.web.asked("three.example.test") == 1);
    CHECK(w.web.asked("epoch.ai") == 0); // nothing to choose from
}

TEST_CASE("auto staff: the providers are asked side by side", "[app][staff]") {
    // No list comes before both providers were asked: one after another, the first would wait
    // for ever.
    World w{"job"};
    std::vector<std::shared_ptr<boost::asio::steady_timer>> waiting;
    w.web.before_list = [&] { return once_both_are_asked(w.web, waiting); };
    // Both serve it, at one price.
    CHECK(w.pick("work/z-ai/glm-5.4").plan.ends_with("/anthropic/claude-fable-5.2"));
}

TEST_CASE("auto staff: an Esc while a provider hangs ends the pick at once", "[app][staff]") {
    World w{"job"}; // a list may take five minutes here: only the Esc ends this in time
    w.web.hanging = {"three.example.test"};
    boost::asio::cancellation_signal esc;
    w.web.on_hang = [&] {
        boost::asio::post(w.io, [&] { esc.emit(boost::asio::cancellation_type::terminal); });
    };
    auto staff = w.staff();
    std::optional<agent::StaffPicks> picks;
    std::exception_ptr error;
    boost::asio::co_spawn(
        w.io,
        staff.pick("work/z-ai/glm-5.4"),
        boost::asio::bind_cancellation_slot(
            esc.slot(), [&](std::exception_ptr e, std::optional<agent::StaffPicks> got) {
                error = std::move(e);
                picks = std::move(got);
            }));
    w.io.run();
    CHECK_FALSE(error);
    CHECK_FALSE(must(picks).any());
    CHECK(w.web.asked("epoch.ai") == 0); // not taken for a provider to pass over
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
