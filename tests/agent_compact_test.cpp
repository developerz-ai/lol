#include "lol/agent/compact.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/loop.hpp"

#include "support/agent_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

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
std::vector<Message> rounds(int n, const std::string& body) {
    std::vector<Message> h{user_message("start")};
    for (int i = 0; i < n; ++i) {
        auto id = std::format("c{}", i);
        h.push_back(calls({call(id, "bash", {{"command", std::format("step {}", i)}})}));
        h.push_back(tool_turn(id, std::format("exit=0 (1 ms)\n{}", body)));
    }
    return h;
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

TEST_CASE("threshold: 1M window at 70 %, 200k only at the limit, override, off",
          "[agent][compact]") {
    CompactPolicy automatic;
    CHECK(compact_threshold(automatic, 1'000'000, 32'000) == 700'000);
    CHECK(compact_threshold(automatic, 200'000, 32'000) == 200'000 - 32'000 - 10'000);
    CHECK(compact_threshold(automatic, 800'000, 32'000) == 800'000 - 32'000 - 40'000);
    auto half = *CompactPolicy::parse("50%");
    CHECK(compact_threshold(half, 1'000'000, 32'000) == 500'000);
    CHECK(compact_threshold(half, 200'000, 32'000) == 100'000);
    CHECK_FALSE(compact_threshold(*CompactPolicy::parse("off"), 200'000, 32'000));
}

TEST_CASE("estimate: last reported usage plus what came after", "[agent][compact]") {
    std::vector<Message> h{user_message(std::string(4000, 'a'))};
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

TEST_CASE("tail: starts at a boundary (never a bare tool result) and fits the budget",
          "[agent][compact]") {
    std::vector<Message> h{
        user_message(std::string(400, 'o')), say("a"), user_message("recent"), say("b")};
    auto t = rounds(2, "y");
    h.insert(h.end(), t.begin() + 1, t.end());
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

TEST_CASE("elision: usage readings that counted the old text are dropped", "[agent][compact]") {
    auto h = rounds(12, std::string(4000, 'q'));
    h.back().usage = {}; // the tool turn; give the last assistant a stale big reading
    h[h.size() - 2].usage = {90'000, 100, 0, 0};
    const auto before = estimate_tokens(h);
    REQUIRE(elide_old_tool_output(h) == 2);
    for (const auto& m : h) {
        CHECK(m.usage == lol::provider::Usage{});
    }
    CHECK(estimate_tokens(h) < before);
    CHECK(estimate_tokens(h) < 20'000);
}

TEST_CASE("summary: a failing compact call is an error, history untouched", "[agent][compact]") {
    FakeProvider p;
    p.push(FakeProvider::Reply(std::unexpected(fake_error(429, "slow down"))));
    auto h = rounds(3, "z");
    auto before = h.size();
    auto r = run_co(
        [](FakeProvider& model,
           std::vector<Message>& history) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor c(model, "cheap", "SUMMARISE", 0);
            co_return co_await c.summarise(history, "sys", Pins{});
        },
        p,
        h);
    REQUIRE_FALSE(r);
    CHECK(r.error().message == "compaction failed: 429 http — slow down");
    CHECK(h.size() == before);
}

TEST_CASE("summary: compact prompt last, summary + pins + verbatim tail", "[agent][compact]") {
    FakeProvider p;
    p.push(say("## Goal\nship it"));
    std::vector<Message> h{user_message(std::string(200'000, 'o')), say("long ago")};
    h.push_back(user_message("the latest instruction"));
    h.push_back(say("on it"));
    Pins pins{"ship the parser", {"ctest passes"}, {"fix the overflow"}};
    auto r = run_co(
        [](FakeProvider& model,
           std::vector<Message>& history,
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

TEST_CASE("summary: input past the compact model's budget sends the newest part that fits",
          "[agent][compact]") {
    FakeProvider p;
    p.push(say("summary"));
    auto h = rounds(40, std::string(4000, 'w')); // ~40k tokens
    h.back().usage = {};
    h[h.size() - 2].usage = {40'000, 10, 0, 0};
    auto r = run_co(
        [](FakeProvider& model,
           std::vector<Message>& history) -> asio::awaitable<std::expected<void, Failure>> {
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
    CHECK(bytes / 4 <= 8'000 + 100);
    CHECK(text_of(req.messages.front()).find("earlier messages are left out") != std::string::npos);
    CHECK(text_of(req.messages.back()).find("SUMMARISE") != std::string::npos);
    for (const auto& m : h) {
        CHECK(m.usage == lol::provider::Usage{}); // kept tail: stale readings dropped
    }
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
            Agent agent(
                ex2,
                spec,
                Services{m, t, o, d.path(), d.path(), nullptr, nullptr, &compactor, nullptr, [&pn] {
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
            agent.set_compact_policy(*CompactPolicy::parse("off"));
            co_await agent.run("again");
            CHECK(c.requests().size() == first_pass + 1);
        }(ex, model, cheap, tools, obs, dir, pins);
    });
    CHECK(obs.saw("compact main"));
}

TEST_CASE("agent: /compact without a compact model says so and changes nothing",
          "[agent][compact]") {
    FakeProvider model;
    FakeTools tools;
    RecordingObserver obs;
    TempDir dir;
    const auto before = rounds(12, "old tool output\nsecond line");
    std::vector<Message> after;
    auto r = run_async([&](auto ex) {
        return [](auto ex2,
                  FakeProvider& m,
                  FakeTools& t,
                  RecordingObserver& o,
                  TempDir& d,
                  const std::vector<Message>& seed,
                  std::vector<Message>& out) -> asio::awaitable<std::expected<void, Failure>> {
            AgentSpec spec;
            Agent agent(
                ex2,
                spec,
                Services{m, t, o, d.path(), d.path(), nullptr, nullptr, nullptr, nullptr, nullptr});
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

TEST_CASE("summary: a cut message never ends inside a UTF-8 character", "[agent][compact]") {
    FakeProvider p;
    p.push(say("summary"));
    // 3-byte characters: a cut at an arbitrary byte would split one.
    std::string text;
    while (text.size() < 100'000) {
        text += "\u20ac";
    }
    std::vector<Message> h{user_message(text)};
    auto r = run_co(
        [](FakeProvider& model,
           std::vector<Message>& history) -> asio::awaitable<std::expected<void, Failure>> {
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

TEST_CASE("summary: a last message larger than the compact budget is cut, not sent whole",
          "[agent][compact]") {
    FakeProvider p;
    p.push(say("summary"));
    std::vector<Message> h{user_message(std::string(100'000, 'v'))}; // ~25k tokens
    auto r = run_co(
        [](FakeProvider& model,
           std::vector<Message>& history) -> asio::awaitable<std::expected<void, Failure>> {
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
    p.push(say("summary"));
    auto h = rounds(1, std::string(100'000, 't')); // start, call, huge result
    auto r = run_co(
        [](FakeProvider& model,
           std::vector<Message>& history) -> asio::awaitable<std::expected<void, Failure>> {
            Compactor c(model, "cheap", "SUMMARISE", 4'000);
            co_return co_await c.summarise(history, "sys", Pins{});
        },
        p,
        h);
    REQUIRE(r);
    const auto sent = p.requests();
    REQUIRE_FALSE(sent.empty());
    for (const auto& m : sent.front().messages) {
        CHECK_FALSE(is_tool_result_turn(m));
        CHECK(m.role != Role::tool);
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
    auto h = rounds(3, "z");
    const auto before = h;
    auto r = run_co(
        [](FakeProvider& model,
           std::vector<Message>& history) -> asio::awaitable<std::expected<void, Failure>> {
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
           std::vector<Message>& history) -> asio::awaitable<std::expected<void, Failure>> {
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
        h[2].parts.emplace_back(
            lol::provider::Image{.media_type = "image/png", .base64 = "cGljdHVyZQ=="});
        auto r = run_co(
            [](FakeProvider& model,
               std::vector<Message>& history) -> asio::awaitable<std::expected<void, Failure>> {
                Compactor c(model, "cheap", "SUMMARISE");
                co_return co_await c.summarise(history, "sys", Pins{});
            },
            p,
            h);
        REQUIRE(r);
        const auto sent = p.requests();
        REQUIRE(sent.size() == 1);
        const auto pictures = [](const std::vector<Message>& messages) {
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
                      std::vector<Message>& h,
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
        for (auto& m : rounds(30, std::string(4000, 'x'))) {
            history.push_back(std::move(m));
        }
    }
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
