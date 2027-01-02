#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/loop.hpp"
#include "lol/agent/mailbox.hpp"
#include "lol/agent/ownership.hpp"
#include "lol/agent/toolset.hpp"
#include "lol/tools/executor.hpp"
#include "lol/tools/workers.hpp"

#include "support/agent_fakes.hpp"

#include <boost/asio/detached.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <functional>
#include <mutex>
#include <tuple>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
namespace json = boost::json;

struct Rig {
    FakeProvider provider;
    FakeTools tools;
    RecordingObserver observer;
    TempDir dir;
    CommandLog commands;

    Services services(std::shared_ptr<Mailbox> inbox = nullptr) {
        return Services{provider,
                        tools,
                        observer,
                        dir.path(),
                        dir.path() / "tmp/lol",
                        std::move(inbox),
                        &commands,
                        nullptr,
                        nullptr};
    }

    AgentSpec spec(std::string name = "main") {
        AgentSpec s;
        s.name = std::move(name);
        s.models = {"model-a", "model-b"};
        s.system = "system";
        return s;
    }
};

std::vector<const lol::provider::ToolResult*> results_of(const Message& m) {
    std::vector<const lol::provider::ToolResult*> out;
    for (const auto& p : m.parts) {
        if (const auto* r = std::get_if<lol::provider::ToolResult>(&p)) {
            out.push_back(r);
        }
    }
    return out;
}

// Refuses a call without a `path` as the executor refuses one that misses a required argument, with
// its `content`, if it has one, quoted.
class MalformedWithoutPath final : public Toolbox {
public:
    explicit MalformedWithoutPath(FakeTools& tools) : tools_(tools) {}

    [[nodiscard]] std::vector<lol::provider::ToolDef> defs() const override {
        return tools_.defs();
    }

    [[nodiscard]] bool parallel_safe(const lol::provider::ToolCall& c) const override {
        return tools_.parallel_safe(c);
    }

    asio::awaitable<CallOutcome> call(const lol::provider::ToolCall& c,
                                      const CallContext& ctx) override {
        if (!c.args.contains("path")) {
            const auto* const sent = c.args.if_contains("content");
            co_return CallOutcome{
                lol::provider::ToolResult{
                    c.id,
                    "write needs path" + (sent == nullptr ? "" : std::string(sent->as_string())),
                    true},
                true};
        }
        co_return co_await tools_.call(c, ctx);
    }

private:
    FakeTools& tools_;
};

// Its `bash` lets go for a line of the user's: the command goes on, or never started.
class LetsGo final : public Toolbox {
public:
    LetsGo(FakeTools& tools, bool started) : tools_(tools), started_(started) {}

    [[nodiscard]] std::vector<lol::provider::ToolDef> defs() const override {
        return tools_.defs();
    }

    [[nodiscard]] bool parallel_safe(const lol::provider::ToolCall& c) const override {
        return tools_.parallel_safe(c);
    }

    asio::awaitable<CallOutcome> call(const lol::provider::ToolCall& c,
                                      const CallContext& ctx) override {
        auto out = co_await tools_.call(c, ctx);
        out.let_go = c.name == "bash";
        out.result.is_error = out.let_go && !started_;
        co_return out;
    }

private:
    FakeTools& tools_;
    bool started_;
};

// Says once that a new phase begins.
class OneHandOver final : public HandOver {
public:
    explicit OneHandOver(int before) : left_(before) {}

    asio::awaitable<std::optional<std::string>> due() override {
        co_return left_-- == 0 ? std::optional<std::string>("The plan has landed.\n")
                               : std::nullopt;
    }

    void done(std::int64_t /*before*/, std::expected<std::int64_t, Failure> after) override {
        handed_over = after.has_value();
    }

    bool handed_over = false;

private:
    int left_; // requests before the one it is due at
};

} // namespace

TEST_CASE("loop: a provider error ends the run with the reason", "[agent][loop]") {
    Rig rig;
    rig.provider.push(FakeProvider::Reply(std::unexpected(fake_error(503, "upstream down"))));
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.models = {"model-a"}; // nobody to stand in
            Agent agent(ex2, std::move(spec), r.services());
            co_return co_await agent.run("hi");
        }(ex, rig);
    });
    CHECK(end.status == TurnEnd::Status::failed);
    CHECK(end.text == "provider error: 503 — upstream down");
}

TEST_CASE("loop: a 503 before output lets the next model of the list answer that call only",
          "[agent][loop]") {
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: hello"); }, true);
    rig.provider.push(FakeProvider::Reply(std::unexpected(fake_error(503, "upstream down"))));
    rig.provider.push(calls({call("c1", "read", {{"path", "a.cpp"}})}));
    rig.provider.push(say("done"));
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("go");
        }(ex, rig);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 3);
    CHECK(reqs[0].model == "model-a");
    CHECK(reqs[1].model == "model-b");
    CHECK(reqs[2].model == "model-a"); // the next call starts on the agent's own model again
    CHECK(std::ranges::contains(rig.observer.notices, "▶ failover: model-a → model-b (503)"));
}

TEST_CASE("loop: a worker whose model is out of quota for days says so, and main can go on",
          "[agent][loop]") {
    Rig rig;
    auto spent = fake_error(429, "");
    spent.message = "out of quota until Dec 31 14:13 (4d20h): team plan";
    spent.back_at = std::chrono::system_clock::now() + std::chrono::hours{116};
    rig.provider.push(FakeProvider::Reply(std::unexpected(spent)));
    auto spec = rig.spec();
    spec.models = {"model-a"}; // nobody to stand in
    const bool main = GENERATE(true, false);
    spec.role = main ? "main" : "worker";
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, AgentSpec s) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, std::move(s), r.services());
            co_return co_await agent.run("hi");
        }(ex, rig, spec);
    });
    CHECK(end.status == TurnEnd::Status::failed);
    CHECK(end.text.contains("until Dec 31 14:13 (4d20h): team plan"));
    CHECK(end.text.contains("`task {model}`") == !main);
    // Main waits until it is back: nobody else could go on.
    CHECK(rig.provider.requests().at(0).longest_park ==
          (main ? std::nullopt : std::optional{std::chrono::minutes{60}}));
}

TEST_CASE("loop: a 400 is no reason to try the next model", "[agent][loop]") {
    Rig rig;
    rig.provider.push(FakeProvider::Reply(std::unexpected(fake_error(400, "bad request"))));
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("hi");
        }(ex, rig);
    });
    CHECK(end.status == TurnEnd::Status::failed);
    CHECK(rig.provider.requests().size() == 1);
}

TEST_CASE("loop: restore after a run is refused; before, the history leads the next request",
          "[agent][loop]") {
    Rig rig;
    rig.provider.push(say("first"));
    rig.provider.push(say("resumed"));
    auto [late, early, end] = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<std::tuple<std::expected<void, std::string>,
                                                                  std::expected<void, std::string>,
                                                                  TurnEnd>> {
            Agent used(ex2, r.spec(), r.services());
            const auto first = co_await used.run("hi");
            CHECK(first.text == "first");
            auto refused = used.restore({user_message("old")});

            Agent fresh(ex2, r.spec(), r.services());
            Messages stored{user_message("earlier question"), say("earlier answer")};
            auto restored = fresh.restore(std::move(stored));
            auto ended = co_await fresh.run("go on");
            co_return std::tuple{std::move(refused), std::move(restored), std::move(ended)};
        }(ex, rig);
    });
    REQUIRE_FALSE(late);
    CHECK(late.error().find("restore after the agent ran") != std::string::npos);
    REQUIRE(early);
    CHECK(end.text == "resumed");
    auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 2);
    const auto& msgs = reqs[1].messages;
    REQUIRE(msgs.size() == 3);
    CHECK(text_of(msgs[0]) == "earlier question");
    CHECK(text_of(msgs[1]) == "earlier answer");
    CHECK(text_of(msgs[2]) == "go on");
}

TEST_CASE("loop: tool round trip, then end_turn", "[agent][loop]") {
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: hello"); }, true);
    rig.provider.push(calls({call("c1", "read", {{"path", "a.txt"}})}, "Reading."));
    rig.provider.push(say("The file says hello."));
    Messages history;
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("what is in a.txt?");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    CHECK(end.text == "The file says hello.");
    REQUIRE(history.size() == 4); // user, assistant(call), tool(result), assistant
    CHECK(history[2].role == lol::provider::Role::tool);
    auto res = results_of(history[2]);
    REQUIRE(res.size() == 1);
    CHECK(res[0]->call_id == "c1");
    CHECK(res[0]->content == "1: hello");
    auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 2);
    CHECK(reqs[0].model == "model-a");
    CHECK(reqs[0].system == "system");
    CHECK(rig.observer.saw("text main Reading."));
    CHECK(rig.observer.saw("tool main read"));
}

TEST_CASE("loop: each completed tool exchange is reported, so a session can checkpoint it",
          "[agent][loop]") {
    struct Exchanges final : Observer {
        std::vector<std::size_t> sizes;

        void on_exchange(std::string_view /*agent*/, const Messages& history) override {
            sizes.push_back(history.size());
        }
    };

    Rig rig;
    Exchanges exchanges;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: hello"); }, true);
    rig.provider.push(calls({call("c1", "read", {{"path", "a.txt"}})}, "Reading."));
    rig.provider.push(say("The file says hello."));
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Observer& o) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2,
                        r.spec(),
                        Services{r.provider,
                                 r.tools,
                                 o,
                                 r.dir.path(),
                                 r.dir.path() / "tmp/lol",
                                 nullptr,
                                 &r.commands,
                                 nullptr,
                                 nullptr});
            co_return co_await agent.run("what is in a.txt?");
        }(ex, rig, exchanges);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    // One exchange: user, assistant(call), tool(result). The final reply is no exchange.
    CHECK(exchanges.sizes == std::vector<std::size_t>{3});
}

TEST_CASE("loop: independent reads run in parallel, writes alone and in order", "[agent][loop]") {
    Rig rig;
    using namespace std::chrono_literals;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "r"); }, true, 30ms);
    rig.tools.add(
        "edit", [](const auto& c, const auto&) { return ok(c, "ok: 1 edits"); }, false, 5ms);
    rig.provider.push(calls({call("r1", "read", {{"path", "a"}}),
                             call("r2", "read", {{"path", "b"}}),
                             call("r3", "read", {{"path", "c"}}),
                             call("e1", "edit", {{"path", "a"}}),
                             call("e2", "edit", {{"path", "b"}})}));
    rig.provider.push(say("done"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("go");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    CHECK(rig.tools.max_in_flight() == 3);
    auto log = rig.tools.log();
    REQUIRE(log.size() == 5);
    CHECK(log[3].find("edit") != std::string::npos);
    CHECK(log[3].find("\"a\"") != std::string::npos);
    CHECK(log[4].find("\"b\"") != std::string::npos);
    auto res = results_of(history[2]);
    REQUIRE(res.size() == 5);
    CHECK(res[0]->call_id == "r1"); // results keep call order whatever the completion order
    CHECK(res[4]->call_id == "e2");
}

TEST_CASE("loop: a message queued while a tool runs arrives on that tool's result",
          "[agent][loop]") {
    Rig rig;
    PostOffice post(rig.observer);
    auto inbox = post.join("main");
    rig.tools.add("bash", [&](const auto& c, const auto&) {
        auto sent = post.send("you", "main", "also add a test");
        CHECK(sent);
        return ok(c, "exit=0 (5 ms)\nbuilt");
    });
    rig.provider.push(calls({call("b1", "bash", {{"command", "make"}})}));
    rig.provider.push(say("done"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::shared_ptr<Mailbox> box) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services(box));
            co_return co_await agent.run("build it");
        }(ex, rig, inbox);
    });
    auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 2);
    auto told = last_text(reqs[1]);
    CHECK(told.find("exit=0") != std::string::npos);
    CHECK(told.find("<lol-reminder>✉ from you: also add a test</lol-reminder>") !=
          std::string::npos);
    CHECK(rig.observer.saw("✉ you → main: also add a test"));
    auto cmds = rig.commands.last(10);
    REQUIRE(cmds.size() == 1);
    CHECK(cmds[0].command == "make");
    CHECK(cmds[0].exit_code == 0);
}

TEST_CASE("loop: a tool sees the line the user typed while it runs, and the model what it is",
          "[agent][loop]") {
    // Main read "also improve how it's working" at the end of a result, and never came to it.
    Rig rig;
    auto inbox = std::make_shared<Mailbox>();
    rig.tools.add("bash", [&](const auto& c, const CallContext& ctx) {
        inbox->post(Mail{"worker:a", "halfway there"});
        CHECK((ctx.inbox && !ctx.inbox->user_waits()));
        inbox->post(Mail{"user", "also add a test"});
        CHECK((ctx.inbox && ctx.inbox->user_waits()));
        return ok(c, "exit=0 (5 ms)\nbuilt");
    });
    auto make = call("b1", "bash", {{"command", "make"}});
    if (GENERATE(false, true)) { // a call of a batch is a call like any other
        rig.tools.add("batch", [](const auto& c, const auto&) { return ok(c, "never runs"); });
        make = call("b1",
                    "batch",
                    {{"calls",
                      json::array{json::object{{"tool", "bash"},
                                               {"args", json::object{{"command", "make"}}}}}}});
    }
    rig.provider.push(calls({make}));
    rig.provider.push(say("done"));
    const auto lines = run_async([&](auto ex) {
        return [](auto ex2,
                  Rig& r,
                  std::shared_ptr<Mailbox> box) -> asio::awaitable<std::vector<std::string>> {
            Agent agent(ex2, r.spec(), r.services(box));
            (void)co_await agent.run("build it");
            co_return agent.user_lines();
        }(ex, rig, inbox);
    });
    CHECK(lines == std::vector<std::string>{"also add a test"}); // their words alone are pinned
    REQUIRE(rig.provider.requests().size() == 2);
    const auto told = last_text(rig.provider.requests()[1]);
    INFO(told);
    CHECK(told.contains("<lol-reminder>✉ from worker:a: halfway there</lol-reminder>\n"
                        "<lol-reminder>✉ from user: also add a test</lol-reminder>\n"
                        "<lol-reminder>The user typed that line"));
}

TEST_CASE("loop: what stands behind a command that let go for the user's line does not run",
          "[agent][loop]") {
    // `npm ci` went to the background, and `npm run lint` ran on a half-installed node_modules.
    const bool started = GENERATE(true, false);
    const bool batched = GENERATE(false, true);
    Rig rig;
    LetsGo toolbox(rig.tools, started);
    rig.tools.add("batch", [](const auto& c, const auto&) { return ok(c, "never runs"); });
    rig.tools.add("bash", [](const auto& c, const auto&) { return ok(c, "let go"); });
    rig.tools.add("edit", [](const auto& c, const auto&) { return ok(c, "ok: 1 edit"); });
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: a"); }, true);
    const std::vector<lol::provider::ToolCall> step{call("c1", "read", {{"path", "a"}}),
                                                    call("c2", "bash", {{"command", "npm ci"}}),
                                                    call("c3", "read", {{"path", "b"}}),
                                                    call("c4", "bash", {{"command", "npm test"}}),
                                                    call("c5", "edit", {{"path", "c"}}),
                                                    call("c6", "read", {{"path", "d"}})};
    if (batched) {
        json::array inner;
        for (const auto& c : step) {
            inner.push_back(json::object{{"tool", c.name}, {"args", c.args}});
        }
        rig.provider.push(calls({call("b", "batch", {{"calls", std::move(inner)}})}));
    } else {
        rig.provider.push(calls(step));
    }
    rig.provider.push(say("done"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Toolbox& tools, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2,
                        r.spec(),
                        Services{r.provider,
                                 tools,
                                 r.observer,
                                 r.dir.path(),
                                 r.dir.path() / "tmp/lol",
                                 {},
                                 &r.commands});
            auto end = co_await agent.run("go");
            h = agent.history();
            co_return end;
        }(ex, rig, toolbox, history);
    });
    const auto log = rig.tools.log();
    INFO(json::serialize(json::value_from(log)));
    REQUIRE(log.size() == 4); // both reads behind it still run
    CHECK(log[1].contains("npm ci"));
    CHECK(log[2].contains("\"b\""));
    CHECK(log[3].contains("\"d\""));
    const auto told = started
                          ? "not run: the command before it still runs in the background; read the "
                            "user's line first"
                          : "not run: the command before it did not start; read the user's line "
                            "first";
    const auto results = results_of(history[2]);
    if (batched) {
        REQUIRE(results.size() == 1);
        INFO(results[0]->content);
        CHECK(results[0]->content.contains("[4 bash · skipped]\n" + std::string(told)));
        CHECK(results[0]->content.contains("[5 edit · skipped]\n" + std::string(told)));
        return;
    }
    REQUIRE(results.size() == 6);
    CHECK(results[2]->content == "1: a");
    CHECK(results[3]->content == told);
    CHECK(results[3]->is_error);
    CHECK(results[4]->content == told);
    CHECK(results[5]->content == "1: a");
}

TEST_CASE("loop: the output of a `!cmd` is read, and is no line that wins over the goal",
          "[agent][loop]") {
    Rig rig;
    auto inbox = std::make_shared<Mailbox>();
    Agent* running = nullptr;
    const Mail note{.from = "user", .text = "The user ran `ls` themselves", .note = true};
    rig.tools.add("bash", [&, n = 0](const auto& c, const auto&) mutable {
        inbox->post(note);
        inbox->post(Mail{"user", ++n == 1 ? "keep the flag" : "and a timeout"});
        return ok(c, "exit=0 (1 ms)");
    });
    // The Esc comes when the second step's mail was taken and no request carried it yet.
    int looks = 0;
    rig.tools.on_step = [&](std::string_view) {
        if (++looks == 3) {
            running->cancel();
        }
    };
    rig.provider.respond([](const auto& req) {
        return FakeProvider::Reply(
            calls({call(std::format("b{}", req.messages.size()), "bash", {{"command", "x"}})}));
    });
    const auto lines = run_async([&](auto ex) {
        return [](auto ex2,
                  Rig& r,
                  std::shared_ptr<Mailbox> box,
                  Agent*& out) -> asio::awaitable<std::vector<std::string>> {
            Agent agent(ex2, r.spec(), r.services(box));
            out = &agent;
            const auto end = co_await agent.run("go");
            CHECK(end.status == TurnEnd::Status::cancelled);
            co_return agent.user_lines();
        }(ex, rig, inbox, running);
    });
    REQUIRE(rig.provider.requests().size() == 2);
    CHECK(last_text(rig.provider.requests()[1]).contains(note.text)); // read all the same
    CHECK(lines == std::vector<std::string>{"keep the flag"});
    const auto back = inbox->drain();
    REQUIRE(back.size() == 2);
    CHECK((back[0].note && back[0].text == note.text));
    CHECK((!back[1].note && back[1].text == "and a timeout"));
}

TEST_CASE("loop: mail at end_turn keeps the loop going", "[agent][loop]") {
    Rig rig;
    PostOffice post(rig.observer);
    auto inbox = post.join("main");
    rig.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            CHECK(post.send("worker:a", "main", "found it in retry.cpp:88"));
            return say("first answer");
        }
        return say("thanks, looked at retry.cpp:88");
    });
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::shared_ptr<Mailbox> box) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services(box));
            co_return co_await agent.run("why is it flaky?");
        }(ex, rig, inbox);
    });
    CHECK(end.text == "thanks, looked at retry.cpp:88");
    auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 2);
    CHECK(last_text(reqs[1]).find("✉ from worker:a: found it in retry.cpp:88") !=
          std::string::npos);
}

TEST_CASE(
    "loop: the end of a server the agent stopped is not worth another request after the report",
    "[agent][loop]") {
    // Failure first: in 3 of 8 recorded runs the whole context went out once more, for "that was
    // the dev server I stopped, nothing to do" under the report.
    constexpr std::string_view kDone = "Done.\nChanged: a.cpp\nVerified: make test → 0";
    Rig rig;
    const auto [news, asked_again] = GENERATE(
        table<std::string_view, bool>({{"task bg_1 (server) exited=143 (900 ms)\nlistening", false},
                                       {"task bg_1 (server) exited=1 (900 ms)\nport in use", true},
                                       {"task bg_1 (server) exited=143 (900 ms) [killed by lol: "
                                        "silent]\nlistening",
                                        true}}));
    CAPTURE(news);
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    rig.provider.respond([&, n = 0](const auto&) mutable {
        if (++n == 1) {
            rig.tools.news->push(std::string(news));
        }
        return FakeProvider::Reply(say(std::string(n == 1 ? kDone : "it ended")));
    });
    const auto [end, next] = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<std::pair<TurnEnd, std::size_t>> {
            Agent agent(ex2, r.spec(), r.services());
            auto first = co_await agent.run("fix it");
            const auto requests = r.provider.requests().size();
            (void)co_await agent.run("and now?");
            co_return std::pair{std::move(first), requests};
        }(ex, rig);
    });
    CHECK(next == (asked_again ? 2 : 1));
    CHECK(end.text.starts_with(kDone));
    CHECK(end.text.contains("it ended") == asked_again);
    CHECK(last_text(rig.provider.requests().back()).contains("exited=") ==
          !asked_again); // told now
}

TEST_CASE("loop: news that waits for the next request is in the history it goes on from",
          "[agent][loop]") {
    // The REPL has an agent for each line, and only the history goes from one to the next.
    Rig rig;
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    rig.provider.respond([&, n = 0](const auto&) mutable {
        if (++n == 1) {
            rig.tools.news->push("task bg_1 (server) exited=143 (900 ms)\nlistening");
        }
        return FakeProvider::Reply(say("Done.\nChanged: a.cpp\nVerified: make test → 0"));
    });
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<void> {
            Agent first(ex2, r.spec(), r.services());
            (void)co_await first.run("fix it");
            Agent second(ex2, r.spec(), r.services());
            CHECK(second.restore(first.history()).has_value());
            (void)co_await second.run("and now?");
        }(ex, rig);
    });
    const auto requests = rig.provider.requests();
    REQUIRE(requests.size() == 2); // none for the news alone
    CHECK(last_text(requests.back()).contains("exited=143"));
    CHECK(last_text(requests.back()).contains("and now?"));
}

TEST_CASE("loop: mail that comes after the report adds to it, never replaces it", "[agent][loop]") {
    constexpr std::string_view kDone = "Done.\nChanged: a.cpp\nVerified: make test → 0";
    Rig rig;
    PostOffice post(rig.observer);
    auto inbox = post.join("main");
    rig.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            CHECK(post.send("worker:a", "main", "the docs are up too"));
            return say(std::string(kDone));
        }
        return say("Noted: docs up.");
    });
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::shared_ptr<Mailbox> box) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services(box));
            co_return co_await agent.run("fix a.cpp");
        }(ex, rig, inbox);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    CHECK(end.text == std::format("{}\n\nSince then:\nNoted: docs up.", kDone));
}

