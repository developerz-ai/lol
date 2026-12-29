#include "lol/agent/claims.hpp"
#include "lol/agent/compact.hpp"
#include "lol/agent/files.hpp"
#include "lol/agent/subagents.hpp"
#include "lol/agent/tree_audit.hpp"
#include "lol/app/toolbox.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/mcp/gateway.hpp"
#include "lol/tools/mcp/manager.hpp"
#include "lol/tools/workers.hpp"

#include "support/agent_fakes.hpp"
#include "support/tools_fakes.hpp"
#include "support/tools_mcp_fakes.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
using namespace std::chrono_literals;

// prompts/subagent.md's stand-in: a member's system prompt. Its task is its first message.
constexpr std::string_view kBrief = "ROLE={{role}} WHY={{why}}\nFILES={{files_owned}}\nROSTER={{"
                                    "roster}}\nWT={{worktree}}\nENV={{environment}}";

class Resolver final : public ModelResolver {
public:
    std::expected<std::string, std::string> resolve(std::string_view ref) const override {
        if (ref == "unknown-vendor-id") {
            return std::unexpected("no such model");
        }
        return std::string(ref);
    }
};

// The task's first line (after `TASK=`, when it has one) names what each scripted agent does.
std::string task_of(const lol::provider::Messages& messages) {
    auto first = text_of(messages.front());
    auto at = first.find("TASK=");
    at = at == std::string::npos ? 0 : at + 5;
    return first.substr(at, first.find('\n', at) - at);
}

std::string task_of(const lol::provider::Request& req) {
    return task_of(req.messages);
}

std::string task_of(const Recorded& rec) {
    return task_of(rec.messages);
}

struct Hive_ {
    FakeProvider provider;
    FakeTools tools;
    FakeShell shell;
    RecordingObserver observer;
    TempDir dir;
    Resolver resolver;
    const ModelResolver* models =
        nullptr;                 // what a role file's names are matched by; null = resolver
    StaffBoard* board = nullptr; // null = staff
    imports::RoleCatalog roles;
    PostOffice post{observer};
    Ownership ownership{dir.path()};
    StaffBoard staff{Staff{.main = "main-m",
                           .worker = {.mix = {"worker-a", "worker-b"}},
                           .explore = Lineup::one("cheap"),
                           .judge = Lineup::one("judge-m"),
                           .compact = Lineup::one("cheap")},
                     resolver,
                     [](const Staff&, bool) { return std::expected<void, std::string>{}; }};
    std::size_t width = kDefaultWidth;
    Model* model = nullptr;        // the members' model; null = provider
    Shell* git = nullptr;          // the members' shell; null = shell
    Toolbox* main_tools = nullptr; // null = tools
    Toolbox* read_only_tools = nullptr;
    std::function<std::optional<imports::RoleCatalog>()> fresh_roles;

    Hive_() {
        shell.on("git status --porcelain", 0, "");
        tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: code"); }, true, 20ms);
        tools.add(
            "edit", [](const auto& c, const auto&) { return ok(c, "ok: 1 edits"); }, false, 40ms);
        tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)"); });
    }

    std::shared_ptr<Hive> make(asio::any_io_executor ex) {
        HiveSetup setup;
        setup.width = width;
        setup.brief_template = std::string(kBrief);
        setup.plan_brief = "PLAN WELL";
        setup.fresh_roles = fresh_roles;
        return Hive::create(ex,
                            HiveDeps{model != nullptr ? *model : provider,
                                     main_tools != nullptr ? *main_tools : tools,
                                     observer,
                                     git != nullptr ? *git : shell,
                                     post,
                                     ownership,
                                     board != nullptr ? *board : staff,
                                     models != nullptr ? *models : resolver,
                                     roles,
                                     dir.path(),
                                     dir.path() / "tmp/lol",
                                     nullptr,
                                     nullptr,
                                     read_only_tools},
                            setup);
    }
};

// Runs `body(hive)` and shuts the hive down after.
template <typename Body>
auto with_hive(Hive_& h, Body body, int threads = 4) {
    return run_async(
        [&](auto ex) {
            return
                [](auto ex2, Hive_& hv, Body b)
                    -> asio::awaitable<typename decltype(b(std::shared_ptr<Hive>{}))::value_type> {
                    auto hive = hv.make(ex2);
                    auto out = co_await b(hive);
                    co_await hive->shutdown();
                    co_return out;
                }(ex, h, body);
        },
        threads);
}

asio::awaitable<CallOutcome>
task(const std::shared_ptr<Hive>& hive, boost::json::object args, std::string id = "t1") {
    auto tool = hive->task_tool();
    co_return co_await tool.run(call(std::move(id), "task", std::move(args)),
                                CallContext{"main", {}});
}

// The members' model, holding each stream until `n` are in at once: whether they run side by side
// shows without a sleep. A stream that waited `patience` in vain goes on, so a cap fails the test
// instead of hanging it. Other work can wait for that moment too (opened()). The count and the
// timers live on one strand of the run's context, which must outlive it.
class Rendezvous final : public Model {
public:
    Rendezvous(Model& inner,
               std::size_t n,
               std::chrono::seconds patience,
               const asio::any_io_executor& ex)
        : inner_(inner), n_(n), patience_(patience), strand_(asio::make_strand(ex)) {}

    asio::awaitable<std::expected<lol::provider::Message, lol::provider::Error>>
    stream(const lol::provider::Request& req, lol::provider::EventSink& sink) override {
        co_await asio::co_spawn(strand_, arrive(), asio::use_awaitable);
        auto reply = co_await inner_.stream(req, sink);
        co_await asio::co_spawn(strand_, leave(), asio::use_awaitable);
        co_return reply;
    }

    // Returns once all `n` streams were in at once, or after `patience`.
    asio::awaitable<void> opened() {
        co_await asio::co_spawn(strand_, wait(), asio::use_awaitable);
    }

    [[nodiscard]] std::size_t peak() const { return peak_.load(); }

private:
    asio::awaitable<void> arrive() {
        peak_ = std::max(peak_.load(), ++in_);
        if (in_ >= n_) {
            open_ = true;
            for (auto* t : waiting_) {
                t->cancel();
            }
            waiting_.clear();
        }
        co_await wait();
    }

    asio::awaitable<void> wait() {
        if (open_) {
            co_return;
        }
        asio::steady_timer timer(strand_, patience_);
        waiting_.push_back(&timer);
        boost::system::error_code ec;
        co_await timer.async_wait(asio::redirect_error(asio::use_awaitable, ec));
        std::erase(waiting_, &timer); // gone already when the last one let it go
    }

    asio::awaitable<void> leave() {
        --in_;
        co_return;
    }

    Model& inner_;
    std::size_t n_;
    std::chrono::seconds patience_;
    asio::strand<asio::any_io_executor> strand_;
    std::size_t in_ = 0;                         // on the strand
    bool open_ = false;                          // on the strand: all were in once
    std::vector<asio::steady_timer*> waiting_{}; // on the strand
    std::atomic<std::size_t> peak_{0};
};

// Reads that hold until the members' streams are all in: how many run at once is what the step
// let go together, not how fast each one is.
struct HeldReads {
    std::atomic<std::size_t> in{0};
    std::atomic<std::size_t> peak{0};
    std::atomic<std::size_t> done{0};
};

asio::awaitable<CallOutcome>
held_read(Rendezvous& gate, HeldReads& reads, const lol::provider::ToolCall& c) {
    const auto now = ++reads.in;
    for (auto p = reads.peak.load(); now > p && !reads.peak.compare_exchange_weak(p, now);) {
    }
    co_await gate.opened();
    --reads.in;
    ++reads.done;
    co_return CallOutcome{lol::provider::ToolResult{c.id, "1: code"}};
}

struct Survey {
    TurnEnd::Status status = TurnEnd::Status::failed;
    std::size_t tasks_peak = 0;
    std::size_t reads_peak = 0;
    std::size_t reads_done = 0;
};

// Main's one reply: `tasks` explore tasks, then `reads` read-only calls that use the pool; the hive
// is as wide as the tasks.
Survey survey(Hive_& h, std::size_t tasks, std::size_t reads) {
    h.width = tasks;
    h.provider.respond(
        [](const auto& req) { return FakeProvider::Reply(say("read " + task_of(req))); });
    FakeProvider main_model;
    std::vector<lol::provider::ToolCall> step;
    for (std::size_t i = 0; i < tasks; ++i) {
        step.push_back(call(std::format("t{}", i),
                            "task",
                            {{"role", "explore"}, {"prompt", std::format("TASK=part{}", i)}}));
    }
    for (std::size_t i = 0; i < reads; ++i) {
        step.push_back(call(std::format("r{}", i), "read", {{"path", std::format("f{}", i)}}));
    }
    // Several tasks in one reply run in the background: main waits for their reports (its
    // inbox), and each wakes it, so it answers any number of turns after the first.
    main_model.respond([step = std::move(step)](const auto& req) {
        return req.messages.size() == 1 ? FakeProvider::Reply(calls(step))
                                        : FakeProvider::Reply(say("all read"));
    });
    return run_async(
        [&](auto ex) {
            return
                [](auto ex2, Hive_& hv, FakeProvider& m, std::size_t n) -> asio::awaitable<Survey> {
                    Rendezvous gate(hv.provider, n, 10s, ex2);
                    HeldReads held;
                    hv.model = &gate;
                    auto hive = hv.make(ex2);
                    LocalTool read;
                    read.def.name = "read";
                    read.parallel_safe = true; // and on the pool: under the cap
                    read.run = [&gate, &held](const lol::provider::ToolCall& c,
                                              const CallContext&) {
                        return held_read(gate, held, c);
                    };
                    ToolSet tools(hv.tools, {hive->task_tool(), std::move(read)});
                    AgentSpec spec;
                    spec.name = "main";
                    spec.models = {"main-m"};
                    spec.system = "system";
                    Agent agent(ex2,
                                spec,
                                Services{m,
                                         tools,
                                         hv.observer,
                                         hv.dir.path(),
                                         hv.dir.path() / "tmp/lol",
                                         hv.post.join("main"),
                                         nullptr,
                                         nullptr,
                                         nullptr});
                    const auto end = co_await agent.run("survey it");
                    co_await hive->shutdown();
                    hv.model = nullptr;
                    co_return Survey{end.status, gate.peak(), held.peak.load(), held.done.load()};
                }(ex, h, main_model, tasks);
        },
        4);
}

} // namespace

TEST_CASE("task: bad arguments are tool errors", "[agent][subagents]") {
    Hive_ h;
    auto out = run_async([&](auto ex) {
        return [](auto ex2, Hive_& hv) -> asio::awaitable<std::vector<CallOutcome>> {
            auto hive = hv.make(ex2);
            std::vector<CallOutcome> v;
            v.push_back(co_await task(hive, {{"role", "worker"}}));
            v.push_back(co_await task(hive, {{"role", "pilot"}, {"prompt", "x"}}));
            v.push_back(co_await task(hive,
                                      {{"role", "explore"},
                                       {"prompt", "x"},
                                       {"files_owned", boost::json::array{"a/**"}}}));
            v.push_back(co_await task(hive, {{"prompt", "x"}, {"files_owned", "src/**"}}));
            v.push_back(co_await task(hive, {{"prompt", "x"}, {"id", "worker:ghost"}}));
            v.push_back(co_await task(hive,
                                      {{"role", "plan"},
                                       {"prompt", "x"},
                                       {"files_owned", boost::json::array{"src/**"}}}));
            co_await hive->shutdown();
            co_return v;
        }(ex, h);
    });
    CHECK(out[0].result.content == "task needs a prompt: the brief for the agent");
    CHECK(out[1].result.content ==
          "unknown role pilot; roles: worker, explore, review, plan, advisor");
    // One report file is all a read-only agent may own: a glob is refused.
    CHECK(out[2].result.content ==
          "role explore is read-only: files_owned may name one report file it writes its "
          "findings to (a path, no glob), nothing else");
    CHECK(out[3].result.content == "files_owned must be a list of globs");
    CHECK(out[4].result.content == "no agent worker:ghost; known: none");
    CHECK(out[5].result.content ==
          "role plan writes plans only: files_owned must be under docs/plans/");
    for (const auto& o : out) {
        CHECK(o.result.is_error);
    }
    CHECK(h.provider.requests().empty());
}

