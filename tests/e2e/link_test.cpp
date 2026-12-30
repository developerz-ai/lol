// LOL_LINK (contracts § 14): the second window of a lol, which a program reads and writes: of a
// REPL, where somebody may sit at the terminal, and of a `lol -p`, where nobody does.
#include "lol/store/db.hpp"

#include "../../src/lol/os/fd.hpp"
#include "../support/platform.hpp"
#include "support/repl.hpp"
#include <fcntl.h>
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;
namespace json = boost::json;

namespace {

constexpr const char* kModel = "claude-e2e-1";

std::string content(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>{in}, {}};
}

// The directory of a link, and who reads and writes there.
struct FarEnd {
    TempDir home{"link"};
    std::filesystem::path dir = home.path() / "of" / "this";

    [[nodiscard]] std::vector<json::object> events() const {
        std::vector<json::object> out;
        std::ifstream in(dir / "events.jsonl");
        for (std::string line; std::getline(in, line) && !in.eof();) { // its last may be unfinished
            out.push_back(json::parse(line).as_object());
        }
        return out;
    }

    // What `key` says in each event `t`, in order; without a key how often there is one.
    [[nodiscard]] std::vector<std::string> said(std::string_view t, std::string_view key) const {
        std::vector<std::string> out;
        for (const auto& e : events()) {
            if (e.at("t").as_string() == t) {
                const auto* const value = e.if_contains(key);
                out.push_back(value == nullptr     ? "(none)"
                              : value->is_string() ? std::string{value->as_string()}
                                                   : json::serialize(*value));
            }
        }
        return out;
    }

    // `t` of the events, without those that come when they come: how far it is, and what lol says.
    [[nodiscard]] std::vector<std::string> kinds() const {
        std::vector<std::string> out;
        for (const auto& e : events()) {
            const std::string_view t = e.at("t").as_string();
            if (t != "status" && t != "notice" && t != "usage" && t != "todo") {
                out.emplace_back(t);
            }
        }
        return out;
    }

    // False: nobody reads there, or the FIFO is full.
    [[nodiscard]] bool sends(const json::object& line) const {
        const lol::os::Fd in{::open((dir / "in").c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC)};
        const auto bytes = json::serialize(line) + "\n";
        return in && ::write(in.get(), bytes.data(), bytes.size()) == std::ssize(bytes);
    }

    void send(const json::object& line) const { REQUIRE(sends(line)); }

    void enter(std::string_view text) const { send({{"t", "line"}, {"text", text}}); }

    [[nodiscard]] json::object state() const {
        return json::parse(content(dir / "state.json")).as_object();
    }
};

// A REPL with a link.
struct Linked : FarEnd {
    Repl repl;

    explicit Linked(const ScriptedModel& model) : repl(model) {
        repl.world().set("LOL_LINK=" + dir.string());
    }

    // The last state told.
    [[nodiscard]] bool comes_to(std::string_view state) {
        const bool there = repl.reads_until(60s, [&] {
            const auto states = said("state", "state");
            return !states.empty() && states.back() == state;
        });
        if (!there) {
            UNSCOPED_INFO("never " << state << ":\n" << content(dir / "events.jsonl"));
        }
        return there;
    }

    [[nodiscard]] bool state_says(std::string_view key, std::string_view value) {
        return repl.reads_until(60s, [&] {
            return std::filesystem::exists(dir / "state.json") &&
                   json::serialize(state().at(key)) == value;
        });
    }
};

// A `lol -p` with a link, in a fixture repo.
struct Steered : FarEnd {
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;

    explicit Steered(Responder responder)
        : provider(started(std::move(responder))), repo(calc()), world(provider->base_url()) {
        world.set("LOL_LINK=" + dir.string());
    }

    explicit Steered(const ScriptedModel& model) : Steered(model.responder()) {}

    [[nodiscard]] Child start(std::vector<std::string> args) const {
        auto child = world.start(repo.root(), std::move(args), false);
        REQUIRE(child.has_value());
        return std::move(*child);
    }

    [[nodiscard]] Captured run(std::vector<std::string> args) const {
        auto ran = world.run(repo.root(), std::move(args));
        REQUIRE(ran.has_value());
        return std::move(*ran);
    }

    // The judge was asked, and read `text`.
    [[nodiscard]] bool judged_with(std::string_view text) const {
        return std::ranges::any_of(provider->requests(), [text](const HttpRequest& request) {
            return request.body.contains(kJudge) && request.body.contains(text);
        });
    }