TEST_CASE("loop: Esc cancels a hanging stream, the next run continues", "[agent][loop]") {
    Rig rig;
    rig.provider.push_hang();
    rig.provider.push(say("resumed"));
    std::vector<TurnEnd> ends;
    std::size_t user_turns = 0;
    run_async([&](auto ex) {
        return [](auto ex2,
                  Rig& r,
                  std::vector<TurnEnd>& out,
                  std::size_t& users) -> asio::awaitable<void> {
            Agent agent(ex2, r.spec(), r.services());
            asio::steady_timer t(ex2);
            t.expires_after(std::chrono::milliseconds(20));
            t.async_wait([&agent](auto) { agent.cancel(); });
            out.push_back(co_await agent.run("long task"));
            agent.clear_cancel(); // the user's next line
            out.push_back(co_await agent.run("try again"));
            for (const auto& m : agent.history()) {
                users += m.role == lol::provider::Role::user ? 1 : 0;
            }
        }(ex, rig, ends, user_turns);
    });
    REQUIRE(ends.size() == 2);
    CHECK(ends[0].status == TurnEnd::Status::cancelled);
    CHECK(ends[1].status == TurnEnd::Status::end_turn);
    CHECK(ends[1].text == "resumed");
    CHECK(user_turns == 1); // the unanswered turn was extended, not doubled
}

TEST_CASE("loop: Esc during tool calls answers every call", "[agent][loop]") {
    Rig rig;
    rig.tools.add(
        "bash",
        [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)"); },
        false,
        std::chrono::milliseconds(2000));
    rig.provider.push(calls(
        {call("b1", "bash", {{"command", "sleep"}}), call("b2", "bash", {{"command", "x"}})}));
    Messages history;
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            asio::steady_timer t(ex2);
            t.expires_after(std::chrono::milliseconds(20));
            t.async_wait([&agent](auto) { agent.cancel(); });
            auto e = co_await agent.run("run");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    CHECK(end.status == TurnEnd::Status::cancelled);
    REQUIRE(history.size() == 3);
    auto res = results_of(history[2]);
    REQUIRE(res.size() == 2);
    CHECK(res[0]->is_error);
    CHECK(res[1]->content == "cancelled by the user (Esc)");
}

TEST_CASE("loop: 3rd identical call gets a note, 8th is refused", "[agent][loop]") {
    Rig rig;
    int runs = 0;
    rig.tools.add(
        "grep",
        [&](const auto& c, const auto&) {
            ++runs;
            return ok(c, "no match");
        },
        true);
    for (int i = 0; i < 8; ++i) {
        // Same call, keys in a different order each time: still one canonical call.
        json::object args = i % 2 == 0 ? json::object{{"pattern", "foo"}, {"path", "src"}}
                                       : json::object{{"path", "src"}, {"pattern", "foo"}};
        rig.provider.push(calls({call(std::format("g{}", i), "grep", args)}));
    }
    rig.provider.push(say("giving up on grep"));
    auto reqs_before = rig.provider.requests().size();
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("find foo");
        }(ex, rig);
    });
    CHECK(reqs_before == 0);
    auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 9);
    CHECK(last_text(reqs[2]).find("this exact call has run") == std::string::npos);
    CHECK(last_text(reqs[3]).find("this exact call has run 3 times") != std::string::npos);
    CHECK(last_text(reqs[8]).find("refused: this exact grep call has run 8 times") !=
          std::string::npos);
    CHECK(runs == 7);
}

TEST_CASE("loop: an edit in between means repeats are not a loop", "[agent][loop]") {
    Rig rig;
    rig.tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=1 (3 ms)\nfail"); });
    rig.tools.add("edit", [](const auto& c, const auto&) { return ok(c, "ok: 1 edits"); });
    for (int i = 0; i < 5; ++i) {
        rig.provider.push(calls({call(std::format("t{}", i), "bash", {{"command", "make test"}})}));
        rig.provider.push(
            calls({call(std::format("e{}", i), "edit", {{"path", std::format("f{}", i)}})}));
    }
    rig.provider.push(say("ok"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("fix");
        }(ex, rig);
    });
    for (const auto& req : rig.provider.requests()) {
        CHECK(last_text(req).find("this exact call") == std::string::npos);
    }
    CHECK(rig.commands.size() == 10); // the edits are facts for the judge, too
}

namespace {

// `n` identical calls, `between` running inside each; how many were refused.
int refused_of(Rig& rig,
               int n,
               std::function<void(int)> between,
               std::shared_ptr<Mailbox> inbox = {}) {
    int runs = 0;
    rig.tools.add("bash", [&](const auto& c, const auto&) {
        between(++runs);
        return ok(c, "exit=0 (1 ms)\nsame");
    });
    for (int i = 0; i < n; ++i) {
        rig.provider.push(
            calls({call(std::format("s{}", i), "bash", {{"command", "git status"}})}));
    }
    rig.provider.push(say("done"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::shared_ptr<Mailbox> box) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services(std::move(box)));
            co_return co_await agent.run("coordinate");
        }(ex, rig, std::move(inbox));
    });
    return n - runs;
}

} // namespace

TEST_CASE("loop: a check run again after each worker's edit is not a loop", "[agent][loop]") {
    Rig polls;
    CHECK(refused_of(polls, 20, [](int) {}) == 13); // nothing changed: from the 8th on

    Rig works;
    CHECK(refused_of(works, 50, [&](int n) {
              if (n % 5 == 0) {
                  works.commands.note_change(); // a worker's edit
              }
          }) == 0);
}

TEST_CASE("loop: a commit, or a word from the user, starts the repeat count again",
          "[agent][loop]") {
    Rig commits;
    const auto log = commits.dir.path() / ".git/logs/HEAD";
    std::filesystem::create_directories(log.parent_path());
    CHECK(refused_of(commits, 30, [&](int n) {
              if (n % 5 == 0) {
                  std::ofstream(log, std::ios::app) << "a b someone commit\n";
              }
          }) == 0);

    Rig told;
    const auto inbox = std::make_shared<Mailbox>();
    CHECK(refused_of(
              told,
              12,
              [&](int n) {
                  if (n == 6) {
                      inbox->post(Mail{.from = "user", .text = "look again"});
                  }
              },
              inbox) == 0);
}

namespace {

// `make test`, `n` times: what it says is `says(run)`. With `edits`, a shell line of another text
// goes in front of each, and calls it. How many of the tests were refused.
int refused_tests(Rig& rig,
                  int n,
                  const std::function<std::string(int)>& says,
                  const std::function<void()>& edits = {}) {
    int runs = 0;
    rig.tools.add("bash", [&](const auto& c, const auto&) {
        if (string_arg(c, "command") == "make test") {
            return ok(c, says(++runs));
        }
        edits();
        return ok(c, "exit=0 (2 ms)");
    });
    for (int i = 0; i < n; ++i) {
        if (edits) {
            rig.provider.push(calls({call(std::format("e{}", i),
                                          "bash",
                                          {{"command", std::format("sed -i s/1/{}/ a.c", i)}})}));
        }
        rig.provider.push(calls({call(std::format("t{}", i), "bash", {{"command", "make test"}})}));
    }
    rig.provider.push(say("Done.\nChanged: a.c\nVerified: make test → 0"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("make the tests pass");
        }(ex, rig);
    });
    return n - runs;
}

// The same failure each time, as test programs tell it: it took another time, has another pid and
// seed, and tests that run side by side end in another order.
std::string same_failure(int run) {
    const std::array lines{std::format("ok adds (0.0{}s)", run),
                           std::string("FAIL divides: 1 != 2"),
                           std::format("[pid {}] seed={}", 48210 + run, 90001 * run)};
    const auto at = static_cast<std::size_t>(run);
    return std::format("exit=1 ({} ms)\n{}\n{}\n{}\n1 failed, 1 passed in {}.31s",
                       run * 700,
                       lines[at % 3],
                       lines[(at + 1) % 3],
                       lines[(at + 2) % 3],
                       run);
}

} // namespace

TEST_CASE(
    "loop: a test that fails the same way with nothing changed is stopped, whatever its times",
    "[agent][loop]") {
    Rig rig;
    int tree = 0;
    rig.tools.files = [&] { return std::format("tree {}", tree); };
    CHECK(refused_tests(rig, 12, same_failure) == 5); // from the 8th on

    Rig unknown; // no git: as if nothing changed
    CHECK(refused_tests(unknown, 12, same_failure) == 5);

    Rig writes; // a report of its own at each run
    writes.tools.files = rig.tools.files;
    CHECK(refused_tests(writes, 12, [&](int run) {
              ++tree;
              return same_failure(run);
          }) == 5);
}

TEST_CASE("loop: a test run again after a shell line changed files is no loop", "[agent][loop]") {
    Rig rig;
    int tree = 0;
    rig.tools.files = [&] { return std::format("tree {}", tree); };
    CHECK(refused_tests(rig, 20, same_failure, [&] { ++tree; }) == 0);

    Rig nothing; // lines that change no file
    nothing.tools.files = rig.tools.files;
    CHECK(refused_tests(nothing, 12, same_failure, [] {}) == 5);
}

TEST_CASE("loop: of identical calls side by side each is counted in its own place",
          "[agent][loop]") {
    // Failure first: all of them were counted before git had answered for the first, and the third
    // was refused as the eighth.
    const auto refused = [](bool changes) {
        Rig rig;
        int tree = 0;
        rig.tools.files = [&] { return std::format("tree {}", tree); };
        rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: code"); }, true);
        rig.tools.add("bash", [&](const auto& c, const auto&) {
            ++tree;
            return ok(c, "exit=0 (2 ms)");
        });
        const auto reads = [](int from, int to) {
            std::vector<lol::provider::ToolCall> out;
            for (int i = from; i < to; ++i) {
                out.push_back(call(std::format("r{}", i), "read", {{"path", "a.cpp"}}));
            }
            return calls(std::move(out));
        };
        rig.provider.push(reads(0, 1));
        rig.provider.push(reads(1, 2));
        if (changes) {
            rig.provider.push(calls({call("s", "bash", {{"command", "sed -i s/1/2/ a.cpp"}})}));
        }
        rig.provider.push(reads(2, 8));
        rig.provider.push(reads(8, 9));
        rig.provider.push(say("done"));
        Messages history;
        run_async([&](auto ex) {
            return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
                Agent agent(ex2, r.spec(), r.services());
                auto end = co_await agent.run("look at it");
                h = agent.history();
                co_return end;
            }(ex, rig, history);
        });
        std::vector<std::string> out;
        for (const auto& message : history) {
            for (const auto* result : results_of(message)) {
                if (result->is_error) {
                    out.push_back(result->call_id);
                }
            }
        }
        return out;
    };
    CHECK(refused(false) == std::vector<std::string>{"r7", "r8"}); // the 8th and the 9th
    CHECK(refused(true).empty()); // a change behind the 2nd: these are the first seven
}

TEST_CASE("loop: a failing test that works in a new temp directory each time is stopped",
          "[agent][loop]") {
    // Failure first: each run said something new, for ever.
    Rig rig;
    CHECK(refused_tests(rig, 12, [](int run) {
              return std::format("exit=1 (5 ms)\nE assert 1 == 2\n  tmp_path = "
                                 "PosixPath('/tmp/pytest-of-me/pytest-{}/test_add0')\n"
                                 "container 3f9ad{:07x}\n1 failed",
                                 run,
                                 run);
          }) == 5);
}

TEST_CASE("loop: a call that says something new each time is told how to wait, and stopped late",
          "[agent][loop]") {
    // A deploy that is polled, or a test with a number of its own in each run: nobody can tell.
    const auto new_each_time = [](int run) {
        return std::format("exit=1 (5 ms)\nup {} of 900", run);
    };
    const auto told = [](const Rig& rig) {
        const auto all = all_text(rig.provider.requests().back().messages);
        std::vector<int> at;
        for (int run = 1; run <= 60; ++run) {
            if (all.contains(
                    std::format("<lol-reminder>this exact call has run {} times, and", run))) {
                at.push_back(run);
            }
        }
        return at;
    };
    Rig polls;
    CHECK(refused_tests(polls, 45, new_each_time) == 6); // from the 40th on
    CHECK(told(polls) == std::vector{12, 24, 36});
    CHECK(all_text(polls.provider.requests().back().messages)
              .contains("refused: this exact call has run 39 times"));

    Rig edits; // by a shell line in front of each run
    int tree = 0;
    edits.tools.files = [&] { return std::format("tree {}", tree); };
    CHECK(refused_tests(edits, 45, new_each_time, [&] { ++tree; }) == 0);
    CHECK(told(edits).empty());
}

TEST_CASE("loop: a call that says something new is no loop, one that says two things in turn is",
          "[agent][loop]") {
    Rig fewer; // a database that is filled meanwhile, a service that comes up
    CHECK(refused_tests(fewer, 20, [](int run) {
              return std::format("exit=1 (5 ms)\n{} failed", 30 - run);
          }) == 0);

    Rig flaky;
    CHECK(refused_tests(flaky, 20, [](int run) {
              return std::format("exit={} (5 ms)", run % 2);
          }) == 12); // the 2nd run says the other one, and the 8th from there is refused
}

TEST_CASE("loop: what works in silence is not taken for polling", "[agent][loop]") {
    const auto told = [](const std::function<std::string(int)>& command) {
        Rig rig;
        rig.tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=0 (3 ms)"); });
        for (int i = 0; i < 9; ++i) {
            rig.provider.push(
                calls({call(std::format("m{}", i), "bash", {{"command", command(i)}})}));
        }
        rig.provider.push(say("done"));
        run_async([&](auto ex) {
            return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
                Agent agent(ex2, r.spec(), r.services());
                co_return co_await agent.run("set it up");
            }(ex, rig);
        });
        return std::ranges::any_of(rig.provider.requests(), [](const auto& req) {
            return last_text(req).contains("brought nothing new");
        });
    };
    CHECK_FALSE(told([](int i) { return std::format("mkdir -p src/{}", i); }));
    CHECK(told([](int i) { return i % 2 == 0 ? "test -f a.lock" : "test -f b.lock"; }));
}

namespace {

// Asked how the files stand, it never answers.
class NeverTells final : public Toolbox {
public:
    explicit NeverTells(FakeTools& tools) : tools_(tools) {}

    std::function<void()> asked{};

    [[nodiscard]] std::vector<lol::provider::ToolDef> defs() const override {
        return tools_.defs();
    }

    [[nodiscard]] bool parallel_safe(const lol::provider::ToolCall& c) const override {
        return tools_.parallel_safe(c);
    }

    asio::awaitable<CallOutcome> call(const lol::provider::ToolCall& c,
                                      const CallContext& ctx) override {
        co_return co_await tools_.call(c, ctx);
    }

    asio::awaitable<std::string> files_now(std::string_view /*agent*/,
                                           std::filesystem::path /*start*/,
                                           std::string /*since*/) override {
        asio::steady_timer never(co_await asio::this_coro::executor, std::chrono::hours{1});
        asked();
        co_await never.async_wait(asio::use_awaitable);
        co_return std::string{};
    }

private:
    FakeTools& tools_;
};

} // namespace

TEST_CASE("loop: an Esc while it looks what a call changed leaves the call's result",
          "[agent][loop]") {
    Rig rig;
    NeverTells tools(rig.tools);
    rig.tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=1 (3 ms)\nred"); });
    for (int i = 0; i < 3; ++i) {
        rig.provider.push(calls({call(std::format("t{}", i), "bash", {{"command", "make test"}})}));
    }
    Messages history;
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, NeverTells& box, Messages& h) -> asio::awaitable<TurnEnd> {
            const auto base = r.services();
            Agent agent(ex2,
                        r.spec(),
                        Services{base.model,
                                 box,
                                 base.observer,
                                 base.cwd,
                                 base.scratch_dir,
                                 base.inbox,
                                 base.commands,
                                 nullptr,
                                 nullptr});
            box.asked = [&agent] { agent.cancel(); };
            auto e = co_await agent.run("make the tests pass");
            h = agent.history();
            co_return e;
        }(ex, rig, tools, history);
    });
    CHECK(end.status == TurnEnd::Status::cancelled);
    REQUIRE_FALSE(history.empty());
    const auto results = results_of(history[history.size() - 1]);
    REQUIRE(results.size() == 1);
    CHECK(results.front()->content.starts_with("exit=1 (3 ms)\nred"));
    CHECK_FALSE(results.front()->is_error);
}