TEST_CASE("task: two workers with disjoint sets edit in parallel; a collision is refused",
          "[agent][subagents][concurrency]") {
    Hive_ h;
    // The first edit of each worker waits (bounded) until the other's has started too, so the
    // overlap is of the two edits themselves, not of any two tools.
    std::atomic<int> first_edits{0};
    std::atomic<bool> overlapped{false};
    h.tools.add(
        "edit",
        [&](const auto& c, const auto& ctx) {
            // As RegistryToolbox's may_write does.
            if (auto allowed = h.ownership.authorize(
                    ctx.agent, h.dir.path() / std::string(c.args.at("path").as_string()));
                !allowed) {
                return lol::provider::ToolResult{c.id, allowed.error(), true};
            }
            if (c.id == "n1" || c.id == "u1") {
                ++first_edits;
                for (int i = 0; i < 1000 && first_edits.load() < 2; ++i) {
                    std::this_thread::sleep_for(2ms);
                }
                if (first_edits.load() == 2) {
                    overlapped = true;
                }
            }
            return ok(c, "ok: 1 edits");
        },
        false);
    // ui keeps its claim (a `hold` step) until net has seen the refusal: no timing assumption.
    std::atomic<bool> net_refused{false};
    h.tools.add("hold", [&](const auto& c, const auto&) {
        for (int i = 0; i < 1000 && !net_refused.load(); ++i) {
            std::this_thread::sleep_for(5ms);
        }
        return ok(c, "held");
    });
    h.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        auto t = task_of(req);
        const auto step = req.messages.size();
        if (t == "net") {
            if (step == 1) {
                return calls({call("n1", "edit", {{"path", "src/net/a.cpp"}}),
                              call("n2", "edit", {{"path", "src/ui/x.cpp"}})});
            }
            net_refused = true;
            return say("net done: " + last_text(req));
        }
        if (t == "ui") {
            if (step == 1) {
                return calls({call("u1", "edit", {{"path", "src/ui/x.cpp"}})});
            }
            if (step == 3) {
                return calls({call("u2", "hold", {})});
            }
            return say("ui done");
        }
        return FakeProvider::Reply(std::unexpected(fake_error(0, "unexpected brief: " + t)));
    });
    auto reports =
        with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::vector<std::string>> {
            auto tool = hive->task_tool();
            auto ex = co_await asio::this_coro::executor;
            using Op = decltype(asio::co_spawn(
                ex, tool.run(call("", "task", {}), CallContext{}), asio::deferred));
            // The calls and context outlive the deferred coroutines that hold references to them.
            std::vector<lol::provider::ToolCall> cs{
                call("a",
                     "task",
                     {{"prompt", "net"}, {"files_owned", boost::json::array{"src/net/**"}}}),
                call("b",
                     "task",
                     {{"prompt", "ui"}, {"files_owned", boost::json::array{"src/ui/**"}}})};
            const CallContext ctx{"main", {}};
            std::vector<Op> ops;
            for (const auto& c : cs) {
                ops.push_back(asio::co_spawn(ex, tool.run(c, ctx), asio::deferred));
            }
            auto group = co_await asio::experimental::make_parallel_group(std::move(ops))
                             .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
            std::vector<std::string> v;
            for (auto& o : std::get<2>(group)) {
                v.push_back(o.result.content);
            }
            co_return v;
        });
    REQUIRE(reports.size() == 2);
    CHECK(reports[0].starts_with("agent worker:src/net · "));
    CHECK(reports[0].find("src/ui/x.cpp is owned by worker:src/ui, report the collision instead") !=
          std::string::npos);
    CHECK(reports[1].starts_with("agent worker:src/ui · "));
    CHECK(reports[1].ends_with("\nui done"));
    CHECK(overlapped.load()); // the two workers' edits ran at the same time
    auto reqs = h.provider.requests();
    std::set<std::string> models;
    for (const auto& r : reqs) {
        models.insert(r.model);
        CHECK(r.system.starts_with("ROLE=worker WHY="));
        CHECK(r.system.contains("- model: " + r.model));            // its own model, not main's
        CHECK(std::ranges::find(r.tools, "task") == r.tools.end()); // depth 1
    }
    CHECK(models == std::set<std::string>{"worker-a", "worker-b"}); // round-robin
    CHECK(h.observer.saw("agent worker:src/net worker start"));
    CHECK(h.observer.saw("agent worker:src/ui worker done"));
    CHECK_FALSE(h.ownership.owner_of("src/net/a.cpp")); // released when the report is in
}

TEST_CASE("task: overlapping file sets are refused at spawn", "[agent][subagents]") {
    Hive_ h;
    REQUIRE(h.ownership.claim("worker:src", {"src/**"}));
    auto out = with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<CallOutcome> {
        co_return co_await task(
            hive, {{"prompt", "x"}, {"files_owned", boost::json::array{"src/net/**"}}});
    });
    CHECK(out.result.is_error);
    CHECK(out.result.content == "files_owned src/net/** overlaps src/** held by worker:src; two "
                                "agents never write one file");
}

TEST_CASE("task: a repo's role is its own name; the next one of it says what it holds",
          "[agent][subagents]") {
    Hive_ h;
    const auto role = [](std::string name) {
        return imports::RoleDef{.name = std::move(name),
                                .description = "",
                                .model = "",
                                .tools = {},
                                .body = "You know this area.",
                                .path = ""};
    };
    // `main`: a member of that name would read main's mail. `explore`: one of lol's own.
    h.roles.roles = {role("ui-terminal"), role("UI Expert"), role("main"), role("explore")};
    h.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    const auto names =
        with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::vector<std::string>> {
            std::vector<std::string> v;
            for (const auto& args : std::vector<boost::json::object>{
                     {{"role", "ui-terminal"}, {"prompt", "x"}, {"files_owned", {"src/ui/**"}}},
                     {{"role", "ui-terminal"}, {"prompt", "x"}, {"files_owned", {"src/app/**"}}},
                     {{"role", "ui-terminal"}, {"prompt", "x"}, {"files_owned", {"src/app/**"}}},
                     {{"id", "ui-terminal"}, {"prompt", "go on"}},
                     {{"id", "ui-terminal:src/app"}, {"prompt", "go on"}},
                     {{"role", "UI Expert"}, {"prompt", "x"}, {"files_owned", {"src/ui/**"}}},
                     {{"role", "main"}, {"prompt", "x"}, {"files_owned", {"src/ui/**"}}},
                     {{"role", "explore"}, {"prompt", "map auth"}}}) {
                const auto r = co_await task(hive, args);
                v.push_back(r.result.content.substr(6, r.result.content.find(" · ") - 6));
            }
            co_return v;
        });
    // Failure first: `ui-terminal:src/ui`, on every row of the screen.
    CHECK(names == std::vector<std::string>{"ui-terminal",
                                            "ui-terminal:src/app",
                                            "ui-terminal:src/app:1",
                                            "ui-terminal",
                                            "ui-terminal:src/app",
                                            "UI-Expert",
                                            "main:src/ui",
                                            "explore:auth"});
}

TEST_CASE("task: a role by its bare name gets mail while it works", "[agent][subagents]") {
    Hive_ h;
    h.roles.roles.push_back(imports::RoleDef{.name = "ui-terminal",
                                             .description = "",
                                             .model = "",
                                             .tools = {},
                                             .body = "",
                                             .path = ""});
    std::vector<std::string> names;
    std::expected<std::string, std::string> sent = std::unexpected("not sent");
    h.tools.add("bash", [&](const auto& c, const auto&) {
        names = h.post.names(); // what the REPL knows `@name` by
        sent = h.post.send("user", "ui-terminal", "use the pool");
        return ok(c, "exit=0 (1 ms)");
    });
    h.provider.respond([](const auto& req) -> FakeProvider::Reply {
        return req.messages.size() == 1 ? calls({call("b", "bash", {{"command", "ls"}})})
                                        : say("Status: done, told: " + last_text(req));
    });
    const auto said = with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<CallOutcome> {
        co_return co_await task(hive, {{"role", "ui-terminal"}, {"prompt", "x"}});
    });
    CHECK(names == std::vector<std::string>{"ui-terminal"});
    CHECK(sent == "delivered at ui-terminal's next tool boundary");
    INFO(said.result.content);
    CHECK(said.result.content.contains("use the pool"));
}

TEST_CASE("task: a member's system prompt is prompts/subagent.md with its own model",
          "[agent][subagents]") {
    Hive_ h;
    std::mutex mutex;
    std::vector<std::string> systems;
    h.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        const std::scoped_lock lock(mutex);
        systems.push_back(req.system);
        return say("done");
    });
    Compactor compactor{h.provider, "new-m", "compact", 0};
    with_hive(h, [&compactor](std::shared_ptr<Hive> hive) {
        return [](std::shared_ptr<Hive> held, Compactor& next) -> asio::awaitable<CallOutcome> {
            (void)co_await task(held, {{"role", "explore"}, {"prompt", "TASK=before"}});
            held->use(next);
            co_return co_await task(held, {{"role", "worker"}, {"prompt", "TASK=after"}}, "t2");
        }(std::move(hive), compactor);
    });
    REQUIRE(systems.size() == 2);
    CHECK(systems[0].starts_with("ROLE=explore WHY=not stated"));
    CHECK(systems[0].contains("- model: cheap"));
    CHECK(systems[1].starts_with("ROLE=worker"));
    CHECK(systems[1].contains("- model: worker-a"));
}

TEST_CASE("task: the width cap holds", "[agent][subagents][concurrency]") {
    Hive_ h;
    h.width = 2;
    std::atomic<int> live{0};
    std::atomic<int> peak{0};
    h.tools.add("read", [&](const auto& c, const auto&) { return ok(c, "x"); }, true, 30ms);
    h.provider.respond([](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            return calls({call("r", "read", {{"path", task_of(req)}})});
        }
        return say("read " + task_of(req));
    });

    struct Counter final : Observer {
        std::atomic<int>& live;
        std::atomic<int>& peak;

        Counter(std::atomic<int>& l, std::atomic<int>& p) : live(l), peak(p) {}

        void on_agent(std::string_view,
                      std::string_view,
                      AgentPhase s,
                      std::string_view,
                      const std::vector<std::string>&) override {
            if (s == AgentPhase::start) {
                auto now = ++live;
                for (auto p = peak.load(); now > p && !peak.compare_exchange_weak(p, now);) {
                }
            } else {
                --live;
            }
        }
    } counter{live, peak};

    auto reports = run_async(
        [&](auto ex) {
            return [](auto ex2, Hive_& hv, Counter& obs) -> asio::awaitable<std::size_t> {
                HiveSetup setup;
                setup.width = hv.width;
                setup.brief_template = std::string(kBrief);
                setup.plan_brief = "PLAN WELL";
                auto hive = Hive::create(ex2,
                                         HiveDeps{hv.provider,
                                                  hv.tools,
                                                  obs,
                                                  hv.shell,
                                                  hv.post,
                                                  hv.ownership,
                                                  hv.staff,
                                                  hv.resolver,
                                                  hv.roles,
                                                  hv.dir.path(),
                                                  hv.dir.path(),
                                                  nullptr,
                                                  nullptr},
                                         setup);
                auto tool = hive->task_tool();
                using Op = decltype(asio::co_spawn(
                    ex2, tool.run(call("", "task", {}), CallContext{}), asio::deferred));
                std::vector<lol::provider::ToolCall> cs;
                for (int i = 0; i < 5; ++i) {
                    cs.push_back(call(std::format("t{}", i),
                                      "task",
                                      {{"role", "explore"}, {"prompt", std::format("f{}", i)}}));
                }
                const CallContext ctx{"main", {}};
                std::vector<Op> ops;
                for (const auto& c : cs) {
                    ops.push_back(asio::co_spawn(ex2, tool.run(c, ctx), asio::deferred));
                }
                auto group =
                    co_await asio::experimental::make_parallel_group(std::move(ops))
                        .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
                co_await hive->shutdown();
                std::size_t n = 0;
                for (const auto& o : std::get<2>(group)) {
                    n += o.result.content.find("read f") != std::string::npos ? 1U : 0U;
                }
                co_return n;
            }(ex, h, counter);
        },
        4);
    CHECK(reports == 5);
    CHECK(peak.load() == 2);
}