    // A long line with LolWorld's key in it again and again, and no blank: at one of these the edge
    // of a quote of it falls into a key.
    void enter_keys(std::string_view start) const {
        for (const std::size_t at : {0U, 5U, 10U, 15U}) {
            std::string line = std::string{start} + std::string(at, '.');
            while (line.size() < 200) {
                line += "/e2e-not-a-real-key";
            }
            enter(line);
        }
    }

    // No notice holds a part of that key.
    [[nodiscard]] bool told_of_key() const {
        return told("e2e-not") || told("real-key") || told("t-a-re");
    }

    // One notice does.
    [[nodiscard]] bool told(std::string_view text) const {
        return std::ranges::any_of(said("notice", "text"), [text](const std::string& notice) {
            return notice.contains(text);
        });
    }

    static constexpr std::string_view kJudge = "You are the judge of an autonomous engineering run";

private:
    static std::unique_ptr<FakeProvider> started(Responder responder) {
        auto provider = FakeProvider::start(std::move(responder));
        REQUIRE(provider.has_value());
        return std::move(*provider);
    }

    static FixtureRepo calc() {
        auto repo = FixtureRepo::create("calc", {.with_origin = false});
        REQUIRE(repo.has_value());
        return std::move(*repo);
    }
};

int code_of(Child& child) {
    const auto exit = child.wait(60s);
    INFO(child.out());
    INFO(child.err());
    REQUIRE(exit.has_value());
    return exit.value_or(Exit{}).code; // Exit{} is -1
}

} // namespace

TEST_CASE("e2e: a link that cannot be is said before the terminal is touched", "[e2e]") {
    const TempDir home{"link"};
    std::ofstream(home.path() / "file") << "";
    Repl repl{ScriptedModel{kModel}};
    repl.world().set("LOL_LINK=" + (home.path() / "file").string());
    auto child = repl.world().start(repl.root(), {}, true);
    REQUIRE(child.has_value());
    const auto exit = child->wait(60s).value_or(Exit{.code = -1});
    INFO(child->out());
    CHECK(exit.code == 2);
    CHECK(child->out().starts_with("lol: LOL_LINK: cannot use "));
    CHECK(child->out().contains("fix: "));
}

TEST_CASE("e2e: a lol that cannot start says why through the link, and leaves", "[e2e]") {
    Linked linked{ScriptedModel{kModel}};
    linked.repl.launch({"--resume=id:4711"}, {});
    REQUIRE(linked.repl.left());
    CHECK(linked.kinds() == std::vector<std::string>{"hello", "bye"});
    REQUIRE(linked.said("notice", "text").size() == 1);
    CHECK(linked.said("notice", "text").front().contains("4711"));
    CHECK_FALSE(std::filesystem::exists(linked.dir / "state.json"));
}

TEST_CASE("e2e: a full disk under the link does not stop the run", "[e2e]") {
    if (!std::filesystem::exists("/dev/full")) {
        SKIP("no /dev/full here");
    }
    ScriptedModel model{kModel};
    model.main({{Say{"STILL-HERE"}}});
    Linked linked{model};
    std::filesystem::create_directories(linked.dir);
    std::filesystem::create_symlink("/dev/full", linked.dir / "events.jsonl");
    linked.repl.start();
    linked.enter("are you there?");
    CHECK(linked.repl.shows("STILL-HERE"));
    CHECK(linked.state_says("state", "\"done\""));
    CHECK(linked.repl.quit());
    CHECK(content(linked.repl.world().home() / ".lol" / "logs" / "lol.log")
              .contains("LOL_LINK: events.jsonl: "));
}