TEST_CASE("loop: past 60 KB in one step, later results spill to a file", "[agent][loop]") {
    Rig rig;
    const std::string big(std::size_t{40} * 1024, 'x');
    rig.tools.add("read", [&](const auto& c, const auto&) { return ok(c, big); }, true);
    rig.provider.push(
        calls({call("r1", "read", {{"path", "a"}}), call("r2", "read", {{"path", "b"}})}));
    rig.provider.push(say("ok"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("read both");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    auto res = results_of(history[2]);
    REQUIRE(res.size() == 2);
    CHECK(res[0]->content == big);
    CHECK(res[1]->content.starts_with(big.substr(0, kSpillPreview) + "\n[… output saved: "));
    CHECK(res[1]->content.size() < 4096);
    // The next page starts on the line the head broke off in (one line here: 1).
    CHECK(res[1]->content.ends_with("main-r2-1.txt\", \"offset\": 1}]"));
    CHECK(rig.dir.read("tmp/lol/out/main-r2-1.txt") == big);
}

TEST_CASE("loop: one result over 60 KB is spilled too, with a bounded head", "[agent][loop]") {
    Rig rig;
    const std::string huge(std::size_t{100} * 1024, 'y');
    rig.tools.add("read", [&](const auto& c, const auto&) { return ok(c, huge); }, true);
    rig.provider.push(calls({call("r1", "read", {{"path", "a"}})}));
    rig.provider.push(say("ok"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("read it");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    auto res = results_of(history[2]);
    REQUIRE(res.size() == 1);
    CHECK(res[0]->content.size() < 4096);
    CHECK(res[0]->content.find("output saved: ") != std::string::npos);
    CHECK(rig.dir.read("tmp/lol/out/main-r1-1.txt") == huge);
}

TEST_CASE("loop: a successful edit resets repeats within the same reply", "[agent][loop]") {
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: code"); }, true);
    rig.tools.add("edit", [](const auto& c, const auto&) { return ok(c, "ok: 1 edits"); });
    for (int i = 0; i < 7; ++i) {
        rig.provider.push(calls({call(std::format("r{}", i), "read", {{"path", "a.cpp"}})}));
    }
    rig.provider.push(
        calls({call("e", "edit", {{"path", "a.cpp"}}), call("r7", "read", {{"path", "a.cpp"}})}));
    rig.provider.push(say("done"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("fix a.cpp");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    REQUIRE(history.size() >= 2);
    auto res = results_of(history[history.size() - 2]);
    REQUIRE(res.size() == 2);
    CHECK_FALSE(res[1]->is_error);
    CHECK(res[1]->content.starts_with("1: code"));
}

TEST_CASE("loop: three malformed calls in a row move to the next model", "[agent][loop]") {
    Rig rig;
    for (int i = 0; i < 3; ++i) {
        rig.provider.push(calls({call(std::format("m{}", i), "ReadFileX", {{"p", 1}})}));
    }
    rig.provider.push(say("ok"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("go");
        }(ex, rig);
    });
    auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 4);
    CHECK(reqs[2].model == "model-a");
    CHECK(reqs[3].model == "model-b");
    CHECK(last_text(reqs[3]).find("switched to model-b") != std::string::npos);
}

TEST_CASE("loop: an edit under any name the model spells keys on the tool that ran it",
          "[agent][loop][owner]") {
    // Ownership lives in edit and write (their may_write), so a name the executor repairs is no
    // way around it; the loop only follows which tool ran. Here the fake tools check the claim the
    // way may_write does, and spell four ways to an edit.
    Rig rig;
    Ownership own(rig.dir.path());
    REQUIRE(own.claim("worker:src/net", {"src/net/**"}));
    int edits = 0;
    auto owned = [&](const auto& c, const auto& ctx) {
        auto path = c.args.contains("path") ? c.args.at("path") : c.args.at("file_path");
        if (auto ok = own.check_write(std::string(ctx.agent),
                                      rig.dir.path() / std::string(path.as_string()));
            !ok) {
            return lol::provider::ToolResult{c.id, ok.error(), true};
        }
        ++edits;
        return lol::agent::test::ok(c, "ok");
    };
    rig.tools.add("edit", owned);
    rig.tools.add("write", owned);
    rig.tools.alias("Edit", "edit");
    rig.tools.alias("str_replace", "edit");
    rig.tools.alias("write_file", "write");
    rig.provider.push(calls({call("e1", "Edit", {{"path", "src/net/a.cpp"}}),
                             call("e2", "str_replace", {{"path", "src/net/b.cpp"}}),
                             call("e3", "write_file", {{"path", "src/net/c.cpp"}}),
                             call("e4", "edit", {{"file_path", "src/net/d.cpp"}})}));
    rig.provider.push(calls({call("e5", "str_replace", {{"path", "src/ui/b.cpp"}})}));
    rig.provider.push(say("ok"));
    Messages history;
    std::vector<std::uint64_t> epochs;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("go");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    const auto refused = results_of(history[2]);
    REQUIRE(refused.size() == 4);
    for (const auto* r : refused) {
        CHECK(r->is_error);
        CHECK(r->content.contains("is owned by worker:src/net"));
    }
    CHECK(rig.commands.epoch() == 1); // only the str_replace that ran counts as a change
    CHECK(edits == 1);
}

TEST_CASE("loop: a repaired edit that worked is a new situation for the repeat count",
          "[agent][loop]") {
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: code"); }, true);
    rig.tools.add("edit", [](const auto& c, const auto&) { return ok(c, "ok: 1 edits"); });
    rig.tools.alias("str_replace", "edit");
    for (int i = 0; i < 7; ++i) {
        rig.provider.push(calls({call(std::format("r{}", i), "read", {{"path", "a.cpp"}})}));
    }
    rig.provider.push(calls(
        {call("e", "str_replace", {{"path", "a.cpp"}}), call("r7", "read", {{"path", "a.cpp"}})}));
    rig.provider.push(say("done"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("fix a.cpp");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    auto res = results_of(history[history.size() - 2]);
    REQUIRE(res.size() == 2);
    CHECK_FALSE(res[1]->is_error); // the 8th identical read is not refused: the edit came between
    CHECK(res[1]->content.starts_with("1: code"));
    CHECK(rig.commands.epoch() == 1);
}

TEST_CASE("loop: every request carries the session secret and names the agent",
          "[agent][loop][cache_key]") {
    Rig rig;
    rig.provider.push(say("ok"));
    rig.provider.push(say("ok"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<void> {
            auto spec = r.spec("worker:src/net");
            spec.session = "5ec2e7";
            Agent agent(ex2, spec, r.services());
            (void)co_await agent.run("go");
            Agent bare(ex2, r.spec(), r.services()); // no session known: the name alone
            (void)co_await bare.run("go");
        }(ex, rig);
    });
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 2);
    CHECK(reqs[0].session_secret == "5ec2e7"); // the provider hashes it with its host
    CHECK(reqs[0].agent == "worker:src/net");
    CHECK(reqs[0].cache);
    CHECK(reqs[1].session_secret.empty());
    CHECK(reqs[1].agent == "main");
}

TEST_CASE("loop: at 75 % of the window the agent is told once per crossing", "[agent][loop]") {
    Rig rig;
    rig.tools.add(
        "read", [](const auto& c, const auto&) { return ok(c, std::string(16'000, 'r')); }, true);
    // A 20k-token window, compaction off: three 16 KB reads cross 75 % (15k tokens) once.
    for (int i = 0; i < 4; ++i) {
        rig.provider.push(
            calls({call(std::format("r{}", i), "read", {{"path", std::to_string(i)}})}));
    }
    rig.provider.push(say("done"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.window = 20'000;
            spec.max_tokens = 1'000;
            spec.compact = *CompactPolicy::parse("off");
            Agent agent(ex2, spec, r.services());
            co_return co_await agent.run("read them");
        }(ex, rig);
    });
    const auto reqs = rig.provider.requests();
    int told = 0;
    for (const auto& req : reqs) {
        const auto last = last_text(req);
        if (last.contains("of the window")) {
            ++told;
            CHECK(last.contains("/autocompact is off"));
        }
    }
    CHECK(told == 1);
}

TEST_CASE("loop: with /autocompact off, an overflow says what to do, not the provider's 400",
          "[agent][loop]") {
    Rig rig;
    rig.provider.push(FakeProvider::Reply(std::unexpected(fake_error(
        400, R"({"error":{"message":"This model's maximum context length is 8192 tokens"}})"))));
    TurnEnd end;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, TurnEnd& out) -> asio::awaitable<void> {
            auto spec = r.spec();
            spec.compact = *CompactPolicy::parse("off");
            Agent agent(ex2, spec, r.services());
            out = co_await agent.run("go");
        }(ex, rig, end);
    });
    CHECK(end.status == TurnEnd::Status::failed);
    CHECK(end.text == "context full; /compact or /autocompact on");
}

TEST_CASE("loop: each step looks at the disk first, and what it found goes with the request",
          "[agent][loop]") {
    Rig rig;
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    int steps = 0;
    rig.tools.on_step = [&](std::string_view agent) {
        CHECK(agent == "main");
        if (++steps == 2) {
            rig.tools.news->push("a.cpp changed on disk (by worker:src/net)");
        }
    };
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: code"); }, true);
    rig.provider.push(calls({call("r1", "read", {{"path", "a.cpp"}})}));
    rig.provider.push(say("done"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("go");
        }(ex, rig);
    });
    CHECK(steps == 2);
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 2);
    CHECK(last_text(reqs[1]).contains(
        "<lol-reminder>a.cpp changed on disk (by worker:src/net)</lol-reminder>"));
}

TEST_CASE("loop: the step's output cap and the tools' window follow the model's window",
          "[agent][loop]") {
    Rig rig;
    const std::string big(std::size_t{200} * 1024, 'x'); // over 60 KB, under a 1M window's tenth
    rig.tools.add("read", [&](const auto& c, const auto&) { return ok(c, big); }, true);
    rig.provider.push(calls({call("r1", "read", {{"path", "a"}})}));
    rig.provider.push(say("ok"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.window = 1'000'000;
            spec.max_tokens = 1'000;
            Agent agent(ex2, spec, r.services());
            auto e = co_await agent.run("read it");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    CHECK(rig.tools.last_window == 1'000'000);
    const auto res = results_of(history[2]);
    REQUIRE(res.size() == 1);
    CHECK(res[0]->content == big);
    CHECK(lol::tools::step_cap_bytes(0) == std::size_t{60} * 1024);
    CHECK(lol::tools::step_cap_bytes(128'000) == std::size_t{60} * 1024);
    CHECK(lol::tools::step_cap_bytes(1'000'000) == 400'000);
    CHECK(lol::tools::step_cap_bytes(100'000'000) == std::size_t{1024} * 1024);
}

TEST_CASE("ownership: claims match anchored at the root, for overlap and for writes",
          "[agent][loop]") {
    TempDir dir;
    Ownership own(dir.path());
    REQUIRE(own.claim("worker:readme", {"README.md"}));
    REQUIRE(own.claim("worker:docs", {"docs/**"})); // docs/README.md is not README.md
    CHECK(own.check_write("worker:docs", dir.path() / "docs/README.md"));
    CHECK_FALSE(own.check_write("worker:readme", dir.path() / "docs/README.md"));
    CHECK(own.check_write("worker:readme", dir.path() / "README.md"));
}

TEST_CASE("ownership: only main writes unclaimed paths; a subagent with no claim nowhere",
          "[agent][loop]") {
    TempDir dir;
    Ownership own(dir.path());
    CHECK(own.check_write("main", dir.path() / "README.md"));
    auto refused = own.check_write("worker", dir.path() / "README.md");
    REQUIRE_FALSE(refused);
    CHECK(refused.error().starts_with("README.md is owned by main, report the collision instead"));
}

TEST_CASE("loop: touching a subdir injects its instructions once", "[agent][loop]") {
    Rig rig;
    fs::create_directories(rig.dir.path() / ".git");
    rig.dir.write("src/net/AGENTS.md", "Use the pool, not a new client.");
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: code"); }, true);
    rig.provider.push(calls({call("r1", "read", {{"path", "src/net/client.cpp"}})}));
    rig.provider.push(calls({call("r2", "read", {{"path", "src/net/pool.cpp"}})}));
    rig.provider.push(say("ok"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.instructions =
                imports::InstructionSet::discover(imports::find_roots(r.dir.path(), {}));
            Agent agent(ex2, std::move(spec), r.services());
            co_return co_await agent.run("go");
        }(ex, rig);
    });
    auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 3);
    CHECK(last_text(reqs[1]).find("Use the pool, not a new client.") != std::string::npos);
    CHECK(last_text(reqs[2]).find("Use the pool") == std::string::npos);
}

TEST_CASE("loop: a subdir's instructions come again once a compaction took them away",
          "[agent][loop][compact]") {
    Rig rig;
    fs::create_directories(rig.dir.path() / ".git");
    rig.dir.write("src/net/AGENTS.md", "Use the pool, not a new client.");
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: code"); }, true);
    rig.provider.push(calls({call("r1", "read", {{"path", "src/net/client.cpp"}})}));
    rig.provider.push(say("read"));
    rig.provider.push(say("long"));
    rig.provider.push(calls({call("r2", "read", {{"path", "src/net/pool.cpp"}})}));
    rig.provider.push(say("read too"));
    FakeProvider summary;
    summary.push(say("It read the client."));
    Compactor compactor(summary, "cheap", "SUMMARISE");
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Compactor& c) -> asio::awaitable<void> {
            auto spec = r.spec();
            spec.instructions =
                imports::InstructionSet::discover(imports::find_roots(r.dir.path(), {}));
            auto services = r.services();
            services.compactor = &c;
            Agent agent(ex2, std::move(spec), services);
            (void)co_await agent.run("go");
            // More than a compaction keeps word for word.
            (void)co_await agent.run(std::string(100'000, 'x'));
            const auto compacted = co_await agent.compact_now();
            CHECK(compacted.has_value());
            CHECK_FALSE(all_text(agent.history()).contains("Use the pool"));
            (void)co_await agent.run("now the pool");
        }(ex, rig, compactor);
    });
    CHECK(last_text(rig.provider.requests().back()).contains("Use the pool, not a new client."));
}

TEST_CASE("loop: a summary takes the system prompt of now, and only a summary does",
          "[agent][loop][compact]") {
    Rig rig;
    for (const auto* text : {"one", "two", "three"}) {
        rig.provider.push(say(text));
    }
    FakeProvider summary;
    summary.push(say("It said one and two."));
    Compactor compactor(summary, "cheap", "SUMMARISE");
    int asked = 0;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Compactor& c, int& n) -> asio::awaitable<void> {
            auto services = r.services();
            services.compactor = &c;
            services.system = [&n] {
                return [](int& asks) -> asio::awaitable<std::string> {
                    ++asks;
                    co_return "system of now";
                }(n);
            };
            Agent agent(ex2, r.spec(), services);
            (void)co_await agent.run("go");
            (void)co_await agent.run(std::string(100'000, 'x'));
            CHECK(n == 0);
            const auto before = agent.prefix();
            const auto compacted = co_await agent.compact_now();
            CHECK(compacted.has_value());
            CHECK(agent.prefix() != before); // no thinking and no cache behind the old one holds
            (void)co_await agent.run("on");
        }(ex, rig, compactor, asked);
    });
    CHECK(asked == 1);
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 3);
    CHECK(reqs[1].system == "system");
    CHECK(reqs[2].system == "system of now");
}

TEST_CASE("loop: an Esc that comes with a summary leaves a history that is known to be another",
          "[agent][loop][compact]") {
    // Failure first (walk 1113): the summary took the history's place, the Esc ended the rest, and
    // no compaction was told: lol.db would have gone on with the messages that were gone.
    struct WithEsc final : Model {
        Agent* live = nullptr;

        asio::awaitable<std::expected<Message, lol::provider::Error>>
        stream(const lol::provider::Request& /*req*/, lol::provider::EventSink& /*sink*/) override {
            live->cancel();
            co_await asio::post(asio::use_awaitable); // the Esc is here, and the reply is whole
            co_return say("The plan is written.");
        }
    } summary;

    const bool handed_over = GENERATE(false, true); // else the threshold is reached
    CAPTURE(handed_over);
    Rig rig;
    Compactor compactor(summary, "cheap", "SUMMARISE");
    OneHandOver hand_over{0};
    const bool summed_up = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Compactor& c, WithEsc& m, OneHandOver* h)
                   -> asio::awaitable<bool> {
            auto services = r.services();
            services.compactor = &c;
            services.hand_over = h;
            auto spec = r.spec();
            spec.window = h == nullptr ? 40'000 : 1'000'000;
            Agent agent(ex2, std::move(spec), services);
            m.live = &agent;
            Messages before;
            before.push_back(user_message("plan it"));
            before.push_back(say(std::string(300'000, 'x')));
            const bool restored = agent.restore(std::move(before)).has_value();
            CHECK(restored);
            const auto end = co_await agent.run("go on");
            CHECK(end.status == TurnEnd::Status::cancelled);
            co_return all_text(agent.history()).contains("The plan is written.");
        }(ex, rig, compactor, summary, handed_over ? &hand_over : nullptr);
    });
    CHECK(rig.observer.saw("compact main") == summed_up);
    CHECK(rig.provider.requests().empty());
}

TEST_CASE("loop: an Esc while a summary asks for the system prompt leaves nothing half done",
          "[agent][loop][compact]") {
    Rig rig;
    FakeProvider summary;
    summary.push(say("The plan is written."));
    Compactor compactor(summary, "cheap", "SUMMARISE");
    OneHandOver hand_over{0};
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Compactor& c, OneHandOver& h) -> asio::awaitable<void> {
            auto services = r.services();
            services.compactor = &c;
            services.hand_over = &h;
            Agent* live = nullptr;
            services.system = [&live] {
                return [](Agent& a) -> asio::awaitable<std::string> {
                    a.cancel();
                    co_await asio::post(asio::use_awaitable); // would throw where the Esc reaches
                    co_await asio::post(asio::use_awaitable);
                    co_return "system of now";
                }(*live);
            };
            Agent agent(ex2, r.spec(), services);
            live = &agent;
            Messages before; // enough of a conversation to be worth a hand-over
            before.push_back(user_message("plan it"));
            before.push_back(say(std::string(300'000, 'x')));
            const bool restored = agent.restore(std::move(before)).has_value();
            CHECK(restored);
            const auto end = co_await agent.run("go on");
            CHECK(end.status == TurnEnd::Status::cancelled);
            CHECK(agent.spec().system == "system of now");
        }(ex, rig, compactor, hand_over);
    });
    CHECK(rig.observer.saw("compact main")); // so the session stores the history anew
}

TEST_CASE("loop: a text reply cut at max_tokens is never a finished turn", "[agent][loop]") {
    Rig rig;
    auto cut = say("half an ans");
    cut.stop = lol::provider::StopReason::max_tokens;
    rig.provider.push(cut);
    rig.provider.push(say("the whole answer"));
    for (int i = 0; i < 3; ++i) {
        rig.provider.push(cut);
    }
    auto [first, second] = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<std::pair<TurnEnd, TurnEnd>> {
            Agent agent(ex2, r.spec(), r.services());
            auto a = co_await agent.run("explain");
            auto b = co_await agent.run("again");
            co_return std::pair{a, b};
        }(ex, rig);
    });
    CHECK(first.status == TurnEnd::Status::end_turn);
    CHECK(first.text == "half an ansthe whole answer"); // the parts joined: the report is whole
    auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() >= 2);
    CHECK(last_text(reqs[1]).starts_with("Your reply was cut off at the output limit"));
    CHECK(second.status == TurnEnd::Status::failed);
    CHECK(second.text.find("cut at max_tokens") != std::string::npos);
}

TEST_CASE("loop: Esc before a run starts holds until clear_cancel", "[agent][loop]") {
    Rig rig;
    rig.provider.push(say("hello"));
    auto ends = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<std::pair<TurnEnd, TurnEnd>> {
            Agent agent(ex2, r.spec(), r.services());
            agent.cancel(); // e.g. a worker cancelled while it waited for a slot
            auto a = co_await agent.run("go");
            agent.clear_cancel();
            auto b = co_await agent.run("go");
            co_return std::pair{a, b};
        }(ex, rig);
    });
    CHECK(ends.first.status == TurnEnd::Status::cancelled);
    CHECK(ends.second.status == TurnEnd::Status::end_turn);
    CHECK(rig.provider.requests().size() == 1);
}

TEST_CASE("loop: cancel on an idle agent that is then destroyed is safe", "[agent][loop]") {
    Rig rig;
    asio::io_context io;
    {
        Agent agent(io.get_executor(), rig.spec(), rig.services());
        agent.cancel(); // posts to the strand; the agent is gone before it runs
    }
    io.run(); // ASan: the posted handler must not touch the destroyed agent
    SUCCEED();
}

TEST_CASE("loop: --max-turns spans every run of one agent", "[agent][loop]") {
    Rig rig;
    rig.provider.push(say("one"));
    rig.provider.push(say("two"));
    auto ends = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<std::pair<TurnEnd, TurnEnd>> {
            auto spec = r.spec();
            spec.max_turns = 1;
            Agent agent(ex2, std::move(spec), r.services());
            auto a = co_await agent.run("first");
            auto b = co_await agent.run("nudge");
            co_return std::pair{a, b};
        }(ex, rig);
    });
    CHECK(ends.first.status == TurnEnd::Status::end_turn);
    CHECK(ends.second.status == TurnEnd::Status::failed);
    CHECK(ends.second.text == "stopped: --max-turns 1 reached");
    CHECK(rig.provider.requests().size() == 1);
}

TEST_CASE("loop: --max-turns stops a script-capped run", "[agent][loop]") {
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "x"); }, true);
    for (int i = 0; i < 3; ++i) {
        rig.provider.push(
            calls({call(std::format("r{}", i), "read", {{"path", std::format("f{}", i)}})}));
    }
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.max_turns = 2;
            Agent agent(ex2, std::move(spec), r.services());
            co_return co_await agent.run("go");
        }(ex, rig);
    });
    CHECK(end.status == TurnEnd::Status::failed);
    CHECK(end.text == "stopped: --max-turns 2 reached");
}

TEST_CASE("toolset: denied tools are hidden and refused, local tools win", "[agent][loop]") {
    FakeTools base;
    base.add("read", [](const auto& c, const auto&) { return ok(c, "base read"); }, true);
    base.add("edit", [](const auto& c, const auto&) { return ok(c, "base edit"); });
    LocalTool send;
    send.def.name = "send";
    send.parallel_safe = true;
    send.run = [](const lol::provider::ToolCall& c,
                  const CallContext&) -> asio::awaitable<CallOutcome> {
        co_return CallOutcome{ok(c, "sent")};
    };
    ToolSet set(base, {send});
    set.deny({"edit"});
    auto names = set.defs();
    CHECK(names.size() == 2);
    CHECK(set.parallel_safe(call("0", "send", {})));
    auto out = run_co(
        [](ToolSet& s) -> asio::awaitable<std::vector<CallOutcome>> {
            std::vector<CallOutcome> v;
            v.push_back(co_await s.call(call("1", "edit", {}), CallContext{"explore", {}}));
            v.push_back(co_await s.call(call("2", "send", {}), CallContext{"explore", {}}));
            co_return v;
        },
        set);
    CHECK(out[0].result.is_error);
    CHECK(out[0].result.content.starts_with(
        "tool edit is not available to this agent; available: read, send"));
    CHECK(out[1].result.content == "sent");
}

TEST_CASE("toolset: a routed tool runs in the other toolbox, by any spelling; the rest stay",
          "[agent][loop]") {
    FakeTools base;
    FakeTools other;
    for (auto* box : {&base, &other}) {
        for (const auto* name : {"mcp", "read"}) {
            box->add(name, [box, &base](const auto& c, const auto&) {
                return ok(c, box == &base ? "base" : "other");
            });
        }
    }
    ToolSet set(base, {});
    set.route("mcp", other);
    CHECK(set.defs().size() == 2);
    const auto said = [&set](const std::string& name) {
        const auto out = run_co(
            [](ToolSet& s, const std::string& n) -> asio::awaitable<CallOutcome> {
                co_return co_await s.call(call("1", n, {}), CallContext{"explore", {}});
            },
            set,
            name);
        return out.result.content;
    };
    CHECK(said("mcp") == "other");
    CHECK(said("MCP") == "other");
    CHECK(said("read") == "base");
    // The guards that count a tool's calls per turn are the other's, so its turns begin as well.
    set.begin_turn("explore");
    CHECK(base.turns("explore") == 1);
    CHECK(other.turns("explore") == 1);
}

TEST_CASE("mailbox: unknown recipients, all, @routing", "[agent][mailbox]") {
    RecordingObserver obs;
    PostOffice post(obs);
    auto main_box = post.join("main");
    auto a = post.join("worker:a");
    auto b = post.join("worker:b");
    auto bad = post.send("main", "worker:zz", "hi");
    REQUIRE_FALSE(bad);
    CHECK(bad.error() == "no agent named worker:zz; live: main, worker:a, worker:b");
    CHECK_FALSE(post.send("main", "worker:a", ""));
    CHECK(post.send("main", "all", "contract changed") ==
          "delivered to 2 agents at their next tool boundary");
    CHECK(main_box->empty());
    CHECK(a->drain().size() == 1);
    CHECK(post.send("you", "worker:b", "use the pool") ==
          "delivered at worker:b's next tool boundary");
    auto got = b->drain();
    REQUIRE(got.size() == 2);
    CHECK(got[1].from == "you");
    CHECK(got[1].text == "use the pool");
    CHECK(render_mail(got[1]) == "<lol-reminder>✉ from you: use the pool</lol-reminder>");
    // What a `!cmd` printed asks for nothing.
    CHECK(render_mail({.from = "user", .text = "The user ran `ls`", .note = true}) ==
          "<lol-reminder>✉ from user: The user ran `ls`</lol-reminder>");
}

TEST_CASE("loop: a run on a cancelled agent keeps nothing of its text", "[agent][loop]") {
    Rig rig;
    rig.provider.push(say("fresh"));
    auto history = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<Messages> {
            Agent agent(ex2, r.spec(), r.services());
            agent.cancel();
            const auto dropped = co_await agent.run("abandoned task");
            CHECK(dropped.status == TurnEnd::Status::cancelled);
            agent.clear_cancel();
            const auto ok_end = co_await agent.run("new task");
            CHECK(ok_end.text == "fresh");
            co_return agent.history();
        }(ex, rig);
    });
    REQUIRE_FALSE(history.empty());
    CHECK(text_of(history.front()) == "new task");
}

TEST_CASE("loop: a reply the provider ended with an error is a failure", "[agent][loop]") {
    Rig rig;
    auto bad = say("overloaded");
    bad.stop = lol::provider::StopReason::error;
    rig.provider.push(bad);
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("go");
        }(ex, rig);
    });
    CHECK(end.status == TurnEnd::Status::failed);
    CHECK(end.text == "the provider ended the reply with an error: overloaded");
    CHECK(end.cause == lol::agent::Failure::Cause::provider); // exit 2, not 1
}

TEST_CASE("loop: many malformed calls in one reply switch the model once", "[agent][loop]") {
    Rig rig;
    std::vector<lol::provider::ToolCall> bad;
    for (int i = 0; i < 6; ++i) {
        bad.push_back(call(std::format("m{}", i), "nosuchtool", {}));
    }
    // FakeTools answers an unknown tool as a malformed call.
    rig.provider.push(calls(bad));
    rig.provider.push(say("done"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.models = {"model-a", "model-b", "model-c"};
            Agent agent(ex2, std::move(spec), r.services());
            co_return co_await agent.run("go");
        }(ex, rig);
    });
    auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 2);
    CHECK(reqs[1].model == "model-b"); // not model-c
}

TEST_CASE("loop: notices count against the step cap; spill names never collide", "[agent][loop]") {
    Rig rig;
    const std::string full(std::size_t{60} * 1024, 'f');
    const std::string huge(std::size_t{80} * 1024, 'h');
    rig.tools.add(
        "read",
        [&](const auto& c, const auto&) {
            return ok(c, c.args.at("path").as_string() == "a" ? full : huge);
        },
        true);
    rig.provider.push(calls({call("a.b", "read", {{"path", "a"}}),
                             call("a_b", "read", {{"path", "b"}}),
                             call("c", "read", {{"path", "c"}})}));
    rig.provider.push(say("ok"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("read");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    auto res = results_of(history[2]);
    REQUIRE(res.size() == 3);
    std::size_t inline_bytes = 0;
    std::set<std::string> paths;
    for (const auto* r : res) {
        inline_bytes += r->content.size();
        if (auto at = r->content.find("output saved: "); at != std::string::npos) {
            paths.insert(r->content.substr(at, r->content.find(" (", at) - at));
        }
    }
    CHECK(inline_bytes <= lol::tools::kStepCapBytes);
    CHECK(paths.size() == 3); // a.b and a_b sanitise alike: the sequence number tells them apart
}

TEST_CASE("loop: each incoming message starts its own agent's tool turn", "[agent][loop]") {
    Rig rig;
    // Like the MCP gateway's repeat guard, kept per agent: the same call twice in one turn of
    // one agent is refused.
    std::set<std::tuple<std::string, int, std::string>> seen;
    std::mutex seen_mu;
    rig.tools.add("mcp_search", [&](const auto& c, const auto& ctx) {
        std::scoped_lock lock(seen_mu);
        const auto agent = std::string(ctx.agent);
        if (!seen.insert({agent, rig.tools.turns(agent), boost::json::serialize(c.args)}).second) {
            return lol::provider::ToolResult{c.id, "refused: repeated in this turn", true};
        }
        return ok(c, "3 hits");
    });
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        // Each turn: one search, then a reply naming the turn.
        if (req.messages.back().role == lol::provider::Role::user) {
            return calls({call("s", "mcp_search", {{"q", "retry"}})});
        }
        return say("searched");
    });
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<void> {
            Agent lead(ex2, r.spec("main"), r.services());
            Agent worker(ex2, r.spec("worker:a"), r.services());
            const auto a = co_await lead.run("search");
            const auto b = co_await worker.run("search"); // the worker's turn is its own
            const auto c = co_await lead.run("search again");
            CHECK(a.text == "searched");
            CHECK(b.text == "searched");
            CHECK(c.text == "searched");
            h = lead.history();
        }(ex, rig, history);
    });
    CHECK(rig.tools.turns("main") == 2);
    CHECK(rig.tools.turns("worker:a") == 1);
    for (const auto& m : history) {
        for (const auto* r : results_of(m)) {
            CHECK_FALSE(r->is_error); // main's second turn reset only main's guard
        }
    }
}

