#include "lol/agent/compact.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/loop.hpp"
#include "lol/agent/mailbox.hpp"
#include "lol/agent/repeat.hpp"

#include "support/agent_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
using lol::provider::Role;

Message tool_turn(std::string id, std::string content) {
    Message m;
    m.role = Role::tool;
    m.parts.emplace_back(lol::provider::ToolResult{std::move(id), std::move(content)});
    return m;
}

// n rounds of: assistant calls bash, tool answers with `body`.
Messages rounds(int n, const std::string& body) {
    Messages h{user_message("start")};
    for (int i = 0; i < n; ++i) {
        auto id = std::format("c{}", i);
        h.push_back(calls({call(id, "bash", {{"command", std::format("step {}", i)}})}));
        h.push_back(tool_turn(id, std::format("exit=0 (1 ms)\n{}", body)));
    }
    return h;
}

// A ledger entry as `pr` reports it; the rest of its fields unset.
PrEntry entry(int number, std::string state, std::string base = {}, std::string head = {}) {
    PrEntry e;
    e.number = number;
    e.state = std::move(state);
    e.base = std::move(base);
    e.head_sha = std::move(head);
    return e;
}

} // namespace

TEST_CASE("autocompact: bad arguments are rejected", "[agent][compact]") {
    CHECK_FALSE(CompactPolicy::parse("0%"));
    CHECK_FALSE(CompactPolicy::parse("101"));
    CHECK_FALSE(CompactPolicy::parse("half"));
    CHECK_FALSE(CompactPolicy::parse("50%%"));
    CHECK(CompactPolicy::parse("50%")->str() == "50%");
    CHECK(CompactPolicy::parse("60")->percent == 60);
    CHECK(CompactPolicy::parse("off")->str() == "off");
    CHECK(CompactPolicy::parse("auto")->str() == "auto");
}