TEST_CASE("task: one reply's tasks all stream at once, past the per-core cap on parallel reads",
          "[agent][subagents][concurrency]") {
    // Read-only calls of one step run at most one per core at once (the blocking pool's crews); a
    // `task` waits on a model, not on the disk, and its bound is the hive's width. Two more tasks
    // than that cap, in main's one reply: each member's model call holds until all are in.
    const auto tasks = lol::tools::crew_helpers() + 3;
    Hive_ h;
    const auto out = survey(h, tasks, 0);
    CHECK(out.status == TurnEnd::Status::end_turn);
    CHECK(out.tasks_peak == tasks);
    CHECK(h.provider.requests().size() == tasks);
}

TEST_CASE("task: tasks beside reads in one reply: every task streams at once, the reads keep the "
          "per-core cap",
          "[agent][subagents][concurrency]") {
    // Each read holds until every task streams, so the reads in flight then are all the step let
    // go together: the cap, never two more.
    const auto cap = lol::tools::crew_helpers() + 1;
    const auto tasks = cap + 2;
    Hive_ h;
    const auto out = survey(h, tasks, cap + 2);
    CHECK(out.status == TurnEnd::Status::end_turn);
    CHECK(out.tasks_peak == tasks);
    CHECK(out.reads_peak == cap);
    CHECK(out.reads_done == cap + 2);
    CHECK(h.provider.requests().size() == tasks);
}

TEST_CASE("task: read-only roles never see edit tools; repo roles narrow tools",
          "[agent][subagents]") {
    Hive_ h;
    h.roles.roles.push_back(imports::RoleDef{
        "auditor", "audits", "unknown-vendor-id", {"read", "grep"}, "You audit.", ""});
    h.provider.respond([](const auto&) { return FakeProvider::Reply(say("report")); });
    with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<int> {
        co_await task(hive, {{"role", "explore"}, {"prompt", "map auth"}});
        co_await task(hive, {{"role", "auditor"}, {"prompt", "audit db"}});
        co_return 0;
    });
    auto reqs = h.provider.requests();
    REQUIRE(reqs.size() == 2);
    CHECK(reqs[0].model == "cheap");
    CHECK(std::ranges::find(reqs[0].tools, "edit") == reqs[0].tools.end());
    CHECK(std::ranges::find(reqs[0].tools, "read") != reqs[0].tools.end());
    CHECK(std::ranges::find(reqs[0].tools, "send") != reqs[0].tools.end());
    CHECK(reqs[1].tools == std::vector<std::string>{"read", "send"});
    CHECK(reqs[1].model == "worker-a"); // unknown vendor id → the staff's worker
    CHECK(task_of(reqs[1]) == "You audit.");
    const auto& brief = reqs[1].system;
    CHECK(brief.starts_with("ROLE=auditor WHY=not stated by the coordinator"));
    CHECK(brief.find("FILES=none: you are read-only") != std::string::npos);
}

TEST_CASE("task: a role file changed since the last spawn is the next spawn's role",
          "[agent][subagents]") {
    Hive_ h;
    std::mutex mutex;
    std::optional<imports::RoleCatalog> changed; // what the role files say once edited
    h.fresh_roles = [&] {
        const std::scoped_lock lock(mutex);
        return std::exchange(changed, std::nullopt);
    };
    const std::function<void(std::string)> edit = [&](std::string body) {
        imports::RoleCatalog catalog;
        catalog.roles.push_back(imports::RoleDef{"auditor", "audits", "", {}, std::move(body), ""});
        const std::scoped_lock lock(mutex);
        changed = std::move(catalog);
    };
    h.provider.respond([](const auto&) { return FakeProvider::Reply(say("report")); });
    std::vector<CallOutcome> out;
    with_hive(h, [&edit, &out](std::shared_ptr<Hive> hive) {
        return [](std::shared_ptr<Hive> held,
                  const std::function<void(std::string)>& write,
                  std::vector<CallOutcome>& seen) -> asio::awaitable<int> {
            // No such role yet: refused, and the next spawn after its file appears has it.
            seen.push_back(co_await task(held, {{"role", "auditor"}, {"prompt", "audit db"}}));
            write("You audit.");
            seen.push_back(
                co_await task(held, {{"role", "auditor"}, {"prompt", "audit db"}}, "t2"));
            write("You audit twice.");
            seen.push_back(
                co_await task(held, {{"role", "auditor"}, {"prompt", "audit net"}}, "t3"));
            co_return 0;
        }(std::move(hive), edit, out);
    });
    REQUIRE(out.size() == 3);
    CHECK(out[0].result.is_error);
    CHECK(out[0].result.content.contains("unknown role auditor"));
    CHECK_FALSE(out[1].result.is_error);
    const auto reqs = h.provider.requests();
    REQUIRE(reqs.size() == 2);
    CHECK(task_of(reqs[0]) == "You audit.");
    CHECK(task_of(reqs[1]) == "You audit twice.");
}

TEST_CASE("task: a spawn that comes while another reads a role edit waits for it",
          "[agent][subagents][concurrency]") {
    Hive_ h;
    std::mutex mutex;
    std::condition_variable entered;
    bool reading = false;    // the first refresh holds the edit, not yet published
    bool overlapped = false; // a second refresh began meanwhile (the old order allowed it)
    std::optional<imports::RoleCatalog> changed = [] {
        imports::RoleCatalog catalog;
        catalog.roles.push_back(imports::RoleDef{.name = "auditor",
                                                 .description = "audits",
                                                 .model = "",
                                                 .tools = {},
                                                 .body = "You audit.",
                                                 .path = ""});
        return catalog;
    }();
    std::function<void()> start_second;
    // The interleaving is forced: the refresh that takes the edit starts the second spawn and
    // gives it the time to come in. Before, it came in, found no edit, and looked the role up in
    // the catalog not yet published; now it waits for the publication.
    h.fresh_roles = [&]() -> std::optional<imports::RoleCatalog> {
        std::unique_lock lock(mutex);
        if (reading) {
            overlapped = true;
            entered.notify_all();
            return std::nullopt;
        }
        auto mine = std::exchange(changed, std::nullopt);
        if (mine) {
            reading = true;
            lock.unlock();
            start_second();
            lock.lock();
            entered.wait_for(lock, std::chrono::milliseconds{500}, [&] { return overlapped; });
            reading = false;
        }
        return mine;
    };
    h.provider.respond([](const auto&) { return FakeProvider::Reply(say("report")); });
    std::future<CallOutcome> second;
    const auto first = with_hive(h, [&start_second, &second](std::shared_ptr<Hive> hive) {
        return [](std::shared_ptr<Hive> held,
                  std::function<void()>& start,
                  std::future<CallOutcome>& other) -> asio::awaitable<CallOutcome> {
            const auto ex = co_await asio::this_coro::executor;
            auto done = std::make_shared<std::promise<CallOutcome>>();
            other = done->get_future();
            // Posted, not started here: co_spawn would run it inline, on the thread that reads the
            // edit, and block that thread on its own lock.
            start = [held, ex, done] {
                asio::post(ex, [held, ex, done] {
                    asio::co_spawn(ex,
                                   task(held, {{"role", "auditor"}, {"prompt", "audit net"}}, "t2"),
                                   [done](const std::exception_ptr& error, CallOutcome outcome) {
                                       if (error) {
                                           done->set_exception(error);
                                       } else {
                                           done->set_value(std::move(outcome));
                                       }
                                   });
                });
            };
            auto mine = co_await task(held, {{"role", "auditor"}, {"prompt", "audit db"}});
            while (other.wait_for(std::chrono::seconds{0}) != std::future_status::ready) {
                asio::steady_timer turn(ex, std::chrono::milliseconds{5}); // let it run meanwhile
                co_await turn.async_wait(asio::use_awaitable);
            }
            start = nullptr; // it holds the hive, which must go with the run, not after it
            co_return mine;
        }(std::move(hive), start_second, second);
    });
    CHECK_FALSE(overlapped);
    CHECK_FALSE(first.result.is_error);
    const auto later = second.get();
    INFO(later.result.content);
    CHECK_FALSE(later.result.is_error); // not "unknown role auditor"
}

TEST_CASE("task: explore and review get the read-only tier, a worker every tool",
          "[agent][subagents]") {
    Hive_ h;
    FakeTools reading;
    reading.add("read", [](const auto& c, const auto&) { return ok(c, "1: code"); });
    h.read_only_tools = &reading;
    h.provider.respond([](const auto&) { return FakeProvider::Reply(say("report")); });
    with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<int> {
        co_await task(hive, {{"role", "explore"}, {"prompt", "map auth"}});
        co_await task(hive, {{"role", "review"}, {"prompt", "review the diff"}});
        co_await task(hive, {{"role", "worker"}, {"prompt", "fix auth"}});
        co_return 0;
    });
    const auto reqs = h.provider.requests();
    REQUIRE(reqs.size() == 3);
    CHECK(reqs[0].tools == std::vector<std::string>{"read", "send"});
    CHECK(reqs[1].tools == std::vector<std::string>{"read", "send"});
    CHECK(std::ranges::find(reqs[2].tools, "bash") != reqs[2].tools.end());
    CHECK(reading.turns("explore:auth") == 1); // named by what it looks into
}

TEST_CASE("task: a worker with no files is offered no edits; an explorer may own one report file",
          "[agent][subagents]") {
    Hive_ h;
    h.tools.add("write", [](const auto& c, const auto&) { return ok(c, "wrote"); });
    h.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    const auto names = with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::string> {
        auto a = co_await task(hive, {{"role", "worker"}, {"prompt", "look at auth"}});
        auto b = co_await task(hive,
                               {{"role", "explore"},
                                {"prompt", "map the auth flow"},
                                {"files_owned", boost::json::array{"docs/plans/x/04-auth.md"}}});
        co_return a.result.content.substr(0, 20) + "|" + b.result.content.substr(0, 20);
    });
    const auto reqs = h.provider.requests();
    REQUIRE(reqs.size() == 2);
    // Failure first: it was offered edit and write, and every write was refused.
    CHECK(std::ranges::find(reqs[0].tools, "edit") == reqs[0].tools.end());
    CHECK(std::ranges::find(reqs[0].tools, "write") == reqs[0].tools.end());
    CHECK(std::ranges::find(reqs[0].tools, "bash") != reqs[0].tools.end());
    CHECK(reqs[0].system.contains("FILES=none: you are read-only"));
    // The explorer writes its findings to its one file, and its name is its topic.
    CHECK(std::ranges::find(reqs[1].tools, "write") != reqs[1].tools.end());
    CHECK(std::ranges::find(reqs[1].tools, "pr_write") == reqs[1].tools.end());
    // Failure first: the file brought it a shell, which can write anywhere.
    CHECK(std::ranges::find(reqs[1].tools, "bash") == reqs[1].tools.end());
    CHECK(reqs[1].system.contains("FILES=docs/plans/x/04-auth.md only: your report file"));
    CHECK(names.contains("|agent explore:auth"));
}

namespace {

// One tier of lol's own tools and the user's MCP servers, as a session builds it.
struct TierBox {
    lol::tools::Registry registry;
    lol::tools::LocalExecutor executor{registry};
    lol::app::RegistryToolbox box;

    TierBox(lol::test::ToolHarness& harness,
            lol::tools::mcp::Manager& servers,
            Hive_& h,
            lol::tools::Tier tier)
        : box(registry,
              executor,
              harness.services,
              {.repo_root = h.dir.path(),
               .scratch_dir = h.dir.path() / "tmp/lol",
               .session_id = "s"}) {
        REQUIRE(lol::tools::register_builtins(registry, {.forge = true, .tier = tier}));
        REQUIRE(registry.add(lol::tools::mcp::gateway_tool(servers, tier)));
        box.set_ownership(h.ownership);
    }
};

lol::provider::ToolCall mcp_call(std::string id, std::string_view tool) {
    return call(
        std::move(id),
        "mcp",
        {{"action", "call"}, {"server", "fake"}, {"tool", tool}, {"args", {{"text", "a word"}}}});
}

} // namespace