TEST_CASE("ownership: `./src/` and `src` are one claim", "[agent][loop]") {
    TempDir dir;
    Ownership own(dir.path());
    REQUIRE(own.claim("worker:a", {"./src/"}));
    auto second = own.claim("worker:b", {"src"});
    REQUIRE_FALSE(second);
    CHECK(second.error().find("held by worker:a") != std::string::npos);
    CHECK(own.check_write("worker:a", dir.path() / "src/a.cpp"));
}

TEST_CASE("loop: a failed reply's calls are never dispatched", "[agent][loop]") {
    Rig rig;
    int edits = 0;
    rig.tools.add("edit", [&](const auto& c, const auto&) {
        ++edits;
        return ok(c, "ok");
    });
    auto bad = calls({call("e", "edit", {{"path", "a.cpp"}})});
    bad.stop = lol::provider::StopReason::error;
    rig.provider.push(bad);
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("go");
        }(ex, rig);
    });
    CHECK(end.status == TurnEnd::Status::failed);
    CHECK(edits == 0);
}

TEST_CASE("loop: a serial command that changes nothing does not reset repeats", "[agent][loop]") {
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: x"); }, true);
    rig.tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)"); });
    for (int i = 0; i < 7; ++i) {
        rig.provider.push(calls({call(std::format("r{}", i), "read", {{"path", "a"}}),
                                 call(std::format("b{}", i), "bash", {{"command", "true"}})}));
    }
    rig.provider.push(calls({call("r7", "read", {{"path", "a"}})}));
    rig.provider.push(say("done"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("go");
        }(ex, rig);
    });
    auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 9);
    CHECK(last_text(reqs[8]).find("refused: this exact read call has run 8 times") !=
          std::string::npos);
}

TEST_CASE("loop: a malformed streak that crosses the line mid-reply still switches",
          "[agent][loop]") {
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "x"); }, true);
    rig.provider.push(calls({call("m1", "nosuch", {}),
                             call("m2", "nosuch", {}),
                             call("m3", "nosuch", {}),
                             call("r", "read", {{"path", "a"}})}));
    rig.provider.push(say("done"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("go");
        }(ex, rig);
    });
    auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 2);
    CHECK(reqs[1].model == "model-b");
}

TEST_CASE("loop: mail and reminders count against the step cap", "[agent][loop]") {
    Rig rig;
    auto inbox = std::make_shared<Mailbox>();
    const std::string full(std::size_t{60} * 1024, 'f');
    rig.tools.add(
        "read",
        [&](const auto& c, const auto&) {
            inbox->post(Mail{"worker", std::string(4000, 'm')});
            return ok(c, full);
        },
        true);
    rig.provider.push(calls({call("r", "read", {{"path", "a"}})}));
    rig.provider.push(say("ok"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2,
                  Rig& r,
                  std::shared_ptr<Mailbox> box,
                  Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services(std::move(box)));
            auto e = co_await agent.run("read");
            h = agent.history();
            co_return e;
        }(ex, rig, inbox, history);
    });
    std::size_t bytes = 0;
    for (const auto* r : results_of(history[2])) {
        bytes += r->content.size();
    }
    CHECK(bytes <= lol::tools::kStepCapBytes);
    CHECK(all_text(history).find(std::string(4000, 'm')) != std::string::npos); // mail kept
}

TEST_CASE("ownership: a symlinked directory is the same files as its target", "[agent][loop]") {
    TempDir dir;
    std::filesystem::create_directories(dir.path() / "real");
    std::filesystem::create_directory_symlink(dir.path() / "real", dir.path() / "alias");
    Ownership own(dir.path());
    REQUIRE(own.claim("worker:a", {"real/a.cpp"}));
    CHECK_FALSE(own.claim("worker:b", {"alias/a.cpp"}));
    CHECK_FALSE(own.check_write("worker:b", dir.path() / "alias/a.cpp"));
    CHECK(own.check_write("worker:a", dir.path() / "alias/a.cpp"));
}

TEST_CASE("loop: a new request gets its own max_tokens retries", "[agent][loop]") {
    Rig rig;
    auto cut = say("half an ans");
    cut.stop = lol::provider::StopReason::max_tokens;
    for (int i = 0; i < 3; ++i) {
        rig.provider.push(cut); // the first request exhausts its retries
    }
    rig.provider.push(cut);
    rig.provider.push(say("the whole answer"));
    auto [first, second] = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<std::pair<TurnEnd, TurnEnd>> {
            Agent agent(ex2, r.spec(), r.services());
            auto a = co_await agent.run("explain");
            auto b = co_await agent.run("try again");
            co_return std::pair{a, b};
        }(ex, rig);
    });
    CHECK(first.status == TurnEnd::Status::failed);
    CHECK(second.status == TurnEnd::Status::end_turn);
    CHECK(second.text == "half an ansthe whole answer"); // its own cut part only, joined
}

TEST_CASE("loop: an edit landing while a command runs makes its result stale", "[agent][loop]") {
    Rig rig;
    rig.tools.add("bash", [&](const auto& c, const auto&) {
        rig.commands.note_change(); // another agent's edit, mid-run
        return ok(c, "exit=0 (5 ms)\npassed");
    });
    rig.provider.push(calls({call("b1", "bash", {{"command", "make test"}})}));
    rig.provider.push(say("done"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("test it");
        }(ex, rig);
    });
    auto cmds = rig.commands.last(1);
    REQUIRE(cmds.size() == 1);
    CHECK(cmds[0].epoch < rig.commands.epoch());
}

TEST_CASE("loop: a spill preview never ends inside a UTF-8 character", "[agent][loop]") {
    Rig rig;
    std::string big(kSpillPreview - 1, 'a');
    while (big.size() < 2 * lol::tools::kStepCapBytes) {
        big += "€";
    }
    rig.tools.add("read", [&](const auto& c, const auto&) { return ok(c, big); }, true);
    rig.provider.push(calls({call("r", "read", {{"path", "a"}})}));
    rig.provider.push(say("ok"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("read");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    auto results = results_of(history[2]);
    REQUIRE(results.size() == 1);
    const auto& shown = results[0]->content;
    CHECK(shown.find("[… output saved: ") != std::string::npos);
    CHECK(shown.substr(0, kSpillPreview) == std::string(kSpillPreview - 1, 'a') + "\n");
}

TEST_CASE("loop: a spill preview holds no part of a key", "[agent][loop]") {
    // Failure first: the message was cut, and only then stored without the keys it still held.
    const std::string tool = GENERATE("read", "bash"); // its head; its head and its tail
    for (std::size_t at = 0; at <= kFakeKey.size(); at += 3) {
        CAPTURE(tool, at);
        Rig rig;
        std::string big = "exit=0 (1 ms)\n";
        while (big.size() < 2 * lol::tools::kStepCapBytes) {
            big += keys_from(at, 1500) + "\n";
        }
        rig.tools.add(tool, [&](const auto& c, const auto&) { return ok(c, big); }, true);
        rig.provider.push(calls({call("r", tool, {{"path", "a"}, {"command", "x"}})}));
        rig.provider.push(say("ok"));
        Messages history;
        run_async([&](auto ex) {
            return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
                auto services = r.services();
                services.scrubber = fake_keys;
                Agent agent(ex2, r.spec(), std::move(services));
                auto e = co_await agent.run("look");
                h = agent.history();
                co_return e;
            }(ex, rig, history);
        });
        const auto results = results_of(history[2]);
        REQUIRE(results.size() == 1);
        CHECK(results[0]->content.contains("[… output saved: "));
        CHECK(results[0]->content.contains(std::format(", {} bytes)", big.size())));
        CHECK_FALSE(holds_part_of_key(results[0]->content));
        CHECK(rig.dir.read("tmp/lol/out/main-r-1.txt") == big); // the agent's own file: as it was
    }
}

TEST_CASE("loop: a spill preview full of short keys is no longer than its room", "[agent][loop]") {
    // Failure first: the mark is longer than a key of eight letters, and the preview was cut before
    // the marks stood in it.
    const std::string tool = GENERATE("read", "bash");
    Rig rig;
    std::string big = "exit=0 (1 ms)\n";
    for (int line = 2; big.size() < 2 * lol::tools::kStepCapBytes; ++line) {
        big += std::format("{} abcd1234 abcd1234 abcd1234 abcd1234 abcd1234\n", line);
    }
    rig.tools.add(tool, [&](const auto& c, const auto&) { return ok(c, big); }, true);
    rig.provider.push(calls({call("r", tool, {{"path", "a"}, {"command", "x"}})}));
    rig.provider.push(say("ok"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            auto services = r.services();
            services.scrubber = [] {
                static const lol::config::Scrubber kShort{std::vector<std::string>{"abcd1234"}};
                return &kShort;
            };
            Agent agent(ex2, r.spec(), std::move(services));
            auto e = co_await agent.run("look");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    const auto results = results_of(history[2]);
    REQUIRE(results.size() == 1);
    const auto& shown = results[0]->content;
    INFO(shown);
    CHECK(shown.contains("«redacted» «redacted»"));
    CHECK_FALSE(shown.contains("abcd1234"));
    const auto notice = shown.substr(shown.find("[… output saved: "));
    CHECK(shown.size() - notice.substr(0, notice.find(']') + 1).size() <= kSpillPreview + 2);
    // The next page starts at the first line that is not whole above, not where the raw text broke.
    const auto head = shown.substr(0, shown.find("[… output saved: "));
    const auto whole = std::ranges::count(head.substr(0, head.rfind('\n')), '\n');
    CHECK(notice.contains(std::format("\"offset\": {}}}", whole + 1)));
    CHECK_FALSE(head.contains(std::format("\n{} «redacted»", whole + 2)));
}

TEST_CASE("loop: the page behind a spill preview starts at a line of the saved text",
          "[agent][loop]") {
    // Failure first: the lines of what is shown were counted, where a private key is one mark, so
    // the next page began in the middle of the key, and nothing said there that it was one.
    const bool short_keys = GENERATE(false, true); // their marks are longer: less is shown
    static const auto short_key = [] {
        static const lol::config::Scrubber known{std::vector<std::string>{"abcd1234"}};
        return &known;
    };
    Rig rig;
    std::string big =
        std::format("{}\n{}-----END PRIVATE KEY-----\n", kPemBegin, lol::test::pem_body(300));
    const auto key_lines = static_cast<std::size_t>(std::ranges::count(big, '\n'));
    for (int i = 0; short_keys && i < 100; ++i) {
        big += std::format("{} abcd1234 abcd1234 abcd1234 abcd1234 abcd1234\n", i);
    }
    big += plain_lines(2 * lol::tools::kStepCapBytes);
    rig.tools.add("read", [&](const auto& c, const auto&) { return ok(c, big); }, true);
    rig.provider.push(calls({call("r", "read", {{"path", "a"}})}));
    rig.provider.push(say("ok"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            auto services = r.services();
            services.scrubber = short_key;
            Agent agent(ex2, r.spec(), std::move(services));
            auto e = co_await agent.run("look");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    const auto results = results_of(history[2]);
    REQUIRE(results.size() == 1);
    const auto& shown = results[0]->content;
    INFO(shown);
    CHECK(shown.starts_with("«redacted»\n"));
    const auto notice = shown.find("\n[… output saved: ");
    REQUIRE(notice != std::string::npos);
    CHECK(notice <= kSpillPreview);
    const auto head = shown.substr(0, notice);
    const std::string_view number = "\"offset\": ";
    const auto next = std::stoul(shown.substr(shown.find(number, notice) + number.size()));
    CHECK(next > key_lines);
    // It is the line that what is shown breaks off in, and the one before it is there whole.
    const auto line = [&](std::size_t n) {
        std::size_t from = 0;
        for (std::size_t i = 1; i < n; ++i) {
            from = big.find('\n', from) + 1;
        }
        return big.substr(from, big.find('\n', from) - from);
    };
    const auto shown_line = [&](std::size_t n) {
        return lol::config::scrubbed(line(n), short_key());
    };
    CHECK(shown_line(next).starts_with(head.substr(head.rfind('\n') + 1)));
    CHECK(head.contains("\n" + shown_line(next - 1) + "\n"));
}

TEST_CASE("loop: a spill preview keeps its end behind the header of a private key",
          "[agent][loop]") {
    // Failure first: from the header on all was a key's, and the preview had no tail.
    const bool real =
        GENERATE(false, true); // or a key, which each of the preview's cuts falls into
    for (const std::size_t from_end : {300U, 2000U, 15'000U}) {
        CAPTURE(real, from_end);
        Rig rig;
        const auto key = std::format("{}\n{}", kPemBegin, real ? pem_body(3000) : "");
        const auto big = std::format("exit=0 (1 ms)\n{}{}{}{}",
                                     plain_lines(from_end),
                                     key,
                                     std::string(2 * lol::tools::kStepCapBytes, '.') + "\n",
                                     key + plain_lines(from_end));
        rig.tools.add("bash", [&](const auto& c, const auto&) { return ok(c, big); }, true);
        rig.provider.push(calls({call("r", "bash", {{"command", "x"}})}));
        rig.provider.push(say("ok"));
        Messages history;
        run_async([&](auto ex) {
            return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
                Agent agent(ex2, r.spec(), r.services());
                auto e = co_await agent.run("look");
                h = agent.history();
                co_return e;
            }(ex, rig, history);
        });
        const auto results = results_of(history[2]);
        REQUIRE(results.size() == 1);
        const auto& shown = results[0]->content;
        INFO(shown);
        CHECK(shown.starts_with("exit=0 (1 ms)\nstep 0 of the build is done\n"));
        CHECK(shown.contains(std::format(", {} bytes)", big.size())));
        CHECK(shown.ends_with("\nLAST-LINE\n"));
        CHECK_FALSE(holds_part_of_pem(shown));
    }
}

TEST_CASE("loop: a spill preview's end leaves out no line that a private key starts in",
          "[agent][loop]") {
    // Failure first: the end was cut through no key, and then its first line went, as only a part
    // of it was there. That one had the header, and nobody knew the lines behind it.
    for (std::size_t from_end = 0; from_end <= 9000; from_end += 1500) {
        CAPTURE(from_end);
        Rig rig;
        const auto big =
            std::format("exit=0 (1 ms)\n{}\nKEY={}\"{}\n{}-----END PRIVATE KEY-----\"\n{}",
                        std::string(2 * lol::tools::kStepCapBytes, '.'),
                        std::string(3000, ' '),
                        kPemBegin,
                        pem_body(300),
                        plain_lines(from_end));
        rig.tools.add("bash", [&](const auto& c, const auto&) { return ok(c, big); }, true);
        rig.provider.push(calls({call("r", "bash", {{"command", "x"}})}));
        rig.provider.push(say("ok"));
        Messages history;
        run_async([&](auto ex) {
            return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
                Agent agent(ex2, r.spec(), r.services());
                auto e = co_await agent.run("look");
                h = agent.history();
                co_return e;
            }(ex, rig, history);
        });
        const auto results = results_of(history[2]);
        REQUIRE(results.size() == 1);
        INFO(results[0]->content);
        CHECK(results[0]->content.ends_with("\nLAST-LINE\n"));
        CHECK_FALSE(holds_part_of_pem(results[0]->content));
    }
}

TEST_CASE("loop: a spill preview loses no failure to a header that is only named",
          "[agent][loop]") {
    // Failure first: from there on all was taken for a key, to the last name that is as mixed.
    // In front of the preview's head, in front of its tail, and in the tail.
    for (const int behind : {3000, 60, 10}) {
        CAPTURE(behind);
        Rig rig;
        const auto log = (behind == 3000 ? "" : std::string(200'000, '.') + "\n") +
                         lol::test::log_of_requests(behind);
        REQUIRE(log.size() > 2 * lol::tools::kStepCapBytes);
        rig.tools.add("bash", [&](const auto& c, const auto&) { return ok(c, log); }, true);
        rig.provider.push(calls({call("r", "bash", {{"command", "x"}})}));
        rig.provider.push(say("ok"));
        Messages history;
        run_async([&](auto ex) {
            return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
                Agent agent(ex2, r.spec(), r.services());
                auto e = co_await agent.run("look");
                h = agent.history();
                co_return e;
            }(ex, rig, history);
        });
        const auto results = results_of(history[2]);
        REQUIRE(results.size() == 1);
        const auto& shown = results[0]->content;
        INFO(shown);
        const auto notice = shown.find("[… output saved: ");
        REQUIRE(notice != std::string::npos);
        const auto tail = shown.substr(shown.find('\n', notice) + 1);
        const auto lines = std::ranges::count(tail, '\n');
        CHECK(lines >= std::min(behind, 15));
        CHECK(log.ends_with(tail.substr(tail.find("req="))));
        CHECK((behind != 3000 ||
               shown.substr(0, notice).contains("req=Aq1010Zk7PdWm3XtLb9 error: ")));
    }
}

TEST_CASE("loop: why a turn of steps that ran nothing ends holds no part of a key",
          "[agent][loop]") {
    // Failure first: what the last call was told was cut at 160 bytes, for the report.
    for (std::size_t at = 0; at <= kFakeKey.size(); at += 3) {
        CAPTURE(at);
        Rig rig;
        rig.tools.add("write", [](const auto& c, const auto&) { return ok(c, "wrote"); });
        MalformedWithoutPath tools{rig.tools};
        rig.provider.respond([at, n = 0](const auto&) mutable { // the same call is told of itself
            const auto sent = std::format("{}{}", ++n % 10, keys_from(at, 400));
            return FakeProvider::Reply(
                calls({call(std::format("w{}", n), "write", {{"content", sent}})}));
        });
        const auto end = run_async([&](auto ex) {
            return [](auto ex2, Rig& r, Toolbox& t) -> asio::awaitable<TurnEnd> {
                const auto s = r.services();
                Services with{s.model, t, s.observer, s.cwd, s.scratch_dir, nullptr, s.commands};
                with.scrubber = fake_keys;
                Agent agent(ex2, r.spec(), std::move(with));
                co_return co_await agent.run("write it");
            }(ex, rig, tools);
        });
        INFO(end.text);
        CHECK(end.stopped);
        CHECK(end.text.contains("was told: write needs path"));
        CHECK_FALSE(holds_part_of_key(end.text));
    }
}

TEST_CASE("loop: a failed spill's notice counts against the step cap", "[agent][loop]") {
    Rig rig;
    std::filesystem::create_directories(rig.dir.path() / "tmp");
    std::ofstream(rig.dir.path() / "tmp/lol") << "not a directory"; // every spill fails
    rig.tools.add(
        "read",
        [&](const auto& c, const auto&) {
            const auto path = std::string(c.args.at("path").as_string());
            return ok(c,
                      std::string(path == "a" ? 100 * std::size_t{1024} : lol::tools::kStepCapBytes,
                                  'x'));
        },
        true);
    rig.provider.push(
        calls({call("r1", "read", {{"path", "a"}}), call("r2", "read", {{"path", "b"}})}));
    rig.provider.push(say("ok"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("read both");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    std::size_t bytes = 0;
    for (const auto* r : results_of(history[2])) {
        bytes += r->content.size();
    }
    CHECK(bytes <= lol::tools::kStepCapBytes);
}

TEST_CASE("loop: a line the user queued stays unread when Esc ends the step", "[agent][loop]") {
    // Esc while the call runs, or a moment after the mail was taken: no request carried the line.
    struct EscOnExchange final : Observer {
        Agent* agent = nullptr;

        void on_exchange(std::string_view /*agent*/, const Messages& /*history*/) override {
            agent->cancel();
        }
    };

    for (const bool late : {false, true}) {
        INFO("late " << late);
        Rig rig;
        EscOnExchange esc;
        auto inbox = std::make_shared<Mailbox>();
        Agent* running = nullptr;
        rig.tools.add("bash", [&](const auto& c, const auto&) {
            inbox->post(Mail{"user", "use the pool"});
            if (!late) {
                running->cancel();
            }
            return ok(c, "exit=0 (1 ms)");
        });
        rig.provider.push(calls({call("b", "bash", {{"command", "x"}})}));
        const auto end = run_async([&](auto ex) {
            return [](auto ex2, Rig& r, EscOnExchange& o, auto box, Agent*& out, bool hook)
                       -> asio::awaitable<TurnEnd> {
                auto services = r.services(std::move(box));
                Agent agent(ex2,
                            r.spec(),
                            Services{services.model,
                                     services.tools,
                                     hook ? static_cast<Observer&>(o) : services.observer,
                                     services.cwd,
                                     services.scratch_dir,
                                     services.inbox,
                                     services.commands,
                                     nullptr,
                                     nullptr});
                o.agent = &agent;
                out = &agent;
                co_return co_await agent.run("go");
            }(ex, rig, esc, inbox, running, late);
        });
        CHECK(end.status == TurnEnd::Status::cancelled);
        CHECK(rig.provider.requests().size() == 1);
        const auto unread = inbox->drain();
        REQUIRE(unread.size() == 1);
        CHECK(unread[0].text == "use the pool");
    }
}

TEST_CASE("loop: usage names the ref that was asked for, not the provider's own id for it",
          "[agent][loop]") {
    struct Models final : Observer {
        std::vector<std::string> seen;

        void on_usage(std::string_view /*agent*/,
                      std::string_view model,
                      const lol::provider::Usage& /*usage*/) override {
            seen.emplace_back(model);
        }
    } models;

    Rig rig;
    auto reply = say("done");
    reply.model = "glm-test-20260816"; // a dated id, as OpenRouter answers: it has no price
    rig.provider.push(std::move(reply));
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Observer& o) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.models = {"openrouter/z-ai/glm-test"};
            Agent agent(ex2,
                        std::move(spec),
                        Services{r.provider,
                                 r.tools,
                                 o,
                                 r.dir.path(),
                                 r.dir.path() / "tmp/lol",
                                 {},
                                 &r.commands});
            co_return co_await agent.run("hi");
        }(ex, rig, models);
    });
    REQUIRE(end.status == TurnEnd::Status::end_turn);
    CHECK(models.seen == std::vector<std::string>{"openrouter/z-ai/glm-test"});
}

TEST_CASE("loop: on a big window the 75 % note comes before the compaction, not after it",
          "[agent][loop]") {
    // 1M window: compaction at 200k, so the note is due from 150k, long before 75 % of 1M.
    Rig rig;
    rig.provider.push(say("ok"));
    auto earlier = say("earlier");
    earlier.usage = {155'000, 10, 0, 0};
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Message seen) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.window = 1'000'000;
            Agent agent(ex2, spec, r.services());
            auto restored = agent.restore({user_message("start"), std::move(seen)});
            REQUIRE(restored);
            co_return co_await agent.run("go on");
        }(ex, rig, earlier);
    });
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 1);
    CHECK(last_text(reqs[0]).contains("of where it compacts (155"));
    CHECK(last_text(reqs[0]).contains("of 200000 tokens"));
}