TEST_CASE("e2e: a run through the link: goal, answer, /clear, /exit", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0",
                      "ask",
                      R"({"questions":[{"q":"Page style?","options":["match the docs","bold"],)"
                      R"("why":"it is seen first"}]})"}},
                {Say{"On it."},
                 Call{"t1", "todo", R"({"items":[{"text":"page","status":"in_progress"}]})"}},
                {Call{"t2", "todo", R"({"items":[{"text":"page","status":"done"}]})"}},
                {Say{report("BUILT")}},
                {Say{"DRAFT-READ"}}});
    model.judge({ScriptedModel::met()});
    Linked linked{model};
    auto& repl = linked.repl;
    repl.start();
    REQUIRE(linked.comes_to("idle"));
    repl.press("my draft"); // somebody types meanwhile, and is not disturbed
    REQUIRE(repl.shows("my draft"));
    linked.enter("/goal a page");
    REQUIRE(repl.shows("❯ /goal a page")); // as if typed
    REQUIRE(linked.comes_to("asking"));
    CHECK(repl.shows("Page style?"));
    REQUIRE(linked.state_says("state", "\"asking\""));
    CHECK(json::serialize(linked.state().at("ask").at("questions")) ==
          R"([{"q":"Page style?","options":["match the docs","bold"],"why":"it is seen first"}])");
    CHECK(linked.state().at("ask").at("until").is_int64());
    CHECK(linked.state().at("goal").as_string() == "/goal a page");
    linked.send({{"t", "answer"}, {"picks", json::array{0, 1}}}); // two for one question
    REQUIRE(repl.shows("fits no question"));
    linked.send({{"t", "answer"}, {"picks", json::array{1}}});
    REQUIRE(linked.comes_to("done"));
    CHECK(repl.asked_with("1. Page style?: bold (chosen by the user)") > 0);
    CHECK(repl.asked_with("my draft") == 0);
    CHECK(linked.kinds() ==
          std::vector<std::string>{"hello",       "session", "state", "say",         "state",
                                   "tool",        "state",   "ask",   "state",       "answered",
                                   "tool_result", "text",    "tool",  "tool_result", "tool",
                                   "tool_result", "text",    "judge", "done",        "state"});
    CHECK(linked.said("todo", "items").back() == R"([{"text":"page","state":"done"}])");
    CHECK(linked.said("say", "text") == std::vector<std::string>{"/goal a page"});
    CHECK(linked.said("answered", "answers").front() ==
          R"([{"q":"Page style?","answer":"bold","by_user":true}])");
    CHECK(linked.said("done", "state") == std::vector<std::string>{"done"});
    CHECK(linked.said("done", "report").front().starts_with("BUILT"));
    CHECK(linked.said("done", "exit") == std::vector<std::string>{"(none)"});
    REQUIRE(linked.state_says("progress", "[1,1]"));
    const auto first = std::string{linked.state().at("session").as_string()};

    repl.press("\r"); // the draft was there all along
    REQUIRE(repl.sends("my draft"));
    REQUIRE(linked.state_says("goal", "\"my draft\""));
    REQUIRE(repl.shows("DRAFT-READ"));
    REQUIRE(repl.reads_until(60s, [&] { return linked.said("done", "state").size() == 2; }));
    REQUIRE(linked.comes_to("done"));
    linked.enter("/clear");
    REQUIRE(repl.shows("· session "));
    REQUIRE(linked.comes_to("idle"));
    const auto sessions = linked.said("session", "id");
    REQUIRE(sessions.size() == 2);
    CHECK(sessions.front() == first);
    CHECK(sessions.back() != first);
    REQUIRE(linked.state_says("session", std::format("\"{}\"", sessions.back())));
    CHECK_FALSE(linked.state().contains("goal"));
    CHECK(json::serialize(linked.state().at("progress")) == "[0,0]");
    linked.enter("/exit");
    REQUIRE(repl.left());
    CHECK(linked.kinds().back() == "bye");
}

TEST_CASE("e2e: no program lol starts hears of the link", "[e2e]") {
    const TempDir seen{"seen"};
    const auto look = [&seen](std::string_view who) {
        return std::format("env > '{}/{}.env'", seen.path().string(), who);
    };
    const auto bash = [&look](std::string_view who) {
        return std::format(R"({{"command":"{}"}})", look(who));
    };
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", bash("main")}},
                {Call{"t1", "task", R"({"prompt":"LOOK-AROUND","why":"test"})"}},
                {Call{"t2", "mcp", R"({"action":"call","server":"fake","tool":"ping"})"}},
                {Say{report("SEEN")}}});
    model.agent("LOOK-AROUND", {{Call{"w0", "bash", bash("worker")}}, {Say{"done"}}});
    model.judge({ScriptedModel::met()});
    Linked linked{model};
    auto& repl = linked.repl;
    std::ofstream(repl.root() / ".mcp.json") << std::format(
        R"({{"mcpServers":{{"fake":{{"command":"sh","args":["-c","{}; exec '{}'"]}}}}}})",
        look("mcp"),
        std::string_view{LOL_E2E_FAKE_MCP});
    repl.start();
    linked.enter("/goal look around");
    REQUIRE(linked.comes_to("done"));
    linked.enter("!" + look("shell"));
    REQUIRE(repl.shows("(exit 0, "));
    for (const auto* const name : {"main.env", "worker.env", "mcp.env", "shell.env"}) {
        INFO(name);
        const auto env = content(seen.path() / name);
        CHECK(env.contains("HOME="));
        CHECK_FALSE(env.contains("LOL_LINK"));
    }
    CHECK(repl.quit());
}

