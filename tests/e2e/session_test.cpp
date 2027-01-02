// The Session as the REPL uses it: Esc pauses a run and the next line goes on with it, news wakes
// main between runs, what a resume brings back.
#include "lol/app/session.hpp"
#include "lol/store/db.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/usage.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/services.hpp"

#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/gate.hpp"
#include "support/live_session.hpp"
#include "support/lol.hpp"
#include "support/procs.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <SQLiteCpp/Column.h>
#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Statement.h>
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
#include <cerrno>
#include <chrono>
#include <cstdint>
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
    REQUIRE(tools::register_builtins(registry, {.forge = true}));
    tools::TaskTable tasks;
    tools::PathLocks locks;
    const tools::Services none{.tasks = tasks, .locks = locks};
    const auto unmet = tools::unmet_needs(registry, none);
    for (const auto* tool : {"bash", "skill", "web", "pr", "pr_write"}) {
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
            CHECK(q.body.contains("1. DONE-WHEN-ONE"));
            CHECK(q.body.contains("The user added: use the pool instead"));
        }
    }
}

TEST_CASE("session: a plain line is no run: nothing is left of it, however it ends", "[app][e2e]") {
    EscOnBash esc{"main"};
    const Rig r({{Call{"t", "bash", R"({"command":"exec sleep 60"})"}}, {Say{"ANSWER"}}});
    auto session = open_session(r.repo.root(), &esc);
    esc.session = session.get();
    const auto stopped = session->run_line("FIRST-LINE");
    CHECK(stopped.interrupted);
    CHECK_FALSE(stopped.paused);
    CHECK_FALSE(stopped.not_proven);
    CHECK(stopped.report.empty());
    CHECK_FALSE(session->unfinished().has_value());
    CHECK(session->recent().value().front().status == "stopped: Esc");

    CHECK(session->run_line("NEXT-LINE").exit == app::Exit::done);
    CHECK(session->recent().value().front().status == "done");
    CHECK(r.requests_with("The user stopped you here (Esc).") == 1);
    CHECK(r.requests_with("The goal stands") == 0);

    const auto failed = session->run_line("ONE-MORE"); // the script has no answer: a 501
    CHECK(failed.exit == app::Exit::config);
    CHECK_FALSE(failed.interrupted);
    CHECK_FALSE(session->unfinished().has_value());
    CHECK(session->recent().value().front().status.starts_with("stopped: "));
    CHECK(r.requests_with("You are the judge") == 0);
    CHECK(session->continue_run().report.empty()); // nothing to go on with

    session.reset(); // the list of /resume still says how it ended
    const auto later = open_session(r.repo.root());
    CHECK(later->recent().value().front().status.starts_with("stopped: "));
}

TEST_CASE("session: headless, a line without a command is a goal", "[app][e2e]") {
    const Rig r({{report("finished")}});
    cli::Run run;
    run.headless = true;
    const auto session = open_session(r.repo.root(), nullptr, run);
    CHECK(session->run_line("THE-WORK").exit == app::Exit::done);
    CHECK(r.requests_with("You are the judge") == 1);
    CHECK(r.requests_with(R"(# /goal\n\nA run:)") == 1);
}

TEST_CASE("session: /compact keeps the rules of a run that waits", "[app][e2e]") {
    EscOnBash esc{"main"};
    const Rig r({{Call{"t", "bash", R"({"command":"exec sleep 60"})"}},
                 {report("finished")},
                 {report("finished")}});
    const auto session = open_session(r.repo.root(), &esc);
    esc.session = session.get();
    REQUIRE(session->run_line("/goal THE-WORK").paused);
    esc.session = nullptr;
    REQUIRE(session->compact_now().has_value());
    CHECK(session->run_line("go on").exit == app::Exit::done);
    CHECK(std::ranges::any_of(r.provider->requests(), [](const HttpRequest& q) {
        const auto summary = q.body.find("Summary of the session so far");
        const auto goal =
            q.body.find(R"(Goal (still in force after compaction):\nTHE-WORK)", summary);
        return goal != std::string::npos && q.body.find("## Until it is done", summary) < goal;
    }));
}