TEST_CASE("loop: the step's budget is shared fairly: small results whole, the big one saved",
          "[agent][loop]") {
    Rig rig;
    const std::string big(std::size_t{50} * 1024, 'b');
    const std::string small(std::size_t{4} * 1024, 's');
    rig.tools.add(
        "read",
        [&](const auto& c, const auto&) {
            return ok(c, c.args.at("path").as_string() == "big" ? big : small);
        },
        true);
    std::vector<lol::provider::ToolCall> step{call("r0", "read", {{"path", "big"}})};
    for (int i = 1; i <= 5; ++i) {
        step.push_back(call(std::format("r{}", i), "read", {{"path", std::format("s{}", i)}}));
    }
    rig.provider.push(calls(step));
    rig.provider.push(say("ok"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("read all");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    const auto res = results_of(history[2]);
    REQUIRE(res.size() == 6);
    CHECK(res[0]->content.contains("[… output saved: ")); // first in the step, but the biggest
    for (std::size_t i = 1; i < 6; ++i) {
        CHECK(res[i]->content == small);
    }
}

TEST_CASE("loop: read-only calls run side by side, at most one per core (8)",
          "[agent][loop][concurrency]") {
    Rig rig;
    rig.tools.add(
        "read",
        [](const auto& c, const auto&) { return ok(c, "1: x"); },
        true,
        std::chrono::milliseconds(20));
    std::vector<lol::provider::ToolCall> step;
    for (int i = 0; i < 20; ++i) {
        step.push_back(call(std::format("r{}", i), "read", {{"path", std::format("f{}", i)}}));
    }
    rig.provider.push(calls(step));
    rig.provider.push(say("ok"));
    run_async(
        [&](auto ex) {
            return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
                Agent agent(ex2, r.spec(), r.services());
                co_return co_await agent.run("read all");
            }(ex, rig);
        },
        2);
    const auto limit = static_cast<int>(lol::tools::crew_helpers() + 1);
    CHECK(rig.tools.max_in_flight() <= limit);
    CHECK(rig.tools.max_in_flight() == std::min(limit, 20));
    CHECK(rig.tools.log().size() == 20);
}

TEST_CASE("loop: what is recorded for the judge holds no part of a key", "[agent][loop][judge]") {
    // Failure first: a long command and what it printed were cut for the record, and the judge's
    // question scrubbed of the keys that were left whole.
    for (std::size_t at = 0; at <= kFakeKey.size(); at += 3) {
        CAPTURE(at);
        Rig rig;
        for (const auto* const name : {"bash", "read"}) { // of one its end, of the other its start
            rig.tools.add(name,
                          [at](const auto& c, const auto&) { return ok(c, keys_from(at, 3000)); });
        }
        rig.provider.push(calls({call("b", "bash", {{"command", "curl " + keys_from(at, 3000)}}),
                                 call("r", "read", {{"path", keys_from(at, 600)}})}));
        rig.provider.push(say("ok"));
        run_async([&](auto ex) {
            return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
                auto services = r.services();
                services.scrubber = fake_keys;
                Agent agent(ex2, r.spec(), std::move(services));
                co_return co_await agent.run("look");
            }(ex, rig);
        });
        const auto records = rig.commands.last(2);
        REQUIRE(records.size() == 2);
        for (const auto& record : records) {
            CHECK(record.output.contains("[lol shortened this copy: "));
            CHECK_FALSE(holds_part_of_key(record.output));
            CHECK(record.command.contains(" … "));
            CHECK_FALSE(holds_part_of_key(record.command));
        }
    }
}

TEST_CASE("loop: the call is recorded as it was sent, whatever is taken out of it later",
          "[agent][loop][judge]") {
    // Failure first: the log got it without its keys, and these arguments were no JSON any more.
    Rig rig;
    rig.tools.add("write", [](const auto& c, const auto&) { return ok(c, "hunter2 written"); });
    rig.provider.push(
        calls({call("w",
                    "write",
                    {{"content", std::format("DB_PASSWORD=hunter2\nKEY=\"{}\n", kPemBegin)},
                     {"path", ".env"}})}));
    rig.provider.push(say("ok"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("write it");
        }(ex, rig);
    });
    const auto records = rig.commands.last(1);
    REQUIRE(records.size() == 1);
    CHECK(records[0].command == ".env");
    CHECK_FALSE(records[0].output.contains("hunter2"));
}

TEST_CASE("loop: `Bash` is recorded as the command it ran, with its exit code",
          "[agent][loop][owner]") {
    // The judge and the hive's claim check read commands by tool: a repaired name is still bash.
    Rig rig;
    rig.tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=3 (5 ms)\nred"); });
    rig.tools.alias("Bash", "bash");
    rig.provider.push(calls({call("b1", "Bash", {{"command", "bin/test"}})}));
    rig.provider.push(say("ok"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("test it");
        }(ex, rig);
    });
    const auto records = rig.commands.last(1);
    REQUIRE(records.size() == 1);
    CHECK(records[0].tool == "bash");
    CHECK(records[0].command == "bin/test");
    CHECK(records[0].exit_code == 3);
}

TEST_CASE("loop: a result the step spills un-reads what its call recorded as read",
          "[agent][loop]") {
    Rig rig;
    const std::string huge(std::size_t{100} * 1024, 'y');

    struct Forgetting final : public Toolbox {
        FakeTools& inner;
        const std::string& body;

        explicit Forgetting(FakeTools& t, const std::string& b) : inner(t), body(b) {}

        std::vector<lol::provider::ToolDef> defs() const override { return inner.defs(); }

        bool parallel_safe(const lol::provider::ToolCall& c) const override {
            return inner.parallel_safe(c);
        }

        asio::awaitable<CallOutcome> call(const lol::provider::ToolCall& c,
                                          const CallContext&) override {
            co_return CallOutcome{.result = {c.id, body, false},
                                  .forget_paths = {std::filesystem::path("/repo/a.cpp")}};
        }

        void forget_reads(std::string_view agent,
                          std::span<const std::filesystem::path> paths) override {
            inner.forget_reads(agent, paths);
        }
    };

    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, ""); }, true);
    Forgetting box(rig.tools, huge);
    rig.provider.push(calls({call("r1", "read", {{"path", "a.cpp"}})}));
    rig.provider.push(say("ok"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Toolbox& t) -> asio::awaitable<TurnEnd> {
            auto services = r.services();
            Agent agent(ex2,
                        r.spec(),
                        Services{services.model,
                                 t,
                                 services.observer,
                                 services.cwd,
                                 services.scratch_dir,
                                 nullptr,
                                 services.commands,
                                 nullptr,
                                 nullptr,
                                 nullptr});
            co_return co_await agent.run("read it");
        }(ex, rig, box);
    });
    REQUIRE(rig.tools.forgotten.size() == 1);
    CHECK(rig.tools.forgotten[0] == "/repo/a.cpp");
}

TEST_CASE("loop: a long line the user typed while a tool ran reaches the model whole",
          "[agent][loop]") {
    // The e2e paste: 2 MB queued while bash waits. Saved to a file, the model was only pointed at
    // it, ended its turn, and the run ended with the line unread and gone from the queue.
    Rig rig;
    auto inbox = std::make_shared<Mailbox>();
    std::string pasted;
    for (int i = 1; i <= 20'000; ++i) {
        pasted += std::format("line {} \n", i);
    }
    rig.tools.add("bash", [&](const auto& c, const auto&) {
        inbox->post(Mail{"user", pasted + " so?"});
        return ok(c, "exit=0 (1 ms)\nopen");
    });
    rig.provider.push(calls({call("t0", "bash", {{"command", "wait for the gate"}})}));
    rig.provider.push(say("all read"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::shared_ptr<Mailbox> box) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services(std::move(box)));
            co_return co_await agent.run("start");
        }(ex, rig, inbox);
    });
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 2);
    const auto sent = last_text(reqs[1]);
    CHECK(sent.contains("line 20000 \n so?")); // the whole line, its end included
    CHECK_FALSE(sent.contains("bytes of reminders and mail saved"));
    CHECK(inbox->count("user") == 0); // read, and read for real
}

TEST_CASE("loop: a line that comes after the last reply stays unread for the next run",
          "[agent][loop]") {
    // The run is over once the model ended its turn and nothing holds it: a line posted then (as
    // while the judge says met) is not taken, so the REPL takes it back as the next run.
    Rig rig;
    auto inbox = std::make_shared<Mailbox>();
    rig.provider.push(say("done"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::shared_ptr<Mailbox> box) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services(box));
            auto end = co_await agent.run("go");
            box->post(Mail{"user", "one more thing"}); // the judge is deciding now
            co_return end;
        }(ex, rig, inbox);
    });
    CHECK(inbox->count("user") == 1);
}

namespace {

Message thinking_say(std::string text) {
    auto m = say(std::move(text));
    m.parts.insert(m.parts.begin(), lol::provider::Thinking{"hmm", "sig"});
    return m;
}

bool any_thinking(const Messages& h) {
    return std::ranges::any_of(h, [](const Message& m) {
        return std::ranges::any_of(m.parts, [](const auto& p) {
            return std::holds_alternative<lol::provider::Thinking>(p);
        });
    });
}

} // namespace

TEST_CASE("loop: a 400 refusing replayed thinking strips it all and sends once more",
          "[agent][loop]") {
    Rig rig;
    rig.provider.push(thinking_say("first"));
    rig.provider.push(FakeProvider::Reply(std::unexpected(fake_error(
        400, R"({"error":{"message":"thinking block is bound to a different conversation"}})"))));
    rig.provider.push(say("second"));
    Messages kept;
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& out) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            (void)co_await agent.run("one");
            auto e = co_await agent.run("two");
            out = agent.history();
            co_return e;
        }(ex, rig, kept);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    CHECK(end.text == "second");
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 3);
    CHECK(any_thinking(reqs[1].messages));
    CHECK_FALSE(any_thinking(reqs[2].messages));
    CHECK_FALSE(any_thinking(kept)); // the stored history too
}

TEST_CASE("loop: a second thinking refusal in a row ends the run", "[agent][loop]") {
    Rig rig;
    const auto refusal = [] {
        return FakeProvider::Reply(
            std::unexpected(fake_error(400, "messages.1.content.0: Invalid `signature`")));
    };
    rig.provider.push(thinking_say("first"));
    rig.provider.push(refusal());
    rig.provider.push(refusal());
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            (void)co_await agent.run("one");
            co_return co_await agent.run("two");
        }(ex, rig);
    });
    CHECK(end.status == TurnEnd::Status::failed);
    CHECK(rig.provider.requests().size() == 3); // nothing left to strip: never a third try
}

TEST_CASE("loop: tools that changed between requests drop every signed thinking block",
          "[agent][loop]") {
    Rig rig;
    rig.provider.push(thinking_say("first"));
    rig.provider.push(thinking_say("second"));
    rig.provider.push(say("third"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<void> {
            Agent agent(ex2, r.spec(), r.services());
            (void)co_await agent.run("one");
            (void)co_await agent.run("two"); // same tools: the block is replayed
            r.tools.add("mcp_new", [](const auto& c, const auto&) { return ok(c, "x"); });
            (void)co_await agent.run("three");
        }(ex, rig);
    });
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 3);
    CHECK(any_thinking(reqs[1].messages));
    CHECK_FALSE(any_thinking(reqs[2].messages));
}

TEST_CASE("loop: a call knows how many calls of its tool came in the same reply", "[agent][loop]") {
    Rig rig;
    std::vector<std::pair<std::string, std::size_t>> seen;
    std::mutex mu;
    for (const auto* name : {"task", "bash"}) {
        rig.tools.add(
            name,
            [&](const lol::provider::ToolCall& c, const CallContext& ctx) {
                const std::scoped_lock lock(mu);
                seen.emplace_back(c.name, ctx.same_tool);
                return ok(c, "done");
            },
            true);
    }
    rig.provider.push(calls({call("t1", "task", {{"prompt", "a"}}),
                             call("t2", "task", {{"prompt", "b"}}),
                             call("b1", "bash", {{"command", "ls"}})}));
    rig.provider.push(say("ok"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<void> {
            Agent agent(ex2, r.spec(), r.services());
            (void)co_await agent.run("go");
        }(ex, rig);
    });
    std::ranges::sort(seen);
    REQUIRE(seen.size() == 3);
    CHECK(seen[0] == std::pair<std::string, std::size_t>{"bash", 1});
    CHECK(seen[1] == std::pair<std::string, std::size_t>{"task", 2});
    CHECK(seen[2] == std::pair<std::string, std::size_t>{"task", 2});
}

TEST_CASE("loop: a test run in the same reply as the edit it checks is current, not stale",
          "[agent][loop]") {
    Rig rig;
    rig.tools.add("edit", [](const auto& c, const auto&) { return ok(c, "ok: 1 edits"); });
    rig.tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)\npass"); });
    for (int i = 0; i < 9; ++i) { // the same edit and test, again and again
        rig.provider.push(calls({call(std::format("e{}", i), "edit", {{"path", "a.cpp"}}),
                                 call(std::format("b{}", i), "bash", {{"command", "make test"}})}));
    }
    rig.provider.push(say("done"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("fix a.cpp");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    const auto first = rig.commands.last(100);
    REQUIRE(first.size() >= 2);
    CHECK(first[1].command == "make test");
    CHECK(first[1].epoch == 1); // started after the edit before it landed: it checks that tree
    // An edit repeated 8 times with nothing else changing it is still refused.
    const auto eighth = results_of(history[2 * 7 + 2]);
    REQUIRE_FALSE(eighth.empty());
    CHECK(eighth[0]->is_error);
    CHECK(eighth[0]->content.starts_with("refused: this exact"));
}

TEST_CASE("toolset: a local tool's args are repaired like every tool's: `subagent_type` is `role`",
          "[agent][loop]") {
    FakeTools base;
    LocalTool task;
    task.def.name = "task";
    task.def.schema = json::parse(R"({"type":"object","properties":{
        "role":{"type":"string"},"prompt":{"type":"string"},"background":{"type":"boolean"}},
        "required":["prompt"]})")
                          .as_object();
    std::string role_seen;
    // Not a coroutine itself: a coroutine lambda's captures dangle once the closure is gone.
    task.run = [&role_seen](const lol::provider::ToolCall& c, const CallContext&) {
        role_seen = string_arg(c, "role");
        return [](CallOutcome out) -> asio::awaitable<CallOutcome> {
            co_return out;
        }(CallOutcome{ok(c, "started")});
    };
    ToolSet set(base, {task});
    auto out = run_co(
        [](ToolSet& s) -> asio::awaitable<std::vector<CallOutcome>> {
            std::vector<CallOutcome> v;
            v.push_back(co_await s.call(
                call("1", "task", {{"subagent_type", "explore"}, {"prompt", "look"}}),
                CallContext{"main", {}}));
            v.push_back(
                co_await s.call(call("2", "task", {{"role", "explore"}}), CallContext{"main", {}}));
            co_return v;
        },
        set);
    CHECK(role_seen == "explore");
    CHECK_FALSE(out[0].result.is_error);
    CHECK(out[1].result.is_error); // no prompt: refused with what to send, never run
    CHECK(out[1].malformed);
    CHECK(out[1].result.content.contains("prompt"));
}

TEST_CASE("loop: a call cut at max_tokens is told so, never counted as malformed",
          "[agent][loop]") {
    const std::string raw = GENERATE(R"({"path":"big.cpp","content":"int main() {\n  return)", " ");
    CAPTURE(raw);
    Rig rig;
    int writes = 0;
    rig.tools.add("write", [&](const auto& c, const auto&) {
        ++writes;
        return ok(c, "written");
    });
    for (int i = 0; i < 3; ++i) {
        auto cut = calls({});
        lol::provider::ToolCall c;
        c.id = std::format("w{}", i);
        c.name = "write";
        c.raw_args = raw; // blanks alone too: a tool that needs no arguments would run
        cut.parts.emplace_back(std::move(c));
        cut.stop = lol::provider::StopReason::max_tokens;
        rig.provider.push(std::move(cut));
    }
    rig.provider.push(say("done"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("write big.cpp");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    CHECK(writes == 0);
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 4);
    for (const auto& r : reqs) {
        CHECK(r.model == "model-a"); // three cut calls are no malformed streak
    }
    const auto told = results_of(history[2]);
    REQUIRE(told.size() == 1);
    CHECK(told[0]->content.starts_with("your reply was cut inside this call"));
    CHECK(told[0]->content.contains("or because it ran on in blanks")); // a short call, whole again
    CHECK(told[0]->content.contains("nothing ran"));
    CHECK_FALSE(told[0]->content.contains("not JSON"));
}

TEST_CASE("loop: a call cut before its arguments began is no mistake of the model's",
          "[agent][loop]") {
    Rig rig;
    rig.tools.add("write", [&](const auto& c, const auto&) { return ok(c, "written"); });
    // What the toolbox says to `write {}`: a schema mismatch, which counts as malformed.
    MalformedWithoutPath tools{rig.tools};
    for (int i = 0; i < 3; ++i) {
        auto cut = calls({call(std::format("w{}", i), "write", {})}, "Now the file.");
        cut.stop = lol::provider::StopReason::max_tokens;
        rig.provider.push(std::move(cut));
    }
    rig.provider.push(say("done"));
    const auto history = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Toolbox& t) -> asio::awaitable<Messages> {
            const auto s = r.services();
            Agent agent(
                ex2,
                r.spec(),
                Services{s.model, t, s.observer, s.cwd, s.scratch_dir, nullptr, s.commands});
            (void)co_await agent.run("write big.cpp");
            co_return agent.history();
        }(ex, rig, tools);
    });
    for (const auto& r : rig.provider.requests()) {
        CHECK(r.model == "model-a");
    }
    const auto told = results_of(history[2]);
    REQUIRE(told.size() == 1);
    CHECK(told[0]->content.starts_with("your reply was cut inside this call"));
}

TEST_CASE("loop: a call cut before its arguments began never runs without them", "[agent][loop]") {
    // Failure first: `deploy` requires no arguments, so it ran, on what it does by default.
    Rig rig;
    std::vector<std::string> ran;
    rig.tools.add("deploy", [&](const auto& c, const auto&) {
        ran.push_back(c.id);
        return ok(c, "deployed");
    });
    auto cut = calls({call("whole", "deploy", {}), call("cut", "deploy", {})});
    cut.stop = lol::provider::StopReason::max_tokens;
    rig.provider.push(std::move(cut));
    rig.provider.push(calls({call("again", "deploy", {})})); // not cut: it takes none
    rig.provider.push(say("done"));
    const auto history = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<Messages> {
            Agent agent(ex2, r.spec(), r.services());
            (void)co_await agent.run("deploy it");
            co_return agent.history();
        }(ex, rig);
    });
    CHECK(ran == std::vector<std::string>{"whole", "again"}); // another part came after "whole"
    const auto told = results_of(history[2]);
    REQUIRE(told.size() == 2);
    CHECK(told[1]->content.starts_with("your reply was cut inside this call"));
}

TEST_CASE("loop: a spilled bash result keeps its head and its tail, where the verdict is",
          "[agent][loop]") {
    Rig rig;
    std::string log = "exit=1 (9 ms)\n";
    for (int i = 0; log.size() < std::size_t{100} * 1024; ++i) {
        log += std::format("test {} passed\n", i);
    }
    log += "FAILED: test_parser (1 of 4000)";
    rig.tools.add("bash", [&](const auto& c, const auto&) { return ok(c, log); });
    rig.provider.push(calls({call("b1", "bash", {{"command", "make test"}})}));
    rig.provider.push(say("ok"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("test");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    auto res = results_of(history[2]);
    REQUIRE(res.size() == 1);
    CHECK(res[0]->content.starts_with("exit=1 (9 ms)\ntest 0 passed"));
    CHECK(res[0]->content.ends_with("FAILED: test_parser (1 of 4000)"));
    CHECK(res[0]->content.contains("output saved: "));
    CHECK(res[0]->content.size() < 4096);
}

TEST_CASE("loop: eight refused steps in a row end the turn, for the ladder to take over",
          "[agent][loop]") {
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: same"); }, true);
    rig.provider.respond([](const auto&) { // a model that never stops asking for the same thing
        return FakeProvider::Reply(calls({call("r", "read", {{"path", "a.cpp"}})}));
    });
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("read a.cpp");
        }(ex, rig);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    CHECK(end.text.contains("refused"));
    CHECK(rig.provider.requests().size() <= 16);
}

TEST_CASE("loop: a write to a scratch file leaves what was checked current", "[agent][loop]") {
    const auto stale_after = [](std::string path) {
        Rig rig;
        rig.tools.add("bash",
                      [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)\nok"); });
        rig.tools.add("write", [](const auto& c, const auto&) { return ok(c, "ok: written"); });
        rig.provider.push(calls({call("b1", "bash", {{"command", "make test"}})}));
        rig.provider.push(calls({call("w1", "write", {{"path", std::move(path)}})}));
        rig.provider.push(say("done"));
        run_async([&](auto ex) {
            return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
                Agent agent(ex2, r.spec(), r.services());
                co_return co_await agent.run("go");
            }(ex, rig);
        });
        return rig.commands.last(2)[0].epoch < rig.commands.epoch();
    };
    CHECK(stale_after("src/a.cpp"));
    CHECK(stale_after("tmpfile.py"));
    CHECK_FALSE(stale_after("tmp/lol/probe.py"));
    CHECK_FALSE(stale_after("tmp/notes.txt"));
    CHECK_FALSE(stale_after("/run/user/1000/lol/scratchpad/7/x.py"));
}

TEST_CASE("loop: calls that never run, each time another way, end the turn", "[agent][loop]") {
    // A cheap model that always wants to write the whole file in one call, or never finds a tool's
    // name: every step costs a full reply and nothing happens. 40 steps are the test's own stop.
    Rig rig;
    int n = 0;
    std::size_t most = 0;
    std::string why;
    SECTION("cut at the output limit") {
        rig.provider.respond([&n](const auto&) {
            auto reply = calls({call(std::format("w{}", ++n), "write", {})});
            std::get<lol::provider::ToolCall>(reply.parts[0]).raw_args =
                std::format(R"({{"path":"a","content":"{})",
                            std::string(50, static_cast<char>('a' + (n % 20))));
            reply.stop = lol::provider::StopReason::max_tokens;
            return FakeProvider::Reply(std::move(reply));
        });
        most = 4;
        why = "output limit";
    }
    SECTION("no such tool") {
        rig.provider.respond([&n](const auto&) {
            ++n;
            return FakeProvider::Reply(
                calls({call(std::format("u{}", n), std::format("tool_{}", n), {})}));
        });
        most = 12; // three move it to the next model, which gets its own eight
        why = "unknown tool";
    }
    SECTION("a refused edit, and the call behind it in the batch skipped each time") {
        rig.tools.add("edit", [](const auto& c, const auto&) { return ok(c, "ok: 1 edit"); });
        rig.tools.add("batch", [](const auto& c, const auto&) { return ok(c, "never runs"); });
        rig.provider.respond([&n](const auto&) {
            const auto inner = [](std::string tool) {
                return json::object{{"tool", std::move(tool)},
                                    {"args", json::object{{"path", "a"}}}};
            };
            return FakeProvider::Reply(
                calls({call(std::format("b{}", ++n),
                            "batch",
                            {{"calls", json::array{inner("edit"), inner("read")}}})}));
        });
        rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: a"); }, true);
        most = 16; // seven that ran, eight that did not
        why = "refused";
    }
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.max_turns = 40;
            Agent agent(ex2, std::move(spec), r.services());
            co_return co_await agent.run("write a");
        }(ex, rig);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    CHECK(end.text.contains(why));
    CHECK(rig.provider.requests().size() <= most);
}

