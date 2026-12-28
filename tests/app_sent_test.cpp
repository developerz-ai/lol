// What a run keeps of the last request, so that the vendor's cache of the conversation holds.
#include "lol/agent/files.hpp"
#include "lol/app/sent.hpp"
#include "lol/app/unfinished.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

using lol::app::environment_news;
using lol::app::go_on;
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
                .at = 100 * kMinute,
                .prompt = "RULE-ONE",
                .known = "RULE-TWO"};
}

// The cached part of a system prompt whose CLAUDE.md says `rule`.
std::string prompt(std::string_view rule, std::string_view own = "SYS") {
    return std::format("{}\n# Project instructions\nThey win.\n<instructions "
                       "path=\"/r/CLAUDE.md\">\n{}\n</instructions>\n\n\n# Skills\nLoad one.\n"
                       "- verify: before done\n",
                       own,
                       rule);
}

// Sent behind `then`, told `known` since.
Sent behind(const std::string& then, std::string known = {}) {
    auto out = sent();
    out.stable = lol::agent::fnv1a(then);
    out.prompt = then;
    out.known = std::move(known);
    return out;
}

constexpr std::int64_t kLong = 100'000; // tokens cached

} // namespace

TEST_CASE("sent: kept with the session, and a damaged or older record is none", "[app]") {
    WorkState state;
    state.sent = sent();
    CHECK(work_state_from(to_json(state)).sent == sent());

    // The texts are there only for a main that was told something: every row is read by the list
    // of sessions, and an older lol, which knows neither, goes by the hash.
    state.sent.known.clear();
    CHECK_FALSE(to_json(state).contains("RULE-ONE"));
    CHECK(work_state_from(to_json(state)).sent.stable == sent().stable);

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

TEST_CASE("sent: warm for an hour, for the same model", "[app]") {
    const auto s = sent();
    CHECK(s.warm(s.model, s.at));
    CHECK(s.warm(s.model, s.at + 59 * kMinute));
    CHECK_FALSE(s.warm(s.model, s.at + 60 * kMinute));
    CHECK_FALSE(s.warm(s.model, s.at - 1)); // the clock went back
    CHECK_FALSE(s.warm("router/claude-sonnet-5-5", s.at));
    CHECK_FALSE(Sent{}.warm("", 0));
}

TEST_CASE("sent: a long warm conversation keeps its prompt, and main is told what changed",
          "[app]") {
    const auto then = prompt("RULE-ONE");
    const auto now = prompt("RULE-TWO");
    const auto next = go_on(behind(then), now, true, kLong);
    CHECK(next.behind);
    CHECK(next.news.contains("\nRULE-TWO\n"));

    // The new prompt, which says it all: cold, short, or an older lol's record without the text.
    CHECK_FALSE(go_on(behind(then), now, false, 0).behind);
    CHECK_FALSE(go_on(behind(then), now, true, 0).behind); // the vendor kept it five minutes
    CHECK_FALSE(go_on(behind(then), now, true, 15'000).behind);
    CHECK(go_on(behind(then), now, true, 15'000).news.empty());
    auto older = behind(then);
    older.prompt.clear();
    CHECK_FALSE(go_on(older, now, true, kLong).behind);
    CHECK(go_on(older, now, true, kLong).news.empty());
    // Another version's prompt differs in what nobody can be told.
    CHECK_FALSE(go_on(behind(then), prompt("RULE-TWO", "NEW SYS"), true, kLong).behind);

    // Nothing changed: as cached as it is, however short.
    CHECK(go_on(behind(then), then, true, 1).behind);
    CHECK(go_on(older, then, true, 1).behind);
    CHECK_FALSE(go_on(older, then, false, 0).behind);
    CHECK(go_on(behind(then), then, true, 1).news.empty());
}

TEST_CASE("sent: news as long as a tenth of the conversation is dearer than a new prompt",
          "[app]") {
    const auto then = behind(prompt("RULE-ONE"));
    const auto big = prompt(std::string(30'000, 'x')); // 7.5k tokens
    CHECK_FALSE(go_on(then, big, true, 60'000).behind);
    CHECK(go_on(then, big, true, 120'000).behind);
}

TEST_CASE("sent: main is told once, of a second change too, and of one taken back", "[app]") {
    const auto one = prompt("RULE-ONE");
    const auto two = prompt("RULE-TWO");
    const auto told = behind(one, two);
    const auto again = go_on(told, two, true, kLong);
    CHECK(again.behind);
    CHECK(again.news.empty());

    const auto three = go_on(told, prompt("RULE-THREE"), true, kLong);
    CHECK(three.behind);
    CHECK(three.news.contains("RULE-THREE"));

    // The prompt says it again, but what main was told stands after it.
    const auto back = go_on(told, one, true, kLong);
    CHECK(back.behind);
    CHECK(back.news.contains("RULE-ONE"));
    // Also when the conversation is cold and the prompt is a new one.
    CHECK_FALSE(go_on(told, prompt("RULE-THREE"), false, 0).behind);
    CHECK(go_on(told, prompt("RULE-THREE"), false, 0).news.contains("RULE-THREE"));
    CHECK(go_on(told, two, false, 0).news.empty());
}

TEST_CASE("sent: a conversation that is not cached as it was keeps what main was told", "[app]") {
    // Failure first: with a masked key in it nothing at all was kept, and main went by the text it
    // was told last, whatever the file said by then.
    const auto kept = behind(prompt("RULE-ONE"), prompt("RULE-TWO")).uncached();
    CHECK_FALSE(kept.warm(kept.model, sent().at));
    const auto next = go_on(kept, prompt("RULE-THREE"), false, 0);
    CHECK_FALSE(next.behind);
    CHECK(next.news.contains("RULE-THREE"));
    WorkState state;
    state.sent = kept;
    CHECK(work_state_from(to_json(state)).sent == kept);
}

TEST_CASE("sent: main knows what it was told once it took the reminder", "[app]") {
    // Failure first: an Esc between the two, lol closed, and the next one took it for told.
    lol::app::MainKnows knows{.known = "ONE", .queued = {}};
    knows.queued = "TWO";
    knows.took(false);
    CHECK(knows.known == "ONE");
    CHECK(knows.latest() == "TWO");
    knows.took(true);
    CHECK(knows.known == "TWO");
    knows.took(true); // nothing more waits
    CHECK(knows.known == "TWO");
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