TEST_CASE("task: a report file brings a read-only agent `edit` and `write` for it, nothing else",
          "[agent][subagents][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness harness;
    lol::tools::mcp::Manager servers{harness.io.get_executor(),
                                     {.cwd = std::filesystem::current_path(), .stdio = {}},
                                     nullptr,
                                     nullptr};
    servers.reconcile({lol::test::fake_stdio("fake")});
    Hive_ h;
    TierBox all(harness, servers, h, lol::tools::Tier::main);
    TierBox reading(harness, servers, h, lol::tools::Tier::read_only);
    h.main_tools = &all.box;
    h.read_only_tools = &reading.box;
    h.dir.write("docs/plans/x/04-auth.md", "# Auth\nfindings: none yet\n");

    h.provider.push(say("Status: done")); // the one without a file
    h.provider.push(calls({mcp_call("1", "fail")}));
    h.provider.push(calls({mcp_call("2", "echo")}));
    boost::json::array inside;
    inside.push_back(boost::json::object{{"tool", "mcp"}, {"args", mcp_call("3", "fail").args}});
    h.provider.push(calls({call("3", "batch", {{"calls", std::move(inside)}})}));
    h.provider.push(calls({call("4", "read", {{"path", "docs/plans/x/04-auth.md"}})}));
    h.provider.push(calls(
        {call("5",
              "write",
              {{"path", "docs/plans/x/04-auth.md"}, {"content", "# Auth\nfindings: one\n"}})}));
    h.provider.push(calls({call("6", "write", {{"path", "src/a.cpp"}, {"content", "int a;\n"}})}));
    h.provider.push(say("Status: done"));
    lol::test::run(harness.io, [](std::shared_ptr<Hive> hive) -> asio::awaitable<void> {
        co_await task(hive, {{"role", "explore"}, {"prompt", "map the auth flow"}});
        co_await task(hive,
                      {{"role", "explore"},
                       {"prompt", "map the auth flow"},
                       {"files_owned", boost::json::array{"docs/plans/x/04-auth.md"}}});
        co_await hive->shutdown();
    }(h.make(harness.io.get_executor())));
    lol::test::run(harness.io, servers.shutdown());

    const auto reqs = h.provider.requests();
    REQUIRE(reqs.size() == 8);
    auto expected = reqs[0].tools;
    expected.insert(expected.end(), {"edit", "write"});
    std::ranges::sort(expected);
    auto offered = reqs[1].tools;
    std::ranges::sort(offered);
    CHECK(offered == expected);

    // Failure first: with the file, a tool that may act ran on the user's server.
    const std::string_view refused = "is not marked read-only (readOnlyHint), and this agent may "
                                     "only read: report it to the main agent to run";
    CHECK(last_text(reqs[2]).contains(refused));
    CHECK(last_text(reqs[3]).contains("a word"));
    CHECK(last_text(reqs[4]).contains(refused)); // nor inside a batch
    // What it read counts for what it writes: both go by one record.
    INFO(last_text(reqs[6]));
    CHECK(h.dir.read("docs/plans/x/04-auth.md") == "# Auth\nfindings: one\n");
    CHECK(last_text(reqs[7]).contains("src/a.cpp is owned by main"));
    CHECK_FALSE(std::filesystem::exists(h.dir.path() / "src/a.cpp"));
}

TEST_CASE("task: a follow-up keeps the agent's context; an unknown one is named",
          "[agent][subagents]") {
    Hive_ h;
    h.provider.respond([](const auto& req) -> FakeProvider::Reply {
        return say(std::format("turn with {} messages", req.messages.size()));
    });
    auto outs =
        with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::vector<std::string>> {
            std::vector<std::string> v;
            v.push_back((co_await task(hive,
                                       {{"prompt", "first"},
                                        {"files_owned", boost::json::array{"lib/**"}},
                                        {"why", "feeds the plan"}}))
                            .result.content);
            v.push_back(
                (co_await task(hive, {{"prompt", "second"}, {"id", "worker:lib"}})).result.content);
            co_return v;
        });
    CHECK(outs[0].ends_with("turn with 1 messages"));
    CHECK(outs[1].ends_with("turn with 3 messages"));
    const auto first = h.provider.requests()[0].system; // a copy: requests() is a temporary
    CHECK(first.find("WHY=feeds the plan") != std::string::npos);
    CHECK(first.find("FILES=lib/**") != std::string::npos);
}

TEST_CASE("task: thinking goes to the worker's requests; unset leaves the default",
          "[agent][subagents]") {
    using lol::provider::Reasoning;
    Hive_ h;
    h.provider.known.reasons = true;
    h.provider.respond([](const auto&) -> FakeProvider::Reply { return say("Status: done"); });
    auto outs =
        with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::vector<CallOutcome>> {
            std::vector<CallOutcome> v;
            v.push_back(co_await task(hive,
                                      {{"prompt", "TASK=low"},
                                       {"role", "explore"},
                                       {"topic", "t1"},
                                       {"thinking", "low"}}));
            v.push_back(co_await task(
                hive, {{"prompt", "TASK=plain"}, {"role", "explore"}, {"topic", "t2"}}));
            v.push_back(co_await task(
                hive, {{"prompt", "TASK=again"}, {"id", "explore:t1"}, {"thinking", "high"}}));
            v.push_back(co_await task(hive, {{"prompt", "TASK=back"}, {"id", "explore:t1"}}));
            v.push_back(co_await task(hive, {{"prompt", "x"}, {"thinking", "max"}}));
            v.push_back(co_await task(hive, {{"prompt", "x"}, {"thinking", 3}}));
            co_return v;
        });
    REQUIRE(outs.size() == 6);
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK_FALSE(outs[i].result.is_error);
        CHECK_FALSE(outs[i].result.content.contains("thinking ignored"));
    }
    for (std::size_t i = 4; i < 6; ++i) {
        CHECK(outs[i].result.is_error);
        CHECK(outs[i].result.content == "thinking must be one of: off, low, medium, high");
    }
    const auto requests = h.provider.requests();
    REQUIRE(requests.size() == 4);
    CHECK(task_of(requests[0]) == "low");
    CHECK(requests[0].reasoning == Reasoning::low);
    CHECK(requests[0].reasoning_chosen);
    CHECK(task_of(requests[1]) == "plain");
    CHECK_FALSE(requests[1].reasoning_chosen);       // the tier and role default, decided later
    CHECK(requests[2].reasoning == Reasoning::high); // the follow-up's own
    CHECK(requests[2].reasoning_chosen);
    // The next follow-up names none: the override does not stick, the default is back.
    CHECK(last_text(requests[3]).contains("TASK=back"));
    CHECK_FALSE(requests[3].reasoning_chosen);
    // How main picks it (00 § Principles 1: value per dollar), in the tool it picks it with.
    boost::asio::io_context io;
    const auto schema = h.make(io.get_executor())->task_tool().def.schema;
    CHECK(schema.at("properties").at("thinking").at("description") ==
          "low: mechanical work; high: hard decisions; a cheap model one level more");
}

TEST_CASE("task: thinking on a model that does not reason is said once, in the result",
          "[agent][subagents]") {
    Hive_ h; // known.reasons unset: nothing says it reasons
    h.provider.respond([](const auto&) -> FakeProvider::Reply { return say("Status: done"); });
    auto outs =
        with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::vector<CallOutcome>> {
            std::vector<CallOutcome> v;
            v.push_back(
                co_await task(hive, {{"prompt", "a"}, {"role", "explore"}, {"thinking", "high"}}));
            v.push_back(
                co_await task(hive, {{"prompt", "b"}, {"role", "explore"}, {"thinking", "off"}}));
            co_return v;
        });
    CHECK(outs[0].result.content.starts_with("thinking ignored: cheap does not reason\n"));
    CHECK_FALSE(outs[1].result.content.contains("thinking ignored"));
}

TEST_CASE("task: a worker's ask is refused: it reports the gap to main", "[agent][subagents]") {
    Hive_ h;
    h.provider.respond([](const lol::provider::Request& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            return calls(
                {call("a1",
                      "ask",
                      boost::json::parse(R"({"questions":[{"q":"Key?","options":["x","y"]}]})")
                          .as_object())});
        }
        return say("Status: blocked\nNot done: " + last_text(req.messages));
    });
    auto out = with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<CallOutcome> {
        co_return co_await task(hive, {{"prompt", "x"}, {"role", "explore"}});
    });
    CHECK(out.result.content.contains("workers never ask the user: report the gap to main"));
    for (const auto& r : h.provider.requests()) {
        CHECK(std::ranges::find(r.tools, "ask") == r.tools.end());
    }
}

namespace {

// Starts a background explorer and collects main's mail until its report is in (bounded): the
// hive's shutdown cancels whatever still runs.
asio::awaitable<std::pair<std::string, std::vector<Mail>>>
start_and_collect(std::shared_ptr<Hive> hive, std::shared_ptr<Mailbox> main_box) {
    auto out = (co_await task(
                    hive, {{"role", "explore"}, {"prompt", "explore auth"}, {"background", true}}))
                   .result.content;
    std::vector<Mail> got;
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (int i = 0; i < 1000 && got.size() < 2; ++i) {
        for (auto& m : main_box->drain()) {
            got.push_back(std::move(m));
        }
        timer.expires_after(10ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    co_return std::pair{std::move(out), std::move(got)};
}

} // namespace

TEST_CASE("task: background agents report by mail; agents mail each other",
          "[agent][subagents][concurrency]") {
    Hive_ h;
    auto main_box = h.post.join("main");
    h.provider.respond([](const auto& req) -> FakeProvider::Reply {
        auto t = task_of(req);
        if (t == "explore auth" && req.messages.size() == 1) {
            return calls({call("s", "send", {{"to", "main"}, {"text", "bug is in retry.cpp:88"}})});
        }
        return say("auth mapped");
    });
    auto [started, mail] = with_hive(h, [main_box](std::shared_ptr<Hive> hive) {
        return start_and_collect(std::move(hive), main_box);
    });
    CHECK(started.starts_with("started agent explore:auth in the background"));
    REQUIRE(mail.size() == 2);
    CHECK(mail[0].from == "explore:auth");
    CHECK(mail[0].text == "bug is in retry.cpp:88");
    CHECK(mail[1].text.starts_with("finished (nobody else at work):\nagent explore:auth · "));
    CHECK(mail[1].text.ends_with("auth mapped"));
    // Taken apart for the screen; what it wrote to main on its way is no report.
    const auto shown = report_mail(mail[1].text).value_or(ReportMail{});
    CHECK(shown.finished);
    CHECK(shown.cost.contains(" tok · "));
    CHECK(shown.gist == "auth mapped");
    CHECK_FALSE(report_mail(mail[0].text).has_value());
    const auto died =
        report_mail("stopped early (nobody else at work):\nagent worker:a · 9 tok · 1s"
                    "\nfailed: the model is gone\n\nlol: it changed nothing")
            .value_or(ReportMail{});
    CHECK_FALSE(died.finished);
    CHECK(died.gist == "failed: the model is gone");
    const auto done = report_mail("finished (nobody else at work):\nagent review:1 · 9 tok · 1s\n"
                                  "Status: done\n\nChanged: a.cpp — x")
                          .value_or(ReportMail{});
    CHECK(done.gist == "Changed: a.cpp — x");
    CHECK(h.observer.saw("✉ explore:auth → main: bug is in retry.cpp:88"));
}

namespace {

// Two tasks from one reply, the slow one first: each returns at once, and main reads the fast
// report while the slow one still runs (it waits, bounded, until the fast report is in).
asio::awaitable<std::pair<std::vector<std::string>, std::vector<Mail>>>
two_in_one_reply(std::shared_ptr<Hive> hive, std::shared_ptr<Mailbox> main_box) {
    auto tool = hive->task_tool();
    const CallContext ctx{.agent = "main", .cwd = {}, .window = 0, .same_tool = 2};
    std::vector<std::string> results;
    for (const auto* name : {"slow", "fast"}) {
        auto out = co_await tool.run(
            call(name,
                 "task",
                 {{"prompt", std::format("TASK={}", name)},
                  {"files_owned", boost::json::array{std::format("{}/**", name)}}}),
            ctx);
        results.push_back(out.result.content);
    }
    std::vector<Mail> got;
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (int i = 0; i < 1000 && got.size() < 2; ++i) {
        for (auto& m : main_box->drain()) {
            got.push_back(std::move(m));
        }
        timer.expires_after(10ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    co_return std::pair{std::move(results), std::move(got)};
}

} // namespace

TEST_CASE("task: two tasks in one reply go to the background; the fast report is used first",
          "[agent][subagents][concurrency]") {
    Hive_ h;
    auto main_box = h.post.join("main");
    std::atomic<bool> fast_in{false};
    // The slow worker's one command holds (bounded) until main has the fast report.
    h.tools.add("wait_fast", [&](const auto& c, const auto&) {
        for (int i = 0; i < 500 && !fast_in.load(); ++i) {
            std::this_thread::sleep_for(10ms);
        }
        return ok(c, "exit=0 (1 ms)");
    });
    h.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        if (task_of(req) == "slow") {
            if (req.messages.size() == 1) {
                return calls({call("w", "wait_fast", {})});
            }
            return say(fast_in.load() ? "slow done after fast" : "slow done first");
        }
        return say("fast done");
    });
    main_box->on_post([&] {
        // Main reads the fast report while the slow worker is still at it.
        fast_in = fast_in.load() || main_box->count("worker:fast") > 0;
    });
    auto [results, mail] = with_hive(h, [main_box](std::shared_ptr<Hive> hive) {
        return two_in_one_reply(std::move(hive), main_box);
    });
    REQUIRE(results.size() == 2);
    for (const auto& r : results) {
        CHECK(r.starts_with("started agent worker:"));
        CHECK(r.contains("in the background"));
    }
    REQUIRE(mail.size() == 2);
    CHECK(mail[0].from == "worker:fast");
    CHECK(mail[1].from == "worker:slow");
    CHECK(mail[1].text.ends_with("slow done after fast"));
}

TEST_CASE("task: one more agent beside others at work goes to the background",
          "[agent][subagents][concurrency]") {
    Hive_ h;
    h.provider.push_hang();
    const auto out = with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::string> {
        co_await task(hive, {{"prompt", "long"}, {"background", true}}, "a");
        // Failure first: main waited on this one, deaf to the other's report and to the user.
        auto second = co_await task(hive, {{"prompt", "short"}, {"background", false}}, "b");
        hive->cancel_all();
        co_return second.result.content;
    });
    CHECK(out.starts_with("started agent worker:2 in the background"));
    // What main does next is decided here: told to write to it, a model polled for 28 turns.
    CHECK(out.contains("With nothing else of yours to do, end your turn: the run goes on"));
}

namespace {

// `opus` is known only once the providers' lists were read, which find() does.
class ListedLater final : public ModelResolver {
public:
    std::expected<std::string, std::string> resolve(std::string_view ref) const override {
        if (ref == "opus" && listed_ > 0) {
            return "router/claude-opus";
        }
        if (ref == "opsu" && served_) {
            return "router/opsu";
        }
        return std::unexpected("no model matches");
    }

