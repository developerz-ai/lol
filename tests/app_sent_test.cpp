// What a run keeps of the last request, so that the vendor's cache of the conversation holds.
#include "lol/app/sent.hpp"
#include "lol/app/unfinished.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <limits>
#include <string>

using lol::app::environment_news;
using lol::app::Sent;
using lol::app::sent_from;
using lol::app::to_json;
using lol::app::work_state_from;
using lol::app::WorkState;

namespace {

constexpr std::int64_t kMinute = std::chrono::nanoseconds{std::chrono::minutes{1}}.count();

Sent sent() {
    return Sent{.model = "router/claude-opus-5-5",
                .stable = std::numeric_limits<std::uint64_t>::max(), // no double holds it
                .tail = "# Environment\n- date: 2026-12-23",
                .told = "# Environment\n- date: 2026-12-24",
                .prefix = 7,
                .at = 100 * kMinute};
}

} // namespace

TEST_CASE("sent: kept with the session, and a damaged or older record is none", "[app]") {
    WorkState state;
    state.sent = sent();
    CHECK(work_state_from(to_json(state)).sent == sent());

    CHECK(work_state_from(R"({"todo":[]})").sent == Sent{}); // an older lol's
    CHECK(work_state_from(to_json(WorkState{})).sent == Sent{});
    for (const auto* broken : {R"({"sent":7,"todo":[]})",
                               R"({"sent":{},"todo":[]})",
                               R"({"sent":{"model":"m","stable":"x","prefix":"1","at":1}})",
                               R"({"sent":{"model":"m","stable":"1","prefix":"-1","at":1}})",
                               R"({"sent":{"model":"m","stable":"1","prefix":"1","at":"1"}})"}) {
        CAPTURE(broken);
        CHECK(work_state_from(broken).sent == Sent{});
    }
}

TEST_CASE("sent: warm for an hour, for the same model behind the same prompt", "[app]") {
    const auto s = sent();
    CHECK(s.warm(s.model, s.stable, s.at));
    CHECK(s.warm(s.model, s.stable, s.at + 59 * kMinute));
    CHECK_FALSE(s.warm(s.model, s.stable, s.at + 60 * kMinute));
    CHECK_FALSE(s.warm(s.model, s.stable, s.at - 1)); // the clock went back
    CHECK_FALSE(s.warm("router/claude-sonnet-5-5", s.stable, s.at));
    CHECK_FALSE(s.warm(s.model, s.stable - 1, s.at));
    CHECK_FALSE(Sent{}.warm("", 0, 0));
}

TEST_CASE("sent: main is told what of its environment changed, and no more", "[app]") {
    const std::string then = "# Environment\n- cwd: /repo\n- scratchpad: /tmp/lol-1/a (notes)\n"
                             "- date: 2026-12-23\n- git: branch main, 0 changed\n"
                             "- tree (2 levels):\n  a.txt";
    CHECK(environment_news(then, then).empty());

    auto now = then;
    now.replace(now.find("lol-1/a"), 7, "lol-1/b");
    const auto news = environment_news(then, now);
    CHECK(news.contains("- scratchpad: /tmp/lol-1/b (notes)")); // the old one is deleted
    CHECK_FALSE(news.contains("cwd"));
    CHECK_FALSE(news.contains("tree"));

    // A file more: that it changed, never the list again.
    const auto grown = environment_news(then, then + "\n  b.txt");
    CHECK(grown.contains("- tree"));
    CHECK_FALSE(grown.contains("b.txt"));

    // No scratchpad could be made this time: the one in the prompt is gone all the same.
    auto none = then;
    const auto at = none.find("- scratchpad");
    none.erase(at, none.find('\n', at) + 1 - at);
    CHECK(environment_news(then, none).contains("- scratchpad: none"));
}
