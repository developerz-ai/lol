// `batch` (contracts § 3): several calls in one, opened by the loop into calls that run exactly as
// if the model had sent them side by side.
#include "lol/agent/batch.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/loop.hpp"
#include "lol/agent/ownership.hpp"
#include "lol/agent/toolset.hpp"

#include "support/agent_fakes.hpp"

#include <boost/asio/detached.hpp>
#include <boost/asio/steady_timer.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <string>
#include <vector>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
using namespace std::chrono_literals;
namespace json = boost::json;

json::object inner(std::string tool, json::object args) {
    return json::object{{"tool", std::move(tool)}, {"args", std::move(args)}};
}

lol::provider::ToolCall batch(std::string id, json::array calls) {
    return call(std::move(id), "batch", {{"calls", std::move(calls)}});
}

// The agent has the batch tool: the loop opens a batch only then. Its own body never runs.
void offer_batch(FakeTools& tools) {
    tools.add("batch", [](const auto& c, const auto&) {
        return lol::provider::ToolResult{c.id, "the loop should have opened this batch", true};
    });
}

struct Rig {
    FakeProvider provider;
    FakeTools tools;
    RecordingObserver observer;
    TempDir dir;
    CommandLog commands;

    Rig() { offer_batch(tools); }

    Services services(Toolbox* toolbox = nullptr) {
        return Services{provider,
                        toolbox != nullptr ? *toolbox : tools,
                        observer,
                        dir.path(),
                        dir.path() / "tmp/lol",
                        nullptr,
                        &commands,
                        nullptr,
                        nullptr};
    }

    static AgentSpec spec() {
        AgentSpec s;
        s.name = "main";
        s.models = {"model-a", "model-b"};
        s.system = "system";
        return s;
    }

    // Runs one request with the scripted replies; the agent's history after it.
    Messages run(Toolbox* toolbox = nullptr) {
        Messages history;
        run_async([&](auto ex) {
            return [](auto ex2, Rig& r, Toolbox* t, Messages& h) -> asio::awaitable<TurnEnd> {
                Agent agent(ex2, spec(), r.services(t));
                auto e = co_await agent.run("go");
                h = agent.history();
                co_return e;
            }(ex, *this, toolbox, history);
        });
        return history;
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

// An edit that checks the claim as the real tool's may_write does: ownership is the tool's.
void add_owned_edit(FakeTools& tools,
                    Ownership& own,
                    const std::filesystem::path& root,
                    int& edits) {
    tools.add("edit", [&own, root, &edits](const auto& c, const auto& ctx) {
        const auto path = std::string(c.args.at("path").as_string());
        if (auto ok = own.check_write(std::string(ctx.agent), root / path); !ok) {
            return lol::provider::ToolResult{c.id, ok.error(), true};
        }
        ++edits;
        return lol::agent::test::ok(c, "ok");
    });
}

void add_reads(FakeTools& tools) {
    tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: line"); }, true, 30ms);
    tools.add("grep", [](const auto& c, const auto&) { return ok(c, "a.txt:1:line"); }, true, 30ms);
    tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)\nclean"); });
}

} // namespace

TEST_CASE("batch: a batch that cannot open says why, and none of its calls run", "[agent]") {
    auto empty = open_batch(batch("b", {}));
    REQUIRE_FALSE(empty);
    CHECK(empty.error().contains("no calls"));

    json::array eleven;
    for (int i = 0; i < 11; ++i) {
        eleven.push_back(inner("read", {{"path", "a"}}));
    }
    auto many = open_batch(batch("b", eleven));
    REQUIRE_FALSE(many);
    CHECK(many.error().contains("at most 10"));

    auto nested = open_batch(
        batch("b", {inner("read", {{"path", "a"}}), inner("Batch", {{"calls", json::array{}}})}));
    REQUIRE_FALSE(nested);
    CHECK(nested.error().contains("call 2 is a batch"));

    auto nameless = open_batch(batch("b", {json::object{{"args", json::object{}}}}));
    REQUIRE_FALSE(nameless);
    CHECK(nameless.error().contains("call 1 names no tool"));

    auto bad_args =
        open_batch(batch("b", {json::object{{"tool", "read"}, {"args", json::array{1}}}}));
    REQUIRE_FALSE(bad_args);
    CHECK(bad_args.error().contains("no object"));

    auto unparsed = open_batch(
        lol::provider::ToolCall{.id = "b", .name = "batch", .args = {}, .raw_args = "{not json"});
    REQUIRE_FALSE(unparsed);
    CHECK(unparsed.error().contains("no JSON object"));
}