TEST_CASE("e2e: through the link: Esc stops, a picker gives way, nonsense is told", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    Linked linked{model};
    auto& repl = linked.repl;
    const Gate here{repl.root(), "step"};
    repl.start();
    linked.enter("/effort"); // opens on the terminal, where nobody sits
    REQUIRE(repl.shows("Faster"));
    linked.enter("/goal one step");
    REQUIRE(repl.reaches(here));
    linked.send({{"t", "quit"}});
    REQUIRE(repl.shows("is no `line`, `esc` or `answer`"));
    linked.send({{"t", "esc"}});
    REQUIRE(linked.comes_to("paused"));
    CHECK(linked.said("done", "state") == std::vector<std::string>{"paused"});
    CHECK(std::ranges::any_of(linked.said("notice", "text"),
                              [](const auto& text) { return text.contains("no `line`"); }));
    // Killed as its server goes down: no last word, and the state says that work is left.
    REQUIRE(linked.state_says("state", "\"paused\""));
    repl.kill();
    CHECK(linked.kinds().back() != "bye");
}

TEST_CASE("e2e: a hint for whoever is at the terminal stays there", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}});
    Linked linked{model};
    auto& repl = linked.repl;
    const Gate here{repl.root(), "step"};
    repl.world().set("LOL_LINK="); // the other one has none: a directory is for one lol
    const auto other = repl.world().start(repl.root(), {"-p", "first"}, false);
    repl.world().set("LOL_LINK=" + linked.dir.string());
    REQUIRE(other.has_value());
    REQUIRE(within(60s, [&here] { return std::filesystem::exists(here.reached()); }));
    repl.start();
    REQUIRE(repl.shows("type what you want"));
    linked.enter("go");
    REQUIRE(repl.shows("another lol works in this checkout"));
    linked.send({{"t", "esc"}});
    REQUIRE(repl.reads_until(60s, [&] { return !linked.said("done", "state").empty(); }));
    linked.send({{"t", "nonsense"}}); // what went wrong is told as ever
    REQUIRE(repl.reads_until(60s, [&] { return !linked.said("notice", "text").empty(); }));
    const auto notices = linked.said("notice", "text");
    CHECK(notices.size() == 1);
    CHECK(notices.front().starts_with("LOL_LINK: "));
    CHECK(repl.quit());
}

TEST_CASE("e2e: what the old session's agents still tell stands before the new one", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t1", "task", R"({"prompt":"LOOK-AROUND","why":"w","background":true})"}}});
    model.refuses_once(1, "no such thing"); // main's run is over, its agent works on
    model.agent("LOOK-AROUND", {{Call{"w0", "bash", gate.bash()}}, {Say{"done"}}});
    Linked linked{model};
    auto& repl = linked.repl;
    const Gate here{repl.root(), "step"};
    repl.start();
    linked.enter("look around");
    REQUIRE(repl.reaches(here));
    REQUIRE(repl.reads_until(60s, [&] { return !linked.said("done", "state").empty(); }));
    linked.enter("/clear"); // ends the agent, which is still at work
    REQUIRE(repl.shows("· session "));
    REQUIRE(linked.comes_to("idle"));
    linked.enter("/exit");
    REQUIRE(repl.left());
    const auto kinds = linked.kinds();
    CHECK(std::ranges::count(kinds, "agent") == 2); // its start and its end
    REQUIRE(kinds.size() >= 3);
    CHECK(std::vector<std::string>(kinds.end() - 3, kinds.end()) ==
          std::vector<std::string>{"session", "state", "bye"});
}

TEST_CASE("e2e: a /clear that a newer lol.db refuses is told through the link, whole", "[e2e]") {
    Linked linked{ScriptedModel{kModel}};
    auto& repl = linked.repl;
    repl.start();
    const auto path = repl.world().home() / ".lol" / "lol.db";
    SQLite::Database{path.string(), SQLite::OPEN_READWRITE, 10'000}.exec(
        std::format("PRAGMA user_version = {}", lol::store::schema_version() + 1));
    linked.enter("/clear");
    REQUIRE(repl.reads_until(60s, [&] { return !linked.said("notice", "text").empty(); }));
    CHECK(linked.said("notice", "text").front() ==
          std::format("/clear: {} has schema v{}, this lol knows up to v{} (fix: lol update)",
                      path.string(),
                      lol::store::schema_version() + 1,
                      lol::store::schema_version()));
    CHECK(repl.quit());
}

