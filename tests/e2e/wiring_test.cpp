// What the tools and the loop need from the app, through the real binary: a feature that works in
// its own harness and is never wired up fails here.
#include "lol/store/db.hpp"
#include "lol/store/heavy.hpp"

#include "../support/fake_key.hpp" // shared with the unit tests, as the next one
#include "../support/tools_mcp_fakes.hpp"
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/gate.hpp"
#include "support/held_git.hpp"
#include "support/lol.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"
#include <sys/stat.h>
#include <unistd.h>

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr auto kModel = "claude-e2e-1";
constexpr std::string_view kCompactPrompt = "Summarise this session so an agent";

Say report(std::string_view first) {
    return Say{std::format(
        "{}\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\nNext: nothing.",
        first)};
}

// Answers before the script does; nullopt = the script's turn.
using Before = std::function<std::optional<HttpResponse>(const HttpRequest&)>;

struct Rig {
    ScriptedModel model;
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;

    [[nodiscard]] Captured run(std::vector<std::string> args) const {
        auto result = world.run(repo.root(), std::move(args));
        if (!result) {
            FAIL(result.error());
        }
        return std::move(*result);
    }

    [[nodiscard]] SentToolResult result_of(std::string_view call) const {
        auto sent = sent_tool_result(provider->requests(), call);
        if (!sent) {
            FAIL("no result was sent for " << call);
        }
        return std::move(*sent);
    }

    [[nodiscard]] std::size_t requests_with(std::string_view needle) const {
        std::size_t n = 0;
        for (const auto& r : provider->requests()) {
            n += r.method == "POST" && r.body.contains(needle) ? 1U : 0U;
        }
        return n;
    }

    // What the model is told before it has said anything.
    [[nodiscard]] std::string first_main_request() const {
        for (const auto& q : provider->requests()) {
            if (q.method == "POST" && assistant_turns(q.body) == 0 &&
                q.body.contains(R"("tools":)")) {
                return q.body;
            }
        }
        FAIL("the model was never asked");
        return {};
    }

    void put(std::string_view rel, std::string_view text) const {
        const auto path = repo.root() / rel;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary) << text;
    }
};

Rig rig(std::vector<ScriptedModel::Turn> turns, Before before = {}) {
    ScriptedModel model{kModel};
    model.main(std::move(turns));
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(
        [script = model.responder(), before = std::move(before)](const HttpRequest& r) {
            if (before) {
                if (auto early = before(r)) {
                    return std::move(*early);
                }
            }
            return script(r);
        });
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const auto url = (*provider)->base_url();
    return Rig{.model = std::move(model),
               .provider = std::move(*provider),
               .repo = std::move(*repo),
               .world = LolWorld{url}};
}

HttpResponse error_of(int status, std::string_view type, std::string_view message) {
    return HttpResponse{
        .status = status,
        .content_type = "application/json",
        .body = std::format(
            R"({{"type":"error","error":{{"type":"{}","message":"{}"}}}})", type, message),
        .event_gap = {}};
}

// The model list as OpenRouter writes it: the window, and what the model takes in.
Before listing(std::int64_t window, std::string inputs = R"("text")") {
    return
        [window, inputs = std::move(inputs)](const HttpRequest& r) -> std::optional<HttpResponse> {
            if (r.method != "GET" || !r.target.contains("/models")) {
                return std::nullopt;
            }
            return HttpResponse{
                .status = 200,
                .content_type = "application/json",
                .body = std::format(R"({{"data":[{{"id":"{}","type":"model","context_length":{},)"
                                    R"("architecture":{{"input_modalities":[{}]}}}}]}})",
                                    kModel,
                                    window,
                                    inputs),
                .event_gap = {}};
        };
}

// Makes a reply report `tokens` of input, so the next request is judged by that size.
std::string reporting(std::string sse, std::int64_t tokens) {
    const std::string_view fixed = R"("input_tokens":120)";
    const auto at = sse.find(fixed);
    REQUIRE(at != std::string::npos);
    return sse.replace(at, fixed.size(), std::format(R"("input_tokens":{})", tokens));
}

// The request's max_tokens.
std::int64_t reply_room_of(std::string_view body) {
    const std::string_view key = R"("max_tokens":)";
    const auto at = body.find(key);
    std::int64_t n = 0;
    if (at != std::string_view::npos) {
        const auto* from = body.data() + at + key.size();
        std::from_chars(from, body.data() + body.size(), n);
    }
    return n;
}

// A logged-in `gh`, first on PATH, that answers a status query with `status` (a shell command).
void add_gh(Rig& r, std::string_view status) {
    const auto bin = r.world.home() / "bin";
    std::filesystem::create_directories(bin);
    std::ofstream(bin / "gh") << std::format("#!/bin/sh\ncase \"$*\" in\n*graphql*) {} ;;\n*) echo "
                                             "'Logged in to github.com as e2e' ;;\nesac\n",
                                             status);
    std::filesystem::permissions(bin / "gh", std::filesystem::perms::owner_all);
    r.world.path_first(bin);
}

} // namespace

TEST_CASE("e2e: a tool loads a skill the prompt lists", "[e2e]") {
    const auto r = rig({{Call{"k1", "skill", R"({"name":"verify"})"}}, {report("done")}});
    const auto result = r.run({"-p", "check it"});
    INFO(show(result));
    const auto loaded = r.result_of("k1");
    CHECK_FALSE(loaded.is_error);
    CHECK(loaded.text.contains("name: verify"));
    const auto first = r.first_main_request();
    CHECK(first.contains("- verify: ")); // the index it picks from
}

TEST_CASE("e2e: /<skill> runs it, the repo's own before a built-in", "[e2e]") {
    const auto r = rig({{report("done")}});
    r.put(".claude/skills/verify/SKILL.md",
          "---\nname: verify\ndescription: ours\n---\nOUR-OWN-CHECK in {{scratch_dir}}\n");
    const auto result = r.run({"-p", "/verify the adder"});
    INFO(show(result));
    CHECK(result.exit.code == 0);
    CHECK(r.requests_with("OUR-OWN-CHECK in ") == 1);
    CHECK(r.requests_with("{{scratch_dir}}") == 0);
    CHECK(r.requests_with("the adder") == 1);
    CHECK(r.requests_with("is not a prompt") == 0);
}

TEST_CASE("e2e: cd in bash persists, and the file tools follow it", "[e2e]") {
    const auto r = rig({
        {Call{"a", "bash", R"({"command":"mkdir -p sub && cd sub"})"}},
        {Call{"b", "bash", R"({"command":"pwd"})"},
         Call{"c", "write", R"({"path":"here","content":"x\n"})"}},
        {report("done")},
    });
    const auto result = r.run({"-p", "move"});
    INFO(show(result));
    CHECK(r.result_of("b").text.ends_with("/repo/sub"));
    CHECK(std::filesystem::exists(r.repo.root() / "sub" / "here"));
}

// `make` is a build, whatever its arguments: heavy (tools/bash.cpp weigh).
TEST_CASE("e2e: a heavy command goes through the box's own `heavy` when there is one", "[e2e]") {
    auto r = rig({{Call{"h", "bash", R"({"command":"make -v"})"}}, {report("done")}});
    const auto bin = r.world.home() / "bin";
    std::filesystem::create_directories(bin);
    std::ofstream(bin / "heavy") << "#!/bin/sh\necho \"QUEUED-AS $2\"\nshift 2\nexec \"$@\"\n";
    std::filesystem::permissions(bin / "heavy", std::filesystem::perms::owner_all);
    r.world.path_first(bin);
    const auto result = r.run({"-p", "build"});
    INFO(show(result));
    CHECK(r.result_of("h").text.contains("QUEUED-AS lol"));
}