    asio::awaitable<std::expected<std::string, std::string>> find(std::string ref) const override {
        ++listed_;
        co_return resolve(ref);
    }

    [[nodiscard]] int listed() const { return listed_; }

    void serve_opsu() { served_ = true; } // a provider was added, and its list read

private:
    mutable std::atomic<int> listed_{0};
    std::atomic<bool> served_{false};
};

} // namespace

TEST_CASE("task: a role file's loosely written model is matched as /model does, or said once",
          "[agent][subagents]") {
    Hive_ h;
    ListedLater names;
    h.models = &names;
    const auto role = [](std::string name, std::string model) {
        return imports::RoleDef{.name = name,
                                .description = {},
                                .model = std::move(model),
                                .tools = {},
                                .body = {},
                                .path = std::format(".claude/agents/{}.md", name)};
    };
    h.roles.roles = {role("fixer", "opus"), role("typo", "opsu"), role("same", "inherit")};
    h.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    const auto run = [](std::shared_ptr<Hive> hive, ListedLater& known) -> asio::awaitable<int> {
        for (const auto* name : {"fixer", "typo", "typo", "same"}) {
            (void)co_await task(hive, {{"role", name}, {"prompt", "x"}});
        }
        known.serve_opsu();
        (void)co_await task(hive, {{"role", "typo"}, {"prompt", "x"}});
        co_return 0;
    };
    (void)with_hive(h, [&](std::shared_ptr<Hive> hive) { return run(std::move(hive), names); });
    const auto asked = h.provider.requests();
    REQUIRE(asked.size() == 5);
    CHECK(asked[0].model == "router/claude-opus"); // failure first: it ran on the staff's worker
    CHECK(asked[1].model.starts_with("worker-"));
    CHECK(asked[3].model.starts_with("worker-"));
    CHECK(asked[4].model == "router/opsu"); // failure first: one miss, and never looked up again
    REQUIRE(h.observer.notices.size() == 1);
    CHECK(h.observer.notices[0].starts_with(
        ".claude/agents/typo.md: model \"opsu\" matches nothing served here: worker-"));
    CHECK(names.listed() == 2); // the lists are not read again for a name already told about
}

TEST_CASE("task: a model version main made up is the family the user named, and the answer says so",
          "[agent][subagents][staff]") {
    class Listed final : public ModelResolver {
    public:
        std::expected<std::string, std::string> resolve(std::string_view ref) const override {
            return ref == "glm" ? "or/glm-5.4" : std::string(ref);
        }
    };

    const Listed names;
    Hive_ h;
    // The board resolves them: it alone knows the user's words.
    StaffBoard staff{Staff::all("main-m"), names, [](const Staff&, bool) {
                         return std::expected<void, std::string>{};
                     }};
    h.board = &staff;
    staff.heard("use glm for it");
    h.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    const auto spawn = [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::string> {
        const auto guessed = co_await task(hive, {{"prompt", "a"}, {"model", "or/glm-4.6"}});
        const auto named = co_await task(hive, {{"prompt", "b"}, {"model", "or/kimi-k3"}});
        co_return guessed.result.content + "\n--\n" + named.result.content;
    };
    const auto out = with_hive(h, spawn);
    INFO(out);
    const auto asked = h.provider.requests();
    REQUIRE(asked.size() == 2);
    CHECK(asked[0].model == "or/glm-5.4"); // failure first: it ran on the version made up
    CHECK(asked[1].model == "or/kimi-k3");
    CHECK(out.starts_with("or/glm-4.6 is no version the user named: glm → or/glm-5.4 "
                          "(name it again to keep it)\n"));
    CHECK_FALSE(out.substr(out.find("\n--\n")).contains("no version"));
}

TEST_CASE("task: a model far dearer than main is told of with its price, or not taken",
          "[agent][subagents][staff]") {
    Hive_ h;
    h.staff.main_is("main-m");
    h.staff.offer({.main = Pick{.ref = "main-m", .family = "main", .score = {}, .price = 0.4},
                   .plan = "smart-m",
                   .worker = "cheap-m",
                   .explore = "cheap-m",
                   .compact = "cheap-m",
                   .judges = {},
                   .choices = {Pick{.ref = "step-m", .family = "step", .score = {}, .price = 6}},
                   .plan_price = 16});
    h.staff.run_on(h.staff.base());
    h.staff.rates_from([](std::string_view ref) -> std::optional<StaffBoard::Rate> {
        return StaffBoard::Rate{.price = ref == "smart-m"  ? 16
                                         : ref == "step-m" ? 6
                                         : ref == "main-m" ? 0.4
                                                           : 0.01};
    });
    h.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    const auto run = [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::vector<std::string>> {
        std::vector<std::string> out;
        for (const auto* model : {"smart-m", "cheap", "strong", "strong"}) {
            const auto done = co_await task(hive, {{"prompt", "x"}, {"model", model}});
            out.push_back(done.result.content);
        }
        // A follow-up goes on with the model it names: failure first, it was passed over in
        // silence.
        for (const auto* model : {"step-m", "", "smart-m"}) {
            const auto done =
                co_await task(hive, {{"id", "worker:2"}, {"prompt", "again"}, {"model", model}});
            out.push_back(done.result.content);
        }
        co_return out;
    };
    const auto out = with_hive(h, run);
    std::vector<std::string> asked;
    for (const auto& r : h.provider.requests()) {
        asked.push_back(r.model);
    }
    // Failure first: the first ran on smart-m, and "cheap" and "strong" matched no model.
    CHECK(asked == std::vector<std::string>{
                       "step-m", "cheap-m", "smart-m", "smart-m", "step-m", "step-m", "smart-m"});
    CHECK(out.at(0).starts_with("smart-m costs 40x main's price, and the user did not ask for it: "
                                "step-m does this job."));
    CHECK(out.at(1).starts_with("agent worker:2 · "));
    CHECK(out.at(2).starts_with("agent worker:3 · "));
    CHECK(out.at(6).starts_with("agent worker:2 · ")); // where its failed checks had brought it
    // Each dear model once, for the user, and who takes over.
    CHECK(
        h.observer.notices ==
        std::vector<std::string>{"worker:1 runs on step-m: 15x main's price",
                                 "worker:3 runs on smart-m: 40x main's price",
                                 "worker:2 failed its check 2 times on step-m: smart-m takes over "
                                 "(40x main's price)"});
}

TEST_CASE("audit: a file lol itself prints into is nobody's change", "[agent][subagents]") {
    TempDir dir;
    const auto err = dir.path() / "err.txt";
    std::ofstream(dir.path() / "new.txt") << "a worker's\n";
    FakeShell shell;
    shell.on("git rev-parse --show-toplevel", 0, dir.path().string() + "\n");
    shell.on("git status --porcelain", 0, porcelain_z({"?? err.txt", "?? new.txt"}));

    // `lol -p … 2> err.txt`, for as long as this lives.
    struct Stderr {
        int before = ::dup(2);

        explicit Stderr(const fs::path& file) {
            const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
            REQUIRE(before >= 0);
            REQUIRE(fd >= 0);
            ::dup2(fd, 2);
            ::close(fd);
        }

        Stderr(const Stderr&) = delete;
        Stderr& operator=(const Stderr&) = delete;
        Stderr(Stderr&&) = delete;
        Stderr& operator=(Stderr&&) = delete;

        ~Stderr() {
            if (before >= 0) {
                ::dup2(before, 2);
                ::close(before);
            }
        }
    };

    const auto state = [&] {
        const Stderr redirected(err);
        return run_async([&](auto) { return tree_state(shell, dir.path()); });
    }();
    CHECK(state.files.contains("new.txt"));
    CHECK_FALSE(state.files.contains("err.txt"));
}

TEST_CASE("audit: a patch to the index alone is a change, in a checkout of any name",
          "[agent][subagents]") {
    const lol::test::TempDir dir;
    const auto repo = dir.path() / "project ";
    fs::create_directories(repo);
    RealShell shell;
    const auto git = [&](const std::string& command) {
        const auto ran = run_async([&](auto) { return shell.run(command, repo); });
        REQUIRE(ran.has_value());
        INFO(command << ": " << ran->output);
        REQUIRE(ran->exit_code == 0);
    };
    const auto seen = [&] { return run_async([&](auto) { return tree_state(shell, repo); }); };
    git("git init -q && echo one > a.txt && echo one > b.txt && git add . && git -c user.name=a "
        "-c user.email=a commit -qm a && echo two > a.txt && git add a.txt && echo mine > b.txt");
    auto before = seen();
    CHECK(before.top == fs::canonical(repo));
    CHECK(before.files.size() == 2);
    const auto changed = [&] {
        const Ownership ownership(repo);
        const auto after = seen();
        const auto changes = run_async([&](auto) {
            return changes_between(shell, ownership, "worker", false, before, after, 0);
        });
        std::vector<std::string> out;
        for (const auto& each : changes.outside) {
            out.push_back(each.path);
        }
        return out;
    };
    CHECK(changed().empty());
    git("git add b.txt"); // the bytes of the tree
    CHECK(changed().empty());
    git("git update-index --cacheinfo 100644,$(echo three | git hash-object -w --stdin),a.txt");
    CHECK(changed() == std::vector<std::string>{"a.txt"});
    // What is staged alone is gone with its entry, unless it was committed.
    git("git reset -q --hard && echo two > a.txt && git add a.txt && echo one > a.txt");
    before = seen();
    CHECK(changed().empty());
    git("git reset -q");
    CHECK(changed() == std::vector<std::string>{"a.txt"});
    git("echo two > a.txt && git add a.txt && echo three > a.txt");
    before = seen();
    git("git restore --staged a.txt"); // the tree's own edit stays
    CHECK(changed() == std::vector<std::string>{"a.txt"});
    git("git add a.txt"); // the bytes of the tree
    CHECK(changed().empty());
}

TEST_CASE("audit: a file another agent edited and let go is theirs, and a lost edit is named",
          "[agent][subagents]") {
    TempDir dir;
    FakeShell shell;
    shell.on("git rev-parse", 1, "");
    Ownership own(dir.path());
    REQUIRE(own.claim("worker:src/ui", {"docs/10-ui.md", "docs/11-next.md", "docs/13-back.md"}));
    REQUIRE(own.claim("worker:docs", {"docs/**"}));
    for (const auto* name : {"10-ui.md", "11-next.md", "12-mine.md", "13-back.md"}) {
        const auto path = dir.write(std::format("docs/{}", name), "new");
        if (own.authorize("worker:src/ui", path)) {
            own.landed("worker:src/ui", path, entry_fingerprint(path));
        }
    }
    // A worktree's worker, whose worktree is gone since: nothing of the checkout.
    REQUIRE(own.claim("worker:auth", {".claude/worktrees/auth"}));
    REQUIRE(own.authorize("worker:auth", ".claude/worktrees/auth/a.cpp"));
    own.landed("worker:auth", ".claude/worktrees/auth/a.cpp", 1);
    // Commands of worker:docs: a formatter, and `git checkout`, after which git lists nothing.
    dir.write("docs/11-next.md", "formatted");
    dir.write("docs/13-back.md", "old");
    own.release("worker:src/ui"); // it ends first: its paths are worker:docs' from here on
    REQUIRE(own.owner_of("docs/11-next.md") == "worker:docs");
    const TreeState before{
        .top = dir.path(), .head = {}, .files = {}, .staged = {}, .unstaged = {}};
    auto after = before;
    after.files = {{"docs/10-ui.md", 1}, {"docs/11-next.md", 1}, {"docs/12-mine.md", 1}};
    const auto changes = run_async(
        [&](auto) { return changes_between(shell, own, "worker:docs", true, before, after, 0); });
    CHECK(changes.inside == std::vector<std::string>{"docs/12-mine.md"});
    // Failure first: `inside`, as what worker:docs left, and nobody heard that an edit was gone.
    REQUIRE(changes.outside.size() == 2);
    CHECK(changes.outside[0].path == "docs/11-next.md");
    CHECK(changes.outside[0].owner == "worker:src/ui");
    CHECK(changes.outside[1].path == "docs/13-back.md");
    CHECK(changes.outside[1].owner == "worker:src/ui");
}

TEST_CASE("task: files a command changed outside the set are reported", "[agent][subagents]") {
    Hive_ h;
    h.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            h.shell.on(
                "git status --porcelain",
                0,
                porcelain_z({" M src/net/a.cpp", "?? gen/out.txt", "R  src/ui/moved.cpp", "old"}));
            return calls({call("b", "bash", {{"command", "make gen"}})});
        }
        return say("generated");
    });
    auto out = with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::string> {
        co_return (
            co_await task(hive,
                          {{"prompt", "gen"}, {"files_owned", boost::json::array{"src/net/**"}}}))
            .result.content;
    });
    CHECK(out.find("lol: files changed outside worker:src/net's set while it ran, not by another "
                   "agent's edit: gen/out.txt, old, src/ui/moved.cpp") != std::string::npos);
}