TEST_CASE("threshold: 200k, or when a smaller window is full, override, off", "[agent][compact]") {
    // Failure first: a window of 1M compacted at 700k, and every step until then read all of it.
    CompactPolicy automatic;
    CHECK(compact_threshold(automatic, 1'000'000, 32'000) == 200'000);
    CHECK(compact_threshold(automatic, 500'000, 32'000) == 200'000);
    CHECK(compact_threshold(automatic, 400'000, 32'000) == 200'000);
    // A smaller one only when full, less the next reply and a 5 % margin: a summary at 90k costs
    // more than it saves.
    CHECK(compact_threshold(automatic, 200'000, 32'000) == 158'000);
    CHECK(compact_threshold(automatic, 128'000, 32'000) == 89'600);
    // No window compacts earlier than a smaller one.
    std::int64_t before = 0;
    for (std::int64_t window = 100'000; window <= 1'000'000; window += 1'000) {
        const auto at = compact_threshold(automatic, window, 32'000).value_or(0);
        CAPTURE(window);
        CHECK(at >= before);
        before = at;
    }
    auto half = *CompactPolicy::parse("50%");
    CHECK(compact_threshold(half, 1'000'000, 32'000) == 500'000);
    CHECK(compact_threshold(half, 200'000, 32'000) == 100'000);
    // Never past full, where the next request does not fit.
    const auto all = *CompactPolicy::parse("100%");
    CHECK(compact_threshold(all, 200'000, 32'000) == 200'000 - 32'000 - 10'000);
    CHECK(compact_threshold(all, 1'000'000, 32'000) == 1'000'000 - 32'000 - 50'000);
    CHECK(compact_threshold(*CompactPolicy::parse("90%"), 1'000'000, 32'000) == 900'000);
    CHECK_FALSE(compact_threshold(*CompactPolicy::parse("off"), 200'000, 32'000));

    // A prompt whose whole price jumps from 100k tokens on (Claude Haiku 5.5: five times) is
    // compacted just before that, not at 200k; the user's own word stands.
    CHECK(compact_threshold(automatic, 1'000'000, 32'000, 100'000) == 97'000);
    CHECK(compact_threshold(automatic, 1'000'000, 32'000, 272'000) == 200'000);
    CHECK(compact_threshold(automatic, 200'000, 32'000, 272'000) == 158'000);
    CHECK(compact_threshold(half, 1'000'000, 32'000, 100'000) == 500'000);
    CHECK_FALSE(compact_threshold(*CompactPolicy::parse("off"), 1'000'000, 32'000, 100'000));
}

TEST_CASE("estimate: last reported usage plus what came after", "[agent][compact]") {
    Messages h{user_message(std::string(4000, 'a'))};
    CHECK(estimate_tokens(h) == 1000);
    auto reply = say("ok");
    reply.usage = {5000, 100, 2000, 0};
    h.push_back(reply);
    h.push_back(user_message(std::string(400, 'b')));
    CHECK(estimate_tokens(h) == 7100 + 100);
}

TEST_CASE("elision: only tool output older than the last 10 turns, once", "[agent][compact]") {
    auto h = rounds(12, "line one\nline two");
    CHECK(elide_old_tool_output(h) == 2);
    const auto& first = std::get<lol::provider::ToolResult>(h[2].parts[0]);
    CHECK(first.content == "[elided: bash exit=0 (1 ms)]");
    const auto& kept = std::get<lol::provider::ToolResult>(h[6].parts[0]);
    CHECK(kept.content == "exit=0 (1 ms)\nline one\nline two");
    CHECK(elide_old_tool_output(h) == 0);
    auto short_h = rounds(5, "x");
    CHECK(elide_old_tool_output(short_h) == 0);
}

TEST_CASE("elision: the line that stays of an output holds no part of a key", "[agent][compact]") {
    // Failure first: it was cut at 160 bytes, and only then stored without the keys it still held.
    for (std::size_t at = 0; at <= kFakeKey.size(); at += 3) {
        CAPTURE(at);
        auto h = rounds(12, "x");
        std::get<lol::provider::ToolResult>(h.edit(2).parts[0]).content = keys_from(at, 400);
        REQUIRE(elide_old_tool_output(h, kElideAfterTurns, fake_keys()) == 2);
        const auto& stub = std::get<lol::provider::ToolResult>(h[2].parts[0]).content;
        CHECK(stub.starts_with("[elided: bash "));
        CHECK_FALSE(holds_part_of_key(stub));
    }
}

TEST_CASE("tail: starts at a boundary (never a bare tool result) and fits the budget",
          "[agent][compact]") {
    Messages h{user_message(std::string(400, 'o')), say("a"), user_message("recent"), say("b")};
    auto t = rounds(2, "y");
    h.append(t.begin() + 1, t.end());
    CHECK(verbatim_tail_start(h, 1'000'000) == 0);
    const auto s = verbatim_tail_start(h, 30);
    REQUIRE(s < h.size());
    CHECK(s > 0);
    CHECK(h[s].role != Role::tool);
    CHECK(verbatim_tail_start(h, 1) == h.size()); // nothing fits
}

TEST_CASE("tail: one long goal still keeps its latest tool exchanges", "[agent][compact]") {
    auto h = rounds(30, std::string(2000, 'z')); // one user turn, then ~15k tokens of tools
    const auto s = verbatim_tail_start(h, 1500);
    REQUIRE(s < h.size());
    CHECK(s > 0);
    CHECK(h[s].role == Role::assistant); // the call, with its result after it
}

TEST_CASE("elision: the provider's count stays the base, less what was elided",
          "[agent][compact]") {
    // What cannot be elided (call arguments, text) is in the provider's count and not in the
    // bytes: an estimate from bytes alone (18k for a real 80k) never reaches the threshold.
    auto h = rounds(12, std::string(4000, 'q'));
    h.edit(h.size() - 4).usage = {50'000, 100, 0, 0}; // an older reading: superseded by the last
    h.edit(h.size() - 2).usage = {60'000, 100, 30'000, 0};
    const auto before = estimate_tokens(h); // 90'100 + the last result's 1k
    REQUIRE(elide_old_tool_output(h) == 2);
    const auto after = estimate_tokens(h);
    const auto saved = before - after; // two results of ~4 KB: ~2k tokens
    CHECK(saved > 1'900);
    CHECK(saved < 2'100);
    CHECK(h[h.size() - 4].usage == lol::provider::Usage{});

    auto r = rounds(3, "x");
    auto read = [](std::string id) {
        return calls({call(std::move(id), "read", {{"path", "a.cpp"}})});
    };
    r.push_back(read("r1"));
    r.push_back(tool_turn("r1", std::string(8000, 'a')));
    r.push_back(read("r2"));
    r.push_back(tool_turn("r2", std::string(8000, 'A')));
    r.edit(r.size() - 2).usage = {80'000, 10, 0, 0};
    const auto read_before = estimate_tokens(r);
    REQUIRE(elide_superseded_reads(r, 1, *std::pmr::get_default_resource()) > 1'900);
    CHECK(estimate_tokens(r) > read_before - 2'100);
    CHECK(estimate_tokens(r) > 70'000);
}

TEST_CASE("summary: a failing compact call is an error, history untouched", "[agent][compact]") {
    FakeProvider p;
    p.push(FakeProvider::Reply(std::unexpected(fake_error(429, "slow down"))));
    auto h = rounds(3, "z");
    auto before = h.size();
    auto r = run_co(
        [](FakeProvider& model,
           Messages& history) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor c(model, "cheap", "SUMMARISE", 0);
            co_return co_await c.summarise(history, "sys", Pins{});
        },
        p,
        h);
    REQUIRE_FALSE(r);
    CHECK(r.error().message == "compaction failed: 429 — slow down");
    CHECK(h.size() == before);
}

TEST_CASE("summary: compact prompt last, summary + pins + verbatim tail", "[agent][compact]") {
    FakeProvider p;
    p.push(say("## Goal\nship it"));
    Messages h{user_message(std::string(200'000, 'o')), say("long ago")};
    h.push_back(user_message("the latest instruction"));
    h.push_back(say("on it"));
    Pins pins{"ship the parser", {"ctest passes"}, {"fix the overflow"}};
    auto r = run_co(
        [](FakeProvider& model,
           Messages& history,
           const Pins& pn) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor c(model, "cheap", "SUMMARISE", 0);
            co_return co_await c.summarise(history, "sys", pn);
        },
        p,
        h,
        pins);
    REQUIRE(r);
    auto req = p.requests().at(0);
    CHECK(req.model == "cheap");
    CHECK(req.system == "sys");
    CHECK(req.messages.size() == 5);
    CHECK(text_of(req.messages.back()) == "SUMMARISE");
    REQUIRE(h.size() == 5);
    auto head = text_of(h[0]);
    CHECK(head.starts_with("Summary of the session so far (compacted):\n\n## Goal\nship it"));
    CHECK(head.find("Goal (still in force after compaction):\nship the parser") !=
          std::string::npos);
    CHECK(head.find("- ctest passes") != std::string::npos);
    CHECK(head.find("The judge's last gaps:\n- fix the overflow") != std::string::npos);
    CHECK(text_of(h[1]) == "long ago"); // the tail may start at an assistant turn: no ack
    CHECK(text_of(h[2]) == "the latest instruction");
    CHECK(text_of(h[3]) == "on it");
    CHECK(text_of(h[4]) == "Continue from the summary."); // a request never ends on the assistant
}

TEST_CASE("summary: history at 3x the compact input is summarised in parts, then merged",
          "[agent][compact]") {
    FakeProvider p;
    int part = 0;
    p.respond([&](const lol::provider::Request& req) -> FakeProvider::Reply {
        const auto last = last_text(req);
        if (last.contains("Merge the parts' summaries")) {
            return say("## Goal\nmerged");
        }
        return say(std::format("summary of part {}", ++part));
    });
    auto h = rounds(48, std::string(2000, 'w')); // ~24k tokens against an 8k input
    h.insert(h.begin(), user_message("Summary of the session so far (compacted):\n\nDECISION-0"));
    h.erase(h.begin() + 1,
            h.begin() + 2); // the old summary is message 0, as after an earlier compaction
    auto r = run_co(
        [](FakeProvider& model,
           Messages& history) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor c(model, "cheap", "SUMMARISE", 8'000);
            co_return co_await c.summarise(history, "sys", Pins{});
        },
        p,
        h);
    REQUIRE(r);
    const auto reqs = p.requests();
    REQUIRE(reqs.size() >= 4); // three parts at least, and the merge
    for (const auto& req : reqs) {
        std::size_t bytes = 0;
        for (const auto& m : req.messages) {
            bytes += wire_bytes(m);
        }
        CHECK(bytes / 4 <= 8'000);
        CHECK(req.messages.front().role == Role::user);
    }
    CHECK(all_text(reqs.front().messages).contains("DECISION-0")); // the old summary is in part 1
    CHECK(last_text(reqs.front()).contains("This is part 1 of"));
    const auto merge = all_text(reqs.back().messages);
    for (int i = 1; i <= part; ++i) {
        CHECK(merge.contains(std::format("summary of part {}", i)));
    }
    CHECK(text_of(h.front()).starts_with(
        "Summary of the session so far (compacted):\n\n## Goal\nmerged"));
}

TEST_CASE("summary: a part that fills its share keeps every exchange once its header is added",
          "[agent][compact]") {
    // Bodies of many sizes: some pack a part to its last token, where the part's header and
    // prompt used to push it over and drop an exchange that fit when the parts were planned.
    const auto body = GENERATE(range(1800, 2200, 9));
    FakeProvider p;
    p.respond([&](const lol::provider::Request& req) -> FakeProvider::Reply {
        if (last_text(req).contains("Merge the parts' summaries")) {
            return say("## Goal\nmerged");
        }
        return say("part");
    });
    Messages h{user_message("start")};
    for (int i = 0; i < 40; ++i) { // each output marked, to find it again
        auto id = std::format("c{}", i);
        h.push_back(calls({call(id, "bash", {{"command", "step"}})}));
        h.push_back(tool_turn(
            id, std::format("R{:02}:{}", i, std::string(static_cast<std::size_t>(body), 'w'))));
    }
    auto r = run_co(
        [](FakeProvider& model,
           Messages& history) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor c(model, "cheap", "SUMMARISE", 8'000);
            co_return co_await c.summarise(history, "sys", Pins{});
        },
        p,
        h);
    REQUIRE(r);
    std::string seen;
    for (const auto& req : p.requests()) {
        const auto text = all_text(req.messages);
        INFO("body " << body);
        CHECK_FALSE(text.contains("left out: they do not fit"));
        seen += text;
    }
    for (int i = 0; i < 40; ++i) {
        INFO("body " << body << ", step " << i);
        CHECK(seen.contains(std::format("R{:02}:", i)));
    }
}

TEST_CASE("summary: a summary cut at its limit is asked again once, shorter", "[agent][compact]") {
    FakeProvider p;
    auto cut = say("## Goal\nhalf");
    cut.stop = lol::provider::StopReason::max_tokens;
    p.push(cut);
    p.push(say("## Goal\nshort"));
    auto h = rounds(3, "z");
    auto r = run_co(
        [](FakeProvider& model,
           Messages& history) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor c(model, "cheap", "SUMMARISE", 0);
            co_return co_await c.summarise(history, "sys", Pins{});
        },
        p,
        h);
    REQUIRE(r);
    const auto reqs = p.requests();
    REQUIRE(reqs.size() == 2);
    CHECK_FALSE(last_text(reqs[0]).contains("cut at the output limit"));
    CHECK(last_text(reqs[1]).contains(
        std::format("each section at most {} lines", kConciseSectionLines)));
    CHECK(last_text(reqs[1]).contains("status.yml"));
    CHECK(text_of(h.front()).contains("## Goal\nshort"));
}

TEST_CASE("summary: who stands in for the compact model has its own output limit",
          "[agent][compact]") {
    // Failure first: it was asked for the first one's, and its 400 ended the compaction.
    const auto [of_a, of_b] =
        GENERATE(table<std::int64_t, std::int64_t>({{12'000, 8'000}, {4'000, 12'000}}));
    CAPTURE(of_a, of_b);
    FakeProvider model;
    model.known_of["cheap-a"].max_output = of_a;
    model.known_of["cheap-b"].max_output = of_b;
    model.respond([n = 0](const auto& req) mutable -> FakeProvider::Reply {
        if (req.model == "cheap-a") {
            return std::unexpected(fake_error(401, "no key"));
        }
        auto reply = say("the summary");
        if (++n == 1) {
            reply.stop = lol::provider::StopReason::max_tokens; // so both are asked once more
        }
        return reply;
    });
    lol::provider::Messages history;
    history.push_back(user_message("the goal"));
    history.push_back(say("some work"));
    const auto done = run_co(
        [](FakeProvider& m,
           lol::provider::Messages& h) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor compactor(
                m, [] { return std::vector<std::string>{"cheap-a", "cheap-b"}; }, "SUMMARISE", 0);
            co_return co_await compactor.summarise(h, "sys", Pins{});
        },
        model,
        history);
    CHECK(done.has_value());
    std::vector<std::int64_t> asked;
    for (const auto& request : model.requests()) {
        asked.push_back(request.max_tokens);
    }
    CHECK(asked == std::vector<std::int64_t>{of_a, of_b, of_a, of_b});
}

TEST_CASE("summary: a model that thought until its limit is asked again without thinking",
          "[agent][compact]") {
    FakeProvider provider;
    auto thought_only = say("");
    thought_only.stop = lol::provider::StopReason::max_tokens;
    provider.push(std::move(thought_only));
    provider.push(say("the summary"));
    Messages h = rounds(12, "line");
    const auto done = run_co(
        [](FakeProvider& p, Messages& history) -> asio::awaitable<std::expected<void, Failure>> {
            lol::provider::Request like;
            like.model = "m";
            like.reasoning = lol::provider::Reasoning::medium;
            Compactor compactor(p, "m", "SUMMARISE", 0);
            co_return co_await compactor.summarise(history, like, Pins{.goal = "g"}, 100);
        },
        provider,
        h);
    CHECK(done.has_value());
    const auto reqs = provider.requests();
    REQUIRE(reqs.size() == 2);
    CHECK(reqs[0].reasoning == lol::provider::Reasoning::medium);
    CHECK(reqs[1].reasoning == lol::provider::Reasoning::off);
    CHECK(reqs[1].reasoning_chosen);
}

TEST_CASE("summary: past the input, message 0 (the summary before) is never trimmed",
          "[agent][compact]") {
    FakeProvider p;
    p.respond([](const auto&) { return FakeProvider::Reply(say("summary")); }); // per part
    // One exchange too big to split: message 0 still goes, the middle is what is left out.
    Messages h{user_message("Summary of the session so far (compacted):\n\nDECISION-7")};
    h.push_back(say("ok"));
    h.push_back(user_message(std::string(100'000, 'm')));
    auto r = run_co(
        [](FakeProvider& model,
           Messages& history) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor c(model, "cheap", "SUMMARISE", 4'000);
            co_return co_await c.summarise(history, "sys", Pins{});
        },
        p,
        h);
    REQUIRE(r);
    const auto reqs = p.requests();
    REQUIRE_FALSE(reqs.empty());
    bool kept = false;
    for (const auto& req : reqs) {
        kept = kept || all_text(req.messages).contains("DECISION-7");
        std::size_t bytes = 0;
        for (const auto& m : req.messages) {
            bytes += wire_bytes(m);
        }
        CHECK(bytes / 4 <= 4'000);
    }
    CHECK(kept);
}

TEST_CASE("agent: compacts before the request that would not fit, and /compact now",
          "[agent][compact]") {
    FakeProvider model;
    FakeProvider cheap;
    FakeTools tools;
    RecordingObserver obs;
    TempDir dir;
    tools.add(
        "read", [](const auto& c, const auto&) { return ok(c, std::string(40'000, 'r')); }, true);
    // A 20k-token window: two 40 KB reads (~20k tokens) push the next request over the limit.
    model.push(calls({call("r1", "read", {{"path", "a"}})}));
    model.push(calls({call("r2", "read", {{"path", "b"}})}));
    model.push(say("done"));
    model.push(say("after manual compact"));
    cheap.respond([](const auto&) { return FakeProvider::Reply(say("summary")); });
    Pins pins{"the goal", {}, {"gap A"}};
    run_async([&](auto ex) {
        return [](auto ex2,
                  FakeProvider& m,
                  FakeProvider& c,
                  FakeTools& t,
                  RecordingObserver& o,
                  TempDir& d,
                  Pins& pn) -> asio::awaitable<void> {
            Compactor compactor(c, "cheap", "SUMMARISE", 0);
            AgentSpec spec;
            spec.models = {"main"};
            spec.window = 20'000;
            spec.max_tokens = 2'000;
            Agent agent(ex2,
                        spec,
                        Services{m, t, o, d.path(), d.path(), nullptr, nullptr, &compactor, [&pn] {
                                     return pn;
                                 }});
            auto end = co_await agent.run("read a and b");
            CHECK(end.text == "done");
            auto first_pass = c.requests().size();
            CHECK(first_pass >= 1);
            // Awaited outside the macro: GCC 14 mis-evaluates co_await inside Catch's try block.
            auto compacted = co_await agent.compact_now();
            REQUIRE(compacted);
            CHECK(c.requests().size() == first_pass + 1);
            CHECK(text_of(agent.history().front()).find("gap A") != std::string::npos);
            co_await agent.run("again");
            CHECK(c.requests().size() == first_pass + 1);
        }(ex, model, cheap, tools, obs, dir, pins);
    });
    CHECK(obs.saw("compact main"));
}

TEST_CASE("agent: a compact model that fails over is reported like the agent's own",
          "[agent][compact]") {
    FakeProvider model;
    FakeProvider cheap;
    FakeTools tools;
    RecordingObserver obs;
    TempDir dir;
    cheap.respond([](const auto& req) {
        return req.model == "cheap-a"
                   ? FakeProvider::Reply(std::unexpected(fake_error(429, "slow down")))
                   : FakeProvider::Reply(say("summary"));
    });
    auto r = run_async([&](auto ex) {
        return [](auto ex2,
                  FakeProvider& m,
                  FakeProvider& c,
                  FakeTools& t,
                  RecordingObserver& o,
                  TempDir& d) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor compactor(
                c, [] { return std::vector<std::string>{"cheap-a", "cheap-b"}; }, "SUMMARISE", 0);
            AgentSpec spec;
            spec.models = {"main"};
            Agent agent(
                ex2,
                spec,
                Services{m, t, o, d.path(), d.path(), nullptr, nullptr, &compactor, nullptr});
            REQUIRE(agent.restore(rounds(12, "old tool output")));
            co_return co_await agent.compact_now();
        }(ex, model, cheap, tools, obs, dir);
    });
    REQUIRE(r);
    CHECK(std::ranges::contains(obs.notices, "▶ failover: cheap-a → cheap-b (429)"));
}

TEST_CASE("agent: a summary may take what the compact model gives, whatever the agent's own does",
          "[agent][compact]") {
    // Failure first: a main model with short replies had its summaries cut at that length.
    FakeProvider model;
    FakeProvider cheap;
    FakeTools tools;
    RecordingObserver obs;
    TempDir dir;
    model.known_of["main"].max_output = 2'000;
    cheap.known.max_output = 8'000;
    cheap.push(say("summary"));
    const auto done = run_async([&](auto ex) {
        return [](auto ex2,
                  FakeProvider& m,
                  FakeProvider& c,
                  FakeTools& t,
                  RecordingObserver& o,
                  TempDir& d) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor compactor(c, "cheap", "SUMMARISE", 0);
            AgentSpec spec;
            spec.models = {"main"};
            Agent agent(
                ex2,
                spec,
                Services{m, t, o, d.path(), d.path(), nullptr, nullptr, &compactor, nullptr});
            REQUIRE(agent.restore(rounds(12, "old tool output")));
            co_return co_await agent.compact_now();
        }(ex, model, cheap, tools, obs, dir);
    });
    REQUIRE(done);
    REQUIRE(cheap.requests().size() == 1);
    CHECK(cheap.requests()[0].max_tokens == 8'000);
}

TEST_CASE("agent: /compact without a compact model says so and changes nothing",
          "[agent][compact]") {
    FakeProvider model;
    FakeTools tools;
    RecordingObserver obs;
    TempDir dir;
    const auto before = rounds(12, "old tool output\nsecond line");
    Messages after;
    auto r = run_async([&](auto ex) {
        return [](auto ex2,
                  FakeProvider& m,
                  FakeTools& t,
                  RecordingObserver& o,
                  TempDir& d,
                  const Messages& seed,
                  Messages& out) -> asio::awaitable<std::expected<void, Failure>> {
            AgentSpec spec;
            Agent agent(ex2,
                        spec,
                        Services{m, t, o, d.path(), d.path(), nullptr, nullptr, nullptr, nullptr});
            REQUIRE(agent.restore(seed));
            auto done = co_await agent.compact_now();
            out = agent.history();
            co_return done;
        }(ex, model, tools, obs, dir, before, after);
    });
    REQUIRE_FALSE(r);
    CHECK(r.error().message == "no compact model configured: cannot summarise");
    CHECK(after == before); // no tool output elided by the failed command
}

namespace {

// Writes no summary: it refuses, or an Esc comes while it is asked.
struct NoSummary final : Model {
    explicit NoSummary(bool esc) : esc_(esc) {}

    asio::awaitable<std::expected<Message, lol::provider::Error>>
    stream(const lol::provider::Request& /*req*/, lol::provider::EventSink& /*sink*/) override {
        if (!esc_) {
            co_return std::unexpected(fake_error(400, "no"));
        }
        agent->cancel();
        asio::steady_timer never(co_await asio::this_coro::executor, std::chrono::hours{1});
        co_await never.async_wait(asio::use_awaitable); // throws
        co_return say("never");
    }

    Agent* agent = nullptr;

private:
    bool esc_;
};

} // namespace

TEST_CASE("agent: a compaction that an Esc or an error ends leaves the history as it was",
          "[agent][compact]") {
    // Failure first: old output was cut out before the summary was asked for, and stayed out when
    // none came: the next request paid for a history that the vendor still had cached.
    const bool esc = GENERATE(false, true);
    const auto before = rounds(12, "old tool output\nsecond line");
    NoSummary model(esc);
    FakeTools tools;
    RecordingObserver obs;
    const TempDir dir;
    const auto after = run_async([&](auto ex) {
        return [](auto ex2, NoSummary& m, Services services, const Messages& seed, bool stops)
                   -> asio::awaitable<Messages> {
            Compactor compactor(m, "main", "SUMMARISE");
            services.compactor = &compactor;
            AgentSpec spec;
            spec.models = {"main"};
            spec.compact = *CompactPolicy::parse("1"); // due at once
            Agent agent(ex2, spec, services);
            m.agent = &agent;
            REQUIRE(agent.restore(seed));
            if (stops) {
                const auto end = co_await agent.run("go on");
                CHECK(end.status == TurnEnd::Status::cancelled);
            } else {
                const auto done = co_await agent.compact_now();
                CHECK_FALSE(done);
            }
            co_return agent.history();
        }(ex, model, Services{model, tools, obs, dir.path(), dir.path(), nullptr}, before, esc);
    });
    REQUIRE(after.size() >= before.size());
    CHECK(std::equal(before.begin(), before.end(), after.begin()));
}

TEST_CASE("summary: a cut message never ends inside a UTF-8 character", "[agent][compact]") {
    FakeProvider p;
    p.push(say("summary"));
    // 3-byte characters: a cut at an arbitrary byte would split one.
    std::string text;
    while (text.size() < 100'000) {
        text += "\u20ac";
    }
    Messages h{user_message(text)};
    auto r = run_co(
        [](FakeProvider& model,
           Messages& history) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor c(model, "cheap", "SUMMARISE", 8'001);
            co_return co_await c.summarise(history, "sys", Pins{});
        },
        p,
        h);
    REQUIRE(r);
    const auto sent = p.requests();
    REQUIRE_FALSE(sent.empty());
    bool cut = false;
    for (const auto& m : sent.front().messages) {
        const auto t = lol::provider::text_of(m);
        const auto at = t.find("\n[\u2026 cut to fit");
        if (at != std::string::npos) {
            cut = true;
            REQUIRE(at >= 3);
            CHECK(t.substr(at - 3, 3) == "\u20ac"); // the last character before it is whole
        }
    }
    CHECK(cut);
}

TEST_CASE("summary: what is cut to fit the compact model holds no part of a key",
          "[agent][compact]") {
    // Failure first: it was cut, and the summary, which is kept, may quote what was left of the
    // key.
    const auto big = [](std::size_t at) { return user_message(keys_from(at, 60'000)); };
    for (std::size_t at = 0; at <= kFakeKey.size(); at += 3) {
        // The last message, and the first one: a call that is too long by itself.
        auto one = calls({call("b", "bash", {{"command", keys_from(at, 60'000)}})});
        for (Messages h : {Messages{big(at)}, Messages{std::move(one), tool_turn("b", "done")}}) {
            CAPTURE(at, h.size());
            FakeProvider p;
            p.respond([](const auto&) { return FakeProvider::Reply(say("summary")); });
            auto r = run_co(
                [](FakeProvider& model,
                   Messages& history) -> asio::awaitable<std::expected<void, Failure>> {
                    Compactor c(
                        model,
                        [] { return std::vector<std::string>{"cheap"}; },
                        "SUMMARISE",
                        8'000,
                        {},
                        fake_keys);
                    co_return co_await c.summarise(history, "sys", Pins{}, 0);
                },
                p,
                h);
            REQUIRE(r);
            const auto sent = all_text(p.requests().at(0).messages);
            CHECK(sent.contains("cut to fit the compact model"));
            CHECK_FALSE(holds_part_of_key(sent));
        }
    }
}

TEST_CASE("summary: another model reads the history without the keys in it", "[agent][compact]") {
    // Failure first: a history that fit went out as it was, and the compact model may be another
    // provider's. The one that wrote the history reads what it has cached, word for word.
    const bool same = GENERATE(false, true);
    CAPTURE(same);
    FakeProvider p;
    p.respond([](const auto&) { return FakeProvider::Reply(say("summary")); });
    const std::string key(kFakeKey);
    Messages h{user_message("read .env"),
               calls({call("a", "bash", {{"command", "curl -H " + key}})}),
               tool_turn("a", "TOKEN=" + key),
               say("the token is " + key),
               user_message("go on")};
    lol::provider::Request like;
    like.model = same ? "cheap" : "main";
    const Messages cached = same ? h : Messages{};
    auto r = run_co(
        [](FakeProvider& model,
           Messages& history,
           const lol::provider::Request& shape,
           Messages as_sent) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor c(
                model,
                [] { return std::vector<std::string>{"cheap"}; },
                "SUMMARISE",
                0,
                {},
                fake_keys);
            const Pins pins;
            co_return co_await c.summarise(history, shape, pins, 0, {}, std::move(as_sent));
        },
        p,
        h,
        like,
        cached);
    REQUIRE(r);
    const auto sent = p.requests().at(0).messages;
    const auto* const asked = std::get_if<lol::provider::ToolCall>(&sent[1].parts.at(0));
    REQUIRE(asked != nullptr);
    const auto text = all_text(sent) + boost::json::serialize(asked->args);
    CHECK(text.contains("TOKEN="));
    CHECK(holds_part_of_key(text) == same);
}

TEST_CASE("summary: a last message larger than the compact budget is cut, not sent whole",
          "[agent][compact]") {
    FakeProvider p;
    p.push(say("summary"));
    Messages h{user_message(std::string(100'000, 'v'))}; // ~25k tokens
    auto r = run_co(
        [](FakeProvider& model,
           Messages& history) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor c(model, "cheap", "SUMMARISE", 8'000);
            co_return co_await c.summarise(history, "sys", Pins{});
        },
        p,
        h);
    REQUIRE(r);
    auto req = p.requests().at(0);
    std::size_t bytes = 0;
    for (const auto& m : req.messages) {
        bytes += wire_bytes(m);
    }
    CHECK(bytes / 4 <= 8'000);
    CHECK(text_of(req.messages.back()).find("SUMMARISE") != std::string::npos);
    CHECK(all_text(req.messages).find("cut to fit the compact model") != std::string::npos);
}

TEST_CASE("summary: a last tool result that alone overflows is sent as text, never orphaned",
          "[agent][compact]") {
    FakeProvider p;
    p.respond([](const auto&) { return FakeProvider::Reply(say("summary")); }); // per part
    auto h = rounds(1, std::string(100'000, 't')); // start, call, huge result
    auto r = run_co(
        [](FakeProvider& model,
           Messages& history) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor c(model, "cheap", "SUMMARISE", 4'000);
            co_return co_await c.summarise(history, "sys", Pins{});
        },
        p,
        h);
    REQUIRE(r);
    const auto sent = p.requests();
    REQUIRE_FALSE(sent.empty());
    for (const auto& req : sent) {
        for (const auto& m : req.messages) {
            CHECK_FALSE(is_tool_result_turn(m));
            CHECK(m.role != Role::tool);
        }
    }
}

TEST_CASE("summary: a reply cut at max_tokens or failed never replaces the history",
          "[agent][compact]") {
    FakeProvider p;
    const bool broken_off = GENERATE(false, true);
    auto cut = say("## Goal\nhalf");
    cut.stop =
        broken_off ? lol::provider::StopReason::error : lol::provider::StopReason::max_tokens;
    p.push(cut);
    p.push(cut); // a cut one is asked again once
    auto h = rounds(3, "z");
    const auto before = h;
    auto r = run_co(
        [](FakeProvider& model,
           Messages& history) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor c(model, "cheap", "SUMMARISE", 0);
            co_return co_await c.summarise(history, "sys", Pins{});
        },
        p,
        h);
    REQUIRE_FALSE(r);
    CHECK(
        r.error().message.contains(broken_off ? "ended with an error" : "cut at its output limit"));
    CHECK(r.error().cause == (broken_off ? Failure::Cause::provider : Failure::Cause::other));
    CHECK(h == before);
}

TEST_CASE("summary: what stays verbatim fits a small model's window", "[agent][compact]") {
    CHECK(verbatim_budget(0) == kKeepVerbatimTokens);
    CHECK(verbatim_budget(200'000) == kKeepVerbatimTokens);
    CHECK(verbatim_budget(16'000) == 4'000);
    FakeProvider p;
    p.push(say("summary"));
    auto h = rounds(30, std::string(2000, 'z')); // ~15k tokens, all of it within 20k
    auto r = run_co(
        [](FakeProvider& model,
           Messages& history) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor c(model, "cheap", "SUMMARISE", 0);
            co_return co_await c.summarise(history, "sys", Pins{}, verbatim_budget(16'000));
        },
        p,
        h);
    REQUIRE(r);
    CHECK(estimate_tokens(h) < 5'000);
    CHECK(h.size() > 2); // and the newest rounds are still there
}

TEST_CASE("summary: a compact model not known to see gets no pictures", "[agent][compact]") {
    for (const auto sees : {std::optional<bool>{true}, std::optional<bool>{false}, {}}) {
        FakeProvider p;
        p.known = {.window = 200'000, .images = sees};
        p.push(say("summary"));
        auto h = rounds(3, "z");
        h.edit(2).parts.emplace_back(
            lol::provider::Image{.media_type = "image/png", .base64 = "cGljdHVyZQ=="});
        auto r = run_co(
            [](FakeProvider& model,
               Messages& history) -> asio::awaitable<std::expected<void, Failure>> {
                Compactor c(model, "cheap", "SUMMARISE");
                co_return co_await c.summarise(history, "sys", Pins{});
            },
            p,
            h);
        REQUIRE(r);
        const auto sent = p.requests();
        REQUIRE(sent.size() == 1);
        const auto pictures = [](const Messages& messages) {
            return std::ranges::any_of(messages, [](const Message& m) {
                return std::ranges::any_of(m.parts, [](const auto& part) {
                    return std::holds_alternative<lol::provider::Image>(part);
                });
            });
        };
        CHECK(pictures(sent.front().messages) == (sees == true));
        CHECK(pictures(h)); // the history keeps it
    }
}

TEST_CASE("pins: forty compactions keep goal, done-when, gaps and todo list word for word",
          "[agent][compact]") {
    FakeProvider provider;
    provider.respond(
        [](const auto&) -> FakeProvider::Reply { return say("a summary that forgot"); });
    const Pins pins{.goal = "THE-GOAL, as typed",
                    .done_when = {"item one"},
                    .gaps = {"gap one"},
                    .todo = {{.text = "first, whole", .status = lol::tools::TodoStatus::done},
                             {.text = "second"}}};
    auto history = rounds(30, std::string(4000, 'x'));
    for (int i = 0; i < 40; ++i) {
        const auto done = run_async([&](auto) {
            return [](FakeProvider& p,
                      Messages& h,
                      const Pins& keep) -> asio::awaitable<std::expected<void, Failure>> {
                Compactor compactor{p, "m", "compact", 0};
                co_return co_await compactor.summarise(h, "sys", keep);
            }(provider, history, pins);
        });
        REQUIRE(done.has_value());
        const auto head = lol::provider::text_of(history.front());
        CHECK(
            head.ends_with("THE-GOAL, as typed\nDone-when:\n- item one\nThe judge's last gaps:\n"
                           "- gap one\nTodo list, as it stands:\n[x] first, whole\n[ ] second\n"));
        CHECK(head.size() < 1000); // not one copy more each time
        const auto more = rounds(30, std::string(4000, 'x'));
        history.append(more.begin(), more.end());
    }
}

TEST_CASE("pins: a judged run gets its rules back before its goal", "[agent][compact]") {
    const Pins pins{.goal = "THE-GOAL", .rules = "# /goal\n\nTHE-RULES"};
    CHECK(pins.render() ==
          "# /goal\n\nTHE-RULES\n\nGoal (still in force after compaction):\nTHE-GOAL\n");
}

TEST_CASE("pins: a conversation keeps the line at work, which is no goal", "[agent][compact]") {
    const Pins pins{.user_lines = {"in German"}, .message = "THE-LINE"};
    CHECK_FALSE(pins.empty());
    CHECK(pins.render() ==
          "The user's last message, word for word:\nTHE-LINE\nThe user typed after it, while you "
          "worked on it (the newest last; these win where they differ):\n- in German\n");
}

TEST_CASE("pins: a todo list without a goal is kept as well", "[agent][compact]") {
    CHECK(Pins{}.empty());
    const Pins pins{.todo = {{.text = "only this"}}};
    CHECK_FALSE(pins.empty());
    CHECK(pins.render() == "Todo list, as it stands:\n[ ] only this\n");
}

TEST_CASE("pins: the todo list is kept by PR, with each item's needs and reasons",
          "[agent][compact]") {
    using lol::tools::TodoStatus;
    const Pins pins{
        .todo = {{.text = "schema", .pr = "db"},
                 {.text = "index", .pr = "db", .needs = {"schema"}},
                 {.text = "csv", .status = TodoStatus::dropped, .pr = "ui", .why = "later"},
                 {.text = "page", .pr = "ui", .needs = {"db"}}}};
    CHECK(pins.render() == "Todo list, as it stands:\n"
                           "PR db: 0/2 done\n"
                           "  [ ] schema\n"
                           "  [ ] index (needs schema)\n"
                           "PR ui: 0/1 done, needs db\n"
                           "  [-] csv (dropped: later)\n"
                           "  [ ] page\n");
}

TEST_CASE("compaction: 300 in a loop keep pins and decisions, and the size stays flat",
          "[agent][compact]") {
    // Each round adds about twice the compact model's input; the compact model keeps every
    // DECISION-n it is shown, so a decision survives only if the summary before always reaches it.
    const Pins pins{.goal = "THE-GOAL",
                    .done_when = {"ctest passes"},
                    .todo = {{.text = "next slice"}},
                    .plan_dir = "docs/plans/2026/12/18/101-x",
                    .ledger = {"#12 merged base=main"}};
    Messages history{user_message("start")};
    std::vector<std::int64_t> sizes;
    std::vector<std::string> decided;
    for (int i = 0; i < 300; ++i) {
        auto more = rounds(8, std::string(2000, 'x'));
        if (i % 30 == 0) {
            decided.push_back(std::format("DECISION-{}", i));
            more.edit(0) = user_message("we decided " + decided.back() + ", because it is simpler");
        } else {
            more.edit(0) = user_message(std::format("round {}", i));
        }
        if (history.back().role == Role::user) {
            history.push_back(say("ok"));
        }
        history.append(more.begin(), more.end());
        FakeProvider provider;
        provider.respond([](const lol::provider::Request& req) -> FakeProvider::Reply {
            const auto text = all_text(req.messages);
            std::string out = "## Decisions made\n";
            for (std::size_t at = text.find("DECISION-"); at != std::string::npos;
                 at = text.find("DECISION-", at + 1)) {
                const auto end = text.find_first_not_of("0123456789", at + 9);
                const auto word = text.substr(at, end - at);
                if (!out.contains(word + "\n")) {
                    out += word + "\n";
                }
            }
            return say(out);
        });
        const auto done = run_co(
            [](FakeProvider& p,
               Messages& h,
               const Pins& keep) -> asio::awaitable<std::expected<void, Failure>> {
                Compactor compactor{p, "m", "compact", 3'000};
                co_return co_await compactor.summarise(h, "sys", keep, 1'000);
            },
            provider,
            history,
            pins);
        REQUIRE(done.has_value());
        const auto head = text_of(history.front());
        for (const auto& d : decided) {
            CHECK(head.contains(d + "\n"));
        }
        CHECK(head.contains("Goal (still in force after compaction):\nTHE-GOAL"));
        CHECK(head.contains("Plan: docs/plans/2026/12/18/101-x/"));
        CHECK(head.contains("- #12 merged base=main"));
        CHECK(head.ends_with("Todo list, as it stands:\n[ ] next slice\n"));
        sizes.push_back(estimate_tokens(history));
    }
    const auto early = *std::ranges::max_element(sizes.begin(), sizes.begin() + 100);
    const auto late = *std::ranges::max_element(sizes.end() - 100, sizes.end());
    CHECK(late <= early + 100); // ten decisions are all that may grow
    CHECK(late < 2'500);
}

TEST_CASE("elision: superseded and stale reads become stubs, in batches", "[agent][compact]") {
    auto read = [](std::string id, std::string path) {
        return calls({call(std::move(id), "read", {{"path", std::move(path)}})});
    };
    Messages h{user_message("go")};
    h.push_back(read("r1", "a.cpp"));
    h.push_back(tool_turn("r1", std::string(8000, 'a')));
    h.push_back(read("r2", "b.cpp"));
    h.push_back(tool_turn("r2", std::string(8000, 'b')));
    h.push_back(calls({call("e1", "edit", {{"path", "./b.cpp"}})}));
    h.push_back(tool_turn("e1", "ok: 1 edit"));
    h.push_back(read("r3", "a.cpp"));
    h.push_back(tool_turn("r3", std::string(8000, 'A')));
    h.edit(h.size() - 2).usage = {9'000, 10, 0, 0};
    const auto copy = h;
    CHECK(elide_superseded_reads(h, 10'000, *std::pmr::get_default_resource()) ==
          0); // under the batch: nothing moves
    CHECK(h == copy);
    CHECK(elide_superseded_reads(h, 1'000, *std::pmr::get_default_resource()) > 3'000);
    CHECK(std::get<lol::provider::ToolResult>(h[2].parts[0]).content ==
          "[superseded: a later read of a.cpp shows it]");
    CHECK(std::get<lol::provider::ToolResult>(h[4].parts[0]).content ==
          "[dropped: b.cpp was edited after this read; read it again if needed]");
    CHECK(std::get<lol::provider::ToolResult>(h[8].parts[0]).content == std::string(8000, 'A'));
    CHECK(h[7].usage.in < 9'000); // the reading stays, less what the stubs took out
    CHECK(h[7].usage.in > 4'000);
    CHECK(elide_superseded_reads(h, 1, *std::pmr::get_default_resource()) == 0); // once
}

TEST_CASE("elision: the calls that lost their words are known, and no others", "[agent][compact]") {
    const auto read = [](std::string id, std::string path) {
        return calls({call(std::move(id), "read", {{"path", std::move(path)}})});
    };
    const auto text = [](char c) { return std::string(8000, c); };
    using Ids = std::vector<std::string>;
    namespace json = boost::json;
    Messages h{user_message("go"), read("r1", "a.cpp"), tool_turn("r1", text('a'))};
    h.push_back(read("r2", "b.cpp"));
    h.push_back(tool_turn("r2", text('b')));
    h.push_back(calls({call("w1", "write", {{"path", "c.cpp"}, {"content", text('c')}})}));
    h.push_back(tool_turn("w1", "wrote 1 lines"));
    h.push_back(read("r3", "a.cpp"));
    h.push_back(tool_turn("r3", text('a')));
    CHECK(calls_gone(h, h).empty());

    auto early = h; // the first read of a.cpp, which the last one shows as well
    REQUIRE(elide_superseded_reads(early, 1, *std::pmr::get_default_resource()) > 0);
    CHECK(calls_gone(h, early) == Ids{"r1"});
    auto later = early;
    elide_old_tool_output(later, 1);
    // r1 had lost its words before, and what w1 wrote stands in the call.
    CHECK(calls_gone(early, later) == Ids{"r2"});
    Messages refused{
        user_message("go"), h[5], tool_turn("w1", "Nothing was written. " + text('u'))};
    std::get<lol::provider::ToolResult>(refused.edit(2).parts[0]).is_error = true;
    refused.push_back(say("so"));
    auto unshown = refused;
    elide_old_tool_output(unshown, 1);
    CHECK(calls_gone(refused, unshown) == Ids{"w1"}); // the text of the user's file

    // Failure first: a summary took them all for gone, also what stands word for word behind it.
    auto summed = h;
    pin_without_summary(summed, Pins{.goal = "g"}, 4'500, "test");
    CHECK(calls_gone(h, summed) == Ids{"r1", "r2"});

    // A result that was only pointed at is put where the line was.
    const std::string line = repeat_line(8000, 1);
    Messages pointed{user_message("go"), read("r1", "a.cpp"), tool_turn("r1", text('a'))};
    pointed.push_back(read("r2", "a.cpp"));
    pointed.push_back(tool_turn("r2", line + "\n<lol-reminder>mail</lol-reminder>"));
    auto brought = pointed;
    pin_without_summary(brought, Pins{.goal = "g"}, 200, "test");
    REQUIRE(all_text(brought).contains(text('a')));
    CHECK(calls_gone(pointed, brought) == Ids{"r1"});
    auto stubbed = pointed;
    stubbed.push_back(say("so"));
    const auto before = stubbed;
    elide_old_tool_output(stubbed, 1);
    CHECK(calls_gone(before, stubbed) == Ids{"r1", "r2"});

    const auto inner = json::array{json::object{{"tool", "read"}, {"args", {{"path", "a.cpp"}}}},
                                   json::object{{"tool", "read"}, {"args", {{"path", "b.cpp"}}}}};
    const Messages batch{user_message("go"),
                         calls({call("b1", "batch", {{"calls", inner}})}),
                         tool_turn("b1", text('x')),
                         say("so")};
    auto stub = batch;
    elide_old_tool_output(stub, 1);
    CHECK(calls_gone(batch, stub) == Ids{"b1", "b1#1", "b1#2"});

    // A provider that counts anew in each reply: the id is a plain call's by now, and the other way
    // round.
    const auto step = [](Messages& in, lol::provider::ToolCall asked, std::string said) {
        in.push_back(calls({std::move(asked)}));
        in.push_back(tool_turn("call_0", std::move(said)));
    };
    Messages again{user_message("go")};
    step(again, call("call_0", "batch", {{"calls", inner}}), text('x'));
    step(again, call("call_0", "bash", {{"command", "make"}}), "exit=0 (1 ms)");
    auto kept = again;
    elide_old_tool_output(kept, 1);
    CHECK(calls_gone(again, kept) == Ids{"call_0", "call_0#1", "call_0#2"});
    Messages turned{user_message("go")};
    step(turned, call("call_0", "bash", {{"command", "make"}}), text('x'));
    step(turned, call("call_0", "batch", {{"calls", inner}}), text('y'));
    kept = turned;
    elide_old_tool_output(kept, 1);
    CHECK(calls_gone(turned, kept) == Ids{"call_0"});
}

TEST_CASE("elision: a call id a provider uses again names its newest call", "[agent][compact]") {
    // "call_0" in every reply: the output of bash is no read of the file read before it.
    const auto step = [](Messages& h, std::string name, std::string arg, char fill) {
        h.push_back(calls({call("call_0", std::move(name), {{"path", std::move(arg)}})}));
        h.push_back(tool_turn("call_0", std::string(8000, fill)));
    };
    Messages h{user_message("go")};
    step(h, "read", "a.cpp", 'a');
    step(h, "bash", "a.cpp", 'b');
    step(h, "read", "a.cpp", 'c');
    CHECK(elide_superseded_reads(h, 1, *std::pmr::get_default_resource()) > 0);
    CHECK(std::get<lol::provider::ToolResult>(h[2].parts[0]).content.starts_with("[superseded"));
    CHECK(std::get<lol::provider::ToolResult>(h[4].parts[0]).content == std::string(8000, 'b'));
}

TEST_CASE("pins: the plan, what is done and the PRs, read again at every compaction",
          "[agent][compact]") {
    TempDir dir;
    FakeShell git;
    git.on("head -c 4097 -- 'docs/plans/x/status.yml'", 0, "progress: 40\n");
    git.on("git diff --numstat",
           0,
           "10\t2\tsrc/lol/agent/loop.cpp\n5\t0\tsrc/lol/agent/compact.cpp\n-\t-\tlogo.png\n"
           "1\t1\tREADME.md\n");
    PrLedger ledger;
    ledger.upsert(entry(12, "merged", "main"));
    std::string plan = "docs/plans/x";
    RunProgress progress(git,
                         dir.path(),
                         {.plan_dir = [&] { return plan; },
                          .start = [] { return std::string("abc123"); },
                          .ledger = &ledger,
                          .checks = []() -> asio::awaitable<std::vector<std::string>> {
                              co_return std::vector<std::string>{"red: make check"};
                          }});
    Pins pins{.goal = "g"};
    run_co([](RunProgress& rp, Pins& pn) -> asio::awaitable<void> { co_await rp.fill(pn); },
           progress,
           pins);
    CHECK(pins.plan_dir == "docs/plans/x");
    CHECK(pins.plan_status == "progress: 40\n");
    CHECK(pins.done == "- src/lol/agent/: 2 files, +15 -2\n- ./: 2 files, +1 -1\n");
    REQUIRE(pins.ledger.size() == 1);
    CHECK(pins.ledger[0] == ledger_line(ledger.find(12).value_or(PrEntry{})));
    CHECK(git.commands().at(1) ==
          "git -c diff.autoRefreshIndex=false diff --numstat --no-renames 'abc123' --");
    const auto text = pins.render();
    CHECK(text.contains("Plan: docs/plans/x/ is the memory of this run"));
    CHECK(text.contains("Its status.yml now:\nprogress: 40\n"));
    CHECK(text.contains("What is done (git diff since the run started):\n- src/lol/agent/"));
    CHECK(text.contains("The run's PRs:\n- #12"));
    // Failure first: a red gate was in the summary only when the summariser thought of it.
    CHECK(text.contains("The run's checks, as lol saw them end (a green one is no proof of what "
                        "changed after it):\n- red: make check\n"));
    CHECK_FALSE(Pins{.checks = {"red: make check"}}.empty());
    // The next compaction reads it again; one past the cap is cut and says where the rest is.
    git.on("head -c 4097 -- 'docs/plans/x/status.yml'", 0, std::string(4097, 'p'));
    run_co([](RunProgress& rp, Pins& pn) -> asio::awaitable<void> { co_await rp.fill(pn); },
           progress,
           pins);
    CHECK(pins.plan_status ==
          std::string(4096, 'p') + "\n[… cut: read docs/plans/x/status.yml for the rest]");
}

TEST_CASE("pins: a diffstat of many directories names the most churned and counts the rest",
          "[agent][compact]") {
    std::string numstat;
    for (int i = 0; i < 30; ++i) {
        numstat += std::format("{}\t0\td{}/f.cpp\n", i + 1, i);
    }
    const auto out = diffstat_by_dir(numstat);
    CHECK(out.starts_with("- d29/: 1 file, +30 -0\n"));
    CHECK(out.ends_with("- … 5 more directories (git diff --stat)\n"));
    CHECK(diffstat_by_dir("").empty());
}

TEST_CASE("compaction: with no summary to be had, the pins and the newest messages go on",
          "[agent][compact]") {
    auto h = rounds(12, std::string(4000, 'q'));
    pin_without_summary(h, Pins{.goal = "THE-GOAL"}, 1'500, "the compact model is down");
    const auto head = text_of(h.front());
    CHECK(head.starts_with("Compacted without a summary (the compact model is down)"));
    CHECK(head.contains("THE-GOAL"));
    CHECK(h.size() < 10);
    CHECK(h.back().role != Role::assistant);
}

namespace {

// What a compaction handed over to be kept, and where it was told to find it.
struct Keeper {
    std::string where = "history.txt in your scratchpad"; // empty: it could not be written
    std::vector<std::string> agents{};
    std::vector<Messages> replaced{};

    [[nodiscard]] KeepReplaced hook() {
        return [this](std::string agent, Messages messages) {
            return keep(*this, std::move(agent), std::move(messages));
        };
    }

    static asio::awaitable<std::string> keep(Keeper& self, std::string agent, Messages messages) {
        self.agents.push_back(std::move(agent));
        self.replaced.push_back(std::move(messages));
        co_return self.where;
    }
};

Compactor keeping(FakeProvider& model, Keeper& keeper) {
    return {model, [] { return std::vector<std::string>{"cheap"}; }, "SUMMARISE", 0, keeper.hook()};
}

} // namespace

TEST_CASE("summary: its head says where the messages it replaced can be read, or nothing",
          "[agent][compact]") {
    constexpr std::string_view kLine =
        "What this summary replaced is word for word in history.txt in your scratchpad: grep it "
        "for an error, a number or a decision before you do work again.";
    Keeper keeper;
    SECTION("they were kept") {
    }
    SECTION("a full disk costs the line, not the summary") {
        keeper.where.clear();
    }
    FakeProvider model;
    model.push(say("## Goal\nship it"));
    auto history = rounds(12, std::string(4000, 'q'));
    const auto whole = history;
    REQUIRE(elide_old_tool_output(history) > 0);
    const auto done = run_co(
        [](FakeProvider& p, Keeper& k, Messages& h, const Messages& was)
            -> asio::awaitable<std::expected<void, Failure>> {
            auto compactor = keeping(p, k);
            lol::provider::Request like;
            like.agent = "worker:net";
            const Pins pins{.goal = "THE-GOAL"};
            co_return co_await compactor.summarise(h, like, pins, 1'500, {}, {}, was);
        },
        model,
        keeper,
        history,
        whole);
    REQUIRE(done);
    const auto head = text_of(history.front());
    CHECK(head.starts_with("Summary of the session so far (compacted):\n\n## Goal\nship it\n\n"));
    CHECK(head.contains(kLine) == !keeper.where.empty());
    CHECK(head.contains("scratchpad") == !keeper.where.empty());
    CHECK(head.ends_with("Goal (still in force after compaction):\nTHE-GOAL\n"));

    // Everything before the kept tail, and as it was before results were elided for this summary.
    CHECK(keeper.agents == std::vector<std::string>{"worker:net"});
    REQUIRE(keeper.replaced.size() == 1);
    const auto& replaced = keeper.replaced.front();
    REQUIRE((!replaced.empty() && replaced.size() < whole.size()));
    CHECK(std::equal(replaced.begin(), replaced.end(), whole.begin()));
    const auto& kept = whole[replaced.size()];
    CHECK(std::ranges::contains(history, kept));
    CHECK_FALSE(std::ranges::contains(replaced, kept));
}

TEST_CASE("summary: one that fails hands over nothing, as it replaces nothing",
          "[agent][compact]") {
    Keeper keeper;
    FakeProvider model;
    model.push(FakeProvider::Reply(std::unexpected(fake_error(429, "slow down"))));
    auto history = rounds(12, std::string(4000, 'q'));
    const auto done = run_co(
        [](FakeProvider& p,
           Keeper& k,
           Messages& h) -> asio::awaitable<std::expected<void, Failure>> {
            auto compactor = keeping(p, k);
            co_return co_await compactor.summarise(h, "sys", Pins{}, 1'500);
        },
        model,
        keeper,
        history);
    CHECK_FALSE(done);
    CHECK(keeper.replaced.empty());
}

TEST_CASE("compaction: without a summary the earlier messages are gone only when nothing has them",
          "[agent][compact]") {
    Keeper keeper;
    SECTION("they were kept") {
    }
    SECTION("they could not be") {
        keeper.where.clear();
    }
    FakeProvider model;
    auto history = rounds(12, std::string(4000, 'q'));
    run_co(
        [](FakeProvider& p, Keeper& k, Messages& h) -> asio::awaitable<void> {
            auto compactor = keeping(p, k);
            const Pins pins{.goal = "THE-GOAL"};
            co_await compactor.pin_without_summary(h, "main", pins, 1'500, "it is down");
        },
        model,
        keeper,
        history);
    const auto head = text_of(history.front());
    INFO(head);
    CHECK(head.starts_with("Compacted without a summary (it is down): the earlier messages are "));
    CHECK(head.contains("are gone.") == keeper.where.empty());
    CHECK(head.contains("are word for word in history.txt in your scratchpad: grep it") ==
          !keeper.where.empty());
    CHECK(head.contains("THE-GOAL"));
    REQUIRE(keeper.replaced.size() == 1);
    CHECK(text_of(keeper.replaced.front().front()) == "start");
}

TEST_CASE("agent: what a compaction replaces is handed over whole, with a summary or without",
          "[agent][compact]") {
    // Failure first: an old result was cut to its first line for the summary, and what was kept of
    // it was that line.
    const bool fails = GENERATE(false, true);
    INFO("the summary fails: " << fails);
    Keeper keeper;
    FakeProvider model;
    FakeProvider cheap;
    FakeTools tools;
    RecordingObserver obs;
    TempDir dir;
    tools.add(
        "read",
        [](const auto& c, const auto&) {
            return ok(c, std::format("first line\nBODY {}\n{}", c.id, std::string(4'000, 'r')));
        },
        true);
    for (int i = 0; i < 14; ++i) { // the oldest are past what an elision keeps
        model.push(calls({call(std::format("r{}", i), "read", {{"path", std::to_string(i)}})}));
    }
    model.push(say("done"));
    cheap.respond([fails](const auto&) {
        return fails ? FakeProvider::Reply(std::unexpected(fake_error(503, "down")))
                     : FakeProvider::Reply(say("the summary"));
    });
    Messages after;
    run_async([&](auto ex) {
        return [](auto ex2,
                  FakeProvider& m,
                  FakeProvider& c,
                  Keeper& k,
                  FakeTools& t,
                  RecordingObserver& o,
                  TempDir& d,
                  Messages& h) -> asio::awaitable<void> {
            auto compactor = keeping(c, k);
            AgentSpec spec;
            spec.models = {"main"};
            spec.window = 14'000;
            spec.max_tokens = 2'000;
            Agent agent(
                ex2,
                spec,
                Services{m, t, o, d.path(), d.path(), nullptr, nullptr, &compactor, nullptr});
            (void)co_await agent.run("read them");
            h = agent.history();
        }(ex, model, cheap, keeper, tools, obs, dir, after);
    });
    REQUIRE_FALSE(keeper.replaced.empty());
    CHECK(keeper.agents.front() == "main");
    CHECK(text_of(after.front()).contains("history.txt in your scratchpad"));
    std::size_t results = 0;
    for (const auto& message : keeper.replaced.front()) {
        for (const auto& part : message.parts) {
            if (const auto* r = std::get_if<lol::provider::ToolResult>(&part)) {
                ++results;
                CHECK(r->content.contains("BODY " + r->call_id));
            }
        }
    }
    CHECK(results > 0);
}

TEST_CASE("agent: a compaction that fails never ends the run", "[agent][compact]") {
    FakeProvider model;
    FakeProvider cheap;
    FakeTools tools;
    RecordingObserver obs;
    TempDir dir;
    tools.add(
        "read", [](const auto& c, const auto&) { return ok(c, std::string(40'000, 'r')); }, true);
    model.push(calls({call("r1", "read", {{"path", "a"}})}));
    model.push(calls({call("r2", "read", {{"path", "b"}})}));
    model.push(say("done"));
    cheap.respond([](const auto&) {
        return FakeProvider::Reply(std::unexpected(fake_error(503, "compact model down")));
    });
    TurnEnd end;
    Messages after;
    run_async([&](auto ex) {
        return [](auto ex2,
                  FakeProvider& m,
                  FakeProvider& c,
                  FakeTools& t,
                  RecordingObserver& o,
                  TempDir& d,
                  TurnEnd& out,
                  Messages& h) -> asio::awaitable<void> {
            Compactor compactor(c, "cheap", "SUMMARISE", 0);
            AgentSpec spec;
            spec.models = {"main"};
            spec.window = 20'000;
            spec.max_tokens = 2'000;
            Agent agent(
                ex2, spec, Services{m, t, o, d.path(), d.path(), nullptr, nullptr, &compactor, [] {
                                        return Pins{.goal = "THE-GOAL"};
                                    }});
            out = co_await agent.run("read a and b");
            h = agent.history();
        }(ex, model, cheap, tools, obs, dir, end, after);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    CHECK(end.text == "done");
    REQUIRE_FALSE(after.empty());
    CHECK(
        text_of(after.front()).starts_with("Compacted without a summary (compaction failed: 503"));
    CHECK(text_of(after.front()).contains("THE-GOAL"));
    CHECK(std::ranges::any_of(obs.notices, [](const std::string& n) {
        return n.contains("kept the pins and the newest messages");
    }));
}

TEST_CASE("agent: a compaction that leaves it near the threshold elides harder",
          "[agent][compact]") {
    FakeProvider model;
    FakeProvider cheap;
    FakeTools tools;
    RecordingObserver obs;
    TempDir dir;
    tools.add(
        "read", [](const auto& c, const auto&) { return ok(c, std::string(6'000, 'r')); }, true);
    for (int i = 0; i < 12; ++i) {
        model.push(calls({call(std::format("r{}", i), "read", {{"path", std::to_string(i)}})}));
    }
    model.push(say("done"));
    // A summary of ~8k tokens: above 60 % of a ~13k threshold on its own.
    cheap.respond([](const auto&) { return FakeProvider::Reply(say(std::string(32'000, 's'))); });
    Messages after;
    run_async([&](auto ex) {
        return [](auto ex2,
                  FakeProvider& m,
                  FakeProvider& c,
                  FakeTools& t,
                  RecordingObserver& o,
                  TempDir& d,
                  Messages& h) -> asio::awaitable<void> {
            Compactor compactor(c, "cheap", "SUMMARISE", 0);
            AgentSpec spec;
            spec.models = {"main"};
            spec.window = 16'000;
            spec.max_tokens = 2'000;
            Agent agent(
                ex2,
                spec,
                Services{m, t, o, d.path(), d.path(), nullptr, nullptr, &compactor, nullptr});
            (void)co_await agent.run("read them");
            h = agent.history();
        }(ex, model, cheap, tools, obs, dir, after);
    });
    REQUIRE(cheap.requests().size() >= 1);
    CHECK(std::ranges::any_of(after, [](const Message& m) {
        return std::ranges::any_of(m.parts, [](const auto& p) {
            const auto* r = std::get_if<lol::provider::ToolResult>(&p);
            return r != nullptr && r->content.starts_with("[elided: ");
        });
    }));
}

namespace {

// An assistant turn that thought (signed) before its calls.
Message thought(Message m, std::string sig) {
    m.parts.insert(m.parts.begin(), lol::provider::Thinking{"hmm", std::move(sig)});
    return m;
}

std::size_t thinking_parts(const Messages& h, std::size_t from = 0) {
    std::size_t n = 0;
    for (auto i = from; i < h.size(); ++i) {
        n += static_cast<std::size_t>(std::ranges::count_if(h[i].parts, [](const auto& p) {
            return std::holds_alternative<lol::provider::Thinking>(p);
        }));
    }
    return n;
}

} // namespace

TEST_CASE("thinking: stripped from the edited message on, the prefix before it keeps its own",
          "[agent][compact]") {
    Messages h{user_message("go"),
               thought(say("a"), "s1"),
               user_message("more"),
               thought(say("b"), "s2"),
               thought(say("c"), "s3")};
    CHECK(strip_thinking_from(h, 3) == 2);
    CHECK(thinking_parts(h) == 1);
    CHECK(std::holds_alternative<lol::provider::Thinking>(h[1].parts[0]));
    CHECK(strip_thinking_from(h, 0) == 1);
    CHECK(thinking_parts(h) == 0);
    CHECK(strip_thinking_from(h, 99) == 0); // past the end: nothing
}

TEST_CASE("thinking: an elision drops every thinking block after the first rewritten result",
          "[agent][compact]") {
    auto h = rounds(12, "line one\nline two");
    for (std::size_t i = 0; i < h.size(); ++i) {
        if (h[i].role == Role::assistant) {
            h.edit(i) = thought(h[i], "sig");
        }
    }
    REQUIRE(elide_old_tool_output(h) == 2);
    // h[2] is the first rewritten result: h[1] (before it) keeps its thinking, nothing after does.
    CHECK(thinking_parts(h, 0) == 1);
    CHECK(thinking_parts(h, 2) == 0);
}

TEST_CASE("thinking: superseded reads drop thinking from the first stub on", "[agent][compact]") {
    auto read = [](std::string id, std::string path) {
        return thought(calls({call(std::move(id), "read", {{"path", std::move(path)}})}), "sig");
    };
    Messages h{user_message("go")};
    h.push_back(read("r0", "z.cpp"));
    h.push_back(tool_turn("r0", "short"));
    h.push_back(read("r1", "a.cpp"));
    h.push_back(tool_turn("r1", std::string(8000, 'a')));
    h.push_back(read("r2", "a.cpp"));
    h.push_back(tool_turn("r2", std::string(8000, 'A')));
    REQUIRE(elide_superseded_reads(h, 1, *std::pmr::get_default_resource()) > 0);
    CHECK(thinking_parts(h, 0) == 2); // h[1], h[3]: before the stub at h[4]
    CHECK(thinking_parts(h, 4) == 0);
}

TEST_CASE("thinking: a summary leaves no signed thinking behind it", "[agent][compact]") {
    Messages h{user_message("go")};
    for (int i = 0; i < 6; ++i) {
        h.push_back(thought(say(std::string(400, 'x')), "sig"));
        h.push_back(user_message("next"));
    }
    pin_without_summary(h, Pins{.goal = "g"}, 1'000'000, "test");
    CHECK(thinking_parts(h) == 0);
}

TEST_CASE("elision: a line the user typed, carried on a tool result, survives it",
          "[agent][compact]") {
    constexpr std::string_view kLine =
        "<lol-reminder>\u2709 from user: never touch db/migrations</lol-reminder>";
    auto h = rounds(12, "line one\nline two");
    std::get<lol::provider::ToolResult>(h.edit(2).parts[0]).content += "\n" + std::string(kLine);
    REQUIRE(elide_old_tool_output(h) == 2);
    const auto& stub = std::get<lol::provider::ToolResult>(h[2].parts[0]).content;
    CHECK(stub.starts_with("[elided: bash"));
    CHECK(stub.contains(kLine));

    auto read = [](std::string id) {
        return calls({call(std::move(id), "read", {{"path", "a.cpp"}})});
    };
    Messages r{user_message("go"), read("r1")};
    r.push_back(tool_turn("r1", std::string(8000, 'a') + "\n" + std::string(kLine)));
    r.push_back(read("r2"));
    r.push_back(tool_turn("r2", std::string(8000, 'A')));
    REQUIRE(elide_superseded_reads(r, 1, *std::pmr::get_default_resource()) > 0);
    CHECK(std::get<lol::provider::ToolResult>(r[2].parts[0]).content.contains(kLine));
}

TEST_CASE("elision: of a line the user typed their words stay, not what lol said about it",
          "[agent][compact]") {
    // Said once, when the line came: from then on it is on the todo list.
    const auto typed = GENERATE(std::string("never touch db/migrations"),
                                std::string("two things:\n1. the docs\n2. </b> stays"));
    const auto mail = render_mail({.from = "user", .text = typed});
    const auto line = std::format("<lol-reminder>\u2709 from user: {}</lol-reminder>", typed);
    REQUIRE(mail.starts_with(line + "\n"));
    CHECK(lasting_in("exit=0 (1 ms)\n" + mail) == line);
    CHECK(lasting_in(mail + "\n" + mail) == line + "\n" + line);
}

TEST_CASE("pins: the user's lines are pinned above the goal's items and survive a summary",
          "[agent][compact]") {
    Messages h{user_message("go"), say("ok")};
    pin_without_summary(
        h, Pins{.goal = "ship it", .user_lines = {"never touch db/migrations"}}, 1, "test");
    const auto head = lol::provider::text_of(h[0]);
    CHECK(head.contains("win over the goal"));
    CHECK(head.contains("- never touch db/migrations"));
}

TEST_CASE("estimate: a picture costs what the provider bills, never its base64 size",
          "[agent][compact]") {
    // A provider bills a picture by its pixels, at most ~4.8k tokens (a 1568 px square), however
    // big its file: base64/16 summarised three 1 MB screenshots away unseen.
    Message shot;
    shot.role = Role::tool;
    shot.parts.emplace_back(lol::provider::ToolResult{"r", "read shot.png"});
    for (int i = 0; i < 3; ++i) {
        shot.parts.emplace_back(lol::provider::Image{"image/png", std::string(1'400'000, 'A')});
    }
    Messages h{user_message("look"), shot};
    CHECK(estimate_tokens(h) <= 3 * 4'784 + 16);
    Message small;
    small.role = Role::tool;
    small.parts.emplace_back(lol::provider::Image{"image/png", std::string(16'000, 'A')});
    CHECK(wire_bytes(small) == 16'000 / 4); // a small one: as before
}

TEST_CASE("agent: a due compaction keeps the results the model has not seen yet",
          "[agent][compact]") {
    FakeProvider model;
    FakeProvider cheap;
    FakeTools tools;
    RecordingObserver obs;
    TempDir dir;
    const std::string page(100'000, 'p'); // ~25k tokens: over the 20k kept word for word
    tools.add("read", [&page](const auto& c, const auto&) { return ok(c, page); }, true);
    model.push(calls({call("r1", "read", {{"path", "big.log"}})}));
    model.push(say("done"));
    cheap.respond([](const auto&) { return FakeProvider::Reply(say("summary")); });
    auto seen_before = say("earlier");
    run_async([&](auto ex) {
        return [](auto ex2,
                  FakeProvider& m,
                  FakeProvider& c,
                  FakeTools& t,
                  RecordingObserver& o,
                  TempDir& d,
                  Message earlier) -> asio::awaitable<void> {
            Compactor compactor(c, "cheap", "SUMMARISE", 0);
            AgentSpec spec;
            spec.models = {"main"};
            spec.window = 400'000; // a step may carry 160 KB here
            spec.max_tokens = 2'000;
            spec.compact = *CompactPolicy::parse("50%");
            Agent agent(
                ex2,
                spec,
                Services{m, t, o, d.path(), d.path(), nullptr, nullptr, &compactor, nullptr});
            // ~190k tokens already in the window, as the provider counts them: the read tips it.
            const auto restored =
                agent.restore({user_message(std::string(760'000, 's')), std::move(earlier)});
            REQUIRE(restored);
            (void)co_await agent.run("read big.log");
        }(ex, model, cheap, tools, obs, dir, seen_before);
    });
    REQUIRE(cheap.requests().size() >= 1); // it did compact
    const auto reqs = model.requests();
    REQUIRE(reqs.size() == 2);
    CHECK(all_text(reqs[1].messages).contains(page)); // read once by the model, whole
}

TEST_CASE("compact: a request after one the window refused for good gets its own tries",
          "[agent][compact]") {
    FakeProvider model;
    FakeProvider cheap;
    FakeTools tools;
    RecordingObserver obs;
    const TempDir dir;
    int asked = 0;
    model.respond([&asked](const auto&) -> FakeProvider::Reply { // refused 3 times, then once more
        if (++asked <= 4) {
            return std::unexpected(fake_error(400, "prompt is too long: 9 tokens > 8 maximum"));
        }
        return say("done");
    });
    cheap.respond([](const auto&) { return FakeProvider::Reply(say("SUMMARY")); });
    const auto ends = run_async([&](auto ex) {
        return [](auto ex2,
                  FakeProvider& main,
                  FakeProvider& small,
                  FakeTools& with,
                  RecordingObserver& o,
                  const TempDir& at) -> asio::awaitable<std::vector<TurnEnd>> {
            Compactor compactor(small, "cheap", "SUMMARISE", 100'000);
            AgentSpec spec;
            spec.models = {"main"};
            Agent agent(
                ex2,
                spec,
                Services{main, with, o, at.path(), at.path(), nullptr, nullptr, &compactor, [] {
                             return Pins{.goal = "the goal"};
                         }});
            std::vector<TurnEnd> out;
            out.push_back(co_await agent.run("work"));
            out.push_back(co_await agent.run("again"));
            co_return out;
        }(ex, model, cheap, tools, obs, dir);
    });
    CHECK(ends.at(0).status == TurnEnd::Status::failed);
    CHECK(ends.at(1).text == "done");
}

TEST_CASE("compact: an Esc in it still delivers the report written before", "[agent][compact]") {
    FakeProvider model;
    FakeProvider cheap;
    FakeTools tools;
    RecordingObserver obs;
    const TempDir dir;
    auto inbox = std::make_shared<Mailbox>();
    Agent* running = nullptr;
    const std::string report =
        "Done.\nChanged: a.cpp\nVerified: make test → 0\n" + std::string(8'000, 'x');
    model.known = {.window = 32'000, .max_output = 0, .images = std::nullopt};
    model.respond([&](const auto&) {
        inbox->post(Mail{"worker:1", "one more thing"}); // the turn stays open
        return FakeProvider::Reply(say(std::string(report)));
    });
    cheap.respond([&](const auto&) {
        running->cancel();
        return FakeProvider::Reply(say("SUMMARY"));
    });
    const auto end = run_async([&](auto ex) {
        return [](auto ex2,
                  Services services,
                  FakeProvider& small,
                  Agent*& out) -> asio::awaitable<TurnEnd> {
            Compactor compactor(small, "cheap", "SUMMARISE", 100'000);
            services.compactor = &compactor;
            services.pins = [] { return Pins{.goal = "the goal"}; };
            AgentSpec spec;
            spec.models = {"main"};
            spec.compact = *CompactPolicy::parse("5");
            Agent agent(ex2, spec, services);
            out = &agent;
            co_return co_await agent.run("work");
        }(ex, Services{model, tools, obs, dir.path(), dir.path(), inbox}, cheap, running);
    });
    REQUIRE(cheap.requests().size() == 1);
    CHECK(end.status == TurnEnd::Status::cancelled);
    CHECK(end.text == report);
}

namespace {

// A provider that counts as a real one does (system prompt, tools, arguments; 3 bytes a token, as
// dense code comes to) and refuses what does not fit its window with the reply it is asked for.
struct SmallWindow {
    FakeProvider model;
    FakeProvider cheap;
    FakeTools tools;
    RecordingObserver obs;
    TempDir dir;
    std::int64_t window = 32'000;
    std::size_t prompt = 30'000; // bytes
    std::string compact = "auto";
    int steps = 40;
    int refused = 0;
    int refused_in_a_row = 0;
    int most_in_a_row = 0;
    int n = 0;

    SmallWindow() {
        tools.add("bash", [this](const auto& c, const auto&) {
            return ok(c, std::format("exit=0 (1 ms)\nrun {} {}", n, std::string(6'000, 'o')));
        });
        cheap.respond([](const auto& req) -> FakeProvider::Reply { // as much as it may write
            return say("SUMMARY " + std::string(static_cast<std::size_t>(req.max_tokens) * 3, 's'));
        });
        model.known = {.window = window, .max_output = 0, .images = std::nullopt};
        model.respond([this](const auto& req) -> FakeProvider::Reply {
            std::size_t bytes = req.system.size();
            for (const auto& m : req.messages) {
                bytes += wire_bytes(m);
            }
            const auto tokens = static_cast<std::int64_t>(bytes / 3);
            if (tokens + req.max_tokens > window) {
                ++refused;
                most_in_a_row = std::max(most_in_a_row, ++refused_in_a_row);
                return std::unexpected(
                    fake_error(400,
                               std::format("prompt is too long: {} tokens > {} maximum",
                                           tokens + req.max_tokens,
                                           window)));
            }
            refused_in_a_row = 0;
            counted.push_back(tokens);
            if (++n > steps) {
                return say("done");
            }
            return calls(
                {call(std::format("b{}", n), "bash", {{"command", std::format("t {}", n)}})});
        });
    }

    std::vector<std::int64_t> counted{}; // the input of each request it answered

    TurnEnd run() {
        return run_async([this](auto ex) {
            return [](auto ex2, SmallWindow& r) -> asio::awaitable<TurnEnd> {
                Compactor compactor(r.cheap, "cheap", "SUMMARISE", 100'000);
                AgentSpec spec;
                spec.models = {"main"};
                spec.system = std::string(r.prompt, 'p');
                spec.compact = *CompactPolicy::parse(r.compact);
                CountingModel counting(r.model, r.counted);
                Agent agent(ex2,
                            spec,
                            Services{counting,
                                     r.tools,
                                     r.obs,
                                     r.dir.path(),
                                     r.dir.path(),
                                     nullptr,
                                     nullptr,
                                     &compactor,
                                     [] { return Pins{.goal = "the goal"}; }});
                co_return co_await agent.run("work");
            }(ex, *this);
        });
    }

    // The fake counts text alone: this one reports what the window counted.
    class CountingModel final : public Model {
    public:
        CountingModel(FakeProvider& inner, const std::vector<std::int64_t>& counted)
            : inner_(inner), counted_(counted) {}

        asio::awaitable<std::expected<Message, lol::provider::Error>>
        stream(const lol::provider::Request& req, lol::provider::EventSink& sink) override {
            auto reply = co_await inner_.stream(req, sink);
            if (reply) {
                reply->usage.in = counted_.back();
            }
            co_return reply;
        }

        asio::awaitable<ModelLimits> limits(std::string m) override {
            return inner_.limits(std::move(m));
        }

    private:
        FakeProvider& inner_;
        const std::vector<std::int64_t>& counted_;
    };
};

} // namespace

TEST_CASE("agent: a small window with a big prompt goes on after its first compaction",
          "[agent][compact]") {
    SmallWindow rig;
    const auto end = rig.run();
    INFO(end.text);
    CHECK(end.status == TurnEnd::Status::end_turn);
    CHECK(end.text == "done");
    CHECK(rig.cheap.requests().size() >= 1); // it did compact
    CHECK(rig.most_in_a_row <= 2);
    CAPTURE(rig.refused, rig.cheap.requests().size());
    CHECK(rig.refused <= 2); // the first ones teach how dense the text is
}

TEST_CASE("agent: a threshold the prompt alone passes is no summary at every step",
          "[agent][compact]") {
    SmallWindow rig;
    rig.window = 200'000;
    rig.model.known.window = 200'000;
    rig.compact = "5%"; // 10k tokens, and the prompt is that by itself
    const auto end = rig.run();
    CHECK(end.text == "done");
    CAPTURE(rig.cheap.requests().size());
    CHECK(rig.cheap.requests().size() <= 15); // 40 steps of ~2k tokens each: one a step before
}

namespace {

// A model that bills as Claude Haiku 5.5 does: per million tokens 0.1 in, 0.125 to write the cache,
// 0.01 to read it and 0.5 out, and five times all of that for a prompt of 100,000 tokens or more.
// The cache holds what the last request began with.
struct DearPrompt final : Model {
    static constexpr std::int64_t kStep = 100'000;

    struct Asked {
        std::int64_t tokens = 0;
        std::int64_t cached = 0;
        bool summary = false;
    };

    FakeProvider model;
    FakeTools tools;
    RecordingObserver obs;
    TempDir dir;
    std::int64_t prompt = 9'000; // tokens of the system prompt and the tools
    std::int64_t result = 2'000; // of each step's output
    std::int64_t summary = 3'000;
    double per_token = 4; // bytes
    int steps = 60;
    std::int64_t dear_from = kStep; // as lol knows it: 0 = not at all
    int n = 0;
    std::vector<Asked> asked{};
    double usd = 0;
    // The work goes on file by file: two are read, and the first is edited, so its text is stale.
    bool edits = false;

    [[nodiscard]] std::string text(std::int64_t tokens) const {
        return std::string(static_cast<std::size_t>(static_cast<double>(tokens) * per_token), 't');
    }

    asio::awaitable<std::expected<Message, lol::provider::Error>>
    stream(const lol::provider::Request& req, lol::provider::EventSink& sink) override {
        const auto end = sent_.end();
        const auto same =
            std::mismatch(sent_.begin(), end, req.messages.begin(), req.messages.end());
        std::size_t cached = sent_.empty() ? 0 : req.system.size();
        std::size_t bytes = req.system.size();
        for (auto at = req.messages.begin(); at != req.messages.end(); ++at) {
            const auto size = wire_bytes(*at);
            bytes += size;
            cached += at < same.second ? size : 0;
        }
        sent_ = req.messages;
        auto reply = co_await model.stream(req, sink);
        if (reply) {
            const auto tokens = [this](std::size_t b) {
                return static_cast<std::int64_t>(static_cast<double>(b) / per_token);
            };
            const bool sums_up = last_text(req).contains("SUMMARISE");
            asked.push_back({tokens(bytes), tokens(cached), sums_up});
            reply->usage = {.cache_read = tokens(cached),
                            .cache_write = tokens(bytes) - tokens(cached)};
            reply->usage.out = sums_up ? summary : 500;
            const auto& u = reply->usage;
            usd += (tokens(bytes) >= kStep ? 5 : 1) *
                   (static_cast<double>(u.cache_read) * 0.01 +
                    static_cast<double>(u.cache_write) * 0.125 + static_cast<double>(u.out) * 0.5) /
                   1e6;
        }
        co_return reply;
    }

    asio::awaitable<ModelLimits> limits(std::string /*model*/) override {
        co_return ModelLimits{.window = 1'000'000,
                              .max_output = 64'000,
                              .images = std::nullopt,
                              .dear_from = dear_from};
    }

    void run() {
        tools.add("bash", [this](const auto& c, const auto&) {
            return ok(c, std::format("exit=0 (1 ms)\nrun {} {}", n, text(result)));
        });
        tools.add("read", [this](const auto& c, const auto&) {
            return ok(c, std::format("file {} {}", n, text(result)));
        });
        tools.add("edit", [](const auto& c, const auto&) { return ok(c, "ok: 1 edits"); });
        model.respond([this](const auto& req) -> FakeProvider::Reply {
            if (last_text(req).contains("SUMMARISE")) {
                return say("SUMMARY " + text(summary));
            }
            if (++n > steps) {
                return say("done");
            }
            if (edits) {
                const bool change = n % 3 == 0;
                const auto path = std::format("f{}.cpp", change ? n - 2 : n);
                return calls({call(std::format("c{}", n),
                                   change ? "edit" : "read",
                                   {{"path", path}, {"why", text(300)}})});
            }
            const auto command = std::format("t {} {}", n, text(500));
            return calls({call(std::format("b{}", n), "bash", {{"command", command}})});
        });
        const auto end = run_async([this](auto ex) {
            return [](auto ex2, DearPrompt& r) -> asio::awaitable<TurnEnd> {
                Compactor compactor(r, "main", "SUMMARISE");
                AgentSpec spec;
                spec.models = {"main"};
                spec.system = r.text(r.prompt);
                Agent agent(ex2,
                            spec,
                            Services{r,
                                     r.tools,
                                     r.obs,
                                     r.dir.path(),
                                     r.dir.path(),
                                     nullptr,
                                     nullptr,
                                     &compactor,
                                     [] { return Pins{.goal = "the goal"}; }});
                co_return co_await agent.run("work");
            }(ex, *this);
        });
        CHECK(end.text == "done");
    }

    [[nodiscard]] auto dear() const {
        return std::ranges::count_if(asked, [](const Asked& a) { return a.tokens >= kStep; });
    }

    // Requests that found less in the cache than the one before them was long.
    [[nodiscard]] int rewrites() const {
        int found = 0;
        for (std::size_t i = 1; i < asked.size(); ++i) {
            found += asked[i].cached < asked[i - 1].tokens - 1 ? 1 : 0;
        }
        return found;
    }

private:
    Messages sent_{};
};

} // namespace

TEST_CASE("agent: it stays below a price step, and rewrites the cached prefix seldom",
          "[agent][compact]") {
    // Failure first: elision alone kept the prompt just below the step, and wrote the whole cache
    // anew at nearly every request; and the summary's own request, with a big result not yet
    // sent, was past the step.
    struct Case {
        std::int64_t prompt;
        std::int64_t result;
        std::int64_t summary;
        double per_token;
        int rewrites;
    };

    const auto c = GENERATE(Case{9'000, 2'000, 3'000, 4, 2},
                            Case{9'000, 8'000, 3'000, 3, 7},   // big results, dense text
                            Case{35'000, 5'000, 6'000, 4, 7}); // many MCP tools
    CAPTURE(c.prompt, c.result);
    const auto run = [&c](std::int64_t known) {
        auto r = std::make_unique<DearPrompt>();
        r->prompt = c.prompt;
        r->result = c.result;
        r->summary = c.summary;
        r->per_token = c.per_token;
        r->dear_from = known;
        r->run();
        return r;
    };
    const auto knows = run(DearPrompt::kStep);
    CHECK(knows->dear() == 0);
    CHECK(knows->rewrites() <= c.rewrites);
    const auto unaware = run(0);
    CHECK(unaware->dear() > 20);
    CAPTURE(knows->usd, unaware->usd);
    CHECK(knows->usd * 3 < unaware->usd);
}

TEST_CASE("agent: a cut of the history is worth the cache that is written anew for it",
          "[agent][compact]") {
    // Failure first: the reads that an edit made stale were dropped first, and when that alone came
    // out just under the threshold it was taken for enough. A run of 200 steps wrote 137,000 tokens
    // anew to be rid of 6,000, and was over the threshold again four steps later.
    DearPrompt r;
    r.edits = true;
    r.steps = 150;
    r.run();
    std::erase_if(r.asked, [](const DearPrompt::Asked& one) { return one.summary; });
    int cuts = 0;
    for (std::size_t i = 1; i < r.asked.size(); ++i) {
        const auto& last = r.asked[i - 1];
        const auto& next = r.asked[i];
        if (next.cached < last.tokens - 1) {
            CAPTURE(i, last.tokens, next.tokens, next.cached);
            ++cuts;
            CHECK(next.tokens * 2 < last.tokens);
        }
    }
    CHECK(cuts > 0);
    CHECK(cuts <= 4);
}

TEST_CASE("agent: a run that ends at a price step loses next to nothing by compacting",
          "[agent][compact]") {
    // Nobody knows that a run is about to end. One that ends with the request that would have been
    // the last cheap one pays for a rewrite; from the first dear request on it is paid back.
    const auto run = [](int steps, std::int64_t known) {
        DearPrompt r;
        r.steps = steps;
        r.dear_from = known;
        r.run();
        return std::pair{r.usd, r.dear()};
    };
    int steps = 30;
    while (run(steps + 1, 0).second == 0) {
        ++steps;
    }
    const auto [spent, none] = run(steps, DearPrompt::kStep); // unaware: every request was cheap
    CHECK(none == 0);
    CHECK(spent < run(steps, 0).first + 0.005);
    CHECK(run(steps + 1, DearPrompt::kStep).first < run(steps + 1, 0).first);
    CHECK(run(steps + 5, DearPrompt::kStep).first * 1.4 < run(steps + 5, 0).first);
}

TEST_CASE("agent: where a long prompt is dear, a step's output is a share of the cheap part",
          "[agent][compact]") {
    // Failure first: a share of the million-token window is 400 KB. One such step passed the price
    // step by itself, and the compaction that was due then dropped the result unread.
    DearPrompt r;
    r.steps = 1;
    r.result = 90'000;
    r.run();
    REQUIRE(r.asked.size() == 2);
    CHECK_FALSE(r.asked.back().summary);
    CHECK(r.asked.back().tokens < 30'000);
    CHECK(all_text(r.model.requests().back().messages).contains("run 1 t"));
}

namespace {

// Five reads of one file, 50 KB each, on a 100k window: past half the threshold, below it.
struct RereadRig {
    FakeProvider model;
    Model* asked = &model;
    FakeTools tools;
    RecordingObserver obs;
    TempDir dir;
    std::chrono::system_clock::time_point clock{};
    std::chrono::minutes step{0}; // the gap before each request

    RereadRig() {
        tools.add(
            "read",
            [n = 'r'](const auto& c, const auto&) mutable { // someone edits it in between
                return ok(c, std::string(50'000, n++));
            },
            true);
        for (int i = 0; i < 5; ++i) {
            model.push(calls({call(std::format("r{}", i), "read", {{"path", "a.cpp"}})}));
        }
        model.push(say("done"));
    }

    void run() {
        run_async([this](auto ex) {
            return [](auto ex2, RereadRig& r) -> asio::awaitable<void> {
                AgentSpec spec;
                spec.models = {"main"};
                spec.window = 100'000;
                spec.max_tokens = 2'000;
                Services services{*r.asked, r.tools, r.obs, r.dir.path(), r.dir.path(), nullptr};
                services.wall_now = [&r] { return r.clock += r.step; };
                Agent agent(ex2, spec, services);
                (void)co_await agent.run("read a.cpp, five times");
            }(ex, *this);
        });
    }

    [[nodiscard]] bool elided() const {
        return std::ranges::any_of(model.requests(), [](const Recorded& rec) {
            return all_text(rec.messages).contains("[superseded:");
        });
    }

    // Whether each request starts with the whole of the one before it.
    [[nodiscard]] bool kept_prefix() const {
        const auto reqs = model.requests();
        return std::ranges::adjacent_find(reqs, [](const Recorded& a, const Recorded& b) {
                   return a.messages.size() > b.messages.size() ||
                          !std::equal(a.messages.begin(), a.messages.end(), b.messages.begin());
               }) == reqs.end();
    }
};

// Ten minutes go by inside each call: before the reply begins (an outage is waited out there),
// between a reply that was cut off and the one that is whole, or while the reply comes.
struct TenMinutes final : Model {
    enum class Where : std::uint8_t { before, after_a_cut, in_the_reply };

    RereadRig& rig;
    Where where;

    TenMinutes(RereadRig& r, Where w) : rig(r), where(w) {}

    asio::awaitable<std::expected<Message, lol::provider::Error>>
    stream(const lol::provider::Request& req, lol::provider::EventSink& sink) override {
        const lol::provider::UsageEvent begins;
        if (where == Where::after_a_cut) {
            sink.on_event(begins);
            sink.on_restart();
        }
        if (where != Where::in_the_reply) {
            rig.clock += std::chrono::minutes{10};
        }
        sink.on_event(begins);
        if (where == Where::in_the_reply) {
            rig.clock += std::chrono::minutes{10};
        }
        co_return co_await rig.model.stream(req, sink);
    }

    asio::awaitable<ModelLimits> limits(std::string model) override {
        co_return co_await rig.model.limits(std::move(model));
    }
};

} // namespace

TEST_CASE("elision: an outage waited out inside a call leaves the cache as warm as its answer",
          "[agent][compact]") {
    // Failure first: the age of the cache was counted from before the call, so after ten minutes of
    // outage the history that the vendor had just cached was taken for cold and written anew.
    using Where = TenMinutes::Where;
    const auto where = GENERATE(Where::before, Where::after_a_cut, Where::in_the_reply);
    CAPTURE(static_cast<int>(where));
    RereadRig rig;
    TenMinutes model(rig, where);
    rig.asked = &model;
    rig.run();
    CHECK(rig.model.requests().size() == 6);
    // A reply that itself took ten minutes: what it read is as old as its beginning, and gone.
    CHECK(rig.elided() == (where == Where::in_the_reply));
    CHECK(rig.kept_prefix() == (where != Where::in_the_reply));
}

TEST_CASE("elision: a warm cache is not rewritten below the threshold", "[agent][compact]") {
    // Each rewrite invalidates the cached prefix: at 0.1x for a cached token, saving 10k tokens
    // pays back a 90k rewrite only after ~200 steps.
    RereadRig warm;
    warm.step = std::chrono::minutes{1};
    warm.run();
    CHECK_FALSE(warm.elided());
    CHECK(warm.model.requests().size() == 6);

    // Past the cache's lifetime the prefix is cold anyway: then elision is free.
    RereadRig cold;
    cold.step = std::chrono::minutes{10};
    cold.run();
    CHECK(cold.elided());
}

TEST_CASE("agent: a read that is elided without a summary was not seen", "[agent][compact]") {
    // Failure first: the file still counted as read whole, and a write went over text of the user's
    // that nobody had in view any more.
    RereadRig rig;
    rig.step = std::chrono::minutes{10}; // the cache is cold: elided early, and nothing else is
    rig.run();
    REQUIRE(rig.elided());
    REQUIRE_FALSE(rig.tools.gone.empty());
    CHECK(rig.tools.gone.front() == "main r0");
    CHECK_FALSE(std::ranges::contains(rig.tools.gone, "main r4")); // it shows the file as it is
}

TEST_CASE("elision: the next line and a resume know how warm the conversation still is",
          "[agent][compact]") {
    // Failure first: each line has an agent of its own, which took the conversation for cold since
    // it had sent nothing itself: a cached history was written anew, a minute after the last line.
    using Usage = lol::provider::Usage;
    using std::chrono::minutes;

    struct Case {
        Usage last; // of the last reply
        std::optional<minutes> ago;
        bool elided;
    };

    const Usage marked{.cache_read = 60'000, .cache_write = 500};
    const Usage for_an_hour{.cache_read = 60'000, .cache_write = 500, .cache_write_hour = 500};
    const Usage by_itself{.in = 500, .cache_read = 60'000};
    const auto c = GENERATE_COPY(Case{marked, minutes{1}, false},
                                 Case{marked, minutes{6}, true}, // its marks last five minutes
                                 Case{for_an_hour, minutes{40}, false},
                                 Case{by_itself, minutes{40}, false}, // nobody says how long
                                 Case{by_itself, minutes{61}, true},
                                 Case{marked, minutes{-5}, true},   // a clock that was set back
                                 Case{marked, std::nullopt, true}); // nobody knows
    CAPTURE(c.last.cache_write, c.last.cache_write_hour, c.ago);
    RereadRig rig;
    Messages before{user_message("read a.cpp, five times")};
    for (int i = 0; i < 5; ++i) {
        const auto id = std::format("r{}", i);
        before.push_back(calls({call(id, "read", {{"path", "a.cpp"}})}));
        Message result;
        result.role = lol::provider::Role::tool;
        result.parts.emplace_back(
            lol::provider::ToolResult{id, std::string(50'000, static_cast<char>('a' + i)), false});
        before.push_back(std::move(result));
    }
    auto last = say("read");
    last.usage = c.last;
    before.push_back(std::move(last));
    FakeProvider model;
    model.push(say("done"));
    run_async([&](auto ex) {
        return [](auto ex2, FakeProvider& m, RereadRig& r, Messages h, auto age)
                   -> asio::awaitable<void> {
            AgentSpec spec;
            spec.models = {"main"};
            spec.window = 100'000;
            spec.max_tokens = 2'000;
            const Services services{m, r.tools, r.obs, r.dir.path(), r.dir.path(), nullptr};
            // The hash of what stands before the conversation, as the agent before it had it.
            Agent first(ex2, spec, services);
            (void)co_await first.compact_now();
            Agent agent(ex2, spec, services);
            const auto sent =
                age.transform([](minutes ago) { return std::chrono::system_clock::now() - ago; });
            const auto restored = agent.restore(std::move(h), first.prefix(), sent);
            REQUIRE(restored);
            (void)co_await agent.run("and now?");
        }(ex, model, rig, before, c.ago);
    });
    const auto reqs = model.requests();
    REQUIRE(reqs.size() == 1);
    CHECK(all_text(reqs[0].messages).contains("[superseded:") == c.elided);
    CHECK(std::equal(before.begin(), before.end(), reqs[0].messages.begin()) == !c.elided);
}

TEST_CASE("summary: on the agent's model it sends the agent's tools, system and session",
          "[agent][compact]") {
    // At Anthropic the tools lead the cached prefix: a summary without them reads the whole
    // history uncached and writes it again at 1.25x.
    for (const bool same : {true, false}) {
        INFO("compact model is the agent's: " << same);
        FakeProvider model;
        FakeTools tools;
        RecordingObserver obs;
        TempDir dir;
        tools.add(
            "read",
            [](const auto& c, const auto&) { return ok(c, std::string(40'000, 'r')); },
            true);
        model.push(calls({call("r1", "read", {{"path", "a"}})}));
        model.push(calls({call("r2", "read", {{"path", "b"}})}));
        model.respond([](const lol::provider::Request& req) {
            return FakeProvider::Reply(
                say(last_text(req).contains("SUMMARISE") ? "summary" : "done"));
        });
        run_async([&](auto ex) {
            return [](auto ex2,
                      FakeProvider& m,
                      FakeTools& t,
                      RecordingObserver& o,
                      TempDir& d,
                      bool on_same) -> asio::awaitable<void> {
                Compactor compactor(m, on_same ? "main" : "cheap", "SUMMARISE", 0);
                AgentSpec spec;
                spec.models = {"main"};
                spec.window = 20'000;
                spec.max_tokens = 2'000;
                spec.system = "SYS";
                spec.system_tail = "# Environment\n- date: today";
                spec.session = "5ec2e7";
                Agent agent(
                    ex2,
                    spec,
                    Services{m, t, o, d.path(), d.path(), nullptr, nullptr, &compactor, nullptr});
                (void)co_await agent.run("read a and b");
            }(ex, model, tools, obs, dir, same);
        });
        const auto reqs = model.requests();
        const auto summary = std::ranges::find_if(
            reqs, [](const Recorded& r) { return last_text(r.messages).contains("SUMMARISE"); });
        REQUIRE(summary != reqs.end());
        const auto& main_req = reqs.front();
        CHECK(summary->session_secret == "5ec2e7");
        CHECK(summary->system == main_req.system);
        if (same) {
            CHECK(summary->tools == main_req.tools);
            CHECK(summary->agent == main_req.agent);
            CHECK(summary->cache);
            CHECK(last_text(summary->messages).contains("do not call a tool"));
        } else {
            CHECK(summary->tools.empty());
            CHECK_FALSE(summary->cache); // nothing on another model reads that cache
        }
    }
}

TEST_CASE("summary: it reads the history as the vendor has it cached, not with results elided",
          "[agent][compact]") {
    // Eliding old results first moves the prefix at the oldest of them: the summary then pays the
    // full price for a context that a tenth of it would have read.
    for (const bool same : {true, false}) {
        INFO("compact model is the agent's: " << same);
        FakeProvider model;
        FakeTools tools;
        RecordingObserver obs;
        TempDir dir;
        tools.add(
            "read",
            [](const auto& c, const auto&) { return ok(c, std::string(8'000, 'r')); },
            true);
        for (int i = 0; i < 13; ++i) { // three steps older than what elision keeps
            model.push(calls({call(std::format("r{}", i), "read", {{"path", std::to_string(i)}})}));
        }
        model.respond([](const lol::provider::Request& req) {
            return FakeProvider::Reply(
                say(last_text(req).contains("SUMMARISE") ? "summary" : "done"));
        });
        run_async([&](auto ex) {
            return [](auto ex2,
                      FakeProvider& m,
                      FakeTools& t,
                      RecordingObserver& o,
                      TempDir& d,
                      bool on_same) -> asio::awaitable<void> {
                Compactor compactor(m, on_same ? "main" : "cheap", "SUMMARISE", 0);
                AgentSpec spec;
                spec.models = {"main"};
                spec.window = 200'000;
                spec.max_tokens = 32'000;
                Agent agent(
                    ex2,
                    spec,
                    Services{m, t, o, d.path(), d.path(), nullptr, nullptr, &compactor, nullptr});
                (void)co_await agent.run("read them all");
                auto compacted = co_await agent.compact_now();
                REQUIRE(compacted);
            }(ex, model, tools, obs, dir, same);
        });
        const auto reqs = model.requests();
        REQUIRE(reqs.size() == 15);
        const auto& last = reqs[13].messages;
        const auto& summary = reqs[14].messages;
        REQUIRE(last_text(summary).contains("SUMMARISE"));
        REQUIRE(summary.size() > last.size());
        const bool as_sent = std::equal(last.begin(), last.end(), summary.begin());
        CHECK(as_sent == same); // another model has nothing cached: the shorter history is cheaper
    }
}

TEST_CASE("summary: the pictures of a cached conversation stay in it", "[agent][compact]") {
    // Failure first: a model nobody says can see pictures had taken them all along, and only the
    // summary's request left them out: it was read as new from the first of them on.
    class Shots final : public Toolbox {
    public:
        [[nodiscard]] std::vector<lol::provider::ToolDef> defs() const override {
            return {{"read", "read", boost::json::object{{"type", "object"}}}};
        }

        [[nodiscard]] bool parallel_safe(const lol::provider::ToolCall& /*c*/) const override {
            return true;
        }

        asio::awaitable<CallOutcome> call(const lol::provider::ToolCall& c,
                                          const CallContext& /*ctx*/) override {
            CallOutcome out{.result = {c.id, "a picture", false}};
            out.image = lol::provider::Image{.media_type = "image/png", .base64 = "AAAA"};
            co_return out;
        }
    };

    FakeProvider model;
    Shots tools;
    RecordingObserver obs;
    const TempDir dir;
    model.push(calls({call("r1", "read", {{"path", "a.png"}})}));
    model.push(say("seen"));
    model.push(say("SUMMARY"));
    run_async([&](auto ex) {
        return [](auto ex2, FakeProvider& m, Shots& t, RecordingObserver& o, const TempDir& d)
                   -> asio::awaitable<void> {
            Compactor compactor(m, "main", "SUMMARISE");
            AgentSpec spec;
            spec.models = {"main"};
            Agent agent(
                ex2,
                spec,
                Services{m, t, o, d.path(), d.path(), nullptr, nullptr, &compactor, nullptr});
            (void)co_await agent.run("look at a.png");
            // Never co_await inside the macro: GCC 14 awaits it twice (catchorg/Catch2#2925).
            const auto compacted = co_await agent.compact_now();
            REQUIRE(compacted);
        }(ex, model, tools, obs, dir);
    });
    const auto reqs = model.requests();
    REQUIRE(reqs.size() == 3);
    const auto& sent = reqs[1].messages;
    const auto& summary = reqs[2].messages;
    REQUIRE(last_text(summary).contains("SUMMARISE"));
    CHECK(std::equal(sent.begin(), sent.end(), summary.begin()));
}

TEST_CASE("pins: the user's answers to `ask` survive a compaction without a summary",
          "[agent][compact]") {
    Messages h{user_message("go"), say("ok")};
    pin_without_summary(
        h, Pins{.goal = "ship it", .decisions = {"Q: which database? A: keep SQLite"}}, 1, "test");
    const auto head = lol::provider::text_of(h[0]);
    CHECK(head.contains("Decisions the user gave"));
    CHECK(head.contains("- Q: which database? A: keep SQLite"));
}

TEST_CASE("agent: a 400 that says the prompt is too long, with no number, compacts and goes on",
          "[agent][compact]") {
    FakeProvider model;
    FakeProvider cheap;
    FakeTools tools;
    RecordingObserver obs;
    TempDir dir;
    model.push(FakeProvider::Reply(std::unexpected(fake_error(
        400,
        R"({"type":"error","error":{"type":"invalid_request_error","message":"prompt is too long"}})"))));
    model.push(say("answered"));
    cheap.respond([](const auto&) { return FakeProvider::Reply(say("summary")); });
    auto end = run_async([&](auto ex) {
        return [](auto ex2,
                  FakeProvider& m,
                  FakeProvider& c,
                  FakeTools& t,
                  RecordingObserver& o,
                  TempDir& d) -> asio::awaitable<TurnEnd> {
            Compactor compactor(c, "cheap", "SUMMARISE", 0);
            AgentSpec spec;
            spec.models = {"main"};
            Agent agent(
                ex2,
                spec,
                Services{m, t, o, d.path(), d.path(), nullptr, nullptr, &compactor, nullptr});
            REQUIRE(agent.restore({user_message("old"), say("old answer")}));
            co_return co_await agent.run("go on");
        }(ex, model, cheap, tools, obs, dir);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    CHECK(end.text == "answered");
    CHECK(cheap.requests().size() == 1);
}

TEST_CASE("thinking: a summary request after the tools changed replays no signed thinking",
          "[agent][compact]") {
    FakeProvider model;
    FakeTools tools;
    RecordingObserver obs;
    TempDir dir;
    model.push(thought(say("first"), "sig"));
    model.respond(
        [](const lol::provider::Request&) { return FakeProvider::Reply(say("summary")); });
    run_async([&](auto ex) {
        return [](auto ex2, FakeProvider& m, FakeTools& t, RecordingObserver& o, TempDir& d)
                   -> asio::awaitable<void> {
            Compactor compactor(m, "main", "SUMMARISE", 0); // the agent's model: tools ride along
            AgentSpec spec;
            spec.models = {"main"};
            Agent agent(
                ex2,
                spec,
                Services{m, t, o, d.path(), d.path(), nullptr, nullptr, &compactor, nullptr});
            (void)co_await agent.run("one");
            t.add("mcp_new", [](const auto& c, const auto&) { return ok(c, "x"); });
            (void)co_await agent.compact_now();
        }(ex, model, tools, obs, dir);
    });
    const auto reqs = model.requests();
    REQUIRE(reqs.size() == 2);
    CHECK(reqs[1].tools.size() == reqs[0].tools.size() + 1);
    CHECK(thinking_parts(reqs[1].messages) == 0); // signed behind the old tools
}