TEST_CASE("e2e: a terminal that dies under a run leaves no bye", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}});
    Linked linked{model};
    auto& repl = linked.repl;
    const Gate here{repl.root(), "step"};
    repl.start();
    linked.enter("/goal one step");
    REQUIRE(repl.reaches(here));
    REQUIRE(linked.state_says("state", "\"working\""));
    repl.signal(SIGHUP); // what tmux's end sends
    REQUIRE(repl.left());
    CHECK(linked.kinds().back() != "bye");
    CHECK(linked.state().at("state").as_string() == "working");
}

// --- lol -p -------------------------------------------------------------------------------------

TEST_CASE("e2e: a line through the link belongs to the goal of a lol -p", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("BUILT-BOTH")}}});
    model.judge({ScriptedModel::met()});
    const Steered lol{model};
    const Gate here{lol.repo.root(), "step"};
    auto child = lol.start({"-p", "one step"});
    REQUIRE(within(60s, [&] { return std::filesystem::exists(here.reached()); }));
    CHECK(lol.said("state", "state") == std::vector<std::string>{"working"});
    REQUIRE(within(60s, [&] { return std::filesystem::exists(lol.dir / "state.json"); }));
    CHECK(lol.state().at("goal").as_string() == "one step");
    // The command still runs, and nobody ends it: main hears of the line at once.
    lol.enter("ALSO-THIS");
    CHECK(code_of(child) == 0);
    INFO(model.misses_text());
    CHECK(child.out().starts_with("BUILT-BOTH"));
    CHECK(lol.provider->posts_with("ALSO-THIS") >= 2); // main, then the judge
    CHECK(lol.judged_with("ALSO-THIS"));

    const auto kinds = lol.kinds();
    REQUIRE(kinds.size() > 7);
    CHECK(std::vector<std::string>(kinds.begin(), kinds.begin() + 4) ==
          std::vector<std::string>{"hello", "session", "say", "state"});
    CHECK(std::vector<std::string>(kinds.end() - 3, kinds.end()) ==
          std::vector<std::string>{"state", "done", "bye"});
    CHECK(lol.said("say", "text") == std::vector<std::string>{"one step", "ALSO-THIS"});
    CHECK(lol.said("done", "state") == std::vector<std::string>{"done"});
    CHECK(lol.said("done", "report").front().starts_with("BUILT-BOTH"));
    CHECK(lol.state().at("state").as_string() == "done");
}

TEST_CASE("e2e: a line that comes while the judge reads is one more round of a lol -p", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", R"({"command":"printf 'test:\n\t@exit 1\n' > Makefile"})"}},
                {Call{"t1", "bash", R"({"command":"make test"})"}},
                {Say{report("FIRST")}},
                {Say{report("BOTH")}}});
    model.judge({ScriptedModel::met()});
    std::atomic<const Steered*> far = nullptr; // there before lol starts
    std::atomic<bool> sent = false;
    const Steered lol{[&, answer = model.responder()](const HttpRequest& request) {
        if (request.body.contains(Steered::kJudge) && !sent.exchange(true)) {
            const auto& there = *far.load();
            (void)there.sends({{"t", "line"}, {"text", "ONE-MORE"}});
            (void)within(30s, [&there] { return there.said("say", "text").size() == 2; });
        }
        return answer(request);
    }};
    far = &lol;
    const auto ran = lol.run({"-p", "--json", "go"});
    INFO(show(ran));
    INFO(model.misses_text());
    CHECK(ran.exit.code == 0);
    CHECK(model.judge_calls() == 2);
    CHECK(lol.judged_with("ONE-MORE"));
    // One run and one report, which has what was measured before that line, too: a guard in CI
    // reads `failed` there.
    CHECK(lol.said("state", "state") == std::vector<std::string>{"working", "done"});
    REQUIRE(lol.said("done", "report").size() == 1);
    // Main did not write the whole report again, so the old one stands, with what is new below it.
    const auto told = lol.said("done", "report").front();
    CHECK(told.starts_with("FIRST\n"));
    CHECK(told.contains("\n\nSince then:\nBOTH\n"));
    CHECK(lol.said("done", "measured").front().contains(R"("failed":["make test (exit )"));
    CHECK(ran.out.contains(R"("failed":["make test (exit )"));
    CHECK(lol.state().at("goal").as_string() == "go");
}

TEST_CASE("e2e: a line that no request of a lol -p took is there for lol -c", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("WENT-ON")}}});
    model.judge({ScriptedModel::met()});
    std::atomic<bool> asked = false;
    std::atomic<bool> go = false;
    const Steered lol{[&, answer = model.responder()](const HttpRequest& request) {
        if (request.method == "POST") { // main waits for this reply, and reads no line meanwhile
            asked = true;
            (void)within(60s, [&go] { return go.load(); });
        }
        return answer(request);
    }};
    auto child = lol.start({"-p", "go"});
    REQUIRE(within(60s, [&asked] { return asked.load(); }));
    lol.enter("LATER");
    lol.enter_keys("KEPT");
    lol.send({{"t", "esc"}});
    CHECK(code_of(child) == 1);
    go = true;
    CHECK(lol.told("kept for lol -c: LATER"));
    CHECK(lol.told("kept for lol -c: KEPT"));
    CHECK_FALSE(lol.told_of_key());
    const auto again = lol.run({"-c", "-p"});
    INFO(show(again));
    INFO(model.misses_text());
    CHECK(again.exit.code == 0);
    CHECK(lol.provider->posts_with("LATER") > 0);
}