TEST_CASE("hive: cancel_all stops a running member", "[agent][subagents][concurrency]") {
    Hive_ h;
    h.provider.push_hang();
    auto out = with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::string> {
        asio::steady_timer t(co_await asio::this_coro::executor);
        t.expires_after(30ms);
        t.async_wait([hive](auto) { hive->cancel_all(); });
        co_return (co_await task(hive, {{"prompt", "long"}})).result.content;
    });
    CHECK(out.ends_with("cancelled before it finished"));
}

TEST_CASE("ownership: main writes anything unclaimed, never into a claim", "[agent][subagents]") {
    TempDir d;
    Ownership own(d.path());
    REQUIRE(own.claim("worker:a", {"src/a/**"}));
    CHECK(own.check_write("main", d.path() / "README.md"));
    CHECK(own.check_write("main", "src/a/x.cpp").error() ==
          "src/a/x.cpp is owned by worker:a, report the collision instead: send {\"to\": "
          "\"worker:a\", \"text\": \"need src/a/x.cpp changed: <the change>\"}");
    CHECK(own.check_write("worker:a", "src/a/x.cpp"));
    REQUIRE(own.claim("worker:b", {"docs/*.md"}));
    CHECK(own.check_write("worker:b", "README.md").error() ==
          "README.md is owned by main, report the collision instead: send {\"to\": \"main\", "
          "\"text\": \"need README.md changed: <the change>\"}");
    CHECK(own.roster("worker:a") == "worker:b: docs/*.md");
    CHECK_FALSE(own.claim("worker:c", {"docs/x.md"}));
    CHECK(own.claim("worker:d", {"src"}) == "src/a/** stays with worker:a"); // the rest is free
    own.release("worker:d");
    CHECK(own.claim("worker:e", {"tests/**"}));
    own.release("worker:a");
    CHECK(own.check_write("main", "src/a/x.cpp"));
}

TEST_CASE("task: two spawns for the same set race to one name; the second is refused",
          "[agent][subagents][concurrency]") {
    Hive_ h;
    h.provider.respond([](const auto&) { return FakeProvider::Reply(say("done")); });
    auto outs =
        with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::vector<CallOutcome>> {
            auto tool = hive->task_tool();
            auto ex = co_await asio::this_coro::executor;
            using Op = decltype(asio::co_spawn(
                ex, tool.run(call("", "task", {}), CallContext{}), asio::deferred));
            std::vector<lol::provider::ToolCall> cs{
                call("a",
                     "task",
                     {{"prompt", "x"}, {"files_owned", boost::json::array{"src/net/**"}}}),
                call("b",
                     "task",
                     {{"prompt", "y"}, {"files_owned", boost::json::array{"src/net/**"}}})};
            const CallContext ctx{"main", {}};
            std::vector<Op> ops;
            for (const auto& c : cs) {
                ops.push_back(asio::co_spawn(ex, tool.run(c, ctx), asio::deferred));
            }
            auto group = co_await asio::experimental::make_parallel_group(std::move(ops))
                             .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
            co_return std::get<2>(group);
        });
    REQUIRE(outs.size() == 2);
    // Overlapping in time, the second claim is refused; one after the other, both run. Either
    // way they never share a name, and so never one owner of the set.
    std::set<std::string> names;
    for (const auto& o : outs) {
        if (o.result.is_error) {
            CHECK(o.result.content.find("overlaps src/net/** held by worker:src/net") !=
                  std::string::npos);
        } else {
            const auto& c = o.result.content;
            names.insert(c.substr(0, c.find(" · ")));
        }
    }
    const auto ran = std::ranges::count_if(outs, [](const auto& o) { return !o.result.is_error; });
    CHECK(names.size() == static_cast<std::size_t>(ran));
    CHECK(ran >= 1);
}

namespace {

// Runs a held first task and, while it is held, a follow-up to it; then releases the hold.
asio::awaitable<std::pair<CallOutcome, CallOutcome>> follow_up_while_busy(
    std::shared_ptr<Hive> hive, std::atomic<bool>& held, std::atomic<bool>& release) {
    auto tool = hive->task_tool();
    auto ex = co_await asio::this_coro::executor;
    const auto first_call =
        call("a", "task", {{"prompt", "work"}, {"files_owned", boost::json::array{"lib/**"}}});
    const CallContext ctx{"main", {}};
    auto first = asio::co_spawn(ex, tool.run(first_call, ctx), asio::use_future);
    asio::steady_timer timer(ex);
    for (int i = 0; i < 1000 && !held.load(); ++i) {
        timer.expires_after(5ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    auto second = co_await task(hive, {{"prompt", "more"}, {"id", "worker:lib"}}, "b");
    release = true;
    while (first.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        timer.expires_after(5ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    co_return std::pair{first.get(), second};
}

} // namespace

TEST_CASE("task: a follow-up to a running agent reaches it as mail",
          "[agent][subagents][concurrency]") {
    Hive_ h;
    std::atomic<bool> held{false};
    std::atomic<bool> release{false};
    h.tools.add("hold", [&](const auto& c, const auto&) {
        held = true;
        for (int i = 0; i < 2000 && !release.load(); ++i) {
            std::this_thread::sleep_for(2ms);
        }
        return ok(c, "released");
    });
    h.provider.respond([](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            return calls({call("h", "hold", {})});
        }
        return say("worked");
    });
    auto [first, second] = with_hive(h, [&held, &release](std::shared_ptr<Hive> hive) {
        return follow_up_while_busy(std::move(hive), held, release);
    });
    CHECK_FALSE(second.result.is_error);
    CHECK(second.result.content == "delivered at worker:lib's next tool boundary");
    CHECK(first.result.content.ends_with("worked"));
    const auto requests = h.provider.requests();
    REQUIRE(requests.size() == 2); // it joined the running turn instead of starting one
    CHECK(last_text(requests[1]).contains("✉ from main: more"));
}

TEST_CASE("task: a read-only agent whose command rewrites a dirty file is reported",
          "[agent][subagents]") {
    Hive_ h;
    h.dir.write("a.txt", "before\n");
    h.shell.on("git status --porcelain", 0, porcelain_z({" M a.txt"})); // dirty before and after
    h.tools.add("bash", [&](const auto& c, const auto&) {
        h.dir.write("a.txt", "rewritten\n");
        return ok(c, "exit=0 (1 ms)");
    });
    h.provider.respond([](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            return calls({call("b", "bash", {{"command", "sed -i s/before/rewritten/ a.txt"}})});
        }
        return say("explored");
    });
    auto out = with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<CallOutcome> {
        co_return co_await task(hive, {{"role", "explore"}, {"prompt", "look around"}});
    });
    CHECK(out.result.content.find("files changed outside explore:around's set while it ran") !=
          std::string::npos);
    CHECK(out.result.content.find("a.txt") != std::string::npos);
}

namespace {

// Two background agents on a width of 1: the second waits for the slot; Esc then cancels both.
asio::awaitable<int>
cancel_queued(std::shared_ptr<Hive> hive, std::atomic<bool>& held, std::atomic<bool>& release) {
    co_await task(hive, {{"prompt", "first"}, {"background", true}}, "a");
    co_await task(hive, {{"prompt", "second"}, {"background", true}}, "b");
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (int i = 0; i < 1000 && !held.load(); ++i) {
        timer.expires_after(5ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    hive->cancel_all();
    release = true;
    co_await hive->shutdown(); // waits for both reports
    co_return 0;
}

} // namespace

TEST_CASE("task: an agent cancelled while it waits for a slot never starts",
          "[agent][subagents][concurrency]") {
    Hive_ h;
    h.width = 1;
    std::atomic<bool> held{false};
    std::atomic<bool> release{false};
    h.tools.add("hold", [&](const auto& c, const auto&) {
        held = true;
        for (int i = 0; i < 2000 && !release.load(); ++i) {
            std::this_thread::sleep_for(2ms);
        }
        return ok(c, "released");
    });
    h.provider.respond([](const auto& req) -> FakeProvider::Reply {
        if (task_of(req) == "first" && req.messages.size() == 1) {
            return calls({call("h", "hold", {})});
        }
        return say("ran");
    });
    auto main_box = h.post.join("main");
    with_hive(h, [&held, &release](std::shared_ptr<Hive> hive) {
        return cancel_queued(std::move(hive), held, release);
    });
    std::vector<std::string> mail;
    for (auto& m : main_box->drain()) {
        mail.push_back(m.text);
    }
    REQUIRE(mail.size() == 2);
    CHECK(std::ranges::count_if(mail, [](const std::string& t) {
              return t.ends_with("cancelled before it finished");
          }) >= 1);
    for (const auto& r : h.provider.requests()) {
        CHECK(task_of(r) != "second"); // the queued agent made no model request
    }
}

namespace {

// A first task on lib/**; once its report released the claim, another agent takes the set; then
// a follow-up to the first.
asio::awaitable<std::vector<CallOutcome>> follow_up_after_steal(std::shared_ptr<Hive> hive,
                                                                Ownership& ownership) {
    std::vector<CallOutcome> v;
    v.push_back(
        co_await task(hive, {{"prompt", "first"}, {"files_owned", boost::json::array{"lib/**"}}}));
    if (!ownership.claim("worker:other", {"lib/**"})) {
        co_return v;
    }
    v.push_back(co_await task(hive, {{"prompt", "more"}, {"id", "worker:lib"}}, "b"));
    co_return v;
}

} // namespace

TEST_CASE("task: a follow-up that cannot reclaim its files is a tool error", "[agent][subagents]") {
    Hive_ h;
    h.provider.respond([](const auto&) { return FakeProvider::Reply(say("done")); });
    auto outs = with_hive(h, [&h](std::shared_ptr<Hive> hive) {
        return follow_up_after_steal(std::move(hive), h.ownership);
    });
    REQUIRE(outs.size() == 2);
    CHECK_FALSE(outs[0].result.is_error);
    CHECK(outs[1].result.is_error);
    CHECK(outs[1].result.content.starts_with("agent worker:lib could not start: "));
}

TEST_CASE("task: the audit reads raw pathnames and never opens what a symlink points at",
          "[agent][subagents]") {
    Hive_ h;
    h.dir.write("a\tb.txt", "before\n");
    REQUIRE(::mkfifo((h.dir.path() / "pipe").c_str(), 0600) == 0);
    std::filesystem::create_symlink(h.dir.path() / "pipe", h.dir.path() / "link");
    h.shell.on("git status --porcelain", 0, porcelain_z({" M a\tb.txt", "?? link"}));
    h.tools.add("bash", [&](const auto& c, const auto&) {
        h.dir.write("a\tb.txt", "after\n");
        return ok(c, "exit=0 (1 ms)");
    });
    h.provider.respond([](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            return calls({call("b", "bash", {{"command", "touch it"}})});
        }
        return say("done");
    });
    auto out = with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<CallOutcome> {
        co_return co_await task(hive,
                                {{"prompt", "x"}, {"files_owned", boost::json::array{"src/**"}}});
    });
    CHECK(out.result.content.find("files changed outside worker:src's set") != std::string::npos);
    CHECK(out.result.content.find("a\tb.txt") != std::string::npos);
    CHECK(out.result.content.find("link") == std::string::npos); // unchanged: not reported
}

TEST_CASE("task: the audit sees a commit, and a rename flagged in the worktree column",
          "[agent][subagents]") {
    Hive_ h;
    h.shell.on("git rev-parse --verify", 0, "aaa\n");
    h.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            // What the run leaves behind: a commit of README.md and an unstaged rename a → dst.
            h.shell.on("git rev-parse --verify", 0, "bbb\n");
            h.shell.on(
                "git diff --no-renames --name-only -z aaa bbb", 0, porcelain_z({"README.md"}));
            h.shell.on("git status --porcelain", 0, porcelain_z({" R dst.txt", "a"}));
            return calls(
                {call("b", "bash", {{"command", "git commit -am x && git mv a dst.txt"}})});
        }
        return say("done");
    });
    auto out = with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<CallOutcome> {
        co_return co_await task(hive,
                                {{"prompt", "x"}, {"files_owned", boost::json::array{"dst.txt"}}});
    });
    CHECK(out.result.content.find("set while it ran, not by another agent's edit: "
                                  "README.md, a") != std::string::npos);
}

