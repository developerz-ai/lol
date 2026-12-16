// The Session as the REPL uses it: Esc pauses a run and the next line goes on with it, news wakes
// main between runs, /undo, what a resume brings back.
#include "lol/app/session.hpp"
#include "lol/store/db.hpp"
#include "lol/store/sessions.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/services.hpp"

#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/live_session.hpp"
#include "support/lol.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"
#include <sys/stat.h>

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <semaphore>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace lol;
using namespace lol::e2e;
using namespace std::chrono_literals;
using namespace boost::asio::experimental::awaitable_operators;
namespace asio = boost::asio;

namespace {

Say report(std::string_view first) {
    return Say{std::string{first} + "\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                                    "nothing.\nNext: nothing."};
}

// Presses Esc as soon as `agent` calls bash.
class EscOnBash final : public agent::Observer {
public:
    explicit EscOnBash(std::string agent) : agent_(std::move(agent)) {}

    void on_tool(std::string_view agent, const provider::ToolCall& call) override {
        if (agent.starts_with(agent_) && call.name == "bash" && session != nullptr) {
            session->cancel();
        }
    }

    void on_agent(std::string_view name,
                  std::string_view /*role*/,
                  agent::AgentPhase state,
                  std::string_view /*model*/,
                  const std::vector<std::string>& /*files*/) override {
        if (state == agent::AgentPhase::failed) {
            failed = std::string{name};
        }
    }

    app::Session* session = nullptr;
    std::string failed;

private:
    std::string agent_;
};

struct Rig {
    ScriptedModel model;
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;
    SealedEnv env{world};

    explicit Rig(std::vector<ScriptedModel::Turn> turns)
        : model("claude-e2e-1")
        , provider(start(model.main(std::move(turns)).judge({ScriptedModel::met()})))
        , repo(make_repo())
        , world(provider->base_url()) {}

    static std::unique_ptr<FakeProvider> start(const ScriptedModel& model) {
        auto provider = FakeProvider::start(model.responder());
        REQUIRE(provider.has_value());
        return std::move(*provider);
    }

    static FixtureRepo make_repo() {
        auto repo = FixtureRepo::create("calc", {.with_origin = false});
        REQUIRE(repo.has_value());
        return std::move(*repo);
    }

    [[nodiscard]] std::size_t requests_with(std::string_view needle) const {
        std::size_t n = 0;
        for (const auto& r : provider->requests()) {
            n += r.method == "POST" && r.body.contains(needle) ? 1U : 0U;
        }
        return n;
    }
};

asio::awaitable<void> nothing() {
    co_return;
}

// Something that ends on `other`, or the time limit, whichever is first.
asio::awaitable<void> limited(asio::any_io_executor other) {
    asio::steady_timer limit(co_await asio::this_coro::executor, 10s);
    (void)co_await (asio::co_spawn(other, nothing(), asio::use_awaitable) ||
                    limit.async_wait(asio::use_awaitable));
}

const std::vector<ScriptedModel::Turn> kPausedThenDone{
    {Call{"d", "done_when", R"({"items":["DONE-WHEN-ONE"]})"}},
    {Call{"t", "bash", R"({"command":"exec sleep 60"})"}},
    {report("finished")},
    {report("another")},
};

} // namespace

TEST_CASE("session: every registered tool has the services it needs", "[app][e2e]") {
    // The check that keeps a session from starting with a tool that can only fail.
    tools::Registry registry;
    REQUIRE(tools::register_builtins(registry, {.done_when = false, .forge = true}));
    tools::TaskTable tasks;
    tools::PathLocks locks;
    const tools::Services none{.tasks = tasks, .locks = locks};
    const auto unmet = tools::unmet_needs(registry, none);
    for (const auto* tool : {"bash", "skill", "undo", "web", "pr", "pr_write"}) {
        INFO(tool);
        CHECK(std::ranges::any_of(
            unmet, [&](const auto& u) { return u.starts_with(std::string{tool} + " needs"); }));
    }
    // And a real one passes it.
    const Rig r({});
    CHECK(open_session(r.repo.root()) != nullptr);
}

TEST_CASE("session: Esc pauses the run; the next plain line goes on with the same goal",
          "[app][e2e]") {
    EscOnBash esc{"main"};
    const Rig r(kPausedThenDone);
    const auto session = open_session(r.repo.root(), &esc);
    esc.session = session.get();
    const auto paused = session->run_line("/feature THE-GOAL");
    CHECK(paused.paused);
    const auto open = session->unfinished().value_or(app::Unfinished{});
    CHECK(open.goal == "THE-GOAL");
    CHECK(open.done_when == std::vector<std::string>{"DONE-WHEN-ONE"});
    CHECK(open.paused);
    const auto asked = r.provider->requests().size();
    CHECK(session->run_wake().exit == app::Exit::done); // refuses: nothing goes out until a line
    CHECK(r.provider->requests().size() == asked);

    const auto done = session->run_line("use the pool instead");
    CHECK(done.exit == app::Exit::done);
    CHECK_FALSE(session->unfinished().has_value());
    CHECK(r.requests_with("Interrupted by the user.") >= 1);
    CHECK(r.requests_with("You are the judge") == 1);
    for (const auto& q : r.provider->requests()) {
        if (q.body.contains("You are the judge")) {
            CHECK(q.body.contains("THE-GOAL"));
            CHECK(q.body.contains("- DONE-WHEN-ONE"));
            CHECK(q.body.contains("The user added: use the pool instead"));
        }
    }
}

TEST_CASE("session: /goal replaces a paused run", "[app][e2e]") {
    EscOnBash esc{"main"};
    const Rig r(kPausedThenDone);
    const auto session = open_session(r.repo.root(), &esc);
    esc.session = session.get();
    REQUIRE(session->run_line("OLD-GOAL").paused);
    CHECK(session->run_line("/goal NEW-GOAL").exit == app::Exit::done);
    for (const auto& q : r.provider->requests()) {
        if (q.body.contains("You are the judge")) {
            CHECK(q.body.contains(R"(Goal:\nNEW-GOAL\n)"));
            CHECK_FALSE(q.body.contains(R"(Goal:\nOLD-GOAL)"));
        }
    }
}

TEST_CASE("session: an Esc before the run starts leaves it paused, new or not", "[app][e2e]") {
    EscOnBash esc{"main"};
    const Rig r(kPausedThenDone);
    const auto session = open_session(r.repo.root(), &esc);
    esc.session = session.get();
    session->cancel();
    CHECK(session->run_line("FIRST").paused); // a new goal: the next line continues it
    CHECK(r.requests_with("FIRST") == 0);
    session->clear_cancel();
    REQUIRE(session->run_line("SECOND").paused);
    CHECK(r.requests_with("FIRST") >= 1);
    session->cancel();
    CHECK(session->run_line("go on").paused);
    const auto open = session->unfinished();
    CHECK((open && open->goal.starts_with("FIRST")));
}

// For TSan, the only one to see it fail: the wait ~Session ends with, nested as it is there. On the
// bare io_context it could resume while the thread that started it was still setting it up.
TEST_CASE("session: a wait with a time limit is whole on several threads",
          "[app][e2e][concurrency]") {
    const Rig r({});
    const auto session = open_session(r.repo.root());
    const asio::any_io_executor other = asio::make_strand(session->io());
    for (int i = 0; i < 5000; ++i) {
        session->block_on([](asio::any_io_executor ex) -> asio::awaitable<void> {
            co_await (nothing() && limited(std::move(ex)));
        }(other));
    }
    CHECK(session->agents().empty());
}

TEST_CASE("session: quitting right after Esc, while a command that ignores it is being killed",
          "[app][e2e]") {
    const Rig r({{Call{
        "t",
        "bash",
        R"({"command":"trap '' TERM; mkdir -p tmp; echo up > tmp/up; exec tail -f /dev/null"})"}}});
    const auto up = r.repo.root() / "tmp" / "up";
    {
        const auto session = open_session(r.repo.root());
        std::jthread esc([&] { // once the command runs, so that there is something to kill
            for (int i = 0; i < 2000 && !std::filesystem::exists(up); ++i) {
                std::this_thread::sleep_for(10ms);
            }
            session->cancel();
        });
        CHECK(session->run_line("go").paused);
        esc.join();
    } // the kill still waits out its grace
    CHECK(std::filesystem::exists(up));
    cli::Run again;
    again.resume = "last";
    const auto session = open_session(r.repo.root(), nullptr, again); // lol.db is whole
    CHECK(session->unfinished().has_value());
}

TEST_CASE("session: quitting while paused is a run the next lol finds paused", "[app][e2e]") {
    EscOnBash esc{"main"};
    const Rig r(kPausedThenDone);
    {
        const auto session = open_session(r.repo.root(), &esc);
        esc.session = session.get();
        REQUIRE(session->run_line("/feature THE-GOAL").paused);
    }
    esc.session = nullptr;
    cli::Run again;
    again.resume = "last";
    const auto session = open_session(r.repo.root(), nullptr, again);
    const auto open = session->unfinished().value_or(app::Unfinished{});
    CHECK(open.goal == "THE-GOAL");
    CHECK(open.paused);
    const auto here = session->recent();
    REQUIRE(here.has_value());
    CHECK(here->front().status == "paused");
}

TEST_CASE("session: Esc stops a foreground subagent and its command", "[app][e2e]") {
    EscOnBash esc{"worker"};
    Rig r({{Call{"t", "task", R"({"prompt":"SLOW-ONE","why":"test"})"}}, {report("done")}});
    r.model.agent("SLOW-ONE", {{Call{"w", "bash", R"({"command":"exec sleep 60"})"}}});
    const auto session = open_session(r.repo.root(), &esc);
    esc.session = session.get();
    const auto start = std::chrono::steady_clock::now();
    CHECK(session->run_line("go").paused);
    CHECK(std::chrono::steady_clock::now() - start < 30s);
    session->stop_agents();
    CHECK(esc.failed.starts_with("worker"));
    CHECK(session->agents().empty()); // off the roster: the run that goes on is alone
}

TEST_CASE("session: Esc stops a background subagent, a background command goes on", "[app][e2e]") {
    EscOnBash esc{"worker"};
    Rig r({{Call{"b", "bash", R"({"command":"sleep 2; echo OUTLIVES-ESC","background":true})"}},
           {Call{"t", "task", R"({"prompt":"SLOW-ONE","why":"test","background":true})"}},
           {Say{"waiting"}},
           {report("done")},
           {report("done")}});
    r.model.agent("SLOW-ONE", {{Call{"w", "bash", R"({"command":"exec sleep 60"})"}}});
    const auto session = open_session(r.repo.root(), &esc);
    esc.session = session.get();
    const auto start = std::chrono::steady_clock::now();
    CHECK(session->run_line("go").paused);
    session->stop_agents();
    CHECK(std::chrono::steady_clock::now() - start < 30s);
    CHECK(esc.failed.starts_with("worker"));
    std::this_thread::sleep_for(3s);
    CHECK(session->run_line("go on").exit == app::Exit::done);
    CHECK(r.requests_with("OUTLIVES-ESC\\n") >= 1);
}

TEST_CASE("session: a command that ends between runs wakes main", "[app][e2e]") {
    const Rig r({{Call{"b", "bash", R"({"command":"sleep 2; echo IT-ENDED","background":true})"}},
                 {report("started it")},
                 {report("heard it")}});
    const auto session = open_session(r.repo.root());
    std::binary_semaphore woken{0};
    std::atomic_flag once; // it may be called more than once
    session->on_wake([&] {
        if (!once.test_and_set()) {
            woken.release();
        }
    });
    REQUIRE(session->run_line("start it").exit == app::Exit::done);
    REQUIRE(woken.try_acquire_for(20s));
    CHECK(session->run_wake().exit == app::Exit::done);
    CHECK(r.requests_with("IT-ENDED\\n") == 1);
    CHECK_FALSE(session->unfinished().has_value());
}

TEST_CASE("session: /undo restores the last step, also after a resume, and tells the model",
          "[app][e2e]") {
    const Rig r(
        {{Call{"a", "read", R"({"path":"calc.sh"})"}},
         {Call{"b", "edit", R"j({"path":"calc.sh","edits":[{"old":"$1 - $2","new":"$1 + $2"}]})j"}},
         {report("edited")},
         {report("seen")}});
    REQUIRE(open_session(r.repo.root())->run_line("edit it").exit == app::Exit::done);
    REQUIRE(r.repo.read("calc.sh").value_or("").contains("$1 + $2"));

    cli::Run again;
    again.resume = "last";
    const auto session = open_session(r.repo.root(), nullptr, again);
    const auto undone = session->undo();
    REQUIRE(undone.has_value());
    CHECK(undone->files.size() == 1);
    CHECK_FALSE(undone->ran_commands);
    CHECK(r.repo.read("calc.sh").value_or("").contains("$1 - $2"));
    const auto again_undone = session->undo();
    REQUIRE(again_undone.has_value());
    CHECK(again_undone->files.empty());
    REQUIRE(session->run_line("go on").exit == app::Exit::done);
    CHECK(r.requests_with("The user undid your last edit") >= 1);
}

TEST_CASE("session: /undo keeps what the user changed after lol, and names the file",
          "[app][e2e]") {
    const Rig r({{Call{"w", "write", R"({"path":"src/new.sh","content":"by lol\n"})"},
                  Call{"b", "bash", R"({"command":"true"})"}},
                 {report("noted")}});
    const auto session = open_session(r.repo.root());
    REQUIRE(session->run_line("take notes").exit == app::Exit::done);
    const auto notes = r.repo.root() / "src/new.sh";
    std::ofstream(notes, std::ios::app) << "by the user\n";
    const auto refused = session->undo();
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().contains("src/new.sh: changed since"));
    CHECK(r.repo.read("src/new.sh").value_or("") == "by lol\nby the user\n");