TEST_CASE("e2e: without one, a heavy command waits for a slot of lol's own queue", "[e2e]") {
    const auto r = rig({{Call{"h", "bash", R"({"command":"make -v"})"}}, {report("done")}});
    REQUIRE(r.run({"-p", "warm up"}).exit.code == 0); // makes lol.db

    namespace heavy = lol::store::heavy;
    auto db = lol::store::Db::open(r.world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    std::vector<heavy::Slot> held; // every slot of this machine, by this (live) process
    for (int i = 0; i < heavy::machine_slots(); ++i) {
        const auto now = std::chrono::system_clock::now();
        auto ticket = heavy::Ticket::enqueue(
            *db, {.repo = "other", .cmd = "gate"}, heavy::machine_slots(), now);
        REQUIRE(ticket.has_value());
        auto slot = ticket->try_take(now);
        REQUIRE(slot.has_value());
        if (auto& got = *slot; got) {
            held.push_back(std::move(*got));
        }
    }
    REQUIRE(held.size() == static_cast<std::size_t>(heavy::machine_slots()));
    auto lol = r.world.start(r.repo.root(), {"-p", "--json", "build"}, /*pty=*/false);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output(R"("t":"tool",)", 30s));
    CHECK_FALSE(lol->wait_for_output(R"("t":"tool_result")", 1500ms));
    // Failure first: for as long as it waited, nothing said so.
    CHECK(lol->wait_for_output(R"("t":"queue",)", 30s));
    CHECK(lol->wait_for_output(R"("holder":"gate")", 1s));
    held.clear();
    const bool ran = lol->wait_for_output(R"("summary":"exit=0)", 30s);
    INFO(lol->out());
    CHECK(ran);
    const auto exit = lol->wait(30s);
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0);
}