TEST_CASE("e2e: a line that comes when a lol -p is over is not lost without a word", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{std::string(200'000, 'x') + "\n" + report("LONG")}}});
    model.judge({ScriptedModel::met()});
    const Steered lol{model};
    std::array<int, 2> pipe{-1, -1};
    REQUIRE(::pipe(pipe.data()) == 0);
    const ::lol::os::Fd reader{pipe[0]}; // who reads that, as `| less` does, stands still
    const ::lol::os::Fd writer{pipe[1]}; // the child's
    REQUIRE(::fcntl(reader.get(), F_SETFD, FD_CLOEXEC) == 0);
    auto child = Child::spawn({.argv = {"/bin/sh",
                                        "-c",
                                        "exec \"$0\" -p hi </dev/null >\"$1\"",
                                        lol_binary().string(),
                                        std::format("/dev/fd/{}", writer.get())},
                               .cwd = lol.repo.root(),
                               .env = lol.world.env(),
                               .stdin_data = {}});
    REQUIRE(child.has_value());
    REQUIRE(child->read_until(60s, [&reader] { return ::lol::test::full(reader.get()); }));
    lol.enter_keys("NO-MORE");
    lol.enter("TOO-LATE");
    CHECK(within(30s, [&lol] { return lol.told("not kept: TOO-LATE: "); }));
    CHECK(lol.told("not kept: NO-MORE"));
    CHECK_FALSE(lol.told_of_key());
    CHECK(lol.said("say", "text") == std::vector<std::string>{"hi"});
    child->signal(SIGTERM); // which gives the reader up
    CHECK(code_of(*child) == 1);
}

TEST_CASE("e2e: an esc through the link ends a lol -p, and lol -c goes on", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("WENT-ON")}}});
    model.judge({ScriptedModel::met()});
    const Steered lol{model};
    const Gate here{lol.repo.root(), "step"};
    auto child = lol.start({"-p", "one step"});
    REQUIRE(within(60s, [&] { return std::filesystem::exists(here.reached()); }));
    lol.send({{"t", "esc"}});
    CHECK(code_of(child) == 1); // as a signal ends it
    CHECK(child.out().starts_with("stopped through LOL_LINK\n"));
    CHECK(lol.said("done", "state") == std::vector<std::string>{"stopped"});
    CHECK(lol.kinds().back() == "bye");
    CHECK(lol.state().at("state").as_string() == "stopped");
    CHECK(lol.state().at("reason").as_string() == "stopped through LOL_LINK");
    CHECK(lol.told("next: lol -p --resume=id:"));

    const auto again = lol.run({"-c", "-p"});
    INFO(show(again));
    INFO(model.misses_text());
    CHECK(again.exit.code == 0);
    CHECK(lol.state().at("state").as_string() == "done");
    CHECK(lol.state().at("goal").as_string() == "one step");
}