TEST_CASE("batch: calls open in order with their own ids, however the model spelled them",
          "[agent]") {
    // A stringified list, a stringified item, `parameters` for args, and args left out.
    const json::array items{json::object{{"tool", "read"}, {"parameters", {{"path", "a"}}}},
                            R"({"name":"grep","arguments":"{\"pattern\":\"x\"}"})",
                            json::object{{"tool", "glob"}, {"args", nullptr}}};
    auto opened = open_batch(call("b7", "batch", {{"calls", json::serialize(json::value(items))}}));
    REQUIRE(opened);
    REQUIRE(opened->size() == 3);
    // The whole argument object sent as a string that holds a JSON string.
    const auto twice =
        json::serialize(json::value(json::serialize(json::value(json::object{{"calls", items}}))));
    auto again = open_batch(
        lol::provider::ToolCall{.id = "b8", .name = "batch", .args = {}, .raw_args = twice});
    REQUIRE(again);
    CHECK(again->size() == 3);
    CHECK((*opened)[0].id == "b7#1");
    CHECK((*opened)[0].name == "read");
    CHECK((*opened)[0].args.at("path") == "a");
    CHECK((*opened)[1].name == "grep");
    CHECK((*opened)[1].args.at("pattern") == "x"); // parsed here: the loop's guards read it
    CHECK((*opened)[1].raw_args.empty());
    CHECK((*opened)[2].name == "glob");
    CHECK((*opened)[2].args.empty());
}

TEST_CASE("batch: calls as GPT models spell them open like any other", "[agent]") {
    const auto spaced = open_batch(batch("b", {inner("functions.read", {{"path", "a"}})}));
    REQUIRE(spaced);
    CHECK((*spaced)[0].name == "read");

    CHECK(is_batch("multi_tool_use.parallel"));
    const auto parallel = open_batch(
        call("m",
             "multi_tool_use.parallel",
             {{"tool_uses",
               json::array{json::object{{"recipient_name", "functions.grep"},
                                        {"parameters", json::object{{"pattern", "x"}}}}}}}));
    REQUIRE(parallel);
    REQUIRE(parallel->size() == 1);
    CHECK((*parallel)[0].name == "grep");
    CHECK((*parallel)[0].args.at("pattern").as_string() == "x");
}

TEST_CASE("batch: read, grep and bash in one call run as one step, reads side by side",
          "[agent][loop]") {
    Rig rig;
    add_reads(rig.tools);
    rig.provider.push(calls({batch("b1",
                                   {inner("read", {{"path", "a.txt"}}),
                                    inner("grep", {{"pattern", "line"}}),
                                    inner("bash", {{"command", "git status"}})})}));
    rig.provider.push(say("done"));
    const auto history = rig.run();

    CHECK(rig.provider.requests().size() == 2); // one round trip for all three
    CHECK(rig.tools.max_in_flight() == 2);
    REQUIRE(rig.tools.log().size() == 3);
    CHECK(rig.tools.log()[2].starts_with("main:bash:"));
    const auto res = results_of(history[2]);
    REQUIRE(res.size() == 1); // one result per call the model sent
    CHECK(res[0]->call_id == "b1");
    CHECK_FALSE(res[0]->is_error);
    CHECK(res[0]->content ==
          "[1 read]\n1: line\n\n[2 grep]\na.txt:1:line\n\n[3 bash]\nexit=0 (1 ms)\nclean");
    // The user and the judge see every call, as if it had come alone.
    CHECK(rig.observer.saw("tool main read"));
    CHECK(rig.observer.saw("tool main grep"));
    CHECK(rig.observer.saw("tool main bash"));
    CHECK_FALSE(rig.observer.saw("tool main batch"));
    const auto recorded = rig.commands.last(10);
    REQUIRE(recorded.size() == 3);
    CHECK(recorded[2].command == "git status");
}

TEST_CASE("batch: a failed edit skips the batch's later calls, and nothing outside it",
          "[agent][loop]") {
    Rig rig;
    add_reads(rig.tools);
    rig.tools.add("edit", [](const auto& c, const auto&) {
        return lol::provider::ToolResult{c.id, "no match for old text in a.txt", true};
    });
    rig.provider.push(calls({batch("b1",
                                   {inner("read", {{"path", "a.txt"}}),
                                    inner("edit", {{"path", "a.txt"}}),
                                    inner("bash", {{"command", "make test"}}),
                                    inner("read", {{"path", "b.txt"}})}),
                             call("r9", "read", {{"path", "c.txt"}})}));
    rig.provider.push(say("done"));
    const auto history = rig.run();

    const auto log = rig.tools.log();
    REQUIRE(log.size() == 3); // read, edit, and the read outside the batch
    CHECK(log[2].contains("c.txt"));
    const auto res = results_of(history[2]);
    REQUIRE(res.size() == 2);
    CHECK_FALSE(res[0]->is_error); // the first read worked
    CHECK(res[0]->content.contains("[2 edit · error]\nno match"));
    CHECK(res[0]->content.contains("[3 bash · skipped]\nskipped: call 2 of this batch failed"));
    CHECK(res[0]->content.contains("[4 read · skipped]"));
    CHECK(res[1]->call_id == "r9");
}