    std::ofstream(notes) << "by lol\n";
    const auto undone = session->undo();
    REQUIRE(undone.has_value());
    CHECK(undone->ran_commands);
    CHECK_FALSE(std::filesystem::exists(notes));
}

TEST_CASE("session: a resume brings the todo list back", "[app][e2e]") {
    const Rig r({{Call{"l", "todo", R"({"items":[{"text":"TODO-ONE","status":"in_progress"}]})"}},
                 {report("done")}});
    REQUIRE(open_session(r.repo.root())->run_line("plan it").exit == app::Exit::done);
    cli::Run again;
    again.resume = "last";
    const auto session = open_session(r.repo.root(), nullptr, again);
    const auto& todo = session->todo();
    REQUIRE(todo.size() == 1);
    CHECK(todo.front().text == "TODO-ONE");
    CHECK(todo.front().status == tools::TodoStatus::in_progress);
}

TEST_CASE("session: an MCP server added between runs is there in the next one", "[app][e2e]") {
    const Rig r({{report("first")},
                 {Call{"m", "mcp_call", R"({"server":"fake","tool":"ping"})"}},
                 {report("second")}});
    const auto session = open_session(r.repo.root());
    REQUIRE(session->run_line("look").exit == app::Exit::done);
    std::ofstream(r.repo.root() / ".mcp.json")
        << std::format(R"({{"mcpServers":{{"fake":{{"command":"{}"}}}}}})", LOL_E2E_FAKE_MCP);
    REQUIRE(session->run_line("ping it").exit == app::Exit::done);
    const auto sent = sent_tool_result(r.provider->requests(), "m").value_or(SentToolResult{});
    INFO(sent.text);
    CHECK_FALSE(sent.is_error);
    CHECK(sent.text.contains("pong"));
}