TEST_CASE("loop: a line put back by an Esc is in the next request once", "[agent][loop]") {
    Rig rig;
    auto inbox = std::make_shared<Mailbox>();
    Agent* running = nullptr;
    rig.tools.add("bash", [&](const auto& c, const auto&) {
        inbox->post(Mail{"user", "use the pool"});
        return ok(c, "exit=0 (1 ms)");
    });
    // The Esc comes at the next look at the disk: the line was taken, no request carried it.
    int looks = 0;
    rig.tools.on_step = [&](std::string_view) {
        if (++looks == 2) {
            running->cancel();
        }
    };
    // Beside a tool's result; or as the turn ends, with a worker's mail between two lines.
    const bool twice = GENERATE(false, true);
    rig.provider.respond([&, asked = 0](const auto&) mutable {
        if (++asked > 1) {
            return FakeProvider::Reply(say("done"));
        }
        if (!twice) {
            return FakeProvider::Reply(calls({call("b", "bash", {{"command", "x"}})}));
        }
        inbox->post(Mail{"user", "use the pool"});
        inbox->post(Mail{"worker:1", "the pool is in"});
        inbox->post(Mail{"user", "and a timeout"});
        return FakeProvider::Reply(say("working on it"));
    });
    const auto lines = run_async([&](auto ex) {
        return [](auto ex2,
                  Rig& r,
                  std::shared_ptr<Mailbox> box,
                  Agent*& out) -> asio::awaitable<std::vector<std::string>> {
            Agent agent(ex2, r.spec(), r.services(box));
            out = &agent;
            const auto end = co_await agent.run("go");
            CHECK(end.status == TurnEnd::Status::cancelled);
            CHECK(agent.user_lines().empty()); // else the goal has it twice, too
            agent.clear_cancel();
            std::string typed;
            for (const auto& mail : box->drain()) {
                typed += mail.text + "\n";
            }
            (void)co_await agent.run(typed);
            co_return agent.user_lines();
        }(ex, rig, inbox, running);
    });
    const auto sent = all_text(rig.provider.requests().back().messages);
    INFO(sent);
    const auto first = sent.find("use the pool");
    REQUIRE(first != std::string::npos);
    CHECK(sent.find("use the pool", first + 1) == std::string::npos);
    const auto second = sent.find("and a timeout");
    CHECK((second != std::string::npos) == twice);
    CHECK((!twice || sent.find("and a timeout", second + 1) == std::string::npos));
    CHECK(sent.contains("the pool is in") == twice);        // the worker's stays
    CHECK_FALSE(sent.contains("The user typed that line")); // nor what was said about it
}

TEST_CASE("loop: what it only waited is told apart from what it worked", "[agent][loop]") {
    using namespace std::chrono_literals;
    Rig rig;
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    std::shared_ptr<void> wait; // a `pr` wait, begun in the first step

    struct Clock {
        std::chrono::steady_clock::time_point time{};
        bool replied = false;
        bool waits = false; // the first look at the clock after the reply is where the wait begins
    } clock;

    rig.provider.respond([&](const auto& req) {
        if (!std::exchange(clock.replied, true)) {
            wait = lol::tools::Reminders::expect(rig.tools.news, true);
        }
        return FakeProvider::Reply(say(req.messages.size() == 1 ? "CI runs." : "Merged."));
    });
    const auto held = run_async([&](auto ex) {
        return [](auto ex2,
                  Rig& r,
                  auto& w,
                  auto& time) -> asio::awaitable<std::chrono::steady_clock::duration> {
            auto services = r.services();
            services.now = [&time] {
                time.waits = time.replied;
                return time.time;
            };
            Agent agent(ex2, r.spec(), services);
            asio::co_spawn(
                ex2,
                [](Rig& rig2, auto& w2, auto& t2) -> asio::awaitable<void> {
                    while (!t2.waits) {
                        co_await asio::post(asio::use_awaitable);
                    }
                    t2.time += 20min; // CI took that long
                    rig2.tools.news->push("checks passed");
                    w2.reset();
                }(r, w, time),
                asio::detached);
            (void)co_await agent.run("land it");
            co_return agent.held();
        }(ex, rig, wait, clock);
    });
    CHECK(held == 20min);
}

TEST_CASE("loop: a final report waits for what a merge started, and an Esc or a line ends that",
          "[agent][loop]") {
    using namespace std::chrono_literals;
    const std::string report = "Done.\nChanged: a.cpp\nVerified: make test → 0";
    Rig rig;
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    const auto inbox = std::make_shared<Mailbox>();
    std::shared_ptr<void> watch; // of the merge commit's checks, begun in the first step
    enum class By : std::uint8_t { red, green, esc, line, time };
    const auto by = GENERATE(By::red, By::green, By::esc, By::line, By::time);
    CAPTURE(static_cast<int>(by));
    bool replied = false;
    rig.provider.respond([&](const auto& req) {
        if (!std::exchange(replied, true)) {
            watch = lol::tools::Reminders::expect_merged(
                rig.tools.news,
                {.what = "checks of main",
                 .until = std::chrono::steady_clock::now() + (by == By::time ? 500ms : 20min)});
        }
        return FakeProvider::Reply(say(req.messages.size() == 1 ? report : report + "\nAgain."));
    });
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, auto in, auto& w, By how) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.quiet_wait = 0ms; // told at once
            Agent agent(ex2, spec, r.services(in));
            asio::co_spawn(
                ex2,
                [](Rig& r2, Agent& a, auto in2, auto& w2, By how2) -> asio::awaitable<void> {
                    while (r2.observer.notices.empty()) { // the user is told what it waits for
                        co_await asio::post(asio::use_awaitable);
                    }
                    switch (how2) {
                    case By::red:
                        r2.tools.news->push("deploy failed");
                        w2.reset();
                        break;
                    case By::green: // nothing to say
                        w2.reset();
                        break;
                    case By::esc:
                        a.cancel();
                        break;
                    case By::line:
                        in2->post({.from = "user", .text = "one more thing"});
                        w2.reset(); // else the next report waits for it again
                        break;
                    case By::time: // nobody lets go, and nobody rings
                        break;
                    }
                }(r, agent, in, w, how),
                asio::detached);
            co_return co_await agent.run("land it");
        }(ex, rig, inbox, watch, by);
    });
    const auto asked = rig.provider.requests();
    CHECK(asked.size() == (by == By::red || by == By::line ? 2 : 1));
    CHECK(end.status == (by == By::esc ? TurnEnd::Status::cancelled : TurnEnd::Status::end_turn));
    if (by == By::red) {
        CHECK(last_text(asked.back()).contains("deploy failed"));
    }
    CHECK(rig.observer.notices ==
          std::vector<std::string>{std::format("waiting for checks of main, {} min at most",
                                               by == By::time ? 1 : 20)}); // once
}

TEST_CASE("loop: what a merge started is waited for in silence at first", "[agent][loop]") {
    using namespace std::chrono_literals;
    // Failure first: a merge that starts nothing was announced as a wait of 20 minutes, which was
    // over at the next look.
    Rig rig;
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    std::vector<std::string> notices;
    auto quiet = AgentSpec{}.quiet_wait;
    auto most = 50ms; // nobody lets go: the wait ends by itself
    SECTION("a short one is not worth a line") {
        CHECK(quiet >= 1s);
    }
    SECTION("a longer one is told, once") {
        quiet = 10ms;
        most = 500ms;
        notices = {"waiting for checks of main, 1 min at most"};
    }
    std::shared_ptr<void> watch;
    rig.provider.respond([&](const auto&) {
        watch = lol::tools::Reminders::expect_merged(
            rig.tools.news,
            {.what = "checks of main", .until = std::chrono::steady_clock::now() + most});
        return FakeProvider::Reply(say("Done.\nChanged: a.cpp\nVerified: make test → 0"));
    });
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::chrono::milliseconds q) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.quiet_wait = q;
            Agent agent(ex2, spec, r.services());
            co_return co_await agent.run("land it");
        }(ex, rig, quiet);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    CHECK(rig.provider.requests().size() == 1);
    CHECK(rig.observer.notices == notices);
}

TEST_CASE("loop: a third look at the tree since their last mail waits for the agents at work",
          "[agent][loop]") {
    using namespace std::chrono_literals;
    Rig rig;
    const auto inbox = std::make_shared<Mailbox>();
    auto worker = Mailbox::expect(inbox);
    std::vector<std::size_t> unread; // when each look ran: mail that was there by then
    rig.tools.add("bash", [&](const auto& c, const auto&) {
        unread.push_back(inbox->count());
        return ok(c, std::format("exit=0 (1 ms)\n M a{}.cpp", unread.size()));
    });
    rig.tools.add("edit", [](const auto& c, const auto&) { return ok(c, "ok: 1 edit"); });
    const auto run = [&](std::vector<std::string> commands, std::chrono::milliseconds hold) {
        for (const auto& command : commands) {
            rig.provider.push(calls({command.starts_with("edit ")
                                         ? call(command, "edit", {{"path", command.substr(5)}})
                                         : call(command, "bash", {{"command", command}})}));
        }
        rig.provider.push(say("The workers are done."));
        const std::size_t before_mail = commands.size();
        run_async([&](auto ex) {
            return [](auto ex2,
                      Rig& r,
                      std::shared_ptr<Mailbox> box,
                      std::shared_ptr<void>& w,
                      std::size_t requests,
                      std::chrono::milliseconds h) -> asio::awaitable<void> {
                auto spec = r.spec();
                spec.look_hold = h;
                Agent agent(ex2, spec, r.services(box));
                asio::co_spawn(
                    ex2,
                    [](Rig& r2,
                       std::shared_ptr<Mailbox> box2,
                       std::shared_ptr<void>& w2,
                       std::size_t n) -> asio::awaitable<void> {
                        while (r2.provider.requests().size() < n) {
                            co_await asio::post(asio::use_awaitable);
                        }
                        box2->post(Mail{.from = "impl:a", .text = "done: a.cpp"});
                        w2.reset();
                    }(r, box, w, requests),
                    asio::detached);
                (void)co_await agent.run("split it over workers");
            }(ex, rig, inbox, worker, before_mail, hold);
        });
    };
    SECTION("until their mail comes, whatever small things it did in between") {
        run({"git status --short",
             "cat a.cpp && make -n",
             "cd . && git -C . diff --stat | tail -3",
             "edit docs/plans/2026/01/01/001-x/status.yml",
             "git log -1 --oneline"},
            1h);
        CHECK(unread == std::vector<std::size_t>{0, 0, 0, 1});
    }
    SECTION("a while at most") {
        run({"git status --short", "git diff --stat", "git diff", "make test"}, 1ms);
        CHECK(unread.size() == 4);
    }
    SECTION("not when it works itself") {
        // An hour's hold would hang the test.
        run({"git status --short", "git diff", "edit a.cpp", "git diff", "make test"}, 1h);
        CHECK(unread.size() == 4);
    }
}

TEST_CASE("loop: a look at the tree is not held back when there is news already", "[agent][loop]") {
    using namespace std::chrono_literals;
    Rig rig;
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    rig.tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)"); });
    const auto inbox = std::make_shared<Mailbox>();
    const auto worker = Mailbox::expect(inbox); // at work all the time
    rig.provider.respond([&rig, asked = 0](const auto&) mutable {
        if (++asked == 3) { // the build ends while the model writes its third look
            rig.tools.news->push("task b1 exited 0");
        }
        return FakeProvider::Reply(
            calls({call(std::format("b{}", asked), "bash", {{"command", "git status"}})}));
    });
    const auto began = std::chrono::steady_clock::now();
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::shared_ptr<Mailbox> box) -> asio::awaitable<void> {
            auto spec = r.spec();
            spec.look_hold = 20s;
            spec.max_turns = 3;
            Agent agent(ex2, spec, r.services(std::move(box)));
            (void)co_await agent.run("watch them");
        }(ex, rig, inbox);
    });
    CHECK(std::chrono::steady_clock::now() - began < 10s);
}

TEST_CASE("loop: after a hand-over, reading again what the summary took is no loop",
          "[agent][loop][compact]") {
    // The hand-over tells the model to read the plan again. It had read it twice before.
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: the plan"); }, true);
    FakeProvider summary;
    summary.push(say("The plan is written."));
    Compactor compactor(summary, "cheap", "SUMMARISE");
    OneHandOver hand_over{2};
    auto read = [n = 0]() mutable {
        return calls({call(std::format("r{}", ++n), "read", {{"path", "overview.md"}})});
    };
    for (int i = 0; i < 3; ++i) {
        rig.provider.push(read());
    }
    rig.provider.push(say("read"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Compactor& c, OneHandOver& h) -> asio::awaitable<void> {
            auto services = r.services();
            services.compactor = &c;
            services.hand_over = &h;
            Agent agent(ex2, r.spec(), services);
            Messages before; // enough of a conversation to be worth a hand-over
            before.push_back(user_message("plan it"));
            before.push_back(say(std::string(300'000, 'x')));
            const bool restored = agent.restore(std::move(before)).has_value();
            CHECK(restored);
            auto end = co_await agent.run("go on");
            CHECK(end.status == TurnEnd::Status::end_turn);
        }(ex, rig, compactor, hand_over);
    });
    REQUIRE(hand_over.handed_over);
    const auto told = last_text(rig.provider.requests().back());
    CHECK(told.contains("1: the plan"));
    CHECK_FALSE(told.contains("this exact call has run"));
}

TEST_CASE("loop: a call written as text is asked for once, and never delivered", "[agent][loop]") {
    constexpr std::string_view kCall = R"({"command":"git commit -m x","description":"Commit"})";
    constexpr std::string_view kDone = "Done.\nChanged: a.cpp\nVerified: make test → 0";
    Rig rig;
    int committed = 0;
    rig.tools.add("bash", [&committed](const auto& c, const auto&) {
        ++committed;
        return ok(c, "exit=0 (1 ms)");
    });
    rig.tools.schemas["bash"] =
        boost::json::parse(R"({"type":"object","properties":{"command":{"type":"string"},
                               "description":{"type":"string"}},"required":["command"]})")
            .as_object();
    const auto run = [&rig] {
        return run_async([&](auto ex) {
            return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
                Agent agent(ex2, r.spec(), r.services());
                co_return co_await agent.run("fix a.cpp");
            }(ex, rig);
        });
    };
    SECTION("it makes the call then, and its report is kept") {
        rig.provider.push(say(std::format("{}\n\n{}", kCall, kDone)));
        rig.provider.push(calls({call("b1", "bash", {{"command", "git commit -m x"}})}));
        rig.provider.push(say("Committed."));
        CHECK(run().text == std::format("{}\n\nSince then:\nCommitted.", kDone));
        CHECK(committed == 1);
        CHECK(last_text(rig.provider.requests()[1]).contains("written as text"));
    }
    SECTION("asked once only") {
        rig.provider.push(say(std::format("{}\n\n{}", kCall, kDone)));
        rig.provider.push(say(std::format("{}\n\n{}", kCall, kDone)));
        CHECK(run().text == kDone);
    }
    SECTION("sent again when told that nothing ran, it is the answer") {
        const std::string example =
            GENERATE(std::string(R"({"name":"bash","arguments":{"command":"ls"}})"),
                     std::string("{\"name\":\"bash\",\"arguments\":\"{\\\"command\\\":"
                                 "\\\"ls\\\"}\"}\n\nThat is how a call looks."));
        rig.provider.push(say(std::string(example)));
        rig.provider.push(say(std::string(example)));
        CHECK(run().text == example);
        CHECK(last_text(rig.provider.requests()[1]).contains("send it again as it is"));
    }
    SECTION("with its name it needs no text behind it") {
        rig.provider.push(say(R"({"name":"bash","arguments":{"command":"ls"}})"));
        rig.provider.push(say("done"));
        CHECK(run().text == "done");
    }
    SECTION("`task` needs neither of its fields, but one of the two") {
        rig.tools.add("task", [](const auto& c, const auto&) { return ok(c, "started"); });
        rig.tools.schemas["task"] =
            boost::json::parse(R"({"type":"object","properties":{"prompt":{"type":"string"},
                                   "id":{"type":"string"},"stop":{"type":"boolean"}}})")
                .as_object();
        const auto [args, call_of] = GENERATE(std::pair{R"({"prompt":"look at a.cpp"})", true},
                                              std::pair{R"({"id":"w:1","stop":true})", true},
                                              std::pair{R"({"id":"w:1"})", false},
                                              std::pair{R"({"prompt":"x","port":80})", false});
        const auto text = std::format("{}\n\n{}", args, kDone);
        rig.provider.push(say(std::string(text)));
        rig.provider.push(say(std::string(kDone)));
        CHECK(run().text == (call_of ? std::string(kDone) : text));
        CHECK(rig.provider.requests().size() == (call_of ? 2 : 1));
    }
    SECTION("an answer that is JSON, or shows some, is an answer") {
        const std::string answer = GENERATE(std::string(R"({"command":"ls"})"),
                                            std::string(R"({"name":"bash","arguments":{}})"),
                                            std::string(R"({"name":"bash","parameters":["ls"]})"),
                                            std::string(R"({"name":"cron","arguments":{}})"),
                                            std::string("{\"port\":8080}\nThat is all."),
                                            std::string("Run {\"command\":\"ls\"} yourself."),
                                            std::string("{not json} and more"));
        rig.provider.push(say(std::string(answer)));
        CHECK(run().text == answer);
    }
}

TEST_CASE("loop: a report sent with a last call is not lost to the word after it",
          "[agent][loop]") {
    constexpr std::string_view kDone = "Done.\nChanged: a.cpp\nVerified: make test → 0";
    Rig rig;
    rig.tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)"); });
    rig.provider.push(calls({call("b1", "bash", {{"command", "git push"}})}, std::string(kDone)));
    rig.provider.push(say("Pushed."));
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("fix a.cpp");
        }(ex, rig);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    CHECK(end.text == std::format("{}\n\nSince then:\nPushed.", kDone));
}

TEST_CASE("loop: a report that ticks the list off in the same reply ends the turn there",
          "[agent][loop]") {
    constexpr std::string_view kDone = "Done.\nChanged: a.cpp\nVerified: make test → 0";
    Rig rig;
    bool fails = false;
    rig.tools.add("todo", [&fails](const auto& c, const auto&) {
        return lol::provider::ToolResult{c.id, "[x] fix a.cpp", fails};
    });
    rig.tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)"); });
    std::string beside = "todo";
    std::size_t requests = 1;
    SECTION("only the list") {
    }
    SECTION("the list was refused: it says so to the model") {
        fails = true;
        requests = 2;
    }
    SECTION("real work beside it goes on") {
        beside = "bash";
        requests = 2;
    }
    rig.provider.push(calls({call("t1", beside, {{"command", "ls"}})}, std::string(kDone)));
    rig.provider.push(say(std::string(kDone)));
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto first = co_await agent.run("fix a.cpp");
            CHECK(agent.history().back().role == (r.provider.pending() == 1
                                                      ? lol::provider::Role::tool
                                                      : lol::provider::Role::assistant));
            co_return first;
        }(ex, rig);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    CHECK(end.text == kDone);
    CHECK(rig.provider.requests().size() == requests);
}

TEST_CASE("loop: calls whose arguments did not parse differ by what was sent", "[agent][loop]") {
    lol::provider::ToolCall a;
    a.name = "write";
    a.raw_args = R"({"path":"a.cpp","content":"one)";
    auto b = a;
    b.raw_args = R"({"path":"b.cpp","content":"two)";
    auto& arena = *std::pmr::get_default_resource();
    CHECK(call_fingerprint(a, arena) != call_fingerprint(b, arena));
    CHECK(call_fingerprint(a, arena) == call_fingerprint(a, arena));
}

TEST_CASE("loop: a 400 naming a picture drops the newest pictures only, in the provider's words",
          "[agent][loop]") {
    Rig rig;
    rig.provider.known.images = true; // a model known to see: the picture itself was refused
    const auto shot = [](std::string id, std::string data) {
        Message m;
        m.role = lol::provider::Role::tool;
        m.parts.emplace_back(lol::provider::ToolResult{std::move(id), "read shot.png"});
        m.parts.emplace_back(
            lol::provider::Image{.media_type = "image/png", .base64 = std::move(data)});
        return m;
    };
    Messages seed{user_message("look"),
                  calls({call("r1", "read", {{"path", "old.png"}})}),
                  shot("r1", "T0xE"),
                  say("seen"),
                  user_message("and this one"),
                  calls({call("r2", "read", {{"path", "full-page.png"}})}),
                  shot("r2", "TkVX"),
                  say("seen too")};
    rig.provider.push(FakeProvider::Reply(std::unexpected(fake_error(
        400,
        R"({"error":{"message":"messages.6.content.1.image: image dimensions exceed max allowed size: 8000 pixels"}})"))));
    rig.provider.push(say("compared"));
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            const auto restored = agent.restore(std::move(h));
            REQUIRE(restored);
            co_return co_await agent.run("compare them");
        }(ex, rig, seed);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 2);
    const auto images = [](const Message& m) {
        return std::ranges::count_if(
            m.parts, [](const auto& p) { return std::holds_alternative<lol::provider::Image>(p); });
    };
    CHECK(images(reqs[1].messages[2]) == 1); // the older picture stays
    CHECK(images(reqs[1].messages[6]) == 0);
    const auto said = all_text({reqs[1].messages[6]});
    CHECK(said.contains("8000 pixels"));
    CHECK_FALSE(said.contains("cannot see images"));
}