TEST_CASE("task: main's commit of bytes the worker never touched is not the worker's; another's "
          "set is named",
          "[agent][subagents]") {
    Hive_ h;
    {
        std::ofstream(h.dir.path() / "notes.md") << "main's work\n";
    }
    REQUIRE(h.ownership.claim("worker:src/ui", {"src/ui/**"}));
    h.shell.on("git rev-parse --verify", 0, "aaa\n");
    h.shell.on("git status --porcelain", 0, porcelain_z({" M notes.md"}));
    h.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            // Meanwhile main commits its notes.md (HEAD moves, its bytes do not), and the
            // worker's command touches a file of worker:src/ui's.
            h.shell.on("git rev-parse --verify", 0, "bbb\n");
            h.shell.on(
                "git diff --no-renames --name-only -z aaa bbb", 0, porcelain_z({"notes.md"}));
            h.shell.on("git status --porcelain", 0, porcelain_z({" M src/ui/view.cpp"}));
            return calls({call("b", "bash", {{"command", "make fmt"}})});
        }
        return say("done");
    });
    auto out = with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<CallOutcome> {
        co_return co_await task(
            hive, {{"prompt", "x"}, {"files_owned", boost::json::array{"src/net/**"}}});
    });
    INFO(out.result.content);
    // Failure first: notes.md was blamed on the worker, and the file named without its owner.
    CHECK_FALSE(out.result.content.contains("notes.md"));
    CHECK(out.result.content.contains(
        "not by another agent's edit: src/ui/view.cpp (in worker:src/ui's set)"));
}

namespace {

// The audit's second `git status` (after the run): another agent mails the worker just then.
class MailDuringAudit final : public Shell {
public:
    MailDuringAudit(Shell& inner, PostOffice& post) : inner_(inner), post_(post) {}

    asio::awaitable<std::expected<ShellResult, std::string>> run(std::string command,
                                                                 fs::path cwd) override {
        if (command.starts_with("git status") && answered.load() && !sent) {
            sent = post_.send("explore:auth", "worker:src/net", "the bug is in retry.cpp:88");
        }
        co_return co_await inner_.run(std::move(command), std::move(cwd));
    }

    std::atomic<bool> answered{false}; // the worker's last answer is in: what runs now is the audit
    std::expected<std::string, std::string> sent = std::unexpected("not sent");

private:
    Shell& inner_;
    PostOffice& post_;
};

} // namespace

TEST_CASE("mail: what was delivered is there for the last look, however close the end",
          "[agent][subagents][concurrency]") {
    // Seen by the hive's walk on four threads: main was told "delivered", and the agent had looked
    // into its box for the last time between finding that box and putting the word into it.
    Observer observer;
    PostOffice post{observer};
    for (int round = 0; round < 300; ++round) {
        const auto box = post.join("worker");
        std::atomic<std::size_t> delivered = 0;
        std::vector<std::thread> senders;
        for (int i = 0; i < 4; ++i) {
            senders.emplace_back([&post, &delivered] {
                while (post.send("main", "worker", "use b")) {
                    ++delivered;
                }
            });
        }
        while (box->empty()) {
            std::this_thread::yield();
        }
        post.leave("worker");
        const auto read = box->drain().size();
        for (auto& sender : senders) {
            sender.join();
        }
        REQUIRE(read == delivered.load());
        CHECK_FALSE(box->post({.from = "main", .text = "too late"}));
        post.attach("worker", box); // back for a follow-up
        CHECK(post.send("main", "worker", "more"));
        post.leave("worker");
    }
}

TEST_CASE("task: mail to a worker that stopped is refused, never \"delivered\" and lost",
          "[agent][subagents]") {
    Hive_ h;
    MailDuringAudit git(h.shell, h.post);
    h.git = &git;
    h.provider.respond([&git](const auto&) {
        git.answered = true;
        return FakeProvider::Reply(say("Status: done"));
    });
    const auto out = with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<CallOutcome> {
        co_return co_await task(
            hive, {{"prompt", "x"}, {"files_owned", boost::json::array{"src/net/**"}}});
    });
    INFO(out.result.content);
    // Failure first: while git ran its audit the box was still open, and the mail was lost.
    REQUIRE_FALSE(git.sent);
    CHECK(git.sent.error().starts_with("no agent named worker:src/net"));
    CHECK_FALSE(out.result.content.contains("retry.cpp"));
}

TEST_CASE("task: the audit sees the first commit of a new repo, both sides of a rename",
          "[agent][subagents]") {
    Hive_ h;
    h.shell.on("git rev-parse --verify", 1, ""); // unborn: no HEAD yet
    h.shell.on("git hash-object -t tree", 0, "4b825dc642cb6eb9a060e54bf8d69288fbee4904\n");
    h.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            h.shell.on("git rev-parse --verify", 0, "bbb\n");
            h.shell.on("git diff --no-renames --name-only -z "
                       "4b825dc642cb6eb9a060e54bf8d69288fbee4904 bbb",
                       0,
                       porcelain_z({"new.txt", "old.txt"}));
            return calls({call("b", "bash", {{"command", "git add -A && git commit -m x"}})});
        }
        return say("done");
    });
    auto out = with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<CallOutcome> {
        co_return co_await task(hive,
                                {{"prompt", "x"}, {"files_owned", boost::json::array{"new.txt"}}});
    });
    CHECK(out.result.content.find("set while it ran, not by another agent's edit: "
                                  "old.txt") != std::string::npos);
}

TEST_CASE("task: an edit through a claimed symlinked directory is inside the set",
          "[agent][subagents]") {
    Hive_ h;
    std::filesystem::create_directories(h.dir.path() / "real");
    std::filesystem::create_directory_symlink(h.dir.path() / "real", h.dir.path() / "alias");
    h.dir.write("real/a.cpp", "int a;\n");
    h.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            h.shell.on("git status --porcelain", 0, porcelain_z({" M real/a.cpp"}));
            return calls({call("b", "bash", {{"command", "echo 'int b;' >> alias/a.cpp"}})});
        }
        return say("done");
    });
    auto out = with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<CallOutcome> {
        co_return co_await task(
            hive, {{"prompt", "x"}, {"files_owned", boost::json::array{"alias/a.cpp"}}});
    });
    CHECK(out.result.content.find("set while it ran") == std::string::npos);
}