TEST_CASE("session: /autocompact is kept for later sessions", "[app][e2e]") {
    const Rig r({});
    {
        const auto session = open_session(r.repo.root());
        CHECK(session->set_autocompact("50%") == "50%");
        CHECK(session->compact_at() == 64'000); // of the 128k an unknown model is taken to have
        CHECK_FALSE(session->set_autocompact("half").has_value());
    }
    CHECK(open_session(r.repo.root())->compact_at() == 64'000);
}

TEST_CASE("session: a run goes on with its command's model until it is done", "[app][e2e]") {
    EscOnBash esc{"main"};
    Rig r({{Call{"t", "bash", R"({"command":"exec sleep 60"})"}},
           {report("finished")},
           {report("another")}});
    r.model.also_lists("claude-e2e-2");
    const auto dir = r.repo.root() / ".claude" / "commands";
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "ship.md") << "---\nmodel: env.anthropic/claude-e2e-2\n---\nSHIP-IT\n";
    const bool resume = GENERATE(false, true); // Esc then a line; or quit, and the next lol
    cli::Run run;
    run.model = "env.anthropic/claude-e2e-1";
    auto session = open_session(r.repo.root(), &esc, run);
    esc.session = session.get();
    REQUIRE(session->run_line("/ship").paused);
    if (resume) {
        session.reset();
        run.resume = "last";
        run.model.clear();
        session = open_session(r.repo.root(), nullptr, run);
    }
    const auto before = r.provider->requests().size();
    CHECK(session->run_line("go on").exit == app::Exit::done);
    CHECK_FALSE(session->unfinished().has_value());
    const auto requests = r.provider->requests();
    int asked = 0;
    for (std::size_t i = before; i < requests.size(); ++i) {
        const auto& q = requests[i];
        if (q.method == "POST" && q.body.contains(R"("tools":)")) {
            ++asked;
            CHECK(q.body.contains(R"("model":"claude-e2e-2")"));
        }
    }
    CHECK(asked > 0);
}

TEST_CASE("session: a wake that fails leaves no unfinished run behind", "[app][e2e]") {
    const Rig r({{Call{"b", "bash", R"({"command":"cat pipe","background":true})"}},
                 {report("started it")}}); // the wake's request gets a 500
    const auto pipe = r.repo.root() / "pipe";
    REQUIRE(::mkfifo(pipe.c_str(), 0600) == 0);
    const auto session = open_session(r.repo.root());
    std::binary_semaphore woken{0};
    std::atomic_flag once; // it may be called more than once
    session->on_wake([&] {
        if (!once.test_and_set()) {
            woken.release();
        }
    });
    REQUIRE(session->run_line("start it").exit == app::Exit::done);
    std::ofstream(pipe) << "LATE\n"; // the command ends now, between runs
    REQUIRE(woken.try_acquire_for(20s));
    CHECK(session->run_wake().exit == app::Exit::config);
    CHECK_FALSE(session->unfinished().has_value());
}

TEST_CASE("session: /model takes over a paused run for good, also after a resume", "[app][e2e]") {
    EscOnBash esc{"main"};
    Rig r({{Call{"t", "bash", R"({"command":"exec sleep 60"})"}}, {report("finished")}});
    r.model.also_lists("claude-e2e-2").also_lists("claude-e2e-3");
    const auto dir = r.repo.root() / ".claude" / "commands";
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "ship.md") << "---\nmodel: env.anthropic/claude-e2e-2\n---\nSHIP-IT\n";
    cli::Run run;
    run.model = "env.anthropic/claude-e2e-1";
    auto session = open_session(r.repo.root(), &esc, run);
    esc.session = session.get();
    REQUIRE(session->run_line("/ship").paused);
    REQUIRE(session->switch_model("env.anthropic/claude-e2e-3").has_value());
    session.reset();
    run.resume = "last";
    run.model.clear();
    session = open_session(r.repo.root(), nullptr, run);
    const auto before = r.requests_with(R"("model":"claude-e2e-2")");
    CHECK(session->run_line("go on").exit == app::Exit::done);
    CHECK(r.requests_with(R"("model":"claude-e2e-2")") == before);
    CHECK(r.requests_with(R"("model":"claude-e2e-3")") > 0);
}