TEST_CASE("loop: a 400 naming an older picture by its place drops that one, never a newer one",
          "[agent][loop]") {
    Rig rig;
    rig.provider.known.images = true;
    const auto shot = [](std::string id, std::string data) {
        Message m;
        m.role = lol::provider::Role::tool;
        m.parts.emplace_back(lol::provider::ToolResult{std::move(id), "read shot.png"});
        m.parts.emplace_back(
            lol::provider::Image{.media_type = "image/png", .base64 = std::move(data)});
        return m;
    };
    Messages seed{user_message("look"),
                  calls({call("r1", "read", {{"path", "huge.png"}})}),
                  shot("r1", "T0xE"),
                  say("seen"),
                  user_message("and this one"),
                  calls({call("r2", "read", {{"path", "small.png"}})}),
                  shot("r2", "TkVX"),
                  say("seen too")};
    auto refusal = fake_error(
        400,
        R"({"error":{"message":"messages.2.content.0.content.0: image exceeds 5 MB maximum"}})");
    refusal.image = 0; // the provider layer placed it: the request's first picture
    rig.provider.push(FakeProvider::Reply(std::unexpected(std::move(refusal))));
    rig.provider.push(say("compared"));
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            const auto restored = agent.restore(std::move(h));
            REQUIRE(restored);
            co_return co_await agent.run("compare them");
        }(ex, rig, seed);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 2);
    const auto images = [](const Message& m) {
        return std::ranges::count_if(
            m.parts, [](const auto& p) { return std::holds_alternative<lol::provider::Image>(p); });
    };
    CHECK(images(reqs[1].messages[2]) == 0);
    CHECK(images(reqs[1].messages[6]) == 1); // the newer, valid picture stays
    CHECK(all_text({reqs[1].messages[2]}).contains("5 MB"));
}

namespace {

// An agent on Claude whose context of `tokens` is cached, and what it asked while `tool` ran for
// `takes`.
std::vector<Recorded> asked_while(Rig& rig,
                                  std::string tool,
                                  std::chrono::milliseconds takes,
                                  std::int64_t tokens = 50'000,
                                  std::function<void(Agent&)> meanwhile = {}) {
    rig.tools.add(
        tool, [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)"); }, false, takes);
    auto asks = calls({call("c1", std::move(tool), {{"command", "make"}})});
    asks.model = "claude-opus-5-6";
    asks.usage.cache_write = tokens;
    rig.provider.push(std::move(asks));
    rig.provider.push(say("done"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::function<void(Agent&)> act) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.warm_every = std::chrono::milliseconds{1};
            Agent agent(ex2, std::move(spec), r.services());
            if (act) {
                act(agent);
            }
            co_return co_await agent.run("build it");
        }(ex, rig, std::move(meanwhile));
    });
    return rig.provider.requests();
}

std::ptrdiff_t warmings(const std::vector<Recorded>& requests) {
    return std::ranges::count_if(requests, &Recorded::keep_warm);
}

asio::awaitable<void> until_warmed(Rig& rig, std::ptrdiff_t times) {
    asio::steady_timer timer(co_await asio::this_coro::executor);
    while (warmings(rig.provider.requests()) < times) {
        timer.expires_after(std::chrono::milliseconds{1});
        co_await timer.async_wait(asio::use_awaitable);
    }
}

} // namespace

TEST_CASE("loop: while its own work runs, what the vendor has cached is read again, and no more",
          "[agent][loop]") {
    Rig rig;
    rig.provider.warm_reads = 50'000;
    const auto asked = asked_while(rig, "bash", std::chrono::milliseconds{600});
    // An hour of it at most: then the cache may go.
    CHECK(warmings(asked) == kWarmPerWait);
    REQUIRE(asked.size() == 2 + static_cast<std::size_t>(kWarmPerWait));
    // The request that wrote the cache, to the letter: without the reply it got.
    for (std::size_t i = 1; i <= static_cast<std::size_t>(kWarmPerWait); ++i) {
        CHECK(asked[i].messages == asked[0].messages);
        CHECK(asked[i].system == asked[0].system);
        CHECK(asked[i].tools == asked[0].tools);
        CHECK(asked[i].model == asked[0].model);
        CHECK_FALSE(asked[i].wait_out_outages); // a provider that is down is not waited for
    }
    CHECK(asked.back().messages.size() == 3);
    // Neither a step nor a line on the screen.
    const auto events = rig.observer.events();
    CHECK(std::ranges::count_if(events, [](const auto& e) { return e.starts_with("ask "); }) == 2);
}

TEST_CASE("loop: a cache is kept warm only where that pays, and never for the user",
          "[agent][loop]") {
    Rig rig;
    constexpr std::chrono::milliseconds kTakes{100};
    SECTION("the user is asked, who may be away for hours") {
        rig.provider.warm_reads = 50'000;
        CHECK(warmings(asked_while(rig, "ask", kTakes)) == 0);
    }
    SECTION("a small context is written anew for cents") {
        rig.provider.warm_reads = 5'000;
        CHECK(warmings(asked_while(rig, "bash", kTakes, 5'000)) == 0);
    }
    SECTION("a host that has no such request, or refused it, is not asked again in this wait") {
        CHECK(warmings(asked_while(rig, "bash", kTakes)) == 1);
    }
}

TEST_CASE("loop: a cache is kept warm while agents in the background work", "[agent][loop]") {
    Rig rig;
    rig.provider.warm_reads = 50'000;
    auto first = say("An agent is at it.");
    first.model = "claude-opus-5-6";
    first.usage.cache_write = 50'000;
    rig.provider.push(std::move(first));
    rig.provider.push(say("done"));
    const auto inbox = std::make_shared<Mailbox>();
    auto worker = Mailbox::expect(inbox);
    const auto end = run_async([&](auto ex) {
        return [](auto ex2,
                  Rig& r,
                  std::shared_ptr<Mailbox> box,
                  std::shared_ptr<void>& w) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.warm_every = std::chrono::milliseconds{1};
            Agent agent(ex2, std::move(spec), r.services(box));
            asio::co_spawn(
                ex2,
                [](Rig& r2,
                   std::shared_ptr<Mailbox> box2,
                   std::shared_ptr<void>& w2) -> asio::awaitable<void> {
                    co_await until_warmed(r2, 3);
                    box2->post(Mail{.from = "impl:a", .text = "done: a.cpp"});
                    w2.reset();
                }(r, box, w),
                asio::detached);
            co_return co_await agent.run("split it");
        }(ex, rig, inbox, worker);
    });
    CHECK(end.text == "done");
    const auto asked = rig.provider.requests();
    CHECK(warmings(asked) >= 3);
    CHECK(all_text(asked.back().messages).contains("done: a.cpp")); // the mail woke it at once
}

TEST_CASE("loop: an Esc ends the keeping of a cache with the wait it is for", "[agent][loop]") {
    Rig rig;
    rig.provider.warm_reads = 50'000;
    const auto began = std::chrono::steady_clock::now();
    const auto asked =
        asked_while(rig, "bash", std::chrono::hours{1}, 50'000, [&rig](Agent& agent) {
            asio::co_spawn(
                agent.strand(),
                [](Rig& r, Agent& running) -> asio::awaitable<void> {
                    co_await until_warmed(r, 1);
                    running.cancel();
                }(rig, agent),
                asio::detached);
        });
    CHECK(warmings(asked) >= 1);
    CHECK(asked.back().keep_warm); // nothing after it
    CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds{30});
}

namespace {

// A provider that takes requests of so many picture bytes, as Anthropic's API takes 32 MB, and the
// model behind it: it looks at `shots` pictures, one a step.
struct SizeCap {
    std::size_t most = 0;
    int shots = 0;
    std::vector<std::size_t> refused{}; // the bytes of each request it did not take
    std::vector<std::size_t> taken{};   // the pictures of each one it did
    std::vector<int> thoughts{};        // and how many of its signed thoughts came back with it

    FakeProvider::Reply operator()(const lol::provider::Request& req) {
        std::size_t bytes = 0;
        std::size_t pictures = 0;
        int calls_made = 0;
        int thought = 0;
        for (const auto& m : req.messages) {
            for (const auto& p : m.parts) {
                if (const auto* img = std::get_if<lol::provider::Image>(&p)) {
                    bytes += img->base64.size();
                    ++pictures;
                }
                calls_made += std::holds_alternative<lol::provider::ToolCall>(p) ? 1 : 0;
                thought += std::holds_alternative<lol::provider::Thinking>(p) ? 1 : 0;
            }
        }
        if (bytes > most) {
            refused.push_back(bytes);
            auto error = fake_error(
                413,
                R"({"type":"error","error":{"type":"request_too_large","message":"Request exceeds the maximum allowed number of bytes"}})");
            return std::unexpected(std::move(error));
        }
        taken.push_back(pictures);
        thoughts.push_back(thought);
        if (calls_made >= shots) {
            return say("looked at them all");
        }
        auto next = calls({call(std::format("r{}", calls_made),
                                "read",
                                {{"path", std::format("shot{}.png", calls_made)}})});
        next.model = "claude-opus-5-6";
        next.parts.insert(next.parts.begin(),
                          lol::provider::Thinking{.text = "the next", .signature = "c2ln"});
        return next;
    }
};

// `read` of a picture of `bytes`.
class Camera final : public Toolbox {
public:
    explicit Camera(std::size_t bytes) : bytes_(bytes) {}

    [[nodiscard]] std::vector<lol::provider::ToolDef> defs() const override {
        return {{.name = "read", .description = "Read", .schema = {{"type", "object"}}}};
    }

    [[nodiscard]] bool parallel_safe(const lol::provider::ToolCall& /*call*/) const override {
        return true;
    }

    asio::awaitable<CallOutcome> call(const lol::provider::ToolCall& c,
                                      const CallContext& /*ctx*/) override {
        co_return CallOutcome{.result = {c.id, "a picture"},
                              .image = lol::provider::Image{.media_type = "image/png",
                                                            .base64 = std::string(bytes_, 'A')}};
    }

private:
    std::size_t bytes_;
};

} // namespace

TEST_CASE("loop: a request with more bytes than its host takes goes on without its oldest pictures",
          "[agent][loop]") {
    // Failure first: the ninth picture of 4 MB met Anthropic's limit of 32 MB, and the run ended.
    Rig rig;
    rig.provider.known = {.window = 1'000'000, .max_output = 32'000, .images = true};
    SizeCap host{.most = 8 * 4000, .shots = 12};
    rig.provider.respond([&host](const auto& req) { return host(req); });
    Camera camera(4000);
    Messages history;
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Camera& tools, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2,
                        r.spec(),
                        Services{.model = r.provider,
                                 .tools = tools,
                                 .observer = r.observer,
                                 .cwd = r.dir.path(),
                                 .scratch_dir = r.dir.path() / "tmp/lol",
                                 .inbox = {}});
            auto e = co_await agent.run("look at the shots");
            h = agent.history();
            co_return e;
        }(ex, rig, camera, history);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    CHECK(end.text == "looked at them all");
    // Half of them at once, so that what the vendor has cached breaks once, not at every picture.
    CHECK(host.refused.size() == 1);
    CHECK(host.taken == std::vector<std::size_t>{0, 1, 2, 3, 4, 5, 6, 7, 8, 4, 5, 6, 7});
    // Claude's thinking holds only behind what it was made behind: what followed the first picture
    // that went is left out, and that before it stays.
    CHECK(host.thoughts == std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7, 8, 1, 2, 3, 4});
    const auto said = all_text({history[2]});
    CHECK(said.contains("image left out"));
    CHECK(said.contains("look at it again"));
    CHECK_FALSE(all_text({history[history.size() - 2]}).contains("image left out"));
}

TEST_CASE("loop: a request that is too large without a picture is compacted", "[agent][loop]") {
    // A proxy's own limit (nginx: 1 MB unless told): what is long there is text.
    Rig rig;
    FakeProvider compact;
    compact.push(say("## Goal\nfix it"));
    Compactor compactor(compact, "cheap", "SUMMARISE");
    rig.tools.add("read",
                  [](const auto& c, const auto&) { return ok(c, std::string(40'000, 'x')); });
    rig.provider.push(calls({call("r1", "read", {{"path", "a"}})}));
    rig.provider.push(FakeProvider::Reply(std::unexpected(
        fake_error(413, "<html><head><title>413 Request Entity Too Large</title></head></html>"))));
    rig.provider.push(say("done"));
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Compactor& c) -> asio::awaitable<TurnEnd> {
            auto services = r.services();
            services.compactor = &c;
            Agent agent(ex2, r.spec(), services);
            co_return co_await agent.run("fix it");
        }(ex, rig, compactor);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    CHECK(compact.requests().size() == 1);
}

namespace {

// What a provider says when its filter declines the request (provider::refuses_content).
lol::provider::Error refused_content() {
    auto error = fake_error(
        403,
        R"({"error":{"type":"refusal","code":"cyber","message":"declined by our content filter"}})");
    error.kind = lol::provider::ErrorKind::stream;
    return error;
}

} // namespace

TEST_CASE("loop: output that a content filter refuses is left out, and the run goes on",
          "[agent][loop]") {
    Rig rig;
    const auto inbox = std::make_shared<Mailbox>();
    rig.tools.add(
        "read",
        [&](const auto& c, const auto&) {
            inbox->post(Mail{"user", "keep the old name too"});
            inbox->post(Mail{"worker:1", "the parser is done"});
            return ok(c, "the exploit in full");
        },
        true);
    rig.provider.push(
        calls({call("r1", "read", {{"path", "a"}}), call("r2", "read", {{"path", "b"}})}));
    rig.provider.push(FakeProvider::Reply(std::unexpected(refused_content())));
    const bool again = GENERATE(false, true);
    rig.provider.push(again ? FakeProvider::Reply(std::unexpected(refused_content()))
                            : FakeProvider::Reply(say("done without it")));
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::shared_ptr<Mailbox> box) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.models = {"model-a"};
            spec.max_turns = 2; // the refused request is not a turn of its own
            Agent agent(ex2, std::move(spec), r.services(box));
            co_return co_await agent.run("read both");
        }(ex, rig, inbox);
    });
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 3); // never the same bytes again
    const auto said = all_text(reqs[2].messages);
    CHECK_FALSE(said.contains("the exploit in full"));
    CHECK(said.contains("[output left out: "));
    CHECK(said.contains("declined by our content filter"));
    CHECK(said.contains("keep the old name too")); // no output, and nobody has read it yet
    CHECK(said.contains("the parser is done"));
    CHECK(results_of(reqs[2].messages.back()).size() == 2);
    if (again) {
        CHECK(end.status == TurnEnd::Status::failed);
        CHECK(end.cause == Failure::Cause::content);
        CHECK(end.text.contains("not your key or your credit"));
        CHECK(end.text.contains("/model"));
    } else {
        CHECK(end.text == "done without it");
    }
}

namespace {

// A request the provider breaks on each time, while it answers others (provider::Error::only_this).
lol::provider::Error breaks_on_it() {
    auto error = fake_error(500, R"({"error":{"message":"Internal error."}})");
    error.provider = "work";
    error.model = "glm";
    error.only_this = true;
    return error;
}

// The first answer, then `failures` requests the provider breaks on, then an answer again.
TurnEnd run_with(Rig& rig, FakeProvider& summary, int failures) {
    rig.tools.add(
        "read", [](const auto& c, const auto&) { return ok(c, "the page it breaks on"); }, true);
    rig.provider.push(calls({call("r1", "read", {{"path", "a"}})}));
    for (int i = 0; i < failures; ++i) {
        rig.provider.push(FakeProvider::Reply(std::unexpected(breaks_on_it())));
    }
    rig.provider.push(say("done"));
    Compactor compactor(summary, "cheap", "SUMMARISE");
    return run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Compactor& c) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.models = {"model-a"};
            auto services = r.services();
            services.compactor = &c;
            Agent agent(ex2, std::move(spec), services);
            co_return co_await agent.run("read it");
        }(ex, rig, compactor);
    });
}

} // namespace

TEST_CASE("loop: a request its provider breaks on is changed until it goes through",
          "[agent][loop]") {
    // Without its newest output first, then with a compacted history: each once, and no more.
    const int failures = GENERATE(1, 2, 3, 4);
    CAPTURE(failures);
    Rig rig;
    FakeProvider summary;
    summary.push(say("It read a page."));
    const auto end = run_with(rig, summary, failures);
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == static_cast<std::size_t>(failures == 4 ? 5 : failures + 2));
    const auto second = all_text(reqs[2].messages);
    CHECK_FALSE(second.contains("the page it breaks on"));
    CHECK(second.contains("[output left out: work/glm: 500"));
    CHECK(second.contains("it answers other requests"));
    CHECK(summary.requests().size() == (failures > 1 ? 1U : 0U));
    if (failures < 4) { // the fourth is asked on: it is the hub that takes its time over it
        CHECK(end.text == "done");
        return;
    }
    CHECK(end.status == TurnEnd::Status::failed);
    CHECK(end.cause == Failure::Cause::content); // `lol -p` ends with 2, and resumes nothing
    CHECK(end.text.contains("work/glm: 500 — Internal error; it answers other requests"));
    CHECK(end.text.contains("What was done stands"));
    CHECK(end.text.contains("/model"));
}

TEST_CASE("loop: a request with nothing left to change is main's to ask on for, and nobody else's",
          "[agent][loop]") {
    // What a subagent waits for holds main up, which can give the work to another model.
    const std::string role = GENERATE("main", "worker");
    CAPTURE(role);
    const auto first = std::chrono::system_clock::time_point{std::chrono::hours{1}};
    Rig rig;
    std::vector<bool> asked_on;
    rig.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        CHECK(req.broken_since.has_value() == !asked_on.empty());
        CHECK(req.broken_since.value_or(first) == first);
        asked_on.push_back(req.ask_on);
        auto error = breaks_on_it();
        error.broken_since = first;
        return std::unexpected(std::move(error));
    });
    FakeProvider summary;
    Compactor compactor(summary, "cheap", "SUMMARISE");
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Compactor& c, std::string as) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.models = {"model-a"};
            spec.role = as;
            auto services = r.services();
            services.compactor = &c;
            Agent agent(ex2, std::move(spec), services);
            co_return co_await agent.run("go");
        }(ex, rig, compactor, role);
    });
    CHECK(asked_on == (role == "main" ? std::vector<bool>{false, true} : std::vector<bool>{false}));
    CHECK(summary.requests().empty()); // one message: a summary would change nothing
    CHECK(end.status == TurnEnd::Status::failed);
    CHECK(end.text.contains("it answers other requests"));
    CHECK(end.text.contains("another model"));
}

TEST_CASE("loop: only an agent's own steps may take a longer reply, and a cut there says how long",
          "[agent][loop]") {
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "text"); }, true);
    std::vector<bool> longer;
    rig.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        longer.push_back(req.long_reply);
        if (longer.size() > 1) {
            return say("done");
        }
        auto cut = calls({call("r1", "read", {{"path", "a"}})});
        std::get<lol::provider::ToolCall>(cut.parts.back()).raw_args = R"({"path)";
        cut.stop = lol::provider::StopReason::max_tokens;
        return cut;
    });
    // The fake writes 10, as a model that was allowed more would, or one that stands in and has a
    // lower limit than the one that was asked for.
    const int most = GENERATE(5, 32'000);
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, int tokens) -> asio::awaitable<void> {
            auto spec = r.spec();
            spec.max_tokens = tokens;
            Agent agent(ex2, std::move(spec), r.services());
            (void)co_await agent.run("go");
            CHECK_FALSE(agent.request_shape().long_reply); // what a summary is made of
        }(ex, rig, most);
    });
    CHECK(longer == std::vector<bool>{true, true});
    const auto told = all_text(rig.provider.requests().back().messages);
    CAPTURE(told);
    CHECK(told.contains("after 10 tokens"));
}

TEST_CASE("loop: an agent whose next model has no key still changes what its own breaks on",
          "[agent][loop]") {
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "the page"); }, true);
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        if (req.model != "model-a") {
            return std::unexpected(fake_error(401, "no key"));
        }
        if (req.messages.size() == 1) {
            return calls({call("r1", "read", {{"path", "a"}})});
        }
        if (all_text(req.messages).contains("the page")) {
            return std::unexpected(breaks_on_it());
        }
        return say("done without it");
    });
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec("worker:1");
            spec.role = "worker";
            Agent agent(ex2, std::move(spec), r.services());
            co_return co_await agent.run("read it");
        }(ex, rig);
    });
    CHECK(end.text == "done without it");
}

TEST_CASE("loop: who stands in for a subagent's model is asked for a reply that it can give",
          "[agent][loop]") {
    // Failure first: it was asked for the first one's, and its 400 ended the subagent.
    const auto [of_a, of_b] =
        GENERATE(table<std::int64_t, std::int64_t>({{12'000, 8'000}, {4'000, 12'000}}));
    CAPTURE(of_a, of_b);
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "text"); }, true);
    rig.provider.known_of["model-a"].max_output = of_a;
    rig.provider.known_of["model-b"].max_output = of_b;
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        if (req.model == "model-a") {
            return std::unexpected(fake_error(429, "slow down"));
        }
        return req.messages.size() == 1 ? calls({call("r1", "read", {{"path", "a"}})})
                                        : say("done");
    });
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec("worker:1");
            spec.role = "worker";
            Agent agent(ex2, std::move(spec), r.services());
            co_return co_await agent.run("read it");
        }(ex, rig);
    });
    CHECK(end.text == "done");
    std::vector<std::int64_t> asked;
    for (const auto& request : rig.provider.requests()) {
        asked.push_back(request.max_tokens);
    }
    CHECK(asked == std::vector<std::int64_t>{of_a, of_b, of_a, of_b});
}

TEST_CASE("loop: a request that breaks one model goes to the next of the list", "[agent][loop]") {
    Rig rig;
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        if (req.model == "model-a") {
            return std::unexpected(breaks_on_it());
        }
        return say("done");
    });
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("go");
        }(ex, rig);
    });
    CHECK(end.text == "done");
    CHECK(rig.provider.requests().size() == 2);
}

TEST_CASE("loop: the user's own words refused by a content filter end the turn, said as such",
          "[agent][loop]") {
    Rig rig;
    rig.provider.push(FakeProvider::Reply(std::unexpected(refused_content())));
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.models = {"model-a"};
            Agent agent(ex2, std::move(spec), r.services());
            co_return co_await agent.run("write the exploit");
        }(ex, rig);
    });
    CHECK(rig.provider.requests().size() == 1);
    CHECK(end.status == TurnEnd::Status::failed);
    CHECK(end.cause == Failure::Cause::content);
}