TEST_CASE("batch: a failed edit under a name the executor repairs stops the batch too",
          "[agent][loop]") {
    Rig rig;
    add_reads(rig.tools);
    rig.tools.add("edit", [](const auto& c, const auto&) {
        return lol::provider::ToolResult{c.id, "no match for old text in a.txt", true};
    });
    rig.tools.alias("str_replace", "edit");
    rig.provider.push(calls({batch(
        "b1",
        {inner("str_replace", {{"path", "a.txt"}}), inner("bash", {{"command", "make test"}})})}));
    rig.provider.push(say("done"));
    const auto history = rig.run();

    REQUIRE(rig.tools.log().size() == 1); // the bash after it never ran
    const auto res = results_of(history[2]);
    REQUIRE(res.size() == 1);
    CHECK(res[0]->content.contains("[2 bash · skipped]\nskipped: call 1 of this batch failed"));
}

TEST_CASE("batch: a command that fails does not stop the batch", "[agent][loop]") {
    Rig rig;
    rig.tools.add("bash", [](const auto& c, const auto&) {
        return lol::provider::ToolResult{c.id, "could not start: no such file", true};
    });
    rig.provider.push(calls(
        {batch("b1", {inner("bash", {{"command", "./x"}}), inner("bash", {{"command", "./y"}})})}));
    rig.provider.push(say("done"));
    const auto history = rig.run();

    CHECK(rig.tools.log().size() == 2);
    const auto res = results_of(history[2]);
    REQUIRE(res.size() == 1);
    CHECK(res[0]->is_error); // every call in it failed
}

TEST_CASE("batch: a refused edit inside a batch is refused as it is alone", "[agent][loop]") {
    Rig rig;
    Ownership own(rig.dir.path());
    REQUIRE(own.claim("worker:src/net", {"src/net/**"}));
    int edits = 0;
    add_owned_edit(rig.tools, own, rig.dir.path(), edits);
    rig.provider.push(calls({batch("b1", {inner("edit", {{"path", "src/net/a.cpp"}})})}));
    rig.provider.push(say("done"));
    const auto history = rig.run();

    CHECK(edits == 0);
    const auto res = results_of(history[2]);
    REQUIRE(res.size() == 1);
    CHECK(res[0]->content.starts_with(
        "[1 edit · error]\nsrc/net/a.cpp is owned by worker:src/net, report the collision "
        "instead"));
}

TEST_CASE("batch: a tool the agent lacks is refused inside a batch too", "[agent][loop]") {
    Rig rig;
    add_reads(rig.tools);
    ToolSet set(rig.tools, {});
    set.deny({"bash"});
    rig.provider.push(calls({batch(
        "b1", {inner("bash", {{"command", "rm -rf x"}}), inner("read", {{"path", "a.txt"}})})}));
    rig.provider.push(say("done"));
    const auto history = rig.run(&set);

    REQUIRE(rig.tools.log().size() == 1);
    CHECK(rig.tools.log()[0].starts_with("main:read:"));
    const auto res = results_of(history[2]);
    REQUIRE(res.size() == 1);
    CHECK(res[0]->content.starts_with("[1 bash · error]\ntool bash is not available"));
}

TEST_CASE("batch: the loop guard counts each call inside a batch", "[agent][loop]") {
    Rig rig;
    add_reads(rig.tools);
    json::array same;
    for (int i = 0; i < 8; ++i) {
        same.push_back(inner("bash", {{"command", "make"}}));
    }
    rig.provider.push(calls({batch("b1", same)}));
    rig.provider.push(say("done"));
    const auto history = rig.run();

    CHECK(rig.tools.log().size() == 7); // the 8th identical call is refused
    const auto res = results_of(history[2]);
    REQUIRE(res.size() == 1);
    CHECK(res[0]->content.contains("[8 bash · error]\nrefused: this exact bash call has run 8"));
}