TEST_CASE("session: an Esc before a run starts does not lose the news of older work",
          "[app][e2e]") {
    const Rig r({{Call{"b", "bash", R"({"command":"cat pipe","background":true})"}},
                 {report("started it")},
                 {report("went on")},
                 {report("heard it")}}); // the news may come just after the line
    const auto pipe = r.repo.root() / "pipe";
    REQUIRE(::mkfifo(pipe.c_str(), 0600) == 0);
    const auto session = open_session(r.repo.root());
    REQUIRE(session->run_line("start it").exit == app::Exit::done);
    session->cancel();
    CHECK(session->run_line("never mind").paused);
    session->clear_cancel();
    std::ofstream(pipe) << "LATE\n"; // the command ends now
    for (int i = 0; i < 2000 && !session->at_work().empty(); ++i) {
        std::this_thread::sleep_for(10ms);
    }
    REQUIRE(session->at_work().empty());
    (void)session->run_wake(); // the run is paused: nothing goes to a model until a line
    CHECK(r.requests_with("LATE\\n") == 0);
    CHECK(session->run_line("go on").exit == app::Exit::done);
    CHECK(r.requests_with("LATE\\n") >= 1);
}

TEST_CASE("session: pruning an old session takes its snapshots and nothing else", "[app][e2e]") {
    const Rig r({});
    const auto snapshots = r.world.home() / ".lol" / "snap";
    const auto put = [](const std::filesystem::path& file, std::string_view text) {
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file) << text;
    };
    const std::string_view changed = R"({"agent":"main","step":"1.1","path":"/r/a","mode":420})";
    for (const auto* id : {"1", "2"}) {
        put(snapshots / id / "1", "old bytes");
        put(snapshots / id / "1.json", changed);
    }
    const auto elsewhere = r.world.home() / "elsewhere";
    put(elsewhere / "precious", "theirs");
    put(snapshots / "1" / "notes.txt", "theirs");
    put(snapshots / "1" / "8" / "deep", "theirs");
    put(snapshots / "1" / "7", "theirs"); // named like a copy, in no record
    std::filesystem::create_directory_symlink(elsewhere, snapshots / "1" / "link");
    for (int i = 0; i < 6; ++i) { // the latest four stay: 1 and 2 go
        REQUIRE(open_session(r.repo.root()) != nullptr);
    }
    for (const auto* left : {"notes.txt", "8/deep", "7", "link/precious"}) {
        INFO(left);
        CHECK(std::filesystem::exists(snapshots / "1" / left));
    }
    CHECK_FALSE(std::filesystem::exists(snapshots / "1" / "1.json"));
    CHECK_FALSE(std::filesystem::exists(snapshots / "2"));
}