namespace {

// Types a line at each notice that lol waits before it asks again, so that it asks at once.
class TypesOn final : public agent::Observer {
public:
    void on_notice(std::string_view text) override {
        if (text.contains("asking again in") && session != nullptr) {
            session->queue("and?", "and?");
        }
    }

    app::Session* session = nullptr;
};

} // namespace

TEST_CASE("session: every reply cut off: only a run is said to go on with lol -c", "[app][e2e]") {
    auto provider = FakeProvider::start([](const HttpRequest& q) {
        if (q.method == "GET") {
            return HttpResponse{.status = 200,
                                .content_type = "application/json",
                                .body = models_json(std::vector<std::string>{"claude-e2e-1"})};
        }
        const std::vector<Block> blocks{Say{"cut off in the middle"}};
        HttpResponse reply{.status = 200,
                           .content_type = "text/event-stream",
                           .body = anthropic_sse(blocks, "claude-e2e-1")};
        reply.reset_after = reply.body.find("content_block_stop");
        return reply;
    });
    REQUIRE(provider.has_value());
    LolWorld world{(*provider)->base_url()};
    world.set("LOL_TEST_CLOCK_SPEED=2000"); // its backoffs
    const SealedEnv env{world};
    const auto repo = Rig::make_repo();
    TypesOn types;
    const auto session = open_session(repo.root(), &types);
    types.session = session.get();
    const bool goal = GENERATE(true, false);
    const auto out = session->run_line(goal ? "/goal THE-WORK" : "THE-LINE");
    INFO(out.report);
    CHECK(out.report.contains("What was done stands"));
    CHECK(out.report.contains("`lol -c` goes on from here") == goal);
    CHECK(out.report.contains("/model"));
}

TEST_CASE("session: a plain goal that v1.7 left goes on, with the rules it had then",
          "[app][e2e]") {
    const Rig r({{Say{"hello"}}, {report("finished")}});
    {
        const auto session = open_session(r.repo.root());
        REQUIRE(session->run_line("hi").exit == app::Exit::done);
        auto db = store::Db::open(r.world.home() / ".lol" / "lol.db");
        REQUIRE(db.has_value());
        REQUIRE(store::sessions::set_run(*db,
                                         session->id(),
                                         R"({"run":{"goal":"OLD-GOAL","done_when":["it works"],)"
                                         R"("gaps":[],"model":"","judged":true,"paused":false},)"
                                         R"("todo":[]})"));
    }
    cli::Run again;
    again.resume = "last";
    const auto session = open_session(r.repo.root(), nullptr, again);
    CHECK(session->continue_run().exit == app::Exit::done);
    CHECK_FALSE(session->unfinished().has_value());
    CHECK(r.requests_with("You are the judge") == 1);
    CHECK(std::ranges::any_of(r.provider->requests(), [](const HttpRequest& q) {
        const auto rules = q.body.find(R"(# /goal\n\nA run:)");
        return rules < q.body.find(R"(Goal:\nOLD-GOAL)", rules);
    }));
}