TEST_CASE("e2e: a lol -p that has to ask is blocked, and says there how to answer", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}},
                {Call{"q", "ask", R"({"questions":[{"q":"59 or 61?","options":["59","61"]}]})"}},
                {Say{report("SIXTY-ONE")}}});
    model.judge({ScriptedModel::met()});
    const Steered lol{model};
    const Gate here{lol.repo.root(), "step"};
    auto child = lol.start({"-p", "one step"});
    REQUIRE(within(60s, [&] { return std::filesystem::exists(here.reached()); }));
    // Nothing waits for an answer, and there is no prompt for a command.
    lol.send({{"t", "answer"}, {"picks", json::array{0}}});
    lol.enter("/model opus");
    lol.enter("!ls");
    lol.enter_keys("!curl");
    lol.send({{"t", "quit"}});
    REQUIRE(within(60s, [&] { return lol.told("is no `line`, `esc` or `answer`"); }));
    CHECK(lol.told("no question waits"));
    CHECK(lol.told("not run: /model opus: "));
    CHECK(lol.told("not run: !ls: "));
    CHECK(lol.told("not run: !curl"));
    CHECK_FALSE(lol.told_of_key());
    CHECK(lol.said("say", "text") == std::vector<std::string>{"one step"});
    here.open();
    CHECK(code_of(child) == 4);
    INFO(model.misses_text());
    const auto state = lol.state();
    CHECK(state.at("state").as_string() == "blocked");
    CHECK(state.at("reason").as_string() == "1 question");
    const auto resume =
        std::format("--resume=id:{}", std::string_view{state.at("session").as_string()});
    CHECK(json::serialize(state.at("ask")) ==
          std::format(R"({{"questions":[{{"q":"59 or 61?","options":["59","61"]}}],"until":null,)"
                      R"("continue":"lol -p {} -- '<answers>'"}})",
                      resume));
    CHECK(lol.said("ask", "continue").size() == 1);
    CHECK(lol.said("done", "state") == std::vector<std::string>{"blocked"});
    CHECK(lol.kinds().back() == "bye");

    // Without a word there is no answer: the same question, and no model is asked to guess.
    const auto posts = lol.provider->posts_with("\"messages\"");
    const auto silent = lol.run({"-p", resume});
    INFO(show(silent));
    CHECK(silent.exit.code == 4);
    CHECK(silent.out.contains("1. 59 or 61?\n"));
    CHECK(silent.err.contains("next: lol -p " + resume + " -- '<answers>'"));
    CHECK(lol.provider->posts_with("\"messages\"") == posts);
    CHECK(lol.state().at("state").as_string() == "blocked");
    CHECK(lol.state().contains("ask"));

    const auto answered = lol.run({"-p", resume, "--", "61"});
    INFO(show(answered));
    CHECK(answered.exit.code == 0);
    CHECK(lol.state().at("state").as_string() == "done");
    CHECK_FALSE(lol.state().contains("ask"));
}

TEST_CASE("e2e: a signal ends a lol -p in order, and its link has no bye", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}});
    const Steered lol{model};
    const Gate here{lol.repo.root(), "step"};
    auto child = lol.start({"-p", "--json", "one step"});
    REQUIRE(within(60s, [&] { return std::filesystem::exists(here.reached()); }));
    child.signal(SIGTERM);
    CHECK(code_of(child) == 1);
    CHECK(child.out().contains(R"("t":"done","exit":1)"));
    CHECK(lol.kinds().back() == "done");
    CHECK(lol.said("done", "state") == std::vector<std::string>{"stopped"});
    CHECK(lol.state().at("state").as_string() == "stopped");
    CHECK(lol.state().at("reason").as_string() == "stopped by SIGTERM");
}

TEST_CASE("e2e: a lol -p that cannot start says so through the link", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}});
    const Steered lol{model};
    for (const auto& args :
         std::vector<std::vector<std::string>>{{"-p"}, {"-p", "--resume=id:4711", "go"}}) {
        const auto before = lol.said("bye", "at").size();
        const auto ran = lol.run(args);
        INFO(show(ran));
        CHECK(ran.exit.code == 2);
        CHECK(lol.said("bye", "at").size() == before + 1);
        CHECK(lol.kinds().back() == "bye");
        CHECK_FALSE(std::filesystem::exists(lol.dir / "state.json"));
    }
    CHECK(lol.told("the prompt is empty"));
    CHECK(lol.told("4711"));

    // One lol at a time there: the second one touches nothing.
    const Gate here{lol.repo.root(), "step"};
    auto child = lol.start({"-p", "one step"});
    REQUIRE(within(60s, [&] { return std::filesystem::exists(here.reached()); }));
    const auto second = lol.run({"-p", "--json", "me too"});
    INFO(show(second));
    CHECK(second.exit.code == 2);
    CHECK(second.err.contains("another lol writes there"));
    CHECK(second.out.starts_with(R"({"t":"done","exit":2)"));
    CHECK(lol.said("hello", "v").size() == 3);
    child.signal(SIGTERM);
    CHECK(code_of(child) == 1);
}