namespace {

// Width 1: a foreground task queues behind a hanging one, then its caller's Esc fires. Whether the
// queued one still had an inbox after it comes back too.
asio::awaitable<std::pair<CallOutcome, bool>>
cancel_while_queued(std::shared_ptr<Hive> hive, FakeProvider& provider, PostOffice& post) {
    auto ex = co_await asio::this_coro::executor;
    asio::co_spawn(ex, task(hive, {{"prompt", "first"}}, "a"), asio::detached);
    asio::steady_timer timer(ex);
    for (int i = 0; i < 1000 && provider.requests().empty(); ++i) { // first holds the slot
        timer.expires_after(5ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    asio::cancellation_signal esc;
    timer.expires_after(50ms);
    timer.async_wait([&esc](auto) { esc.emit(asio::cancellation_type::terminal); });
    auto tool = hive->task_tool();
    // Whether the cancelled call returns its report or throws operation_aborted, the queued
    // agent must not have run.
    CallOutcome out;
    try {
        out = co_await asio::co_spawn(
            ex,
            tool.run(call("b", "task", {{"prompt", "second"}}), CallContext{"main", {}}),
            asio::bind_cancellation_slot(esc.slot(), asio::use_awaitable));
    } catch (const boost::system::system_error&) {
        out.result = lol::provider::ToolResult{"b", "cancelled before it started", true};
    }
    const bool reachable = post.box("worker:2") != nullptr;
    // The first still holds the only slot: a third task must wait, not ask the model.
    co_await task(hive, {{"prompt", "third"}, {"background", true}}, "c");
    timer.expires_after(100ms);
    co_await timer.async_wait(asio::use_awaitable);
    hive->cancel_all(); // let the first one end, so shutdown returns
    for (int i = 0; i < 1000 && hive->running() > 0; ++i) {
        timer.expires_after(5ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    co_return std::pair{std::move(out), reachable};
}

// Shutdown has begun; a background task admitted after it must start cancelled, or the second
// shutdown waits on it forever.
asio::awaitable<bool> admit_after_shutdown(std::shared_ptr<Hive> hive) {
    co_await hive->shutdown();
    auto started = co_await task(hive, {{"prompt", "late"}, {"background", true}}, "a");
    co_return started.result.content.starts_with("started agent");
}

} // namespace

namespace {

// A model whose first limits() answer never comes: on_asked, once that ask is waiting, is where an
// Esc lands. Every later ask (an agent's own, before its first request) is answered at once. For a
// run on one thread.
class HungLimits final : public Model {
public:
    explicit HungLimits(Model& inner) : inner_(inner) {}

    std::function<void()> on_asked{};

    asio::awaitable<std::expected<lol::provider::Message, lol::provider::Error>>
    stream(const lol::provider::Request& req, lol::provider::EventSink& sink) override {
        co_return co_await inner_.stream(req, sink);
    }

    asio::awaitable<ModelLimits> limits(std::string /*model*/) override {
        if (!std::exchange(asked_, true)) {
            const auto ex = co_await asio::this_coro::executor;
            asio::steady_timer never(ex, 1h);
            asio::post(ex, on_asked); // runs once this waits: there is one thread
            co_await never.async_wait(asio::use_awaitable);
        }
        co_return ModelLimits{};
    }

private:
    Model& inner_;
    bool asked_ = false;
};

// Esc while the spawn asks for the model's limits, then the same files again.
asio::awaitable<std::pair<bool, CallOutcome>> esc_mid_spawn(std::shared_ptr<Hive> hive,
                                                            HungLimits& model) {
    auto ex = co_await asio::this_coro::executor;
    asio::cancellation_signal esc;
    model.on_asked = [&esc] { esc.emit(asio::cancellation_type::terminal); };
    auto tool = hive->task_tool();
    bool aborted = false;
    try {
        (void)co_await asio::co_spawn(
            ex,
            tool.run(call("a",
                          "task",
                          {{"prompt", "first"},
                           {"thinking", "high"},
                           {"files_owned", boost::json::array{"src/net/**"}}}),
                     CallContext{"main", {}}),
            asio::bind_cancellation_slot(esc.slot(), asio::use_awaitable));
    } catch (const boost::system::system_error&) {
        aborted = true;
    }
    // Without `thinking`, the next spawn never asks for the limits.
    co_return std::pair{
        aborted,
        co_await task(hive,
                      {{"prompt", "again"}, {"files_owned", boost::json::array{"src/net/**"}}})};
}

} // namespace

TEST_CASE("task: Esc during a spawn leaves no ghost holding its name and files",
          "[agent][subagents][concurrency]") {
    // Proves: a spawn cut while it waits for the model's limits gives its name and files back, so
    // the same task starts again under the same name.
    Hive_ h;
    h.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    HungLimits hung(h.provider);
    h.model = &hung;
    auto [aborted, again] = with_hive(
        h, [&hung](std::shared_ptr<Hive> hive) { return esc_mid_spawn(std::move(hive), hung); }, 1);
    CHECK(aborted);
    INFO(again.result.content);
    CHECK_FALSE(again.result.is_error);
    // The ghost's name is free: the second takes it, not `worker:src/net:1`.
    CHECK(again.result.content.starts_with("agent worker:src/net · "));
}

TEST_CASE("task: Esc on a task waiting for a slot never runs it nor frees another's slot",
          "[agent][subagents][concurrency]") {
    Hive_ h;
    h.width = 1;
    h.provider.push_hang();
    h.provider.push(say("second ran"));
    const auto [out, reachable] = with_hive(h, [&h](std::shared_ptr<Hive> hive) {
        return cancel_while_queued(std::move(hive), h.provider, h.post);
    });
    CHECK_FALSE(reachable); // mail to it would be "delivered" and read by nobody
    CHECK(out.result.is_error);
    CHECK(out.result.content.ends_with("cancelled before it started"));
    CHECK(h.provider.requests().size() == 1); // neither queued task ever asked the model
}

TEST_CASE("hive: a background task admitted during shutdown starts cancelled",
          "[agent][subagents][concurrency]") {
    Hive_ h;
    h.provider.push_hang();
    CHECK(with_hive(h, admit_after_shutdown)); // returns: the late worker did not hang shutdown
}

namespace {

// lol's own picks for `main-m`, as auto staff makes them.
StaffPicks some_picks() {
    const auto pick = [](std::string ref, std::string family, double score, double price) {
        return Pick{.ref = std::move(ref),
                    .family = std::move(family),
                    .score = {.value = score, .low = score - 3, .high = score + 3},
                    .price = price};
    };
    return {
        .main = pick("main-m", "main", 157, 0.4),
        .plan = "smart-m",
        .worker = "cheap-m",
        .explore = "cheap-m",
        .compact = "cheap-m",
        .judges = {pick("cheap-judge", "cheap", 166, 0.1), pick("other-judge", "other", 167, 0.2)},
        .choices = {pick("smart-m", "smart", 172, 1.1)}};
}

void use_picks(Hive_& h) {
    h.staff.main_is("main-m");
    h.staff.offer(some_picks());
    h.staff.run_on(h.staff.base());
}

} // namespace

TEST_CASE("task: a planner gets its brief, the plan files only, and the smart model",
          "[agent][subagents][staff]") {
    Hive_ h;
    use_picks(h);
    h.provider.push(say("Status: done"));
    const auto out = with_hive(h, [](auto hive) -> asio::awaitable<CallOutcome> {
        co_return co_await task(hive, {{"role", "plan"}, {"prompt", "TASK=ship it"}});
    });
    CHECK_FALSE(out.result.is_error);
    CHECK(out.result.content.contains("plan:docs/plans"));
    const auto asked = h.provider.requests();
    REQUIRE(asked.size() == 1);
    CHECK(asked[0].model == "smart-m");
    CHECK(all_text(asked[0].messages).contains("PLAN WELL"));
    CHECK(std::ranges::contains(asked[0].tools, "edit")); // it writes; ownership bounds where
    // A planner is not a coder: its family may still judge.
    h.staff.worked("main-m");
    CHECK(h.staff.judge_now().front() == "cheap-judge");
}

namespace {

// One worker spawned on the first of these, and called again with each of the rest; no command is
// recorded here, so each round before a call counts as failed.
std::vector<std::string> models_run(Hive_& h, std::vector<std::string> said) {
    h.provider.respond([](const auto&) { return say("Status: done"); });
    (void)with_hive(h, [&said](std::shared_ptr<Hive> hive) {
        return
            [](std::shared_ptr<Hive> to, std::vector<std::string> models) -> asio::awaitable<int> {
                for (std::size_t i = 0; i < models.size(); ++i) {
                    boost::json::object args{{"prompt", "x"}, {"model", models[i]}};
                    if (i == 0) {
                        args["files_owned"] = boost::json::array{"src/**"};
                    } else {
                        args["id"] = "worker:src";
                    }
                    (void)co_await task(to, std::move(args));
                }
                co_return 0;
            }(std::move(hive), said);
    });
    std::vector<std::string> out;
    for (const auto& r : h.provider.requests()) {
        out.push_back(r.model);
    }
    return out;
}

} // namespace

TEST_CASE("task: a follow-up on `cheap` brings a worker back to what its role runs on",
          "[agent][subagents][staff]") {
    using Models = std::vector<std::string>;
    Hive_ h;
    use_picks(h);
    SECTION("from the planner's model, which it was given for a hard slice") {
        // Failure first: it stayed there, and each easy slice after the hard one was billed so.
        CHECK(models_run(h, {"strong", "cheap"}) == Models{"smart-m", "cheap-m"});
    }
    SECTION("from main's own, which stands in for the cheap one too") {
        // Failure first: main's model is in the worker's list, so `cheap` changed nothing.
        CHECK(models_run(h, {"cheap", "main-m", "cheap"}) ==
              Models{"cheap-m", "main-m", "cheap-m"});
    }
    SECTION("also after it failed twice there: nobody but main had put it there") {
        CHECK(models_run(h, {"strong", "", "", "cheap"}) ==
              Models{"smart-m", "smart-m", "smart-m", "cheap-m"});
    }
    SECTION("but not from where its failed checks brought it") {
        // A plan's cell says `cheap` in each call.
        CHECK(models_run(h, {"cheap", "cheap", "cheap", "cheap"}) ==
              Models{"cheap-m", "cheap-m", "smart-m", "smart-m"});
    }
    SECTION("nor from one seat of a mix to another") {
        REQUIRE(h.staff.apply({{"role", "worker"}, {"model", "one, two"}}));
        CHECK(models_run(h, {"cheap", "cheap", "cheap"}) == Models{"one", "one", "one"});
        CHECK(h.staff.model_for("worker") == "two"); // and it took no seat of the next one's
    }
    SECTION("the model of its role's file, if that names one") {
        h.roles.roles.push_back(imports::RoleDef{.name = "porter",
                                                 .description = "ports",
                                                 .model = "file-m",
                                                 .tools = {},
                                                 .body = {},
                                                 .path = {}});
        h.provider.respond([](const auto&) { return say("Status: done"); });
        (void)with_hive(h, [](std::shared_ptr<Hive> hive) -> asio::awaitable<int> {
            (void)co_await task(hive, {{"role", "porter"}, {"prompt", "x"}, {"model", "strong"}});
            for (const auto* model : {"main-m", "cheap", "cheap"}) {
                (void)co_await task(hive, {{"id", "porter"}, {"prompt", "x"}, {"model", model}});
            }
            co_return 0;
        });
        Models asked;
        for (const auto& r : h.provider.requests()) {
            asked.push_back(r.model);
        }
        REQUIRE(asked.size() == 4);
        CHECK(asked[1] == "main-m");
        CHECK(asked[2] == "file-m");
        CHECK(asked[3] == "file-m");
    }
}

TEST_CASE("task: the model main names for a slice that failed twice is the one that gets it",
          "[agent][subagents][staff]") {
    Hive_ h;
    auto picks = some_picks();
    picks.choices.push_back(Pick{.ref = "step-m", .family = "step", .score = {}, .price = 0.8});
    h.staff.main_is("main-m");
    h.staff.offer(std::move(picks));
    h.staff.run_on(h.staff.base());
    // Failure first: the third ran on the planner's model, and main read nothing of it; then the
    // fourth did, for one failure of step-m's, and the user read of three.
    CHECK(models_run(h, {"", "", "step-m", "", ""}) ==
          std::vector<std::string>{"cheap-m", "cheap-m", "step-m", "step-m", "smart-m"});
    CHECK(h.observer.notices ==
          std::vector<std::string>{
              "worker:src failed its check 2 times on step-m: smart-m takes over"});
}

TEST_CASE("task: a cheap worker that failed two checks hands its slice to the planner's model",
          "[agent][subagents][staff]") {
    Hive_ h;
    use_picks(h);
    h.provider.respond([](const auto&) { return say("Status: done"); });
    const auto spawn = [](std::shared_ptr<Hive> hive) -> asio::awaitable<CallOutcome> {
        (void)co_await task(hive,
                            {{"prompt", "TASK=a"}, {"files_owned", boost::json::array{"src/**"}}});
        for (int i = 0; i < 3; ++i) {
            (void)co_await task(hive, {{"id", "worker:src"}, {"prompt", "the review found a bug"}});
        }
        co_return CallOutcome{};
    };

    SECTION("lol's own pick") {
        (void)with_hive(h, spawn);
        const auto asked = h.provider.requests();
        REQUIRE(asked.size() == 4);
        CHECK(asked[0].model == "cheap-m");
        CHECK(asked[1].model == "cheap-m");
        CHECK(asked[2].model == "smart-m");
        CHECK(asked[3].model == "smart-m");
        CHECK(all_text(asked[2].messages).contains("TASK=a")); // the findings so far go along
        REQUIRE(h.observer.notices.size() == 1);
        CHECK(h.observer.notices[0] ==
              "worker:src failed its check 2 times on cheap-m: smart-m takes over");
        // Both families worked on it: neither judges.
        CHECK(h.staff.judge_now().front() == "other-judge");
    }
    SECTION("a worker the user named stays") {
        REQUIRE(h.staff.apply({{"role", "worker"}, {"model", "mine"}}));
        (void)with_hive(h, spawn);
        for (const auto& r : h.provider.requests()) {
            CHECK(r.model == "mine");
        }
        CHECK(h.observer.notices.empty());
    }
}