TEST_CASE("session: /goal replaces a paused run", "[app][e2e]") {
    EscOnBash esc{"main"};
    const Rig r(kPausedThenDone);
    const auto session = open_session(r.repo.root(), &esc);
    esc.session = session.get();
    REQUIRE(session->run_line("/goal OLD-GOAL").paused);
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
    CHECK(session->run_line("/goal FIRST").paused); // a new goal: the next line continues it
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
        CHECK(session->run_line("/goal go").paused);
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

TEST_CASE("session: a resume without a word adds nothing to the goal", "[app][e2e]") {
    // Failure first: each `lol -c -p` put an empty "The user added:" into the goal.
    const ScriptedModel::Turn sleeps{Call{"t", "bash", R"({"command":"exec sleep 60"})"}};
    EscOnBash esc{"main"};
    const Rig r({sleeps, sleeps, sleeps, {report("finished")}});
    {
        const auto session = open_session(r.repo.root(), &esc);
        esc.session = session.get();
        REQUIRE(session->run_line("/goal THE-GOAL").paused);
        esc.session = nullptr;
    }
    cli::Run again;
    again.resume = "last";
    for (const auto* line : {"", " \n"}) {
        const auto session = open_session(r.repo.root(), &esc, again);
        esc.session = session.get();
        REQUIRE(session->run_line(line).paused);
        CHECK(session->unfinished().value_or(app::Unfinished{}).goal == "THE-GOAL");
        esc.session = nullptr;
    }
    CHECK(r.requests_with("The user add") == 0); // "added", nor "adds"
    const auto session = open_session(r.repo.root(), nullptr, again);
    CHECK(session->run_line("one word").exit == app::Exit::done);
    CHECK(r.requests_with("The user added: one word") >= 1);
}

TEST_CASE("session: a new worker is told what the plan of the goal has learned", "[app][e2e]") {
    constexpr std::string_view kPlan = "docs/plans/2026/12/28/101-x";
    Rig r({{Call{"t",
                 "task",
                 R"({"role":"worker","files_owned":["src/**"],"prompt":"WORK-MARK","why":"x"})"}},
           {report("finished")}});
    r.model.agent("WORK-MARK", {{Say{"Status: done"}}});
    std::filesystem::create_directories(r.repo.root() / kPlan);
    std::ofstream(r.repo.root() / kPlan / "status.yml")
        << "status: building\nworks:\n  - ONE-BUILD\ntried_failed:\n  - LOCK-PER-FILE\n";
    const auto session = open_session(r.repo.root());
    CHECK(session->run_line(std::format("/goal execute {}", kPlan)).exit == app::Exit::done);
    const auto asked = r.provider->requests();
    const auto worker = std::ranges::find_if(asked, [](const HttpRequest& q) {
        return q.body.contains("agent on a team run by a coordinator");
    });
    REQUIRE(worker != asked.end());
    CHECK(worker->body.contains("Tried and failed:\\n- LOCK-PER-FILE"));
    CHECK(worker->body.contains("- ONE-BUILD"));
}

TEST_CASE("session: of two open in one repo, the empty one leaves the other alone", "[app][e2e]") {
    const Rig r({{report("first")}, {report("second")}});
    auto talk = open_session(r.repo.root());
    REQUIRE(talk->run_line("THE-TALK").exit == app::Exit::done);
    auto empty = open_session(r.repo.root());
    const auto later = open_session(r.repo.root()); // opens while both are live, one still empty
    CHECK(empty->recent().value().size() == 1);
    empty.reset();
    REQUIRE(talk->run_line("go on").exit == app::Exit::done);
    const auto id = talk->id();
    talk.reset();
    const auto left = later->recent().value();
    REQUIRE(left.size() == 1);
    CHECK(left[0].id == id);
    CHECK(left[0].message_count == 4);
    REQUIRE(later->run_line("hello").exit == app::Exit::done); // its row is still there
    CHECK(later->recent().value().size() == 2);
}

TEST_CASE("session: Esc stops a foreground subagent and its command", "[app][e2e]") {
    EscOnBash esc{"worker"};
    Rig r({{Call{"t", "task", R"({"prompt":"SLOW-ONE","why":"test"})"}}, {report("done")}});
    r.model.agent("SLOW-ONE", {{Call{"w", "bash", R"({"command":"exec sleep 60"})"}}});
    const auto session = open_session(r.repo.root(), &esc);
    esc.session = session.get();
    const auto start = std::chrono::steady_clock::now();
    CHECK(session->run_line("/goal go").paused);
    CHECK(std::chrono::steady_clock::now() - start < 30s);
    session->stop_agents();
    CHECK(esc.failed.starts_with("worker"));
    CHECK(session->agents().empty()); // off the roster: the run that goes on is alone
}

TEST_CASE("session: Esc stops a background subagent, a background command goes on", "[app][e2e]") {
    EscOnBash esc{"worker"};
    // The command ends when the test writes its fifo, after the Esc: under load a fixed sleep could
    // end while the first run still waits for its worker, and its news would take a turn there.
    const TempDir gates{"gate"}; // outside the repo: no git status or evidence opens the fifo
    const auto gate = gates.path() / "esc-done";
    REQUIRE(::mkfifo(gate.c_str(), 0600) == 0);
    Rig r({{Call{"b",
                 "bash",
                 std::format(R"({{"command":"cat {} > /dev/null; echo OUTLIVES-ESC",)"
                             R"("background":true}})",
                             gate.string())}},
           {Call{"t", "task", R"({"prompt":"SLOW-ONE","why":"test","background":true})"}},
           {Say{"waiting"}},
           {report("done")},
           {report("done")}});
    r.model.agent("SLOW-ONE", {{Call{"w", "bash", R"({"command":"exec sleep 60"})"}}});
    const auto session = open_session(r.repo.root(), &esc);
    esc.session = session.get();
    const auto start = std::chrono::steady_clock::now();
    CHECK(session->run_line("/goal go").paused);
    session->stop_agents();
    CHECK(std::chrono::steady_clock::now() - start < 30s);
    CHECK(esc.failed.starts_with("worker"));
    REQUIRE(release_fifo(gate));
    for (int i = 0; i < 2000 && !session->at_work().empty(); ++i) {
        std::this_thread::sleep_for(10ms); // it has ended, and reported, before the next run
    }
    CHECK(session->run_line("go on").exit == app::Exit::done);
    CHECK(r.requests_with("OUTLIVES-ESC\\n") >= 1);
}

TEST_CASE("session: a command that ends between runs wakes main", "[app][e2e]") {
    // The command ends when the test writes its fifo, after the first run: a fixed sleep could end
    // inside it, and then its news is heard there and its output is also in the judge's evidence.
    const TempDir gates{"gate"}; // outside the repo: no git status or evidence opens the fifo
    const auto gate = gates.path() / "run-done";
    REQUIRE(::mkfifo(gate.c_str(), 0600) == 0);
    const Rig r({{Call{"b",
                       "bash",
                       std::format(R"({{"command":"cat {} > /dev/null; echo IT-ENDED",)"
                                   R"("background":true}})",
                                   gate.string())}},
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
    REQUIRE(release_fifo(gate));
    REQUIRE(woken.try_acquire_for(20s));
    CHECK(session->run_wake().exit == app::Exit::done);
    CHECK(r.requests_with("IT-ENDED\\n") == 1);
    CHECK_FALSE(session->unfinished().has_value());
}

TEST_CASE("session: leaving waits for no zombie that nobody reaps", "[app][e2e]") {
    // As in a container whose first process waits for no orphan: they come here, and stay zombies
    // until the end of the test.
    SubreaperScope orphans;
    const Rig r({{Call{"b",
                       "bash", // `true` is an orphan of the server's group
                       R"({"command":"(true &); exec sleep 60","background":true})"}},
                 {report("started it")}});
    {
        const auto session = open_session(r.repo.root());
        CHECK(session->run_line("start it").exit == app::Exit::done);
        CHECK(session->at_work().size() == 1);
        const auto began = std::chrono::steady_clock::now();
        session->stop_all(20s);
        CHECK(std::chrono::steady_clock::now() - began < 10s);
    }
    orphans.reap_orphans(0);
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

TEST_CASE("session: a resume brings back each item's PR, reason and needs", "[app][e2e]") {
    const Rig r({{Call{"l",
                       "todo",
                       R"({"items":[{"text":"schema","status":"done","pr":"db"},)"
                       R"({"text":"csv","status":"dropped","pr":"ui","why":"not asked"},)"
                       R"({"text":"page","status":"pending","pr":"ui","needs":["db"]}]})"}},
                 {Call{"l2", "todo", R"({"items":[{"text":"schema","status":"done","pr":"db"}]})"}},
                 {report("done")}});
    REQUIRE(open_session(r.repo.root())->run_line("plan it").exit == app::Exit::done);
    cli::Run again;
    again.resume = "last";
    const auto session = open_session(r.repo.root(), nullptr, again);
    const auto& todo = session->todo();
    REQUIRE(todo.size() == 3);
    CHECK(todo[1].pr == "ui");
    CHECK(todo[1].why == "not asked");
    CHECK(todo[1].status == tools::TodoStatus::dropped);
    CHECK(todo[2].needs == std::vector<std::string>{"db"});
    CHECK(todo[2].left_out); // the second call forgot it: dropped, for no reason, and so it stays
    CHECK(todo[2].status == tools::TodoStatus::dropped);
}

TEST_CASE("session: an MCP server added between runs is there in the next one", "[app][e2e]") {
    const Rig r({{report("first")},
                 {Call{"m", "mcp", R"({"action":"call","server":"fake","tool":"ping"})"}},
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
                 {report("started it")}}); // the wake's request gets a 501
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
    CHECK(session->run_line("never mind").interrupted);
    session->clear_cancel();
    std::ofstream(pipe) << "LATE\n"; // the command ends now
    for (int i = 0; i < 2000 && !session->at_work().empty(); ++i) {
        std::this_thread::sleep_for(10ms);
    }
    REQUIRE(session->at_work().empty());
    CHECK(session->run_line("go on").exit == app::Exit::done);
    CHECK(r.requests_with("LATE\\n") >= 1);
}

TEST_CASE("session: pruning an old session leaves ~/.lol/snap of an earlier lol alone",
          "[app][e2e]") {
    const Rig r({});
    const auto old = r.world.home() / ".lol" / "snap" / "1";
    std::filesystem::create_directories(old);
    std::ofstream(old / "1") << "old bytes";
    std::ofstream(old / "1.json") << R"({"agent":"main","step":"1.1","path":"/r/a","mode":420})";
    for (int i = 0; i < 6; ++i) { // the latest four stay: 1 and 2 go
        REQUIRE(open_session(r.repo.root()) != nullptr);
    }
    auto db = store::Db::open(r.world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    const auto owner = store::sessions::get(*db, 1);
    REQUIRE_FALSE(owner.has_value()); // pruned: its files would have gone with it
    CHECK(owner.error().code == store::Code::not_found);
    CHECK(std::filesystem::exists(old / "1"));
    CHECK(std::filesystem::exists(old / "1.json"));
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
    CHECK(session->run_line("/goal THE-GOAL").exit == app::Exit::done);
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
    const auto pipe = r.repo.root() / "pipe"; // the next request gets a 501
    REQUIRE(::mkfifo(pipe.c_str(), 0600) == 0);
    const auto session = open_session(r.repo.root());
    // Waits for the news itself, not for the command to end: under load its reminder lags the
    // end, and a wake with nothing to hear returns before it can pause.
    std::binary_semaphore woken{0};
    std::atomic_flag once; // it may be called more than once
    session->on_wake([&] {
        if (!once.test_and_set()) {
            woken.release();
        }
    });
    REQUIRE(session->run_line("/goal THE-GOAL").exit == app::Exit::config);
    std::ofstream(pipe) << "LATE\n";
    REQUIRE(woken.try_acquire_for(20s));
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
    Rig r({start}); // the next request gets a 501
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
    REQUIRE(session->run_line("/goal THE-GOAL").exit == app::Exit::config);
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

TEST_CASE("session: a stored message that cannot be read costs a resume that message, once",
          "[app][e2e]") {
    const Rig r({{Call{"a", "bash", R"({"command":"echo READ-ME"})"}},
                 {report("FIRST-ANSWER")},
                 {report("SECOND-ANSWER")}});
    REQUIRE(open_session(r.repo.root())->run_line("THE-GOAL").exit == app::Exit::done);
    auto db = store::Db::open(r.world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    REQUIRE(db->exec("UPDATE messages SET content_json = '{\"ro' WHERE seq = 2")); // the call

    cli::Run again;
    again.resume = "last";
    {
        const auto session = open_session(r.repo.root(), nullptr, again);
        REQUIRE(session->warnings().size() == 1);
        CHECK(session->warnings()[0].contains("1 stored message could not be read back"));
        CHECK(session->run_line("AND-NOW").exit == app::Exit::done);
    }
    const auto requests = r.provider->requests();
    const auto last = std::ranges::find_if(requests, [](const HttpRequest& q) {
        return q.body.contains("AND-NOW") && !q.body.contains("You are the judge");
    });
    REQUIRE(last != requests.end());
    CHECK(last->body.contains("THE-GOAL"));
    CHECK(last->body.contains("READ-ME"));
    CHECK(last->body.contains("FIRST-ANSWER"));
    CHECK(open_session(r.repo.root(), nullptr, again)->warnings().empty()); // mended for good
}

TEST_CASE("session: what was used while lol.db took nothing is in the bill once it does again",
          "[app][e2e]") {
    const ScriptedModel::Turn looks{Call{"a", "read", R"({"path":"calc.sh"})"}};
    const Rig r({looks, {report("FIRST-END")}, looks, {report("SECOND-END")}});
    auto session = open_session(r.repo.root());
    auto db = store::Db::open(r.world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    for (const auto* on :
         {"INSERT ON messages", "INSERT ON usage", "UPDATE OF title ON sessions"}) {
        REQUIRE(db->exec(std::format("CREATE TRIGGER \"full {0}\" BEFORE {0} "
                                     "BEGIN SELECT RAISE(ABORT, 'disk full'); END",
                                     on)));
    }
    REQUIRE(session->run_line("FIRST-LINE").exit == app::Exit::done);
    const auto id = session->id();
    const auto bill = [&] { return store::usage::since(*db, id, 0).value(); };
    CHECK(bill().empty());
    for (const auto* on :
         {"INSERT ON messages", "INSERT ON usage", "UPDATE OF title ON sessions"}) {
        REQUIRE(db->exec(std::format("DROP TRIGGER \"full {}\"", on)));
    }
    REQUIRE(session->run_line("SECOND-LINE").exit == app::Exit::done);
    session.reset();
    const auto stored = store::sessions::get(*db, id).value();
    const auto asked = static_cast<std::int64_t>(r.requests_with("claude-e2e-1"));
    CHECK(asked == 4);
    REQUIRE(bill().size() == 1);
    CHECK(bill().at(0).tokens.in == asked * 120); // each reply of the script is billed that
    CHECK(stored.tokens.in == asked * 120);
    CHECK(stored.title == "FIRST-LINE"); // not the second line, which came when it could be saved
    SQLite::Statement at(db->raw(), "SELECT COUNT(DISTINCT at) FROM usage WHERE session_id = ?");
    at.bind(1, id);
    REQUIRE(at.executeStep());
    CHECK(at.getColumn(0).getInt64() == asked); // each has its own time, not that of the save
}

TEST_CASE("session: a usage table that cannot be written costs no message and stores none twice",
          "[app][e2e]") {
    const ScriptedModel::Turn looks{Call{"a", "read", R"({"path":"calc.sh"})"}};
    const Rig r({looks, {report("FIRST-END")}, looks, {report("SECOND-END")}});
    auto session = open_session(r.repo.root());
    auto db = store::Db::open(r.world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    // What a read error under it does: SQLite undoes the whole transaction the insert is in.
    REQUIRE(db->exec("CREATE TRIGGER broken BEFORE INSERT ON usage "
                     "BEGIN SELECT RAISE(ROLLBACK, 'disk I/O error'); END"));
    REQUIRE(session->run_line("FIRST-LINE").exit == app::Exit::done);
    REQUIRE(session->run_line("SECOND-LINE").exit == app::Exit::done);
    const auto id = session->id();
    session.reset();
    std::string stored;
    const auto messages = store::messages::list(*db, id).value();
    for (const auto& message : messages) {
        stored += message.content_json;
    }
    for (const std::string_view once : {"FIRST-LINE", "FIRST-END", "SECOND-LINE", "SECOND-END"}) {
        INFO(once);
        const auto at = stored.find(once);
        REQUIRE(at != std::string::npos);
        CHECK(stored.find(once, at + once.size()) == std::string::npos);
    }
}