TEST_CASE("batch: one that cannot open is a malformed call, and nothing runs", "[agent][loop]") {
    Rig rig;
    add_reads(rig.tools);
    rig.provider.push(calls({batch("b1", {})}));
    rig.provider.push(say("done"));
    const auto history = rig.run();

    CHECK(rig.tools.log().empty());
    const auto res = results_of(history[2]);
    REQUIRE(res.size() == 1);
    CHECK(res[0]->call_id == "b1");
    CHECK(res[0]->is_error);
    CHECK(res[0]->content.starts_with("batch: no calls"));
}

TEST_CASE("batch: arguments sent as a JSON string reach the guards as arguments", "[agent][loop]") {
    Rig rig;
    add_reads(rig.tools);
    Ownership own(rig.dir.path());
    REQUIRE(own.claim("worker:src/net", {"src/net/**"}));
    int edits = 0;
    add_owned_edit(rig.tools, own, rig.dir.path(), edits);
    json::array reads;
    for (int i = 0; i < 9; ++i) { // nine different reads are no loop
        reads.push_back(
            json::object{{"tool", "read"}, {"args", std::format(R"({{"path":"f{}.txt"}})", i)}});
    }
    rig.provider.push(calls({batch("b1", reads)}));
    rig.provider.push(calls(
        {batch("b2", {json::object{{"tool", "edit"}, {"args", R"({"path":"src/net/a.cpp"})"}}})}));
    rig.provider.push(say("done"));
    const auto history = rig.run();

    CHECK(rig.tools.log().size() == 10); // nine reads, and the edit that refused
    CHECK(edits == 0);
    REQUIRE(history.size() == 6);
    const auto first = results_of(history[2]);
    REQUIRE(first.size() == 1);
    CHECK_FALSE(first[0]->content.contains("refused"));
    const auto second = results_of(history[4]);
    REQUIRE(second.size() == 1);
    CHECK(second[0]->content.contains("owned by worker:src/net"));
}

TEST_CASE("batch: an agent without the batch tool opens none", "[agent][loop]") {
    FakeTools bare;
    add_reads(bare);
    Rig rig;
    rig.provider.push(calls({batch("b1", {inner("read", {{"path", "a.txt"}})})}));
    rig.provider.push(say("done"));
    const auto history = rig.run(&bare);

    CHECK(bare.log().empty());
    const auto res = results_of(history[2]);
    REQUIRE(res.size() == 1);
    CHECK(res[0]->content == "unknown tool batch");
}

namespace {

// Presses Esc once a tool has started; stops without pressing when the run ends first, so a
// run that never dispatched a tool fails the test instead of keeping the poll alive.
struct EscGate {
    bool run_over = false;
    bool pressed = false;
};

asio::awaitable<void> esc_once_a_tool_runs(Rig& rig, Agent& agent, EscGate& gate) {
    asio::steady_timer tick(co_await asio::this_coro::executor);
    while (rig.tools.log().empty()) {
        if (gate.run_over) {
            co_return;
        }
        tick.expires_after(1ms);
        co_await tick.async_wait(asio::use_awaitable);
    }
    if (!gate.run_over) {
        gate.pressed = true;
        agent.cancel();
    }
}

} // namespace

TEST_CASE("batch: Esc during a batch still answers it once", "[agent][loop]") {
    Rig rig;
    rig.tools.add(
        "bash", [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)"); }, false, 2000ms);
    rig.provider.push(calls(
        {batch("b1", {inner("bash", {{"command", "sleep"}}), inner("bash", {{"command", "x"}})})}));
    Messages history;
    EscGate gate;
    auto end = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Messages& h, EscGate& g) -> asio::awaitable<TurnEnd> {
            Agent agent(ex2, Rig::spec(), r.services());
            // Esc once the batch's first command runs, not after a fixed time: under load
            // a 20 ms timer fired before the batch started, and the run had nothing to answer.
            asio::co_spawn(ex2, esc_once_a_tool_runs(r, agent, g), asio::detached);
            auto e = co_await agent.run("run");
            g.run_over = true;
            h = agent.history();
            co_return e;
        }(ex, rig, history, gate);
    });
    REQUIRE(gate.pressed); // a tool started, and the Esc came while the batch ran
    CHECK(end.status == TurnEnd::Status::cancelled);
    REQUIRE(history.size() == 3);
    const auto res = results_of(history[2]);
    REQUIRE(res.size() == 1);
    CHECK(res[0]->call_id == "b1");
    CHECK(res[0]->content.contains("[2 bash · error]\ncancelled by the user (Esc)"));
}

namespace {

// Pictures, one per read: what a model that can see them gets behind the result.
class PictureTools final : public Toolbox {
public:
    std::size_t more = 0; // of one call, behind its first

    std::vector<lol::provider::ToolDef> defs() const override {
        return {{"read", "read", json::object{{"type", "object"}}},
                {"batch", "batch", json::object{{"type", "object"}}}};
    }