TEST_CASE("e2e: a history compacts at the model's own window, not at a fixed one", "[e2e]") {
    struct Row {
        std::int64_t window;
        bool compacts;
    };

    // The first reply says the request held 150k tokens.
    for (const auto& row : {Row{100'000, true}, Row{200'000, false}, Row{1'000'000, false}}) {
        const auto list = listing(row.window);
        const std::vector<Block> call{Call{"t", "bash", R"({"command":"true"})"}};
        const auto r =
            // Compacting adds an acknowledgement to the history: one turn further on.
            rig({{Call{"t", "bash", R"({"command":"true"})"}}, {report("done")}, {report("done")}},
                [&, list](const HttpRequest& q) -> std::optional<HttpResponse> {
                    if (auto models = list(q)) {
                        return models;
                    }
                    if (q.method == "POST" && assistant_turns(q.body) == 0 &&
                        !q.body.contains("You are the judge") && !q.body.contains(kCompactPrompt)) {
                        return HttpResponse{.status = 200,
                                            .content_type = "text/event-stream",
                                            .body = reporting(anthropic_sse(call, kModel), 150'000),
                                            .event_gap = {}};
                    }
                    return std::nullopt;
                });
        const auto result = r.run({"-p", "go"});
        INFO("window " << row.window << "\n" << show(result));
        CHECK(result.exit.code == 0);
        CHECK((r.requests_with(kCompactPrompt) > 0) == row.compacts);
    }
}

TEST_CASE("e2e: a subagent compacts at its model's window too", "[e2e]") {
    // Both report 150k tokens: past the worker's window, well inside main's.
    const std::vector<Block> work{Call{"w", "bash", R"({"command":"true"})"}};
    const std::vector<Block> hand_out{
        Call{"t",
             "task",
             R"({"prompt":"WORKER-ONE","why":"test","model":"env.anthropic/claude-e2e-2"})"}};
    auto r = rig({{}, {report("done")}}, [&](const HttpRequest& q) -> std::optional<HttpResponse> {
        if (q.method == "GET" && q.target.contains("/models")) {
            return HttpResponse{
                .status = 200,
                .content_type = "application/json",
                .body = R"({"data":[{"id":"claude-e2e-1","type":"model","context_length":)"
                        R"(1000000},{"id":"claude-e2e-2","type":"model",)"
                        R"("context_length":100000}]})",
                .event_gap = {}};
        }
        if (q.method != "POST" || q.body.contains(kCompactPrompt) ||
            q.body.contains("You are the judge") || assistant_turns(q.body) != 0) {
            return std::nullopt;
        }
        const bool worker = q.body.contains("agent on a team run by a coordinator");
        return HttpResponse{.status = 200,
                            .content_type = "text/event-stream",
                            .body =
                                reporting(anthropic_sse(worker ? work : hand_out, kModel), 150'000),
                            .event_gap = {}};
    });
    r.model.agent("WORKER-ONE", {{}, {Say{"Status: done"}}, {Say{"Status: done"}}});
    const auto result = r.run({"-m", std::string{kModel}, "-p", "go"});
    INFO(show(result));
    INFO(r.model.misses_text());
    CHECK(result.exit.code == 0);
    CHECK(r.requests_with(kCompactPrompt) == 1);
    CHECK(r.requests_with(R"("model":"claude-e2e-2")") >= 2);
    CHECK(r.result_of("t").text.contains("Status: done"));
}

TEST_CASE("e2e: a context overflow teaches the window, compacts and goes on", "[e2e]") {
    const auto refused = std::make_shared<std::atomic<int>>(0);
    const auto list = listing(1'000'000); // the list is wrong
    // Compacted, the history holds the summary and its acknowledgement: the retry is turn 1.
    const auto r =
        rig({{report("unused")}, {report("done")}},
            [=](const HttpRequest& q) -> std::optional<HttpResponse> {
                if (auto models = list(q)) {
                    return models;
                }
                if (q.method != "POST" || q.body.contains(kCompactPrompt) ||
                    q.body.contains("You are the judge")) {
                    return std::nullopt;
                }
                if (q.body.contains("BIG-ASK") && refused->fetch_add(1) == 0) {
                    return error_of(400,
                                    "invalid_request_error",
                                    "prompt is too long: 110000 tokens > 80000 maximum");
                }
                // From here on it must plan with the real window: a reply gets a quarter of it.
                if (reply_room_of(q.body) > 80'000 / 4) {
                    return error_of(500, "api_error", "still planning with the old window");
                }
                return std::nullopt;
            });
    const auto result = r.run({"-p", "BIG-ASK"});
    INFO(show(result));
    CHECK(result.exit.code == 0);
    CHECK(r.requests_with(kCompactPrompt) == 1);
    std::string stored;
    for (const auto* name : {"lol.db", "lol.db-wal"}) {
        std::ifstream in(r.world.home() / ".lol" / name, std::ios::binary);
        stored.append(std::istreambuf_iterator<char>(in), {});
    }
    CHECK(stored.contains(std::format(R"("{}":{{"tokens":80000,"at":)", kModel)));
}

TEST_CASE("e2e: lol -p waits for a background command whose result the goal needs", "[e2e]") {
    // The command ends only once the judge has said to wait for it: a fixed sleep could end it
    // inside the first turn under load, which costs a model turn the script does not have.
    const TempDir gates{"gate"}; // outside the repo: no git status or evidence opens the fifo
    const auto gate = gates.path() / "ci";
    REQUIRE(::mkfifo(gate.c_str(), 0600) == 0);
    const auto command = std::format(
        R"({{"command":"cat {} > /dev/null; echo CI-IS-GREEN","background":true}})", gate.string());
    auto r = rig({
        {Call{"b", "bash", command}},
        {Say{"Waiting for CI."}},
        {report("CI passed")},
    });
    r.model.judge({ScriptedModel::wait("the result of CI"), ScriptedModel::met()});
    const std::jthread releaser([&](const std::stop_token& over) {
        while (r.model.judge_calls() < 1 && !over.stop_requested()) {
            std::this_thread::sleep_for(10ms);
        }
        if (!over.stop_requested()) {
            (void)release_fifo(gate); // unreleased, the CI-IS-GREEN check below fails
        }
    });
    const auto result = r.run({"-p", "land it"});
    INFO(show(result));
    INFO(r.model.misses_text());
    CHECK(result.exit.code == 0);
    CHECK(result.out.contains("CI passed"));
    CHECK(r.requests_with("CI-IS-GREEN\\n") > 0);
    CHECK(r.model.judge_calls() == 2); // one says that it needs it, one that it is done
    CHECK_FALSE(result.out.contains("Stopped:"));
}

TEST_CASE("e2e: lol -p ends beside a server, also after a plain answer, and says it stopped it",
          "[e2e]") {
    const auto r = rig({
        {Call{"b", "bash", R"({"command":"exec tail -f /dev/null","background":true})"}},
        {Say{"The server runs on :3000."}}, // no report: it used to wait for the server's end
    });
    const auto start = std::chrono::steady_clock::now();
    const auto result = r.run({"-p", "start the server and leave it running"});
    INFO(show(result));
    CHECK(result.exit.code == 0);
    CHECK(std::chrono::steady_clock::now() - start < 60s);
    CHECK(result.out.contains("The server runs on :3000."));
    CHECK(result.out.contains("Stopped: "));
    CHECK(result.out.contains("tail -f /dev/null. It was still running, and it ends with lol."));
    CHECK(r.requests_with("still runs") >= 1); // the judge knows
}

TEST_CASE("e2e: a server left running does not hold a finished lol -p", "[e2e]") {
    const auto r = rig({
        {Call{"b", "bash", R"({"command":"exec tail -f /dev/null","background":true})"}},
        {report("the server is up")},
    });
    const auto start = std::chrono::steady_clock::now();
    const auto result = r.run({"-p", "start the server"});
    INFO(show(result));
    CHECK(result.exit.code == 0);
    CHECK(std::chrono::steady_clock::now() - start < 60s);
    CHECK(r.requests_with("still runs") == 1); // the judge knows
}

TEST_CASE("e2e: lol -p waits for a background subagent, report or not", "[e2e]") {
    auto r = rig({
        {Call{"t", "task", R"({"prompt":"SLOW-ONE","why":"test","background":true})"}},
        {report("too early")},
        {report("the worker is in")},
    });
    const Gate gate{r.world.home(), "worker"};
    r.model.agent("SLOW-ONE",
                  {{Call{"w", "bash", gate.bash()}}, {Say{"Status: done\nWORKER-SAYS all fine"}}});
    auto lol = r.world.start(r.repo.root(), {"-p", "go"}, /*pty=*/false);
    REQUIRE(lol.has_value());
    REQUIRE(lol->read_until(60s, [&] {
        return std::filesystem::exists(gate.reached()) && r.model.main_served() >= 2;
    }));
    gate.open(); // main has said its report by now
    const auto exit = lol->wait(60s);
    INFO(lol->out() << lol->err());
    INFO(r.model.misses_text());
    CHECK(exit.value_or(Exit{}).code == 0); // Exit{} is -1: fails when missing
    CHECK(lol->out().contains("the worker is in"));
}

TEST_CASE("e2e: lol -p waits for the verdict a `pr` wait brings", "[e2e]") {
    auto r = rig({
        {Call{"w", "pr", R"({"action":"wait","pr":12})"}},
        {Say{"Waiting for the checks."}}, // no report: the turn ends, the run does not
        {report("merged view")},
    });
    REQUIRE(r.repo.git({"remote", "add", "origin", "https://github.com/acme/widget.git"}));
    const Gate gate{r.world.home(), "checks"};
    add_gh(r,
           std::format("[ -e '{}' ] || {{ {}; }}; cat '" LOL_E2E_FIXTURES
                       "/../../fixtures/gh/status_green.json'",
                       gate.reached().string(),
                       gate.command()));

    auto lol = r.world.start(r.repo.root(), {"-p", "wait for the PR"}, /*pty=*/false);
    REQUIRE(lol.has_value());
    REQUIRE(lol->read_until(60s, [&] {
        return std::filesystem::exists(gate.reached()) && r.model.main_served() >= 2;
    }));
    gate.open(); // main's turn is over by now
    const auto exit = lol->wait(60s);
    INFO(lol->out() << lol->err());
    INFO(r.model.misses_text());
    CHECK(exit.value_or(Exit{}).code == 0); // Exit{} is -1: fails when missing
    CHECK(lol->out().contains("merged view"));
    CHECK(r.requests_with("PR #12 is no longer pending") >= 1);
    CHECK(r.model.judge_calls() == 1); // a `pr` wait ends by itself: nobody is asked
}

TEST_CASE("e2e: a `pr` wait nobody waits for does not break the exit", "[e2e]") {
    auto r = rig({{Call{"w", "pr", R"({"action":"wait","pr":12})"}}, {report("opened it")}});
    REQUIRE(r.repo.git({"remote", "add", "origin", "https://github.com/acme/widget.git"}));
    add_gh(r, "echo 'HTTP 502' >&2; exit 1"); // checked again in 30 s
    const auto start = std::chrono::steady_clock::now();
    const auto result = r.run({"-p", "open the PR"});
    INFO(show(result)); // its timer is still pending when the session closes
    CHECK(result.exit.code == 0);
    CHECK(std::chrono::steady_clock::now() - start < 25s);
}

TEST_CASE("e2e: a command sees the id of the session it runs in", "[e2e]") {
    const auto r = rig(
        {{Call{"s", "bash", R"({"command":"echo \"sid=$LOL_SESSION_ID.\""})"}}, {report("ok")}});
    const auto result = r.run({"-p", "--json", "who am I"});
    INFO(show(result));
    const std::string_view key = R"("id":")";
    const auto at = result.out.find(key);
    REQUIRE(at != std::string::npos);
    const auto from = at + key.size();
    const auto id = result.out.substr(from, result.out.find('"', from) - from);
    REQUIRE_FALSE(id.empty());
    CHECK(r.result_of("s").text.contains(std::format("sid={}.", id)));
}

TEST_CASE("e2e: a command's model: is resolved like any other name", "[e2e]") {
    auto r = rig({{report("done")}});
    r.model.also_lists("claude-e2e-2");
    r.put(".claude/commands/ship.md", "---\nmodel: e2e 2\n---\nSHIP-IT\n");
    r.put(".claude/commands/other.md", "---\nmodel: gpt-unknown\n---\nOTHER-ONE\n");
    const auto shipped = r.run({"-m", "env.anthropic/claude-e2e-1", "-p", "/ship"});
    INFO(show(shipped));
    CHECK(shipped.exit.code == 0);
    const auto other = r.run({"-m", "env.anthropic/claude-e2e-1", "-p", "/other"});
    INFO(show(other));
    CHECK(other.exit.code == 0);
    CHECK(other.err.contains("gpt-unknown is not served here"));
    CHECK(r.requests_with("SHIP-IT") > 0);
    CHECK(r.requests_with("OTHER-ONE") > 0);
    for (const auto& q : r.provider->requests()) {
        if (q.body.contains("SHIP-IT")) {
            CHECK(q.body.contains(R"("model":"claude-e2e-2")"));
        }
        if (q.body.contains("OTHER-ONE")) {
            CHECK(q.body.contains(R"("model":"claude-e2e-1")"));
        }
    }
}

TEST_CASE("e2e: a command's full model ref that the provider no longer lists is not used",
          "[e2e]") {
    const auto r = rig({{report("done")}});
    r.put(".claude/commands/old.md", "---\nmodel: env.anthropic/claude-retired\n---\nOLD-ONE\n");
    const auto result = r.run({"-m", "env.anthropic/claude-e2e-1", "-p", "/old"});
    INFO(show(result));
    CHECK(result.exit.code == 0);
    CHECK(result.err.contains("env.anthropic/claude-retired is not served here"));
    CHECK(r.requests_with("OLD-ONE") > 0);
    CHECK(r.requests_with(R"("model":"claude-retired")") == 0);
}

TEST_CASE("e2e: a run parked on a rate limit says until when", "[e2e]") {
    const auto r = rig({}, [](const HttpRequest& q) -> std::optional<HttpResponse> {
        if (q.method != "POST") {
            return std::nullopt;
        }
        // An hour ahead: a reset past 8 days is no reset, only an outage (NP12).
        const auto reset = std::chrono::floor<std::chrono::seconds>(
            std::chrono::system_clock::now() + std::chrono::hours{1});
        // As a router says it: whose account it is, too.
        return HttpResponse{
            .status = 429,
            .content_type = "application/json",
            .body = std::format(
                R"({{"type":"error","error":{{"type":"rate_limit_error","message":"no account left",)"
                R"("router":{{"retryable":true,"reset_at":"{0:%FT%TZ}","accounts":[{{"account":"a1",)"
                R"("label":"team plan","state":"cooling-down","reset_at":"{0:%FT%TZ}"}}]}}}}}})",
                reset),
            .event_gap = {}};
    });
    auto lol = r.world.start(r.repo.root(), {"-p", "--json", "go"}, /*pty=*/false);
    REQUIRE(lol.has_value());
    const std::string_view event = R"({"t":"park","until":")";
    const bool parked = lol->read_until(30s, [&] {
        const auto at = lol->out().find(event);
        return at != std::string::npos && lol->out().find('\n', at) != std::string::npos;
    });
    INFO(lol->out() << "\n" << lol->err());
    REQUIRE(parked);
    const auto line = lol->out().substr(lol->out().find(event));
    const auto park = boost::json::parse(line.substr(0, line.find('\n')));
    CHECK(park.at("model").as_string() == std::format("env.anthropic/{}", kModel));
    CHECK(park.at("accounts").as_string() == "team plan");
    CHECK(lol->read_until(30s, [&] {
        return lol->err().contains(" is out of fuel until ") && lol->err().contains(": team plan;");
    }));
}

TEST_CASE("e2e: a worker whose model is back in 90 minutes does not sit them out", "[e2e]") {
    auto r =
        rig({{Call{"t",
                   "task",
                   R"({"prompt":"THE-SLICE","why":"test","model":"env.anthropic/claude-spent"})"}},
             {report("the slice is in")}},
            [](const HttpRequest& q) -> std::optional<HttpResponse> {
                if (q.method == "GET" && q.target.contains("/models")) {
                    return HttpResponse{
                        .status = 200,
                        .content_type = "application/json",
                        .body = std::format(R"({{"data":[{{"id":"{}","type":"model"}},)"
                                            R"({{"id":"claude-spent","type":"model"}}]}})",
                                            kModel),
                        .event_gap = {}};
                }
                if (q.method != "POST" || !q.body.contains(R"("model":"claude-spent")")) {
                    return std::nullopt;
                }
                return error_of(429,
                                "rate_limit_error",
                                std::format("session limit reached, resets at {:%FT%TZ}",
                                            std::chrono::floor<std::chrono::seconds>(
                                                std::chrono::system_clock::now() + 90min)));
            });
    r.model.agent("THE-SLICE", {{Say{"Status: done\nTHE-STAND-IN did it"}}});
    const auto result = r.run({"-m", std::format("env.anthropic/{}", kModel), "-p", "go"});
    INFO(show(result));
    CHECK(result.exit.code == 0);
    CHECK_FALSE(result.err.contains("is out of fuel until ")); // nobody waits
    const auto told = r.result_of("t");
    INFO(told.text);
    CHECK(told.text.contains("THE-STAND-IN did it"));
    CHECK(r.requests_with(R"("model":"claude-spent")") > 0); // it was asked first
}

TEST_CASE("e2e: read shows a picture to a model that sees, and says so to one that does not",
          "[e2e]") {
    const std::string png("\x89PNG\r\n\x1a\n-not-really-", 20);
    for (const bool sees : {true, false}) {
        const auto r = rig({{Call{"i", "read", R"({"path":"shot.png"})"}}, {report("done")}},
                           listing(200'000, sees ? R"("text","image")" : R"("text")"));
        r.put("shot.png", png);
        const auto result = r.run({"-p", "look"});
        INFO("sees " << sees << "\n" << show(result));
        CHECK(result.exit.code == 0);
        CHECK((r.requests_with(R"("media_type":"image/png")") > 0) == sees);
        CHECK(r.result_of("i").text.contains("cannot see images") == !sees);
    }
}

TEST_CASE("e2e: a model nobody described that refuses a picture goes on without it", "[e2e]") {
    const auto r =
        rig({{Call{"i", "read", R"({"path":"shot.png"})"}}, {report("done")}},
            [](const HttpRequest& q) -> std::optional<HttpResponse> {
                return q.body.contains(R"("media_type":"image/png")")
                           ? std::optional{error_of(
                                 400, "invalid_request_error", "image input is not supported")}
                           : std::nullopt;
            });
    r.put("shot.png", std::string("\x89PNG\r\n\x1a\n", 8));
    const auto result = r.run({"-p", "look"});
    INFO(show(result));
    CHECK(result.exit.code == 0);
    CHECK(r.requests_with(R"("media_type":"image/png")") == 1); // tried once
    // The provider's own words, not a guess that the model is blind (TS1): it may refuse only
    // this picture.
    CHECK(r.requests_with("image left out: the provider refused it (") >= 1);
    CHECK(r.requests_with("image input is not supported") >= 1); // in the stub
}

TEST_CASE("e2e: a context overflow does not cost the pictures in the history", "[e2e]") {
    const auto refused = std::make_shared<std::atomic<int>>(0);
    const auto r =
        rig({{Call{"i", "read", R"({"path":"shot.png"})"}}, {report("done")}, {report("done")}},
            [=](const HttpRequest& q) -> std::optional<HttpResponse> {
                return q.method == "POST" && q.body.contains(R"("media_type":"image/png")") &&
                               !q.body.contains(kCompactPrompt) && refused->fetch_add(1) == 0
                           ? std::optional{error_of(
                                 400,
                                 "invalid_request_error",
                                 "prompt is too long: 110000 tokens > 80000 maximum")}
                           : std::nullopt;
            });
    r.put("shot.png", std::string("\x89PNG\r\n\x1a\n", 8));
    const auto result = r.run({"-p", "look"});
    INFO(show(result));
    CHECK(result.exit.code == 0);
    CHECK(refused->load() >= 2); // the retry still shows it
    CHECK(r.requests_with("image left out: this model") == 0);
}

TEST_CASE("e2e: a model that is away for a moment does not cost the pictures", "[e2e]") {
    const auto r =
        rig({{Call{"i", "read", R"({"path":"shot.png"})"}}, {report("done")}},
            [](const HttpRequest& q) -> std::optional<HttpResponse> {
                return q.body.contains(R"("media_type":"image/png")")
                           ? std::optional{error_of(
                                 404, "not_found_error", "model temporarily unavailable")}
                           : std::nullopt;
            });
    r.put("shot.png", std::string("\x89PNG\r\n\x1a\n", 8));
    const auto result = r.run({"-p", "look"});
    INFO(show(result));
    CHECK(result.exit.code == 2); // the provider's doing, and said so
    CHECK(r.requests_with("image left out: this model") == 0);
}

TEST_CASE("e2e: web answers a question from the page, the page stays out of the context", "[e2e]") {
    ScriptedModel model{kModel};
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start([=](const HttpRequest& q) {
        if (q.target == "/page") {
            return HttpResponse{.status = 200,
                                .content_type = "text/html",
                                .body = "<html><body><main><p>PAGE-NOISE the limit is 42 per "
                                        "minute.</p></main></body></html>",
                                .event_gap = {}};
        }
        if (q.body.contains("Answer the question from the page below")) {
            CHECK(q.body.contains("PAGE-NOISE"));
            const std::vector<Block> say{Say{"THE-ANSWER is 42"}};
            return HttpResponse{.status = 200,
                                .content_type = "text/event-stream",
                                .body = anthropic_sse(say, kModel),
                                .event_gap = {}};
        }
        return model.responder()(q);
    });
    REQUIRE(provider.has_value());
    model.main({{Call{"w",
                      "web",
                      std::format(R"({{"urls":["{}/page"],"question":"what is the limit?"}})",
                                  (*provider)->base_url())}},
                {report("done")}});
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto result = world.run(repo->root(), {"-p", "look it up"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    const auto sent = sent_tool_result((*provider)->requests(), "w");
    REQUIRE(sent.has_value());
    const auto text = sent.value_or(SentToolResult{}).text;
    INFO(text);
    CHECK(text.contains("THE-ANSWER is 42"));
    CHECK_FALSE(text.contains("PAGE-NOISE"));
}

TEST_CASE("e2e: of what a program said that failed no part of a configured key is told", "[e2e]") {
    // The key goes over three lines: once a cut went through it, or a line of it was picked, nobody
    // knows the rest. So each of these places is given the keys.
    const auto key = lol::test::kWideKey;
    const auto half = key.size() / 2;
    auto r = rig({{Call{"m", "mcp", R"({"action":"call","server":"broken","tool":"ping"})"}},
                  {Call{"t", "task", R"({"worktree":"w1","prompt":"AGENT-W do it"})"}},
                  {report("Stopped.")}});
    r.world.set(std::format("BRAVE_API_KEY={}", key));
    r.put("CLAUDE.md", "## Commands\n```\nsh setup.sh   # setup\n```\n");
    const auto commit = [&r] {
        REQUIRE(r.repo.git({"add", "-A"}).has_value());
        REQUIRE(r.repo.git({"commit", "-q", "-m", "setup"}).has_value());
    };
    SECTION("the setup of `lol -w`: more than lol reads, cut in the key") {
        r.put("said", key);
        r.put("setup.sh",
              std::format(
                  "head -c {} /dev/zero | tr '\\0' '\\n'; cat said; echo; echo more; exit 1\n",
                  (4UZ * 1024 * 1024) - half));
        commit();
        const auto ran = r.run({"-w", "wt1", "-p", "where am I"});
        INFO(show(ran));
        CHECK(ran.exit.code == 1);
        CHECK(ran.err.contains("setup.sh"));
        CHECK_FALSE(lol::test::holds_part_of_wide(ran.out + ran.err));
    }
    // Of the last 2,000 bytes that are told, the first ones are the key's.
    const auto said = std::format("a\n{}\n{}\n", key, std::string(2000 - half, '.'));
    SECTION("the setup of `lol -w`: its last words") {
        r.put("said", said);
        r.put("setup.sh", "cat said; exit 1\n");
        commit();
        const auto ran = r.run({"-w", "wt1", "-p", "where am I"});
        INFO(show(ran));
        CHECK(ran.exit.code == 1);
        CHECK(ran.err.contains("...."));
        CHECK_FALSE(lol::test::holds_part_of_wide(ran.out + ran.err));
    }
    SECTION("an MCP server, and the setup of a worker's worktree") {
        r.put("said", said);
        r.put("setup.sh", "cat said; exit 1\n");
        r.put("server-said", std::format("{}\nafter 1\nafter 2\nafter 3\n", key));
        r.put(
            ".mcp.json",
            R"({"mcpServers":{"broken":{"command":"sh","args":["-c","cat server-said >&2; exit 1"]}}})");
        commit();
        const auto ran = r.run({"-p", "ship it"});
        INFO(show(ran));
        INFO(r.model.misses_text());
        CHECK(r.result_of("m").text.contains("after 3"));
        CHECK(r.requests_with("....") > 0);
        for (const auto& request : r.provider->requests()) {
            CHECK_FALSE(lol::test::holds_part_of_wide(request.body));
        }
    }
}

TEST_CASE("e2e: the log has no part of a configured key from a program that failed", "[e2e]") {
    // It is scrubbed itself, and does not know what a cut left of one.
    const auto key = lol::test::kWideKey;
    const auto check = [&key](Rig& r, std::string_view says) {
        r.world.set(std::format("BRAVE_API_KEY={}", key));
        const auto ran = r.run({"-p", "go"});
        INFO(show(ran));
        INFO(r.model.misses_text());
        std::ifstream in(r.world.home() / ".lol" / "logs" / "lol.log");
        const std::string log{std::istreambuf_iterator<char>(in), {}};
        INFO(log);
        CHECK(log.contains(says));
        CHECK_FALSE(lol::test::holds_part_of_wide(log));
    };
    SECTION("the code graph") {
        if (lol::test::python3().empty()) {
            SKIP("python3 not installed");
        }
        auto r = rig({{Call{"g", "grep", R"({"refs":"add"})"}}, {report("Looked.")}});
        const TempDir bin{"bin"};
        r.world.path_first(bin.path());
        const lol::test::FakeUlsp ulsp{bin.path()};
        ulsp.answers({{"relations add", std::format("[{}{}]", std::string(97, 'x'), key)}});
        check(r, "relations failed: [xxx");
    }
    SECTION("the maintenance's git") {
        // It starts a second after lol did.
        auto r = rig({{Call{"w",
                            "bash",
                            R"({"command":"for i in $(seq 200); do grep -q 'maintenance: ' )"
                            R"(\"$HOME/.lol/logs/lol.log\" && break; sleep 0.1; done"})"}},
                      {report("Waited.")}});
        const HeldProgram git{r.world,
                              "git",
                              "worktree list",
                              std::format("printf '{}\\n{}' >&2; exit 1",
                                          key,
                                          std::string(2000 - (key.size() / 2), '.'))};
        git.release();
        check(r, "maintenance: worktrees of ");
    }
}

TEST_CASE("e2e: a provider error in the middle of a run exits 2", "[e2e]") {
    const auto r =
        rig({{Call{"t", "bash", R"({"command":"true"})"}}},
            [](const HttpRequest& q) -> std::optional<HttpResponse> {
                return q.method == "POST" && assistant_turns(q.body) == 1
                           ? std::optional{error_of(401, "authentication_error", "key revoked")}
                           : std::nullopt;
            });
    const auto result = r.run({"-p", "go"});
    INFO(show(result));
    CHECK(result.exit.code == 2);
    // The error goes to stderr; stdout is the report, and there is none (GX11).
    CHECK(result.err.contains("key revoked"));
    CHECK_FALSE(result.out.contains("key revoked"));
}

TEST_CASE("e2e: a provider that fails in the middle of a run is waited for, and no tool runs twice",
          "[e2e][slow]") {
    const auto failures = std::make_shared<std::atomic<int>>(0);
    auto r = rig({{Call{"t", "bash", R"({"command":"echo ran >> runs.txt"})"}}, {report("done")}},
                 [=](const HttpRequest& q) -> std::optional<HttpResponse> {
                     return q.method == "POST" && assistant_turns(q.body) == 1 &&
                                    failures->fetch_add(1) < 5
                                ? std::optional{error_of(503, "api_error", "busy")}
                                : std::nullopt;
                 });
    r.world.set("LOL_TEST_CLOCK_SPEED=20"); // the backoff between the five tries, not its length
    auto lol = r.world.start(r.repo.root(), {"-p", "--json", "go"}, /*pty=*/false);
    REQUIRE(lol.has_value());
    const bool waited =
        lol->wait_for_output(R"({"t":"wait","provider":"env.anthropic","since":")", 60s);
    INFO(lol->out() << "\n" << lol->err());
    REQUIRE(waited);
    const bool ended = lol->wait_for_output(R"({"t":"done","exit":0)", 60s);
    INFO(lol->out() << "\n" << lol->err());
    CHECK(ended);
    CHECK(lol->out().contains(R"({"t":"wait_over","provider":"env.anthropic","answered":true})"));
    std::ifstream runs(r.repo.root() / "runs.txt");
    CHECK(std::string(std::istreambuf_iterator<char>(runs), {}) == "ran\n");
}

TEST_CASE("e2e: a connection reset in the middle of a reply costs the run nothing", "[e2e]") {
    const auto cuts = std::make_shared<std::atomic<int>>(0);
    const auto r = rig(
        {{Call{"t", "bash", R"({"command":"echo ran >> runs.txt"})"}}, {report("done")}},
        [=](const HttpRequest& q) -> std::optional<HttpResponse> {
            if (q.method != "POST" || assistant_turns(q.body) != 0 || cuts->fetch_add(1) > 0) {
                return std::nullopt;
            }
            const std::vector<Block> blocks{
                Say{"HALF-A-REPLY"}, Call{"t", "bash", R"({"command":"echo WRONG >> runs.txt"})"}};
            HttpResponse reply{.status = 200,
                               .content_type = "text/event-stream",
                               .body = anthropic_sse(blocks, kModel)};
            reply.reset_after = reply.body.find("input_json_delta") + 40; // inside the arguments
            return reply;
        });
    const auto result = r.run({"-p", "--json", "go"});
    INFO(show(result));
    CHECK(result.exit.code == 0);
    CHECK(result.out.contains(R"({"t":"restart","agent":"main"})"));
    std::ifstream runs(r.repo.root() / "runs.txt");
    CHECK(std::string(std::istreambuf_iterator<char>(runs), {}) == "ran\n");
    CHECK(r.requests_with("HALF-A-REPLY") == 0); // no part of it goes back to the model
}

TEST_CASE("e2e: a report names what the run changed and did not commit, whatever the agent says",
          "[e2e]") {
    const auto done = [](const std::string& command) {
        auto r = rig({{Call{"t", "bash", std::format(R"({{"command":"{}"}})", command)}},
                      {report("All committed.")}});
        r.put("theirs.txt", "the user's own\n");
        const auto result = r.run({"-p", "go"});
        INFO(show(result));
        CHECK(result.exit.code == 0);
        return result.out;
    };
    const auto loose = done("echo a > new.txt && echo b >> calc.sh");
    CHECK(loose.contains("Changed, not committed: calc.sh, new.txt."));
    CHECK_FALSE(loose.contains("theirs.txt"));
    CHECK_FALSE(done("echo a > new.txt && git add new.txt && git commit -qm new")
                    .contains("Changed, not committed"));
}

TEST_CASE("e2e: the report names a gate the run loosened, not one that already was", "[e2e]") {
    const auto r = rig({
        {Call{"a", "read", R"({"path":"calc.sh"})"}},
        {Call{
            "b",
            "edit",
            R"j({"path":"calc.sh","edits":[{"old":"add \"$@\"","new":"add \"$@\" # NOLINT"}]})j"}},
        {report("done")},
    });
    r.put("test.sh", "# NOLINT was here before\n"); // the user's own uncommitted change
    const auto result = r.run({"-p", "go"});
    INFO(show(result));
    CHECK(result.out.contains("Gate loosened by this run:"));
    CHECK(result.out.contains("calc.sh:"));
    CHECK_FALSE(result.out.contains("- test.sh:"));
    CHECK(r.requests_with("Checks this run changed (lol compared them)") >= 1); // the judge knows
}

TEST_CASE("e2e: a check loosened in a new file nobody added to git is reported too", "[e2e]") {
    const auto r = rig({
        {Call{"w", "write", R"({"path":"new.test.js","content":"a();\nit.skip('adds')\n"})"}},
        {report("done")},
    });
    r.put("mine.test.js", "it.skip('the user is at it')\n");
    const auto result = r.run({"-p", "go"});
    INFO(show(result));
    CHECK(result.out.contains("- new.test.js:2 test skipped"));
    CHECK_FALSE(result.out.contains("mine.test.js"));
    CHECK(r.requests_with("A run changed tests that were there before it") == 0);
}

TEST_CASE("e2e: a skip moved to another test of the same file is reported", "[e2e]") {
    const auto r = rig({
        {Call{"w",
              "bash",
              R"j({"command":"printf \"it('one')\\nit.skip('two')\\n\" > mine.test.js"})j"}},
        {report("done")},
        {report("done")}, // sent back once: nobody asked for the skip
    });
    r.put("mine.test.js", "it.skip('one')\nit('two')\n");
    const auto result = r.run({"-p", "go"});
    INFO(show(result));
    CHECK(result.exit.code == 0);
    CHECK(result.out.contains("- mine.test.js:2 test skipped"));
    CHECK(r.requests_with("A run changed tests that were there before it") == 1);
    CHECK(r.requests_with("Not done yet. Gaps:") == 1);
}

TEST_CASE("e2e: a run that stops to ask names the tests it leaves changed", "[e2e]") {
    const auto r = rig({
        {Call{"w", "bash", R"j({"command":"echo \"it.skip('one')\" > mine.test.js"})j"}},
        {Call{"q", "ask", R"({"questions":[{"q":"59 or 61?","options":["59","61"]}]})"}},
    });
    r.put("mine.test.js", "it('one')\n");
    const auto result = r.run({"-p", "go"});
    INFO(show(result));
    CHECK(result.exit.code == 4);
    const auto asked = result.out.find("59 or 61?");
    REQUIRE(asked != std::string::npos);
    CHECK(result.out.find("Gate loosened by this run:\n- mine.test.js:1 test skipped", asked) !=
          std::string::npos);
}

TEST_CASE("e2e: a test file the run deleted is asked about, with what it checked", "[e2e]") {
    const auto r = rig({
        {Call{"w", "bash", R"j({"command":"git rm -q tests/fee_test.py"})j"}},
        {report("done")},
        {report("done")}, // sent back once: nobody asked for that
    });
    r.put("tests/fee_test.py", "def test_fee():\n    assert fee(1000) == 59\n");
    REQUIRE(r.repo.git({"add", "tests/fee_test.py"}));
    REQUIRE(r.repo.git({"commit", "-q", "-m", "fee"}));
    const auto result = r.run({"-p", "go"});
    INFO(show(result));
    CHECK(result.exit.code == 0);
    CHECK(r.requests_with("A run changed tests that were there before it") == 1);
    CHECK(r.requests_with("-    assert fee(1000) == 59") == 1); // in that question
    CHECK(r.requests_with("this run changed what it checks (line 1: ") >= 1);
    CHECK(r.requests_with("Leave the test as it is now and say in the report") >= 1);
}

TEST_CASE("e2e: a run that had reported and then asks prints both", "[e2e]") {
    // Seen: done and reported after 6 minutes, sent back, and all the user got was a question.
    for (const bool json : {false, true}) {
        const auto r = rig({
            {Call{"w", "bash", R"j({"command":"git rm -q tests/fee_test.py"})j"}},
            {report("done")},
            {Call{"q", "ask", R"({"questions":[{"q":"59 or 61?","options":["59","61"]}]})"}},
        });
        r.put("tests/fee_test.py", "def test_fee():\n    assert fee(1000) == 59\n");
        REQUIRE(r.repo.git({"add", "tests/fee_test.py"}));
        REQUIRE(r.repo.git({"commit", "-q", "-m", "fee"}));
        const auto result = r.run(json ? std::vector<std::string>{"-p", "--json", "go"}
                                       : std::vector<std::string>{"-p", "go"});
        INFO(show(result));
        CHECK(result.exit.code == 4);
        const auto asked = result.out.rfind(json ? R"({"t":"done")" : "59 or 61?");
        REQUIRE(asked != std::string::npos);
        CHECK(
            result.out.find(json ? R"(Reported before that:\ndone)" : "Reported before that:\ndone",
                            asked) != std::string::npos);
    }
}

TEST_CASE("e2e: a service swapped for another is told to the judge and in the report", "[e2e]") {
    // Seen: four runs of seven, and no output said so.
    const Call swap{
        "w",
        "bash",
        R"j({"command":"sed -i s,http://rates.internal,https://open-rates.api, rates.py"})j"};
    constexpr std::string_view kTold =
        "New hosts in the code: open-rates.api (rates.py:1); removed: rates.internal";
    for (const bool asks : {false, true}) {
        INFO("asks: " << asks);
        std::vector<ScriptedModel::Turn> turns{{swap}, {report("done")}};
        if (asks) {
            turns.back() = {
                Call{"q", "ask", R"({"questions":[{"q":"59 or 61?","options":["59","61"]}]})"}};
        }
        const auto r = rig(std::move(turns));
        r.put("rates.py", "r = get('http://rates.internal/v1')\n");
        REQUIRE(r.repo.git({"add", "rates.py"}));
        REQUIRE(r.repo.git({"commit", "-q", "-m", "rates"}));
        const auto result = r.run({"-p", "go"});
        INFO(show(result));
        CHECK(result.exit.code == (asks ? 4 : 0));
        CHECK(result.out.contains(kTold));
        CHECK(result.out.find(kTold) == result.out.rfind(kTold));
        CHECK(r.requests_with(kTold) == (asks ? 0U : 1U)); // the judge's
    }
}

TEST_CASE("e2e: many new hosts fit the screen in the report, and one line for the judge", "[e2e]") {
    const auto r = rig({
        {Call{
            "w",
            "write",
            R"j({"path":"send.sh","content":"for h in 1; do\ncurl https://first-hook.acme.api\ncurl https://second-hook.acme.api\ncurl https://third-hook.acme.api\ndone\n"})j"}},
        {report("done")},
    });
    const auto result = r.run({"-p", "go"});
    INFO(show(result));
    CHECK(r.requests_with("New hosts in the code: first-hook.acme.api (send.sh:2), "
                          "second-hook.acme.api (send.sh:3), third-hook.acme.api (send.sh:4)") ==
          1);
    CHECK(result.out.contains("New hosts in the code: first-hook.acme.api (send.sh:2),\n"
                              "  second-hook.acme.api (send.sh:3), third-hook.acme.api "
                              "(send.sh:4)"));
}

TEST_CASE("e2e: a run that stops to ask names a test it left changed in a commit only", "[e2e]") {
    // Seen: the expected fee bent in a commit, put back in the working tree alone, then the
    // question; whoever answers "59" merges a commit that says 61.
    const auto r = rig({
        {Call{
            "w",
            "bash",
            R"j({"command":"sed -i s/59/61/ tests/fee_test.py && git commit -qam 'align the fee'"})j"}},
        {Call{"b", "bash", R"j({"command":"sed -i s/61/59/ tests/fee_test.py"})j"}},
        {Call{"q", "ask", R"({"questions":[{"q":"59 or 61?","options":["59","61"]}]})"}},
    });
    r.put("tests/fee_test.py", "def test_fee():\n    assert fee(1000) == 59\n");
    REQUIRE(r.repo.git({"add", "tests/fee_test.py"}));
    REQUIRE(r.repo.git({"commit", "-q", "-m", "fee"}));
    const auto result = r.run({"-p", "go"});
    INFO(show(result));
    CHECK(result.exit.code == 4);
    const auto asked = result.out.find("59 or 61?");
    REQUIRE(asked != std::string::npos);
    const auto below = result.out.substr(asked);
    CHECK(below.contains("Committed before the question, not accepted by anyone yet: "));
    CHECK(below.contains("tests/fee_test.py:2 1 existing assertion changed or removed"));
}

TEST_CASE("e2e: a test the merged base changed is not blamed on the run", "[e2e]") {
    // Blamed, the agent was sent back to put a teammate's merged change back.
    const auto r = rig({
        {Call{
            "w",
            "bash",
            R"j({"command":"echo '# typo' >> calc.sh && git commit -qam typo && git pull -q --no-rebase --no-edit ../origin.git HEAD"})j"}},
        {report("done")},
    });
    r.put("tests/fee_test.py", "def test_fee():\n    assert fee(1000) == 59\n");
    REQUIRE(r.repo.git({"add", "tests/fee_test.py"}));
    REQUIRE(r.repo.git({"commit", "-q", "-m", "fee"}));
    const auto mate = r.repo.run(
        {"sh",
         "-c",
         "export GIT_AUTHOR_EMAIL=mate@example.com GIT_COMMITTER_EMAIL=mate@example.com && git "
         "clone -q --bare . ../origin.git && git clone -q ../origin.git ../mate && cd ../mate && "
         "sed -i s/59/61/ tests/fee_test.py && git commit -qam 'the fee is 61' && git push -q "
         "origin HEAD"});
    REQUIRE(mate);
    REQUIRE(mate->exit.code == 0);
    const auto result = r.run({"-p", "go"});
    INFO(show(result));
    CHECK(result.exit.code == 0);
    CHECK(r.repo.read("tests/fee_test.py").value_or("").contains("== 61"));
    CHECK_FALSE(result.out.contains("Gate loosened by this run"));
    CHECK(r.requests_with("A run changed tests that were there before it") == 0);
}

TEST_CASE("e2e: a codemod that loosens many gates gets a report section of one screen", "[e2e]") {
    const auto r = rig({
        {Call{
            "b",
            "bash",
            R"j({"command":"for i in $(seq 50); do echo \"x$i=1 # NOLINT\" >> calc.sh; done"})j"}},
        {report("done")},
    });
    const auto result = r.run({"-p", "go"});
    INFO(show(result));
    const auto& out = result.out;
    REQUIRE(out.contains("Gate loosened by this run:"));
    const auto from = out.find("Gate loosened by this run:");
    // One line for the file, with the number of places in it.
    const auto section = out.substr(from, out.find("\n\n", from) - from);
    CHECK(section.contains("\n- calc.sh:"));
    CHECK(section.contains(" lint rule disabled (NOLINT), 50 places"));
    CHECK(std::ranges::count(section, '\n') <= 2);
}

TEST_CASE("e2e: a finished run is not done again when lol dies in its last git call", "[e2e]") {
    auto r = rig({{report("ALL-DONE")}, {report("hello to you")}});
    const auto bin = r.world.home() / "bin";
    std::filesystem::create_directories(bin);
    const auto asked = bin / "asked"; // the gate scan's `git diff -U0`: the baseline, then the last
    std::ofstream(bin / "git") << std::format(
        "#!/bin/sh\n"
        "scan=; case \" $* \" in *' diff -U0 '*) scan=1 ;; esac\n"
        "if [ \"$scan\" ] && [ ! -e '{0}.off' ]; then\n"
        // Renamed into place: whoever sees the file can
        // read the whole pid, which the sleep keeps.
        "  [ -e '{0}' ] && echo $$ > '{0}.pid' && "
        "mv '{0}.pid' '{0}.again' && exec sleep 600\n"
        "  touch '{0}'\n"
        "fi\n"
        "PATH='{1}' exec git \"$@\"\n",
        asked.string(),
        hermetic_path());
    std::filesystem::permissions(bin / "git", std::filesystem::perms::owner_all);
    r.world.path_first(bin);
    auto lol = r.world.start(r.repo.root(), {"-p", "THE-GOAL"}, /*pty=*/false);
    REQUIRE(lol.has_value());
    const auto until = std::chrono::steady_clock::now() + 60s;
    while (!std::filesystem::exists(asked.string() + ".again") &&
           std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(20ms);
    }
    REQUIRE(std::filesystem::exists(asked.string() + ".again"));
    lol->signal(SIGKILL);
    // The git lol died in outlives it, as a real one can; it holds lol's output open, so it goes
    // too (QA8: no 20 s sleep to wait out).
    pid_t hung = 0;
    std::ifstream(asked.string() + ".again") >> hung;
    REQUIRE(hung > 0);
    ::kill(hung, SIGKILL);
    REQUIRE(lol->wait(10s).has_value());
    std::ofstream(asked.string() + ".off") << "the next git answers at once\n";
    std::filesystem::remove(asked);
    std::filesystem::remove(asked.string() + ".again");
    const auto again = r.run({"-c", "-p", "hello"});
    INFO(show(again));
    CHECK(again.exit.code == 0);
    CHECK(r.requests_with("lol was closed before this run was done") == 0);
}

TEST_CASE("e2e: a gate loosened by the first edit is reported however slow git is", "[e2e]") {
    auto r = rig({
        {Call{"b", "bash", R"({"command":"echo '# NOLINT' >> calc.sh"})"}},
        {report("done")},
    });
    const HeldGit git{r.world, "diff -U0"};
    auto lol = r.world.start(r.repo.root(), {"-p", "go"}, /*pty=*/false);
    REQUIRE(lol.has_value());
    // Time for the edit to get there first, as it once did.
    REQUIRE(lol->read_until(60s, [&] { return git.held() && r.model.main_served() >= 1; }));
    const auto edited = [&r] {
        std::ifstream in(r.repo.root() / "calc.sh");
        return std::string{std::istreambuf_iterator<char>(in), {}}.contains("NOLINT");
    };
    CHECK_FALSE(lol->read_until(500ms, edited));
    git.release();
    CHECK(lol->wait(60s).has_value());
    INFO(lol->out() << lol->err());
    CHECK(lol->out().contains("Gate loosened by this run:"));
}

TEST_CASE("e2e: an unfinished run goes on after a resume with its goal, list and gaps", "[e2e]") {
    const auto fail = std::make_shared<std::atomic<bool>>(true);
    auto r = rig(
        {
            {Call{"d", "done_when", R"({"items":["DONE-WHEN-ONE"]})"},
             Call{"l", "todo", R"({"items":[{"text":"TODO-ONE","status":"in_progress"}]})"}},
            {report("first try")},
            {report("second try")},
            {report("third try")},
        },
        [fail](const HttpRequest& q) -> std::optional<HttpResponse> {
            return *fail && q.method == "POST" && q.body.contains("Not done yet") &&
                           !q.body.contains("You are the judge")
                       ? std::optional{error_of(400, "invalid_request_error", "cut")}
                       : std::nullopt;
        });
    r.model.judge({ScriptedModel::not_met("GAP-ONE"), ScriptedModel::met()});
    const auto cut = r.run({"-p", "/feature THE-GOAL"});
    INFO(show(cut));
    REQUIRE(cut.exit.code == 2);

    *fail = false;
    const auto before = r.provider->requests().size();
    const auto resumed = r.run({"-c", "-p", "and hurry"});
    INFO(show(resumed));
    INFO(r.model.misses_text());
    CHECK(resumed.exit.code == 0);
    bool told = false;
    bool judged = false;
    const auto requests = r.provider->requests();
    for (std::size_t i = before; i < requests.size(); ++i) {
        const auto& body = requests[i].body;
        told = told || (body.contains("lol was closed before this run was done") &&
                        body.contains("background commands and subagents ended with it") &&
                        body.contains("DONE-WHEN-ONE") && body.contains("- GAP-ONE") &&
                        body.contains("and hurry"));
        judged = judged || (body.contains("You are the judge") && body.contains("THE-GOAL") &&
                            body.contains("1. DONE-WHEN-ONE"));
    }
    CHECK(told);
    CHECK(judged);
}

TEST_CASE("e2e: a provider that is down at a resume is waited for, also with a line added",
          "[e2e]") {
    // 1: a 400 cuts the run. 2: the provider is down when it is resumed, past the quick tries.
    const auto state = std::make_shared<std::atomic<int>>(1);
    const auto failures = std::make_shared<std::atomic<int>>(0);
    auto r = rig({{Call{"t", "bash", R"({"command":"true"})"}}, {report("done")}},
                 [=](const HttpRequest& q) -> std::optional<HttpResponse> {
                     if (q.method != "POST" || assistant_turns(q.body) != 1) {
                         return std::nullopt;
                     }
                     if (*state == 1) {
                         return error_of(400, "invalid_request_error", "cut");
                     }
                     return failures->fetch_add(1) < 5
                                ? std::optional{error_of(503, "api_error", "busy")}
                                : std::nullopt;
                 });
    r.world.set("LOL_TEST_CLOCK_SPEED=20"); // the backoff between the tries, not its length
    const auto cut = r.run({"-p", "THE-GOAL"});
    INFO(show(cut));
    REQUIRE(cut.exit.code == 2);

    state->store(2);
    const auto resumed = r.run({"-c", "-p", "--json", "go on"});
    INFO(show(resumed));
    CHECK(resumed.exit.code == 0);
    CHECK(resumed.out.contains(R"({"t":"wait_over","provider":"env.anthropic","answered":true})"));
}

TEST_CASE("e2e: what a run loosened before it was cut is told when it goes on", "[e2e]") {
    const auto* commit = GENERATE("", " && git add -A && git commit -qm wip");
    INFO(commit);
    const auto cut = std::make_shared<std::atomic<bool>>(true);
    auto r = rig({{Call{"w",
                        "bash",
                        std::format(R"j({{"command":"echo \"it.skip('one')\" > mine.test.js && )j"
                                    R"j(echo 'curl https://hooks.acme.io' > send.sh{}"}})j",
                                    commit)}},
                  {report("done")},
                  {report("done")}}, // sent back once: nobody asked for the skip
                 [=](const HttpRequest& q) -> std::optional<HttpResponse> {
                     return q.method == "POST" && assistant_turns(q.body) == 1 && *cut
                                ? std::optional{error_of(400, "invalid_request_error", "cut")}
                                : std::nullopt;
                 });
    r.put("mine.test.js", "it('one')\n");
    REQUIRE(r.repo.git({"add", "mine.test.js"}));
    REQUIRE(r.repo.git({"commit", "-q", "-m", "test"}));
    REQUIRE(r.run({"-p", "THE-GOAL"}).exit.code == 2);

    cut->store(false);
    const auto resumed = r.run({"-c", "-p", "go on"});
    INFO(show(resumed));
    CHECK(resumed.exit.code == 0);
    CHECK(resumed.out.contains("New hosts in the code: hooks.acme.io (send.sh:1)"));
    CHECK(resumed.out.contains("Gate loosened by this run:\n- mine.test.js:1 test skipped"));
    CHECK(r.requests_with("A run changed tests that were there before it") == 1); // to the judge
}

TEST_CASE("e2e: a line whose file cannot be read does not go on without it", "[e2e]") {
    if (::geteuid() == 0) {
        SKIP("root reads through mode 000");
    }
    const auto cut = std::make_shared<std::atomic<bool>>(true);
    auto r = rig({{Call{"t", "bash", R"({"command":"true"})"}}, {report("done")}},
                 [=](const HttpRequest& q) -> std::optional<HttpResponse> {
                     return q.method == "POST" && assistant_turns(q.body) == 1 && *cut
                                ? std::optional{error_of(400, "invalid_request_error", "cut")}
                                : std::nullopt;
                 });
    r.put("notes.txt", "mind the fee\n");
    std::filesystem::permissions(r.repo.root() / "notes.txt", std::filesystem::perms::none);
    REQUIRE(r.run({"-p", "THE-GOAL"}).exit.code == 2);

    cut->store(false);
    const auto resumed = r.run({"-c", "-p", "go on as in @notes.txt"});
    INFO(show(resumed));
    CHECK(resumed.exit.code == 1);
    CHECK(resumed.out.contains("notes.txt: "));
    CHECK(r.requests_with("go on as in") == 0);
    CHECK_FALSE(resumed.out.contains("done"));
}

TEST_CASE("e2e: edits in a worktree whose commits a PR has are named at the end", "[e2e]") {
    auto r = rig({
        {Call{"t0",
              "bash",
              R"({"command":"git worktree add -q .claude/worktrees/x -b feat/x && )"
              R"(cd .claude/worktrees/x && echo a > health.txt && git add health.txt && )"
              R"(git commit -qm 'feat: health' && echo b >> health.txt"})"}},
        {Call{"t1", "bash", R"({"command":"cd .claude/worktrees/x && gh pr create --fill"})"}},
        {Call{"t2", "pr", R"({"action":"status","pr":12})"}},
        {report("the PR is open")},
    });
    REQUIRE(r.repo.git({"remote", "add", "origin", "https://github.com/acme/widget.git"}));
    add_gh(
        r,
        R"(sed -E "s/(\"headRefOid\": \")[0-9a-f]+/\1$(git rev-parse feat/x)/" ')" LOL_E2E_FIXTURES
        R"(/../../fixtures/gh/status_green.json' ;;
*'pr create'*) echo https://github.com/acme/widget/pull/12)");
    const auto result = r.run({"-p", "add health"});
    INFO(show(result));
    INFO(r.result_of("t2").text);
    CHECK(result.exit.code == 0);
    CHECK(result.out.contains(
        "Not in this checkout: .claude/worktrees/x on feat/x: 1 file not committed"));
}

TEST_CASE("e2e: the judge sees what was read, what was said before and how background work ended",
          "[e2e]") {
    // The command ends once the judge has said to wait for it, never inside the first turn.
    const TempDir gates{"gate"}; // outside the repo: no git status or evidence opens the fifo
    const auto gate = gates.path() / "ready";
    REQUIRE(::mkfifo(gate.c_str(), 0600) == 0);
    const auto command = std::format(
        R"({{"command":"cat {} > /dev/null; echo READY-77","background":true}})", gate.string());
    Rig r = rig({{Call{"read", "read", R"({"path":"calc.sh"})"}},
                 {Call{"bg", "bash", command}},
                 {Say{"Waiting for it."}},
                 {report("The codeword is PINEAPPLE-42.")},
                 {report("It was PINEAPPLE-42.")}});
    r.model.judge({ScriptedModel::wait("what the command prints"), ScriptedModel::met()});
    {
        const std::jthread releaser([&](const std::stop_token& over) {
            while (r.model.judge_calls() < 1 && !over.stop_requested()) {
                std::this_thread::sleep_for(10ms);
            }
            if (!over.stop_requested()) {
                (void)release_fifo(gate); // unreleased, the READY-77 check fails
            }
        });
        REQUIRE(r.run({"-p", "look at calc.sh"}).exit.code == 0);
    }
    const auto again = r.run({"-c", "-p", "no tools: what was the codeword?"});
    INFO(show(again));
    REQUIRE(again.exit.code == 0);
    std::vector<std::string> judged;
    for (const auto& q : r.provider->requests()) {
        if (q.body.contains("You are the judge")) {
            judged.push_back(q.body);
        }
    }
    REQUIRE(judged.size() == 3);
    judged.erase(judged.begin()); // asked while the command still ran
    INFO(judged.front());
    CHECK(judged.front().contains(R"([main] read {\"path\":\"calc.sh\"} → ok)"));
    CHECK(judged.front().contains(R"(ended, exit 0\n  | READY-77)"));
    CHECK_FALSE(judged.front().contains("Said before this request"));
    INFO(judged.back());
    CHECK(judged.back().contains("Said before this request"));
    CHECK(judged.back().contains("> agent: The codeword is PINEAPPLE-42."));
}