TEST_CASE("session: a run whose end cannot be saved is not marked done", "[app][e2e]") {
    const Rig r({{Call{"a", "read", R"({"path":"calc.sh"})"}}, {report("THE-END")}});
    auto session = open_session(r.repo.root());
    auto db = store::Db::open(r.world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    // As a full disk does: the last message does not fit, a smaller write still would.
    REQUIRE(db->exec("CREATE TRIGGER full BEFORE INSERT ON messages "
                     "WHEN NEW.content_json LIKE '%THE-END%' "
                     "BEGIN SELECT RAISE(ABORT, 'disk full'); END"));
    CHECK(session->run_line("THE-GOAL").exit == app::Exit::done);
    const auto id = session->id();
    for (const bool closed : {false, true}) {
        INFO("closed " << closed);
        if (closed) {
            session.reset();
        }
        const auto stored = store::sessions::get(*db, id);
        REQUIRE(stored.has_value());
        CHECK(stored->run_json.contains("THE-GOAL")); // a resume goes on with it
        CHECK(stored->status == "active");
    }
}

TEST_CASE("session: an Esc as news wakes main pauses the run that had stopped", "[app][e2e]") {
    const Rig r({{Call{"b", "bash", R"({"command":"cat pipe","background":true})"}}});
    const auto pipe = r.repo.root() / "pipe"; // the next request gets a 500
    REQUIRE(::mkfifo(pipe.c_str(), 0600) == 0);
    const auto session = open_session(r.repo.root());
    REQUIRE(session->run_line("THE-GOAL").exit == app::Exit::config);
    std::ofstream(pipe) << "LATE\n";
    for (int i = 0; i < 2000 && !session->at_work().empty(); ++i) {
        std::this_thread::sleep_for(10ms);
    }
    session->cancel();
    CHECK(session->run_wake().paused);
    const auto open = session->unfinished();
    CHECK((open && open->paused));
    auto db = store::Db::open(r.world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    const auto stored = store::sessions::get(*db, session->id());
    REQUIRE(stored.has_value());
    CHECK(stored->status == "paused");
    CHECK(stored->run_json.contains(R"("paused":true)"));
}

TEST_CASE("session: news after a run that stopped does not mark that run done", "[app][e2e]") {
    const ScriptedModel::Turn start{
        Call{"b", "bash", R"({"command":"cat pipe","background":true})"}};
    Rig r({start}); // the next request gets a 500
    const auto pipe = r.repo.root() / "pipe";
    REQUIRE(::mkfifo(pipe.c_str(), 0600) == 0);
    auto session = open_session(r.repo.root());
    std::binary_semaphore woken{0};
    std::atomic_flag once; // it may be called more than once
    session->on_wake([&] {
        if (!once.test_and_set()) {
            woken.release();
        }
    });
    REQUIRE(session->run_line("THE-GOAL").exit == app::Exit::config);
    r.model.main({start, {report("heard it")}});
    std::ofstream(pipe) << "LATE\n";
    REQUIRE(woken.try_acquire_for(20s));
    CHECK(session->run_wake().exit == app::Exit::done);
    CHECK(r.requests_with("LATE\\n") >= 1);

    auto db = store::Db::open(r.world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    const auto id = session->id();
    for (const bool closed : {false, true}) {
        INFO("closed " << closed);
        if (closed) {
            session.reset();
        }
        const auto stored = store::sessions::get(*db, id);
        REQUIRE(stored.has_value());
        CHECK(stored->run_json.contains("THE-GOAL"));
        CHECK(stored->status.starts_with("stopped: "));
    }
}