    bool parallel_safe(const lol::provider::ToolCall& /*call*/) const override { return true; }

    asio::awaitable<CallOutcome> call(const lol::provider::ToolCall& c,
                                      const CallContext& /*ctx*/) override {
        CallOutcome out{.result = lol::provider::ToolResult{c.id, "picture " + c.id, false},
                        .malformed = false,
                        .image = lol::provider::Image{.media_type = "image/png", .base64 = c.id}};
        for (std::size_t i = 0; i < more; ++i) {
            out.more_images.push_back(
                {.media_type = "image/png", .base64 = std::format("{}+{}", c.id, i + 1)});
        }
        co_return out;
    }
};

std::vector<std::string> pictures_in(const Message& message) {
    std::vector<std::string> out;
    for (const auto& part : message.parts) {
        if (const auto* image = std::get_if<lol::provider::Image>(&part)) {
            out.push_back(image->base64);
        }
    }
    return out;
}

} // namespace

TEST_CASE("batch: pictures follow the batch's one result, in call order", "[agent][loop]") {
    PictureTools pictures;
    Rig rig;
    rig.provider.push(calls(
        {batch("b1", {inner("read", {{"path", "a.png"}}), inner("read", {{"path", "b.png"}})})}));
    rig.provider.push(say("done"));
    const auto history = rig.run(&pictures);

    const auto& parts = history[2].parts;
    REQUIRE(parts.size() == 3);
    const auto* result = std::get_if<lol::provider::ToolResult>(parts.data());
    REQUIRE(result != nullptr);
    CHECK(result->content == "[1 read]\npicture b1#1\n\n[2 read]\npicture b1#2");
    const auto* first = std::get_if<lol::provider::Image>(&parts[1]);
    const auto* second = std::get_if<lol::provider::Image>(&parts[2]);
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    CHECK(first->base64 == "b1#1");
    CHECK(second->base64 == "b1#2");
}

TEST_CASE("loop: a call that shows several pictures has all of them right behind its result",
          "[agent][loop]") {
    // Failure first: `web {look}` of two pages could hand over one picture only.
    PictureTools pictures;
    pictures.more = 1;
    Rig rig;
    rig.provider.push(
        calls({call("r1", "read", {{"path", "a.png"}}), call("r2", "read", {{"path", "b.png"}})}));
    rig.provider.push(calls(
        {batch("b1", {inner("read", {{"path", "c.png"}}), inner("read", {{"path", "d.png"}})})}));
    rig.provider.push(say("done"));
    const auto history = rig.run(&pictures);

    REQUIRE(history[2].parts.size() == 6);
    CHECK(std::holds_alternative<lol::provider::ToolResult>(history[2].parts[3])); // of r2
    CHECK(pictures_in(history[2]) == std::vector<std::string>{"r1", "r1+1", "r2", "r2+1"});
    CHECK(pictures_in(history[4]) == std::vector<std::string>{"b1#1", "b1#1+1", "b1#2", "b1#2+1"});
}

TEST_CASE("batch: a label keeps at most 64 bytes of a call's name", "[agent]") {
    const std::string name(5000, 'x');
    const lol::provider::ToolCall inner_call{
        .id = "b1#1", .name = name, .args = {}, .raw_args = {}};
    std::vector<CallOutcome> outcomes{
        CallOutcome{lol::provider::ToolResult{"b1#1", "unknown tool", true}, true}};
    const std::vector<Ran> ran{Ran::ran};
    const auto closed = close_batch(batch("b1", {}), std::span(&inner_call, 1), outcomes, ran);
    CHECK(closed.result.content == "[1 " + std::string(64, 'x') + " · error]\nunknown tool");
    const Opened opened{.calls = {inner_call}, .batch_of = {0}, .first_of = {0, 1}};
    CHECK(label_bytes(opened) <= 64 + 24);
}

TEST_CASE("batch: a cut label name never splits a character", "[agent]") {
    const auto name = std::string(63, 'x') + "\xc3\xa9"; // é across the 64-byte cut
    const lol::provider::ToolCall inner_call{
        .id = "b1#1", .name = name, .args = {}, .raw_args = {}};
    std::vector<CallOutcome> outcomes{
        CallOutcome{lol::provider::ToolResult{"b1#1", "unknown tool", true}, true}};
    const std::vector<Ran> ran{Ran::ran};
    const auto closed = close_batch(batch("b1", {}), std::span(&inner_call, 1), outcomes, ran);
    CHECK(closed.result.content == "[1 " + std::string(63, 'x') + " · error]\nunknown tool");
}