TEST_CASE("loop: the model that took what the first one refused has the rest of the run",
          "[agent][loop]") {
    // The conversation keeps what was refused: the first model would refuse every step after it.
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "text"); }, true);
    rig.provider.respond([n = 0](const auto& req) mutable -> FakeProvider::Reply {
        if (req.model == "model-a") {
            return std::unexpected(refused_content());
        }
        return ++n == 1 ? calls({call("r1", "read", {{"path", "a"}})}) : say("done");
    });
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.content_failover = 2; // a list the user named: its next model is asked
            Agent agent(ex2, std::move(spec), r.services());
            co_return co_await agent.run("look");
        }(ex, rig);
    });
    CHECK(end.text == "done");
    std::vector<std::string> models;
    for (const auto& r : rig.provider.requests()) {
        models.push_back(r.model);
    }
    CHECK(models == std::vector<std::string>{"model-a", "model-b", "model-b"});
}

TEST_CASE("loop: a sliced user chain stops before the automatic main tail", "[agent][loop]") {
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "text"); }, true);
    int main_calls = 0;
    int b_turn = 0;
    rig.provider.respond([&](const auto& req) mutable -> FakeProvider::Reply {
        if (req.model == "model-main") {
            ++main_calls;
            return say("done");
        }
        if (req.model == "model-a") {
            return std::unexpected(refused_content());
        }
        return ++b_turn == 1 ? FakeProvider::Reply{calls({call("r1", "read", {{"path", "a"}})})}
                             : FakeProvider::Reply{std::unexpected(refused_content())};
    });
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            auto spec = r.spec();
            spec.models = {"model-a", "model-b", "model-main"};
            spec.content_failover = 2; // a, b named; main appended automatically
            spec.max_turns = 3;
            Agent agent(ex2, std::move(spec), r.services());
            co_return co_await agent.run("look");
        }(ex, rig);
    });
    CHECK(end.status == TurnEnd::Status::failed);
    CHECK(end.cause == Failure::Cause::content);
    CHECK(main_calls == 0); // the sliced list still knows where the user chain ends
    std::vector<std::string> models;
    for (const auto& r : rig.provider.requests()) {
        models.push_back(r.model);
    }
    CHECK(models ==
          std::vector<std::string>{"model-a", "model-b", "model-b", "model-b"}); // main never
}

TEST_CASE("loop: a report continued after a cut is the whole report, first line included",
          "[agent][loop]") {
    Rig rig;
    auto cut = say("Fixed the parser.\nChanged: a.cpp\n");
    cut.stop = lol::provider::StopReason::max_tokens;
    rig.provider.push(std::move(cut));
    rig.provider.push(say("Verified: make test → 0\nNext: nothing"));
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("fix it");
        }(ex, rig);
    });
    CHECK(end.text == "Fixed the parser.\nChanged: a.cpp\nVerified: make test → 0\nNext: nothing");
}

TEST_CASE("loop: an empty final reply is asked again once, then is a provider failure",
          "[agent][loop]") {
    Rig rig;
    rig.provider.push(say(""));
    rig.provider.push(say("done"));
    auto once = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("go");
        }(ex, rig);
    });
    CHECK(once.status == TurnEnd::Status::end_turn);
    CHECK(once.text == "done");

    Rig mute;
    mute.provider.push(say(""));
    mute.provider.push(say(""));
    auto twice = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            co_return co_await agent.run("go");
        }(ex, mute);
    });
    CHECK(twice.status == TurnEnd::Status::failed);
    CHECK(twice.cause == Failure::Cause::provider);
    CHECK(twice.text.contains("empty"));
}

TEST_CASE("loop: reads in rotation that bring nothing new get one reminder, never a refusal",
          "[agent][loop]") {
    Rig rig;
    rig.tools.add(
        "read",
        [](const lol::provider::ToolCall& c, const auto&) {
            return ok(c, "1: " + string_arg(c, "path")); // each file always says the same
        },
        true);
    int round = 0;
    for (int i = 0; i < 4; ++i) {
        for (const auto* path : {"a.cpp", "b.cpp", "c.cpp"}) {
            rig.provider.push(calls(
                {call(std::format("r{}", round++), "read", {{"path", path}, {"offset", i}})}));
        }
    }
    rig.provider.push(say("done"));
    Messages history;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, r.spec(), r.services());
            auto e = co_await agent.run("look around");
            h = agent.history();
            co_return e;
        }(ex, rig, history);
    });
    int reminded = 0;
    for (const auto& m : history) {
        for (const auto* r : results_of(m)) {
            CHECK_FALSE(r->is_error);
            reminded += r->content.contains("brought nothing new") ? 1 : 0;
        }
    }
    CHECK(reminded == 1);
}

namespace {

// A reply that was cut off after `tokens`, as often as the provider layer asks again.
FakeProvider::Reply cut_off(std::int64_t tokens) {
    auto error = fake_error(0, "");
    error.message = "the reply was cut off 6 times in a row: connection reset";
    error.output_started = true;
    error.likely.out = tokens;
    return std::unexpected(std::move(error));
}

// Calls `then` on each notice.
class OnNotice final : public Observer {
public:
    std::vector<std::string> notices{};
    std::function<void(std::string_view)> then{};

    void on_notice(std::string_view text) override {
        notices.emplace_back(text);
        if (then) {
            then(text);
        }
    }
};

struct AfterCuts {
    TurnEnd end;
    std::vector<Recorded> requests;
    std::string notices;
    std::size_t unread = 0;
};

// One run on `replies`; `then`, on each notice, has the agent and its inbox.
AfterCuts after_cuts(std::vector<FakeProvider::Reply> replies,
                     std::array<std::chrono::milliseconds, 3> waits,
                     std::function<void(Agent&, Mailbox&)> then = {},
                     std::vector<std::string> models = {"model-a", "model-b"}) {
    Rig rig;
    OnNotice observer;
    for (auto& reply : replies) {
        rig.provider.push(std::move(reply));
    }
    auto box = std::make_shared<Mailbox>();
    auto spec = rig.spec();
    spec.models = std::move(models);
    spec.cut_waits = waits;
    AfterCuts out;
    out.end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, OnNotice& seen, AgentSpec s, auto inbox, auto told)
                   -> asio::awaitable<TurnEnd> {
            auto services = r.services(inbox);
            Agent agent(ex2,
                        std::move(s),
                        Services{services.model,
                                 services.tools,
                                 seen,
                                 services.cwd,
                                 services.scratch_dir,
                                 services.inbox,
                                 services.commands,
                                 nullptr,
                                 nullptr});
            seen.then = [&](std::string_view text) {
                if (told && text.contains("asking again in")) {
                    told(agent, *inbox);
                }
            };
            auto end = co_await agent.run("write the parser");
            seen.then = {};
            co_return end;
        }(ex, rig, observer, std::move(spec), box, std::move(then));
    });
    out.requests = rig.provider.requests();
    for (const auto& notice : observer.notices) {
        out.notices += notice + "\n";
    }
    out.unread = box->count();
    return out;
}

constexpr std::array<std::chrono::milliseconds, 3> kNoWait{};
constexpr std::array<std::chrono::milliseconds, 3> kLongWait{
    std::chrono::hours{1}, std::chrono::hours{1}, std::chrono::hours{1}};

} // namespace

TEST_CASE("loop: long replies that are cut off again and again: shorter ones are asked for",
          "[agent][loop]") {
    // Failure first: the sixth cut in a row ended the run, with a way on that was never tried.
    const auto out = after_cuts({cut_off(9000), say("done")}, kLongWait);
    CHECK(out.end.status == TurnEnd::Status::end_turn);
    CHECK(out.end.text == "done");
    REQUIRE(out.requests.size() == 2);
    CHECK(out.requests[0].max_tokens == 32000);
    CHECK(out.requests[1].max_tokens == 4500);
    CHECK(out.requests[1].model == "model-a");
    CHECK(last_text(out.requests[1]).contains("Keep each reply short from here on"));
    CHECK(out.notices.contains("asking for shorter replies"));
}

TEST_CASE("loop: replies cut off as they begin are no matter of length: the next model is asked",
          "[agent][loop]") {
    const auto out = after_cuts({cut_off(20), say("done")}, kLongWait);
    CHECK(out.end.text == "done");
    REQUIRE(out.requests.size() == 2);
    CHECK(out.requests[1].model == "model-b");
    CHECK(out.requests[1].max_tokens == 32000);
    CHECK_FALSE(last_text(out.requests[1]).contains("cut off"));
    CHECK(out.notices.contains("▶ failover: model-a → model-b (the reply was cut off 6 times"));
}

TEST_CASE("loop: when nothing helps against cut replies, the end says what was tried",
          "[agent][loop]") {
    std::vector<FakeProvider::Reply> all;
    for (int i = 0; i < 20; ++i) {
        all.push_back(cut_off(9000));
    }
    const auto out = after_cuts(std::move(all), kNoWait);
    CHECK(out.requests.size() == 6); // as it was, shorter, the other model, three waits: bounded
    CHECK(out.end.status == TurnEnd::Status::failed);
    CHECK(out.end.cause == Failure::Cause::provider);
    INFO(out.end.text);
    CHECK(out.end.text.contains("cut off 6 times in a row: connection reset"));
    CHECK(out.end.text.contains("also for shorter replies"));
    CHECK(out.end.text.contains("`lol -c` goes on from here"));
}

TEST_CASE("loop: a complete reply between cuts: the waits count again", "[agent][loop]") {
    std::vector<FakeProvider::Reply> replies;
    for (int round = 0; round < 2; ++round) {
        for (int i = 0; i < 3; ++i) {
            replies.push_back(cut_off(20));
        }
        replies.emplace_back(calls({call(std::format("c{}", round), "none", {{"n", round}})}));
    }
    replies.emplace_back(say("done"));
    const auto out = after_cuts(std::move(replies), kNoWait, {}, {"model-a"});
    CHECK(out.end.text == "done");
}

TEST_CASE("loop: a line typed while it waits after cut replies is asked with at once",
          "[agent][loop]") {
    const auto out =
        after_cuts({cut_off(20), say("done")},
                   kLongWait,
                   [](Agent&, Mailbox& box) { box.post(Mail{"user", "the proxy is back"}); },
                   {"model-a"});
    CHECK(out.end.text == "done");
    REQUIRE(out.requests.size() == 2);
    CHECK(last_text(out.requests[1]).contains("✉ from user: the proxy is back"));
    CHECK(out.unread == 0);
}

TEST_CASE("loop: an Esc ends the wait after cut replies", "[agent][loop]") {
    const auto out = after_cuts(
        {cut_off(20)}, kLongWait, [](Agent& agent, Mailbox&) { agent.cancel(); }, {"model-a"});
    CHECK(out.end.status == TurnEnd::Status::cancelled);
    CHECK(out.requests.size() == 1);
}

namespace {

// Streams half an answer, then hangs until the Esc that `streamed` brings.
class HalfAnswer final : public Model {
public:
    std::function<void()> streamed{};

    asio::awaitable<std::expected<Message, lol::provider::Error>>
    stream(const lol::provider::Request&, lol::provider::EventSink& sink) override {
        sink.on_event(lol::provider::TextDelta{"void"});
        sink.on_restart(); // that reply was cut off, and asked again
        sink.on_event(lol::provider::TextDelta{"Chapter one. "});
        sink.on_event(lol::provider::TextDelta{"It was"});
        streamed();
        asio::steady_timer never(co_await asio::this_coro::executor, std::chrono::hours{1});
        co_await never.async_wait(asio::use_awaitable);
        co_return say("never");
    }
};

} // namespace

namespace {

asio::awaitable<bool> yes_or_no(bool answer) {
    co_return answer;
}

// A git that hangs, and an Esc right after it was asked.
asio::awaitable<bool> hangs(Agent*& asking, bool& to_its_end) {
    const auto strand = co_await asio::this_coro::executor;
    asio::post(strand, [&asking] { asking->cancel(); });
    asio::steady_timer git(strand, std::chrono::seconds(2));
    co_await git.async_wait(asio::use_awaitable);
    to_its_end = true;
    co_return false;
}

} // namespace

TEST_CASE("loop: proven and not committed is said once, and never of a part", "[agent][loop]") {
    // Seen in 32 runs: $0.76 of $2.44 went by between the last proof and the commit.
    Rig rig;
    rig.tools.add("edit", [](const auto& c, const auto&) { return ok(c, "ok: 1 edits"); });
    rig.tools.add("todo", [](const auto& c, const auto&) { return ok(c, "ok"); });
    int asked = 0;
    rig.tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)"); });
    const auto edit = [&asked] {
        return call(std::format("e{}", ++asked), "edit", {{"path", "a.cpp"}, {"n", asked}});
    };
    const auto look = [&asked] {
        const auto n = ++asked;
        return call(std::format("b{}", n), "bash", {{"command", std::format("look {}", n)}});
    };
    const auto list = [&asked](int open) {
        boost::json::array items{boost::json::object{{"text", "part 1"}, {"status", "done"}}};
        for (int i = 0; i < open; ++i) {
            items.push_back(boost::json::object{{"text", std::format("part {}", i + 2)},
                                                {"status", i == 0 ? "in_progress" : "pending"}});
        }
        return call(std::format("l{}", ++asked), "todo", {{"items", std::move(items)}});
    };
    std::vector<std::vector<lol::provider::ToolCall>> steps;
    const auto looks = [&](int n) {
        for (int i = 0; i < n; ++i) {
            steps.push_back({look()});
        }
    };
    bool holds = true;               // what the app says of the checks and the commit
    std::vector<std::size_t> told{}; // before which requests
    const auto inbox = std::make_shared<Mailbox>();
    std::shared_ptr<void> agent_at_work;
    SECTION("item 1 of 5 is proven: the run is not finished, and nothing is said") {
        steps = {{edit()}, {list(4)}};
        looks(8);
    }
    SECTION("all of it is proven: once") {
        steps = {{edit()}, {list(1)}}; // the one that is open is the commit
        looks(8);
        told = {5}; // the edit, then four steps without one
    }
    SECTION("a list from before the first edit is a plan, not where the work stands") {
        steps = {{list(4)}, {edit()}};
        looks(8);
        told = {6};
    }
    SECTION("changed and proven again: once more") {
        steps = {{edit()}};
        looks(5);
        steps.push_back({edit()});
        looks(5);
        told = {5, 11};
    }
    SECTION("an agent is still at work") {
        agent_at_work = Mailbox::expect(inbox);
        steps = {{edit()}};
        looks(8);
    }
    SECTION("the checks fail, or a commit holds it") {
        holds = false;
        steps = {{edit()}};
        looks(8);
    }
    std::size_t at = 0;
    rig.provider.respond([&](const auto&) {
        if (at < steps.size()) {
            return FakeProvider::Reply(calls(steps[at++]));
        }
        agent_at_work.reset(); // nothing more to wait for
        return FakeProvider::Reply(say("done"));
    });
    run_async([&](auto ex) {
        return [](auto ex2,
                  Rig& r,
                  std::shared_ptr<Mailbox> box,
                  bool& proven) -> asio::awaitable<void> {
            auto services = r.services();
            services.inbox = box;
            services.proven = [&proven] { return yes_or_no(proven); };
            Agent agent(ex2, r.spec(), services);
            (void)co_await agent.run("build all five");
        }(ex, rig, inbox, holds);
    });
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() > steps.size());
    std::vector<std::size_t> found;
    for (std::size_t i = 0; i < reqs.size(); ++i) {
        if (last_text(reqs[i]).contains("no commit holds the work yet")) {
            found.push_back(i);
        }
    }
    CHECK(found == told);
}

TEST_CASE("loop: whether the work is proven is asked again only once a command passed",
          "[agent][loop]") {
    // Failure first: with a red check, git was asked at every quiet step, eight processes a time,
    // for an answer that no red result can change.
    Rig rig;
    rig.tools.add("edit", [](const auto& c, const auto&) { return ok(c, "ok: 1 edits"); });
    rig.tools.add("bash", [n = 0](const auto& c, const auto&) mutable {
        const bool lint = string_arg(c, "command") == "make lint";
        return ok(c, std::format("exit={} (1 ms)\nrun {}", lint ? 2 : 0, ++n));
    });
    int step = 0;
    const int passes = GENERATE(0, 1);
    rig.provider.respond([&](const auto&) -> FakeProvider::Reply {
        const auto id = std::format("c{}", ++step);
        if (step == 1) {
            return calls({call(id, "edit", {{"path", "a.cpp"}})});
        }
        if (step > 20) {
            return say("done");
        }
        const bool pass = passes == 1 && step == 12;
        return calls({call(id, "bash", {{"command", pass ? "make test" : "make lint"}})});
    });
    int asked = 0;
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, int& n) -> asio::awaitable<void> {
            auto services = r.services();
            services.proven = [&n] {
                ++n;
                return yes_or_no(false);
            };
            Agent agent(ex2, r.spec(), services);
            (void)co_await agent.run("fix the lint");
        }(ex, rig, asked);
    });
    CHECK(asked == 1 + passes);
}

TEST_CASE("loop: an Esc ends the question whether the work is proven", "[agent][loop]") {
    Rig rig;
    rig.tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)"); });
    rig.provider.respond([n = 0](const auto&) mutable {
        ++n;
        return FakeProvider::Reply(
            calls({call(std::format("b{}", n), "bash", {{"command", std::format("look {}", n)}})}));
    });
    bool to_its_end = false;
    const auto status = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, bool& whole) -> asio::awaitable<TurnEnd::Status> {
            Agent* asking = nullptr;
            auto services = r.services();
            services.proven = [&asking, &whole] { return hangs(asking, whole); };
            Agent agent(ex2, r.spec(), services);
            asking = &agent;
            const auto end = co_await agent.run("go");
            co_return end.status;
        }(ex, rig, to_its_end);
    });
    CHECK(status == TurnEnd::Status::cancelled);
    CHECK_FALSE(to_its_end);
}

TEST_CASE("loop: near a cap the agent is told once to land what is proven", "[agent][loop]") {
    // Seen: a feature built and green for $0.065, the other $0.70 of --max-cost spent on proving it
    // once more, and nothing committed when the run was cut off.
    Rig rig;
    AgentSpec spec = rig.spec();
    std::optional<Services::Cap> cap;
    double step = 0;
    std::optional<std::size_t> told; // before which request
    SECTION("a fifth of --max-cost is left") {
        cap = {.of = 1, .left = 0.5};
        step = 0.0625;
        told = 5; // at 0.1875
    }
    SECTION("earlier, when three more steps like the last would not fit") {
        cap = {.of = 1, .left = 1};
        step = 0.125;
        told = 5; // at 0.375
    }
    SECTION("--max-turns") {
        spec.max_turns = 10;
        told = 7; // three are left
    }
    SECTION("no cap") {
    }
    SECTION("a worker is main's to stop") {
        spec.role = "worker";
        cap = {.of = 1, .left = 0.5};
        step = 0.0625;
    }
    std::size_t asked = 0;
    rig.provider.respond([&](const auto&) {
        if (cap) {
            cap->left -= step;
        }
        ++asked;
        return FakeProvider::Reply(
            asked < 8 ? calls({call(std::format("b{}", asked),
                                    "bash",
                                    {{"command", std::format("make t{}", asked)}})})
                      : say("done"));
    });
    rig.tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)"); });
    run_async([&](auto ex) {
        return [](auto ex2,
                  Rig& r,
                  AgentSpec s,
                  std::optional<Services::Cap>& now) -> asio::awaitable<void> {
            auto services = r.services();
            services.cap = [&now] { return now; };
            Agent agent(ex2, std::move(s), services);
            (void)co_await agent.run("build it");
        }(ex, rig, spec, cap);
    });
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 8);
    const auto notes = [](const auto& req) {
        return all_text(req.messages).contains("Commit what is proven (");
    };
    const auto first = std::ranges::find_if(reqs, notes);
    CHECK((first == reqs.end()
               ? std::nullopt
               : std::optional(static_cast<std::size_t>(first - reqs.begin()))) == told);
    const auto all = all_text(reqs.back().messages);
    const auto at = all.find("Commit what is proven (");
    CHECK((at == all.npos || all.find("Commit what is proven (", at + 1) == all.npos)); // once
    // Seen: half a conversion committed to main, "unverified" by the agent's own words.
    CHECK((at == all.npos || all.find("the rest stays uncommitted", at) != all.npos));
}

TEST_CASE("loop: a reply that was whole when the Esc came is counted", "[agent][loop]") {
    Rig rig;
    std::function<void()> esc;
    rig.provider.respond([&esc](const auto&) {
        esc();
        return FakeProvider::Reply(say("The work is done.")); // 10 tokens, as each of its replies
    });
    const auto out = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::function<void()>& stop) -> asio::awaitable<std::int64_t> {
            Agent agent(ex2, r.spec(), r.services());
            stop = [&agent] { agent.cancel(); };
            const auto end = co_await agent.run("go");
            CHECK(end.status == TurnEnd::Status::cancelled);
            co_return agent.usage().out;
        }(ex, rig, esc);
    });
    CHECK(out == 10); // failure first: 0, of a reply the vendor bills
}

TEST_CASE("loop: what the user read of a stopped reply is in the history of the next run",
          "[agent][loop]") {
    Rig rig;
    HalfAnswer half;
    const auto history = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, HalfAnswer& model) -> asio::awaitable<Messages> {
            auto services = r.services();
            Agent agent(ex2,
                        r.spec(),
                        Services{model,
                                 services.tools,
                                 services.observer,
                                 services.cwd,
                                 services.scratch_dir,
                                 services.inbox,
                                 services.commands,
                                 nullptr,
                                 nullptr});
            model.streamed = [&agent] { agent.cancel(); };
            const auto end = co_await agent.run("write an essay");
            CHECK(end.status == TurnEnd::Status::cancelled);
            co_return agent.history();
        }(ex, rig, half);
    });
    // Failure first: "finish the essay from where it stopped" was answered with "what essay?".
    REQUIRE(history.size() == 2);
    CHECK(history[1].role == lol::provider::Role::assistant);
    CHECK(text_of(history[1]) == "Chapter one. It was");
    CHECK(history[1].stop == lol::provider::StopReason::max_tokens); // no whole answer
}

TEST_CASE("loop: thinking that is not bound to its prefix outlives new tools and a resume",
          "[agent][loop]") {
    auto thought = say("first");
    thought.parts.insert(thought.parts.begin(), lol::provider::Thinking{"plain reasoning", ""});
    Rig rig;
    rig.provider.push(say("second"));
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Message before) -> asio::awaitable<void> {
            Agent agent(ex2, r.spec(), r.services());
            Messages history{user_message("one"), std::move(before)};
            const bool restored = agent.restore(std::move(history)).has_value();
            CHECK(restored);
            (void)co_await agent.run("two");
        }(ex, rig, thought);
    });
    // Failure first: a resumed run of any vendor's lost its train of thought.
    CHECK(any_thinking(rig.provider.requests().at(0).messages));
}
