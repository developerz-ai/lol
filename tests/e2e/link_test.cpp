// LOL_LINK (contracts § 14): the second window of a REPL, which a program reads and writes while
// somebody may sit at the terminal.
#include "lol/store/db.hpp"

#include "../../src/lol/os/fd.hpp"
#include "support/repl.hpp"
#include <fcntl.h>
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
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

// A REPL with a link, and who is at its other end.
struct Linked {
    TempDir home{"link"};
    std::filesystem::path dir = home.path() / "of" / "this";
    Repl repl;

    explicit Linked(const ScriptedModel& model) : repl(model) {
        repl.world().set("LOL_LINK=" + dir.string());
    }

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

    void send(const json::object& line) const {
        const lol::os::Fd in{::open((dir / "in").c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC)};
        REQUIRE(in);
        const auto bytes = json::serialize(line) + "\n";
        REQUIRE(::write(in.get(), bytes.data(), bytes.size()) == std::ssize(bytes));
    }

    void enter(std::string_view text) const { send({{"t", "line"}, {"text", text}}); }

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

    [[nodiscard]] json::object state() const {
        return json::parse(content(dir / "state.json")).as_object();
    }

    [[nodiscard]] bool state_says(std::string_view key, std::string_view value) {
        return repl.reads_until(60s, [&] {
            return std::filesystem::exists(dir / "state.json") &&
                   json::serialize(state().at(key)) == value;
        });
    }
};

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
    const auto other = repl.world().start(repl.root(), {"-p", "first"}, false);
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