TEST_CASE("e2e: an esc behind more lines than main reads at once ends a lol -p", "[e2e]") {
    // Failure first: lol read no further than the lines main had not read, and never saw it.
    ScriptedModel model{kModel};
    model.main({{Say{report("BUILT")}}});
    std::atomic<bool> asked = false;
    std::atomic<bool> go = false;
    const Steered lol{[&, answer = model.responder()](const HttpRequest& request) {
        if (request.method == "POST") { // main waits for this reply, and reads no line meanwhile
            asked = true;
            (void)within(60s, [&go] { return go.load(); });
        }
        return answer(request);
    }};
    auto child = lol.start({"-p", "go"});
    REQUIRE(within(60s, [&asked] { return asked.load(); }));
    for (int i = 0; i < 100; ++i) {
        lol.enter(std::format("line {}", i));
        lol.enter(" \n"); // is none, as at the prompt
    }
    lol.send({{"t", "esc"}});
    CHECK(code_of(child) == 1);
    go = true;
    CHECK(lol.state().at("reason").as_string() == "stopped through LOL_LINK");
    CHECK(lol.told("kept for lol -c: line 0"));
    CHECK(lol.told("kept for lol -c: line 99"));
    CHECK(std::ranges::count_if(lol.said("notice", "text"), [](const std::string& notice) {
              return notice.starts_with("kept for lol -c: ");
          }) == 100);
}

TEST_CASE("e2e: a program that floods a lol -p is held off", "[e2e]") {
    struct Flood {
        std::size_t padding; // of a line below any PIPE_BUF: it is written whole or not at all
        std::size_t most;    // what lol and a pipe hold, not all that somebody may send
    };

    // Short ones too: each is an entry in lol's memory, however few bytes it has.
    const auto flood =
        GENERATE(Flood{.padding = 400, .most = 1000}, Flood{.padding = 0, .most = 20'000});
    INFO(flood.padding);
    ScriptedModel model{kModel};
    model.main({{Say{report("BUILT")}}});
    std::atomic<bool> asked = false;
    std::atomic<bool> go = false;
    const Steered lol{[&, answer = model.responder()](const HttpRequest& request) {
        if (request.method == "POST") { // main waits for this reply, and reads no line meanwhile
            asked = true;
            (void)within(60s, [&go] { return go.load(); });
        }
        return answer(request);
    }};
    auto child = lol.start({"-p", "go"});
    REQUIRE(within(60s, [&asked] { return asked.load(); }));
    const std::string padding(flood.padding, 'x');
    std::size_t written = 0;
    // Until it is full and stays so, for longer than lol takes to look again.
    for (int full = 0; full < 60 && written < flood.most;) {
        if (lol.sends({{"t", "line"}, {"text", "x" + padding}})) {
            ++written;
            full = 0;
        } else {
            ++full;
            std::this_thread::sleep_for(50ms);
        }
    }
    CHECK(written > 32);
    CHECK(written < flood.most);
    child.signal(SIGTERM);
    CHECK(code_of(child) == 1);
    go = true;
}

TEST_CASE("e2e: a lol -p prints the same with a link and without, and writes no file without",
          "[e2e]") {
    const auto printed = [](bool linked, const std::vector<std::string>& args) {
        ScriptedModel model{kModel};
        model.main({{Say{report("SAME")}}});
        model.judge({ScriptedModel::met()});
        Steered lol{model};
        if (!linked) {
            lol.world.set("LOL_LINK="); // the last one of a name counts, and empty is none
        }
        const auto ran = lol.run(args);
        INFO(show(ran));
        CHECK(ran.exit.code == 0);
        CHECK(std::filesystem::exists(lol.dir) == linked);
        std::string out;
        for (const auto line : std::views::split(ran.out, '\n')) {
            std::string text(line.begin(), line.end());
            if (text.starts_with(R"({"t":"done")")) {
                auto done = json::parse(text).as_object();
                done.at("measured").as_object().at("elapsed_s") = 0; // the clock's, not lol's
                text = json::serialize(done);
            }
            out += text + "\n";
        }
        return out;
    };
    CHECK(printed(false, {"-p", "go"}) == printed(true, {"-p", "go"}));
    CHECK(printed(false, {"-p", "--json", "go"}) == printed(true, {"-p", "--json", "go"}));
}
