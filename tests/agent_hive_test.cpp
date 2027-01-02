// The hive at scale (plan 2026/12/18/101 § 11, decision 015): worktree workers landing their PRs,
// only main spawning, the worktree cap, eviction of finished members, quiet and attributable
// audits, report claims checked against the command log, names and the plan role.
#include "lol/agent/files.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/agent/subagents.hpp"

#include "support/agent_fakes.hpp"
#include "support/platform.hpp"
#include "support/sanitized.hpp"
#include "support/tools_fakes.hpp"
#include <unistd.h>

#include <boost/asio/deferred.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/thread_pool.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <atomic>
#include <condition_variable>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <tuple>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
using namespace std::chrono_literals;

constexpr std::string_view kSystem =
    "ROLE={{role}} WHY={{why}}\nFILES={{files_owned}}\nROSTER={{roster}}\nWT={{worktree}}\n"
    "ENV={{environment}}\nPROJECT={{project_instructions}}\nSKILLS={{skills_index}}";

class Resolver final : public ModelResolver {
public:
    std::expected<std::string, std::string> resolve(std::string_view ref) const override {
        return std::string(ref);
    }
};

// Worktrees as directories under the repo; restack answers from a script.
class FakeWorktrees final : public Worktrees {
public:
    explicit FakeWorktrees(fs::path root) : root_(std::move(root)) {}

    asio::awaitable<std::expected<Lease, std::string>> open(std::string name) override {
        if (open_delay.count() > 0) { // a git that takes its time: parallel spawns overlap
            asio::steady_timer timer(co_await asio::this_coro::executor, open_delay);
            co_await timer.async_wait(asio::use_awaitable);
        }
        if (on_open) {
            on_open();
        }
        std::scoped_lock lock(mu_);
        opened.push_back(name);
        auto path = root_ / ".claude/worktrees" / name;
        fs::create_directories(path);
        auto hold = std::make_shared<std::string>(name);
        holds[name] = hold;
        co_return Lease{.path = path, .hold = std::move(hold)};
    }

    asio::awaitable<std::expected<std::string, std::string>>
    restack(fs::path tree, std::string base, MergedPr merged) override {
        if (restack_throws) {
            throw std::runtime_error("git vanished");
        }
        if (restack_gate) { // a slow merge: held until the test lets it go
            ++restacking;
            auto done = restack_gate->get_future().share();
            asio::steady_timer timer(co_await asio::this_coro::executor);
            while (done.wait_for(0ms) != std::future_status::ready) {
                timer.expires_after(2ms);
                co_await timer.async_wait(asio::use_awaitable);
            }
        }
        std::scoped_lock lock(mu_);
        restacked.push_back(
            std::format("{} onto {} after {}", tree.filename().string(), base, merged.head));
        if (tree.filename() == "top") {
            co_return std::format("{} merged in", base);
        }
        co_return std::string("not stacked on it: nothing to do");
    }

    std::mutex mu_;
    std::vector<std::string> opened;
    std::vector<std::string> restacked;
    std::map<std::string, std::weak_ptr<void>> holds;
    std::chrono::milliseconds open_delay{0};
    std::function<void()> on_open; // what comes while git makes the worktree
    bool restack_throws = false;
    std::shared_ptr<std::promise<void>> restack_gate;
    std::atomic<int> restacking{0};

private:
    fs::path root_;
};

// git as the audit and a worktree worker's report see it: each worktree has its own HEAD.
class TreeShell final : public Shell {
public:
    std::map<fs::path, std::string> heads;
    std::atomic<int> asked{0};
    std::atomic<bool> broken{false}; // it throws from here on

    // Another path of `git status --porcelain -z`, from any thread.
    void dirty(std::string_view record) {
        const std::scoped_lock lock(mu_);
        status_ += record;
        status_ += '\0';
    }

    asio::awaitable<std::expected<ShellResult, std::string>> run(std::string command,
                                                                 fs::path cwd) override {
        ++asked;
        if (broken) {
            throw std::runtime_error("git vanished");
        }
        if (command.starts_with("git rev-parse --show-toplevel")) {
            co_return ShellResult{0, cwd.string() + "\n"};
        }
        if (command.starts_with("git rev-parse --verify -q HEAD")) {
            auto it = heads.find(cwd);
            co_return it == heads.end() ? ShellResult{1, ""} : ShellResult{0, it->second + "\n"};
        }
        if (command.starts_with("git status")) {
            const std::scoped_lock lock(mu_);
            co_return ShellResult{0, status_};
        }
        co_return ShellResult{127, "not scripted"};
    }

private:
    std::mutex mu_;
    std::string status_;
};

struct Rig {
    FakeProvider provider;
    FakeTools tools;
    TreeShell shell;
    RecordingObserver observer;
    TempDir dir;
    Resolver resolver;
    imports::RoleCatalog roles;
    PostOffice post{observer};
    Ownership ownership{dir.path()};
    StaffBoard staff{Staff{.main = "main-m",
                           .worker = Lineup::one("worker-a"),
                           .explore = Lineup::one("cheap"),
                           .judge = Lineup::one("judge-m"),
                           .compact = Lineup::one("cheap")},
                     resolver,
                     [](const Staff&, bool) { return std::expected<void, std::string>{}; }};
    FakeWorktrees worktrees{dir.path()};
    PrLedger ledger;
    CommandLog commands;
    std::size_t width = 4;
    std::size_t max_worktrees = 4;
    std::string session;
    std::string id;
    std::vector<imports::SkillDef> skills;
    std::function<const lol::config::Scrubber*()> scrubber;
    std::function<Learned()> learned;
    std::chrono::milliseconds long_step{std::chrono::minutes{15}};
    asio::any_io_executor blocking{}; // none: spills and reloads run inline
    Shell* git = nullptr;             // the members' shell; null = shell
    std::atomic<int> arrived{0};      // members in `hold`
    std::atomic<bool> release{false}; // lets every `hold` go

    Rig() {
        // Waits (bounded) until `release`, or until two members are in it: two runs at once
        // without timing assumptions.
        tools.add("hold", [this](const auto& c, const auto&) {
            ++arrived;
            for (int i = 0; i < 2000 && !release.load() && arrived.load() < 2; ++i) {
                std::this_thread::sleep_for(5ms);
            }
            return ok(c, "held");
        });
        tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: code"); }, true);
        // Writes as RegistryToolbox's may_write lets them.
        tools.add("edit", [this](const auto& c, const auto& ctx) {
            auto path = ctx.cwd / std::string(c.args.at("path").as_string());
            if (auto allowed = ownership.authorize(ctx.agent, path); !allowed) {
                return lol::provider::ToolResult{c.id, allowed.error(), true};
            }
            return ok(c, "ok: 1 edits");
        });
        tools.add("bash", [](const auto& c, const auto&) { return ok(c, "exit=0 (1 ms)"); });
        // A PR landed from the agent's own worktree: the ledger has its head (what the judge's
        // recorder writes from a `pr_write` result).
        tools.add("pr_write", [this](const auto& c, const auto& ctx) {
            const auto number = static_cast<int>(c.args.at("number").as_int64());
            PrEntry pr;
            pr.number = number;
            pr.base = "main";
            // `moved`: the forge updated the branch before the merge, and no worktree has that.
            const bool moved = c.args.contains("moved");
            pr.head_sha = moved ? "ffffffffffff" : shell.heads.at(ctx.cwd).substr(0, 12);
            pr.by = ctx.agent;
            pr.state = "merged";
            pr.gate_cmd = "bin/check";
            pr.gate_exit = 0;
            pr.ci = "green";
            ledger.upsert(pr);
            return ok(c, std::format("merged #{}", number));
        });
    }

    std::shared_ptr<Hive> make(asio::any_io_executor ex) {
        HiveSetup setup;
        setup.width = width;
        setup.max_worktrees = max_worktrees;
        setup.session = session;
        setup.id = id;
        setup.skills = skills;
        setup.scrubber = scrubber;
        setup.learned = learned;
        setup.long_step = long_step;
        setup.brief_template = std::string(kSystem);
        setup.plan_brief = "PLAN WELL";
        setup.advisor_brief = "ADVISE: ideas, a recommendation, trade-offs";
        return Hive::create(ex,
                            HiveDeps{.model = provider,
                                     .tools = tools,
                                     .observer = observer,
                                     .shell = git != nullptr ? *git : shell,
                                     .post = post,
                                     .ownership = ownership,
                                     .staff = staff,
                                     .resolver = resolver,
                                     .roles = roles,
                                     .cwd = dir.path(),
                                     .scratch_dir = dir.path() / "tmp/lol",
                                     .commands = &commands,
                                     .compactor = nullptr,
                                     .read_only_tools = nullptr,
                                     .worktrees = &worktrees,
                                     .ledger = &ledger,
                                     .blocking = blocking},
                            setup);
    }
};

template <typename Body>
auto with_hive(Rig& rig, Body body, int threads = 4) {
    return run_async(
        [&](auto ex) {
            return
                [](auto ex2, Rig& r, Body b)
                    -> asio::awaitable<typename decltype(b(std::shared_ptr<Hive>{}))::value_type> {
                    auto hive = r.make(ex2);
                    auto out = co_await b(hive);
                    co_await hive->shutdown();
                    co_return out;
                }(ex, rig, body);
        },
        threads);
}

asio::awaitable<CallOutcome>
task(const std::shared_ptr<Hive>& hive, boost::json::object args, std::string id = "t1") {
    // As main's calls go: through its tool set, which checks them against the schema first.
    FakeTools none;
    ToolSet tools(none, {hive->task_tool()});
    co_return co_await tools.call(call(std::move(id), "task", std::move(args)),
                                  CallContext{"main", {}});
}

std::string first_text(const lol::provider::Request& req) {
    return text_of(req.messages.front());
}

std::string first_text(const Recorded& rec) {
    return text_of(rec.messages.front());
}

} // namespace

TEST_CASE("hive: two worktree workers land two PRs at once, each reported as its ledger line",
          "[agent][hive][concurrency]") {
    Rig rig;
    rig.shell.heads[rig.dir.path() / ".claude/worktrees/auth"] = "aaaaaaaaaaaaaaaaaaaa";
    rig.shell.heads[rig.dir.path() / ".claude/worktrees/billing"] = "bbbbbbbbbbbbbbbbbbbb";
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        const bool auth = first_text(req).contains("auth");
        switch (req.messages.size()) {
        case 1: // both in flight at once before either goes on
            return calls({call("h", "hold", {})});
        case 3:
            return calls({call("e", "edit", {{"path", "src/a.cpp"}}),
                          call("x", "edit", {{"path", "../../../src/main.cpp"}})});
        case 5:
            return calls({call("p", "pr_write", {{"number", auth ? 1 : 2}})});
        default:
            return say("Status: done (the PR merged)\nChanged: a long story main never needs");
        }
    });
    auto reports =
        with_hive(rig, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::vector<std::string>> {
            auto tool = hive->task_tool();
            auto ex = co_await asio::this_coro::executor;
            using Op = decltype(asio::co_spawn(
                ex, tool.run(call("", "task", {}), CallContext{}), asio::deferred));
            std::vector<lol::provider::ToolCall> cs{
                call("a", "task", {{"prompt", "land auth"}, {"worktree", "auth"}}),
                call("b", "task", {{"prompt", "land billing"}, {"worktree", "billing"}})};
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
    INFO(reports[0] << "\n---\n" << reports[1]);
    CHECK(reports[0].starts_with("agent worker:auth · "));
    CHECK(reports[0].contains("PR #1 merged base=main head=aaaaaaa"));
    CHECK(reports[1].starts_with("agent worker:billing · "));
    CHECK(reports[1].contains("PR #2 merged base=main head=bbbbbbb"));
    for (const auto& r : reports) {
        CHECK(r.contains("Status: done (the PR merged)"));
        CHECK_FALSE(r.contains("a long story"));   // the ledger line, not the story
        CHECK_FALSE(r.contains("was not needed")); // two branches live at once: what it is for
    }
    std::ranges::sort(rig.worktrees.opened);
    CHECK(rig.worktrees.opened == std::vector<std::string>{"auth", "billing"});

    std::map<std::string, Recorded> first_of;
    for (const auto& r : rig.provider.requests()) {
        first_of.try_emplace(first_text(r), r);
    }
    const auto& worker = first_of.at("land auth");
    CHECK(worker.model == "worker-a");
    CHECK_FALSE(std::ranges::contains(worker.tools, "task")); // only main spawns
    CHECK(worker.system.contains("WT=.claude/worktrees/auth (branch lol/auth)"));
    CHECK(worker.system.contains("FILES=every file of your worktree"));
    // Its claim is its worktree: inside it wrote, outside it was refused.
    const auto writer_of = [&rig](const char* path) {
        return lol::test::must(rig.ownership.last_write(rig.dir.path() / path)).agent;
    };
    CHECK(writer_of(".claude/worktrees/auth/src/a.cpp") == "worker:auth");
    CHECK(writer_of(".claude/worktrees/billing/src/a.cpp") == "worker:billing");
    CHECK_FALSE(rig.ownership.last_write(rig.dir.path() / "src/main.cpp"));
    CHECK(rig.ownership.roster("main") == "none"); // every claim released
}

namespace {

// The first mail with `about` in it: another agent's report may be on its way still.
asio::awaitable<std::string> next_mail(std::shared_ptr<Mailbox> box, std::string about = {}) {
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (int i = 0; i < 2000; ++i) {
        for (auto& mail : box->drain()) {
            if (mail.text.contains(about)) {
                co_return std::move(mail.text);
            }
        }
        timer.expires_after(5ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    co_return "nothing came";
}

using Order = boost::json::object; // what main calls `task` with

// Main's calls, one after the other: each answer, once the report it brought is in.
asio::awaitable<std::vector<std::string>>
in_background(std::shared_ptr<Hive> hive, Rig& rig, std::vector<Order> orders) {
    const auto box = rig.post.join("main");
    std::vector<std::string> out;
    for (auto& args : orders) {
        args["background"] = true;
        const auto said = co_await task(hive, std::move(args));
        out.push_back(said.result.content);
        if (!said.result.is_error) {
            (void)co_await next_mail(box);
        }
    }
    co_return out;
}

struct SpawnsAndWorktrees {
    CallOutcome spawned;
    CallOutcome reader;
    CallOutcome over_cap;
    CallOutcome alone;
};

asio::awaitable<SpawnsAndWorktrees> spawns_and_worktrees(std::shared_ptr<Hive> hive, Rig& rig) {
    SpawnsAndWorktrees o;
    o.spawned = co_await task(hive, {{"prompt", "spawn one"}}, "a");
    o.reader = co_await task(hive, {{"role", "explore"}, {"prompt", "x"}, {"worktree", "w"}}, "b");
    // One worktree live (held in `hold`): a second one is past the cap of 1.
    (void)co_await task(hive, {{"prompt", "busy"}, {"worktree", "one"}, {"background", true}}, "c");
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (int i = 0; i < 1000 && rig.arrived.load() == 0; ++i) {
        timer.expires_after(2ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    o.over_cap = co_await task(hive, {{"prompt", "more"}, {"worktree", "two"}}, "d");
    rig.release = true;
    // Alone: no other branch in flight while it ran.
    for (int i = 0; i < 1000 && hive->running() > 0; ++i) {
        timer.expires_after(2ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    // In the background when the report before it is not posted yet: then it comes as mail.
    const auto box = rig.post.join("main");
    o.alone = co_await task(hive, {{"prompt", "solo"}, {"worktree", "solo"}}, "e");
    if (o.alone.result.content.starts_with("started agent ")) {
        o.alone.result.content = co_await next_mail(box, "agent worker:solo");
    }
    co_return o;
}

// Two worktree workers, then a merge of the PR the second is stacked on; main's mail after it.
asio::awaitable<std::vector<Mail>> merge_under(std::shared_ptr<Hive> hive,
                                               std::shared_ptr<Mailbox> main_box) {
    (void)co_await task(hive, {{"prompt", "base"}, {"worktree", "base"}});
    (void)co_await task(hive, {{"prompt", "top"}, {"worktree", "top"}}, "t2");
    PrEntry pr;
    pr.number = 7;
    pr.base = "main";
    pr.head_sha = "abc1234";
    pr.state = "merged";
    hive->merged(pr);
    std::vector<Mail> got;
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (int i = 0; i < 500 && got.empty(); ++i) {
        for (auto& m : main_box->drain()) {
            got.push_back(std::move(m));
        }
        timer.expires_after(5ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    co_return got;
}

} // namespace

TEST_CASE("hive: only main spawns; a worktree is for a worker, capped, and said when unneeded",
          "[agent][hive][concurrency]") {
    Rig rig;
    rig.max_worktrees = 1;
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        const auto task = first_text(req);
        if (req.messages.size() == 1 && task == "spawn one") {
            return calls({call("t", "task", {{"prompt", "help me"}})});
        }
        if (req.messages.size() == 1 && task == "busy") {
            return calls({call("h", "hold", {})});
        }
        return say("Status: done");
    });
    const auto out = with_hive(rig, [&rig](std::shared_ptr<Hive> hive) {
        return spawns_and_worktrees(std::move(hive), rig);
    });
    // The worker's own `task` was answered with the next step.
    std::string asked;
    for (const auto& r : rig.provider.requests()) {
        if (first_text(r) == "spawn one" && r.messages.size() == 3) {
            asked = all_text(r.messages);
        }
    }
    CHECK(asked.contains("only main spawns agents: ask main for one with send {\"to\": \"main\""));
    CHECK_FALSE(out.spawned.result.is_error);
    CHECK(out.reader.result.is_error);
    CHECK(out.reader.result.content.contains("role explore is read-only: a worktree is for a "
                                             "worker that lands its PR there"));
    CHECK(out.over_cap.result.is_error);
    CHECK(out.over_cap.result.content.starts_with(
        "1 worktrees are live (one), the cap: each costs a full build dir and a cold build"));
    INFO(out.alone.result.content);
    CHECK_FALSE(out.alone.result.is_error);
    CHECK(out.alone.result.content.contains("no other branch was in flight while worker:solo ran, "
                                            "so its worktree was not needed"));
}

TEST_CASE("hive: a worktree worker is shown the checkout's status.yml, not its branch's copy",
          "[agent][hive]") {
    Rig rig;
    const auto status = rig.dir.path() / "docs/plans/101-x/status.yml";
    rig.learned = [status] { return Learned{.from = status, .works = {"one build for all"}}; };
    rig.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    (void)with_hive(rig, [](std::shared_ptr<Hive> hive) -> asio::awaitable<int> {
        (void)co_await task(hive, {{"prompt", "here"}, {"files_owned", {"a/**"}}});
        (void)co_await task(hive, {{"prompt", "there"}, {"worktree", "top"}});
        co_return 0;
    });
    const auto requests = rig.provider.requests();
    REQUIRE(requests.size() == 2);
    CHECK(text_of(requests[0].messages.front()).contains("(from docs/plans/101-x/status.yml)"));
    CHECK(text_of(requests[1].messages.front())
              .contains(std::format("(from {})", status.generic_string())));
}

TEST_CASE("hive: a merged PR merges its base into the worktrees built on it and tells them",
          "[agent][hive][concurrency]") {
    Rig rig;
    auto main_box = rig.post.join("main");
    rig.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    const auto mail = with_hive(rig, [main_box](std::shared_ptr<Hive> hive) {
        return merge_under(std::move(hive), main_box);
    });
    std::ranges::sort(rig.worktrees.restacked);
    CHECK(rig.worktrees.restacked ==
          std::vector<std::string>{"base onto main after abc1234", "top onto main after abc1234"});
    // Its worker has finished: main hears it, for the follow-up that pushes.
    REQUIRE(mail.size() == 1);
    CHECK(mail[0].from == "lol");
    CHECK(mail[0].text ==
          "worker:top: #7 merged into main: your branch has main merged in; push it");
}

namespace {

asio::awaitable<bool> wait_until(std::function<bool()> done) {
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (int i = 0; i < 2000 && !done(); ++i) {
        timer.expires_after(2ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    co_return done();
}

// One worker of a worktree is done, a second one is at work in it, and a PR merges.
asio::awaitable<bool> merge_under_the_second(std::shared_ptr<Hive> hive, Rig& rig) {
    (void)co_await task(hive, {{"prompt", "first"}, {"worktree", "w"}});
    (void)co_await task(hive, {{"prompt", "second"}, {"worktree", "w"}, {"background", true}}, "b");
    (void)co_await wait_until([&rig] { return rig.arrived.load() > 0; });
    PrEntry pr;
    pr.number = 7;
    pr.base = "main";
    pr.head_sha = "abc1234";
    pr.state = "merged";
    hive->merged(pr);
    const bool told = co_await wait_until([&rig] {
        return std::ranges::any_of(rig.observer.events(), [](const auto& e) {
            return e.starts_with("✉ lol → worker:w:1") && e.contains("#7 merged into main");
        });
    });
    rig.release = true;
    co_return told;
}

} // namespace

TEST_CASE("hive: nothing is merged into a worktree while any worker is at work in it",
          "[agent][hive][concurrency]") {
    Rig rig;
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        return req.messages.size() == 1 && first_text(req) == "second"
                   ? FakeProvider::Reply(calls({call("h", "hold", {})}))
                   : FakeProvider::Reply(say("Status: done"));
    });
    const bool told = with_hive(rig, [&rig](std::shared_ptr<Hive> hive) {
        return merge_under_the_second(std::move(hive), rig);
    });
    CHECK(told);                            // to merge at a point of its own choosing
    CHECK(rig.worktrees.restacked.empty()); // failure first: the idle worker's record was asked
}

TEST_CASE("hive: a change in another agent's claim is theirs only when their edit made it",
          "[agent][hive]") {
    Rig rig;
    FakeShell shell;
    // Both a.cpp (written by worker:lib's edit tool) and b.cpp (by nobody's edit) changed.
    shell.on("git rev-parse --show-toplevel", 0, rig.dir.path().string() + "\n");
    REQUIRE(rig.ownership.claim("worker:lib", {"lib/**"}));
    rig.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            // worker:lib's edit tool writes a.cpp and c.cpp; then this worker's formatter
            // rewrites c.cpp: a.cpp still holds lib's bytes, c.cpp no longer does.
            fs::create_directories(rig.dir.path() / "lib");
            for (const auto* f : {"lib/a.cpp", "lib/c.cpp"}) {
                const auto path = rig.dir.path() / f;
                if (!rig.ownership.authorize("worker:lib", path)) {
                    return std::unexpected(fake_error(0, "worker:lib may not write it"));
                }
                std::ofstream(path) << "lib's\n";
                rig.ownership.landed("worker:lib", path, entry_fingerprint(path));
            }
            std::ofstream(rig.dir.path() / "lib/c.cpp") << "formatted\n";
            std::vector<std::string> fields;
            for (int i = 0; i < 30; ++i) {
                fields.push_back(std::format("?? out/f{:02}.txt", i));
            }
            fields.emplace_back(" M lib/a.cpp");
            fields.emplace_back(" M lib/b.cpp");
            fields.emplace_back(" M lib/c.cpp");
            std::string z;
            for (const auto& f : fields) {
                z += f;
                z += '\0';
            }
            shell.on("git status --porcelain", 0, z);
            return calls({call("b", "bash", {{"command", "make fmt"}})});
        }
        return say("Status: done");
    });
    shell.on("git status --porcelain", 0, "");
    const auto out = run_async(
        [&](auto ex) {
            return [](auto ex2, Rig& r, FakeShell& sh) -> asio::awaitable<std::string> {
                HiveSetup setup;
                setup.width = 2;
                setup.brief_template = std::string(kSystem);
                auto hive = Hive::create(ex2,
                                         HiveDeps{.model = r.provider,
                                                  .tools = r.tools,
                                                  .observer = r.observer,
                                                  .shell = sh,
                                                  .post = r.post,
                                                  .ownership = r.ownership,
                                                  .staff = r.staff,
                                                  .resolver = r.resolver,
                                                  .roles = r.roles,
                                                  .cwd = r.dir.path(),
                                                  .scratch_dir = r.dir.path() / "tmp/lol"},
                                         setup);
                auto o = co_await task(
                    hive, {{"prompt", "format"}, {"files_owned", boost::json::array{"src/**"}}});
                co_await hive->shutdown();
                co_return o.result.content;
            }(ex, rig, shell);
        },
        2);
    INFO(out);
    CHECK(lol::test::must(rig.ownership.last_write(rig.dir.path() / "lib/a.cpp")).agent ==
          "worker:lib");
    // Its command did lib/b.cpp: reported as its own, and said whose set it is in.
    CHECK(out.contains("files changed outside worker:src's set while it ran, not by another "
                       "agent's edit: lib/b.cpp (in worker:lib's set), lib/c.cpp (in worker:lib's "
                       "set), out/f00.txt"));
    CHECK_FALSE(out.contains("lib/a.cpp")); // worker:lib's edit, as it left it: left out
    CHECK(out.contains(" and 12 more"));    // 32 paths: 20 named
}

TEST_CASE("hive: a claimed pass of a command with a key in it is backed by its record",
          "[agent][hive]") {
    // The log has it without the key (Agent::record_call), the worker's report with it.
    Rig rig;
    rig.scrubber = fake_keys;
    rig.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            rig.commands.record(CommandRecord{
                .agent = "worker:net", .command = "TOKEN=«redacted» make unit", .exit_code = 0});
        }
        return say(std::format(
            "Status: done\nChanged: x\nRan: TOKEN={} make unit → ok\nNot done: none", kFakeKey));
    });
    const auto out = with_hive(rig, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::string> {
        co_return (
            co_await task(hive, {{"prompt", "net"}, {"files_owned", boost::json::array{"net/**"}}}))
            .result.content;
    });
    INFO(out);
    CHECK_FALSE(out.contains("not accepted"));
}

TEST_CASE("hive: a claimed pass with no run of its own behind it is not accepted",
          "[agent][hive]") {
    Rig rig;
    rig.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        const auto task = first_text(req);
        if (req.messages.size() == 1) {
            rig.commands.record(CommandRecord{
                .agent = "worker:" + task, .command = "ctest -R net", .exit_code = 0});
            rig.commands.record(
                CommandRecord{.agent = "worker:" + task, .command = "ctest -R ui", .exit_code = 8});
            // A scoped run is not the whole gate.
            rig.commands.record(CommandRecord{.agent = "worker:" + task,
                                              .command = "cd net && heavy bin/check src/a.cpp",
                                              .exit_code = 0});
            // Exit 0 from the shell line, not from the claimed command.
            rig.commands.record(CommandRecord{
                .agent = "worker:" + task, .command = "bin/check; git status", .exit_code = 0});
            rig.commands.record(CommandRecord{
                .agent = "worker:" + task, .command = "false && bun x; true", .exit_code = 0});
            // Not plain lines: a quoted argument, a comment hiding the `&&`.
            rig.commands.record(CommandRecord{.agent = "worker:" + task,
                                              .command = "grep -F '<ready>' report.xml",
                                              .exit_code = 0});
            rig.commands.record(CommandRecord{
                .agent = "worker:" + task, .command = "true # then && bin/check", .exit_code = 0});
            // Its own exit: the last `&&` step, output redirected.
            rig.commands.record(CommandRecord{.agent = "worker:" + task,
                                              .command = "cd net && make -C net 2>&1",
                                              .exit_code = 0});
            // An assignment can change what runs: this one ran no test.
            rig.commands.record(CommandRecord{.agent = "worker:" + task,
                                              .command = "PYTEST_ADDOPTS=--collect-only pytest",
                                              .exit_code = 0});
            rig.commands.record(CommandRecord{
                .agent = "worker:" + task, .command = "env CI=1 make unit", .exit_code = 0});
            // It passed, then it did not: the last run is the one that counts.
            rig.commands.record(
                CommandRecord{.agent = "worker:" + task, .command = "make test", .exit_code = 0});
            rig.commands.record(
                CommandRecord{.agent = "worker:" + task, .command = "make test", .exit_code = 2});
        }
        return say(
            "Status: done\nChanged: x\nRan:        ctest -R net → 12 tests passed, 0 failed\n"
            "            ctest -R ui → pass; bun test → ok\n"
            "            bin/check → passed\n"
            "            bun x → 3 passed, 0 failures\n"
            "            make -C net → ok\n"
            "            grep -F '<healthy>' report.xml → pass\n"
            "            pytest → ok; CI=1 make unit → ok; make test → pass\n"
            "            make lint → failed (pre-existing)\nNot done:   none");
    });
    const auto out = with_hive(rig, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::string> {
        co_return (
            co_await task(hive, {{"prompt", "net"}, {"files_owned", boost::json::array{"net/**"}}}))
            .result.content;
    });
    INFO(out);
    CHECK(out.contains("lol: worker:net reports these passed, but no run of them by worker:net "
                       "exited 0 in this session, so they are not accepted: `ctest -R ui`, "
                       "`bun test`, `bin/check`, `bun x`, `grep -F '<healthy>' report.xml`, "
                       "`pytest`, `make test`"));
    CHECK_FALSE(out.contains("make unit`"));
    CHECK_FALSE(out.contains("`ctest -R net`"));
    CHECK_FALSE(out.contains("`make -C net`"));
    CHECK_FALSE(out.contains("`make lint`"));
}

TEST_CASE("hive: an advisor gets main's brief and nothing else: no tools, no repo, a follow-up "
          "keeps its context",
          "[agent][hive]") {
    Rig rig;
    rig.skills = {imports::SkillDef{
        .name = "verify", .description = "prove a change", .path = {}, .builtin = true}};
    rig.provider.respond([](const auto& req) {
        return FakeProvider::Reply(say(std::format("idea {}", req.messages.size())));
    });
    const auto out = with_hive(rig, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::string> {
        auto first = co_await task(hive,
                                   {{"role", "advisor"},
                                    {"topic", "queue"},
                                    {"prompt", "lock-free queue or a mutex? 2 M ops/s"}});
        auto again = co_await task(
            hive, {{"id", "advisor:queue"}, {"prompt", "and if the producers are 64?"}}, "t2");
        co_return first.result.content + "\n--\n" + again.result.content;
    });
    INFO(out);
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 2);
    for (const auto& r : reqs) {
        CHECK(r.tools.empty()); // failure first: it had every read tool and `send`
        CHECK(r.system == "ADVISE: ideas, a recommendation, trade-offs");
        CHECK(r.model == "main-m"); // the planner's model
    }
    CHECK(first_text(reqs[0]) == "lock-free queue or a mutex? 2 M ops/s");
    // The follow-up is the next turn of the same conversation.
    REQUIRE(reqs[1].messages.size() == 3);
    CHECK(first_text(reqs[1]) == "lock-free queue or a mutex? 2 M ops/s");
    CHECK(out.contains("idea 1"));
    CHECK(out.contains("idea 3"));
    // It can touch nothing, so nothing is audited: git was never asked.
    CHECK(rig.shell.asked == 0);
}

TEST_CASE("hive: an advisor named by model that declines the brief says so, and nobody answers "
          "in its name",
          "[agent][hive]") {
    // Failure first: the planner's model answered, and main took it for the named one's view.
    Rig rig;
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        if (req.model == "other-m") {
            return std::unexpected(fake_error(
                403, R"({"error":{"code":"content_filter","message":"not this brief"}})"));
        }
        return say("idea");
    });
    const auto out = with_hive(rig, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::string> {
        auto named = co_await task(
            hive, {{"role", "advisor"}, {"model", "other-m"}, {"prompt", "which design?"}});
        co_return named.result.content;
    });
    INFO(out);
    CHECK(out.contains("refused the content"));
    CHECK(out.contains("not this brief"));
    REQUIRE(rig.provider.requests().size() == 1);
    CHECK(rig.provider.requests()[0].model == "other-m");
}

TEST_CASE("hive: a member's brief lists the skills it can use, not main's own workflows",
          "[agent][hive]") {
    Rig rig;
    const auto skill = [](std::string name, bool builtin) {
        return imports::SkillDef{
            .name = std::move(name), .description = "a skill", .path = {}, .builtin = builtin};
    };
    rig.skills = {skill("verify", true), skill("hive", true), skill("status-report", false)};
    rig.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    (void)with_hive(rig, [](std::shared_ptr<Hive> hive) -> asio::awaitable<int> {
        (void)co_await task(hive, {{"prompt", "fix it"}, {"files_owned", {"a/**"}}});
        (void)co_await task(hive, {{"prompt", "plan it"}, {"role", "plan"}});
        hive->use(std::vector<imports::SkillDef>{});
        (void)co_await task(hive, {{"prompt", "fix more"}, {"files_owned", {"b/**"}}});
        co_return 0;
    });
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 3);
    // lol's own that spawn agents, own git or talk to the user are main's; a repo's stays.
    CHECK(reqs[0].system.contains("SKILLS=- verify: a skill\n- status-report: a skill\n"));
    for (const auto* mains : {"- hive: ", "- planx: ", "- feature: ", "- init: "}) {
        CHECK_FALSE(reqs[0].system.contains(mains));
    }
    CHECK(reqs[1].system.contains("- planx: ")); // a planner's brief loads it
    CHECK_FALSE(reqs[1].system.contains("- feature: "));
    // A reload that dropped them: the next spawn's index is empty.
    CHECK(reqs[2].system.contains("SKILLS=(none)"));
}

TEST_CASE("hive: read-only agents are named by their topic; a planner never opens a PR",
          "[agent][hive]") {
    Rig rig;
    rig.tools.add("pr_write", [](const auto& c, const auto&) { return ok(c, "merged"); });
    rig.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    const auto names =
        with_hive(rig, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::vector<std::string>> {
            std::vector<std::string> v;
            for (const auto& args : std::vector<boost::json::object>{
                     {{"role", "explore"}, {"prompt", "Find where the auth tokens are refreshed"}},
                     {{"role", "explore"}, {"prompt", "map src/net/** for leaks"}},
                     {{"role", "review"}, {"prompt", "x"}, {"topic", "billing"}},
                     {{"role", "explore"}, {"prompt", "Find where auth fails"}},
                     {{"role", "plan"}, {"prompt", "plan it"}}}) {
                auto r = co_await task(hive, args);
                v.push_back(r.result.content.substr(6, r.result.content.find(" · ") - 6));
            }
            co_return v;
        });
    CHECK(names == std::vector<std::string>{"explore:auth",
                                            "explore:src/net",
                                            "review:billing",
                                            "explore:auth:1",
                                            "plan:docs/plans"});
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 5);
    CHECK_FALSE(std::ranges::contains(reqs[4].tools, "pr_write"));
    CHECK(std::ranges::contains(reqs[4].tools, "edit")); // its plan files; ownership bounds where
}

namespace {

// A model whose every answer is 64 KiB, recording nothing: what grows is the hive's.
class Bulky final : public Model {
public:
    asio::awaitable<std::expected<lol::provider::Message, lol::provider::Error>>
    stream(const lol::provider::Request& req, lol::provider::EventSink& /*sink*/) override {
        ++calls;
        if (req.messages.size() > 1) {
            co_return say(std::format("Status: done, back with {} messages", req.messages.size()));
        }
        co_return say("Status: done\n" + std::string(std::size_t{64} * 1024, 'x'));
    }

    std::atomic<int> calls{0};
};

struct Quiet final : Observer {};

std::size_t rss_bytes() {
    return lol::test::resident_kb(::getpid()) * 1024;
}

} // namespace

TEST_CASE("hive: RSS stays flat over 200 finished members; an evicted one comes back whole",
          "[agent][hive][slow]") {
    Rig rig;
    Bulky model;
    Quiet quiet;

    struct Out {
        std::size_t after_warmup = 0;
        std::size_t after_all = 0;
        std::size_t resident = 0;
        std::size_t known = 0;
        std::string follow_up;
        std::string forgotten;
    };

    const auto out = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Bulky& m, Quiet& q) -> asio::awaitable<Out> {
            HiveSetup setup;
            setup.width = 2;
            setup.brief_template = std::string(kSystem);
            auto hive = Hive::create(ex2,
                                     HiveDeps{.model = m,
                                              .tools = r.tools,
                                              .observer = q,
                                              .shell = r.shell,
                                              .post = r.post,
                                              .ownership = r.ownership,
                                              .staff = r.staff,
                                              .resolver = r.resolver,
                                              .roles = r.roles,
                                              .cwd = r.dir.path(),
                                              .scratch_dir = r.dir.path() / "tmp/lol"},
                                     setup);
            Out o;
            for (int i = 0; i < 200; ++i) {
                (void)co_await task(hive,
                                    {{"role", "explore"},
                                     {"prompt", std::format("probe{}", i)},
                                     {"topic", std::format("t{}", i)}},
                                    std::format("t{}", i));
                if (i == 19) {
                    o.after_warmup = rss_bytes();
                }
            }
            o.after_all = rss_bytes();
            o.resident = hive->resident();
            o.known = hive->known();
            // Named first: GCC 14 cannot type a braced argument inside a parenthesised co_await.
            const boost::json::object again{{"id", "explore:t150"}, {"prompt", "and again"}};
            auto reply = co_await task(hive, again, "f");
            o.follow_up = std::move(reply.result.content);
            const boost::json::object old{{"id", "explore:t3"}, {"prompt", "and again"}};
            auto gone = co_await task(hive, old, "g"); // GCC 14: a co_await in parentheses
            o.forgotten = std::move(gone.result.content);
            co_await hive->shutdown();
            co_return o;
        }(ex, rig, model, quiet);
    });
    CHECK(out.resident == kWarmMembers);
    // Failure first: all 200 were kept by name, each with its saved history.
    CHECK(out.known == kIdleMembers + kWarmMembers);
    CHECK(out.forgotten.starts_with("no agent explore:t3; known: "));
    std::size_t spilled = 0;
    for (const auto& e : fs::recursive_directory_iterator(rig.dir.path() / "tmp/lol/agents")) {
        if (e.is_regular_file()) {
            ++spilled;
        }
    }
    CHECK(spilled <= kIdleMembers);
    INFO("RSS after 20: " << out.after_warmup << ", after 200: " << out.after_all);
    // Kept in memory, 180 more 64 KiB histories would be > 11 MiB. (A sanitizer's quarantine
    // holds freed memory on purpose: there only the resident count proves it.)
    if (!lol::test::sanitized()) {
        CHECK(out.after_all < out.after_warmup + std::size_t{4} * 1024 * 1024);
    }
    // Its history came back from disk: the brief, its 64 KiB answer, and the follow-up.
    CHECK(out.follow_up.ends_with("back with 3 messages"));
    // Its saved history went with the reload; a forgotten one's with it.
    for (const auto& e : fs::recursive_directory_iterator(rig.dir.path() / "tmp/lol/agents")) {
        CHECK_FALSE(e.path().filename().string().starts_with("explore_t150-"));
        CHECK_FALSE(e.path().filename().string().starts_with("explore_t3-"));
    }
}

TEST_CASE("hive: the width and the worktree cap follow the machine within bounds",
          "[agent][hive]") {
    CHECK(max_worktrees(0) == 2);
    CHECK(max_worktrees(3) == 3);
    CHECK(max_worktrees(9) == 4);
    CHECK(machine_width(2, 1) == 6);
    CHECK(machine_width(8, 1) == 6);
    CHECK(machine_width(16, 2) == 12);
    CHECK(machine_width(64, 8) == 32);
    CHECK(machine_width(0, -1) == 6);
}

TEST_CASE("hive: members finish, are evicted and come back in parallel, each whole",
          "[agent][hive][concurrency]") {
    Rig rig;
    Bulky model;
    Quiet quiet;
    constexpr int kMembers = 10;
    // The app's blocking pool writes and reads the histories; without one they run inline.
    asio::thread_pool pool{2};
    asio::any_io_executor blocking;
    SECTION("on the blocking pool") {
        blocking = pool.get_executor();
    }
    SECTION("inline") {
    }
    const auto out = run_async(
        [&](auto ex) {
            return [](auto ex2, Rig& r, Bulky& m, Quiet& q, asio::any_io_executor b)
                       -> asio::awaitable<std::pair<std::vector<std::string>, std::size_t>> {
                HiveSetup setup;
                setup.width = 4;
                setup.brief_template = std::string(kSystem);
                auto hive = Hive::create(ex2,
                                         HiveDeps{.model = m,
                                                  .tools = r.tools,
                                                  .observer = q,
                                                  .shell = r.shell,
                                                  .post = r.post,
                                                  .ownership = r.ownership,
                                                  .staff = r.staff,
                                                  .resolver = r.resolver,
                                                  .roles = r.roles,
                                                  .cwd = r.dir.path(),
                                                  .scratch_dir = r.dir.path() / "tmp/lol",
                                                  .blocking = std::move(b)},
                                         setup);
                auto tool = hive->task_tool();
                const CallContext ctx{"main", {}};
                using Op = decltype(asio::co_spawn(
                    ex2, tool.run(call("", "task", {}), CallContext{}), asio::deferred));
                // Both waves at once: spawns finishing (and evicting) beside follow-ups
                // reloading.
                std::vector<lol::provider::ToolCall> first;
                for (int i = 0; i < kMembers; ++i) {
                    first.push_back(call(std::format("a{}", i),
                                         "task",
                                         {{"role", "explore"},
                                          {"prompt", "probe"},
                                          {"topic", std::format("p{}", i)}}));
                }
                std::vector<Op> ops;
                for (const auto& c : first) {
                    ops.push_back(asio::co_spawn(ex2, tool.run(c, ctx), asio::deferred));
                }
                (void)co_await asio::experimental::make_parallel_group(std::move(ops))
                    .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
                std::vector<lol::provider::ToolCall> again;
                for (int i = 0; i < kMembers; ++i) {
                    again.push_back(
                        call(std::format("b{}", i),
                             "task",
                             {{"id", std::format("explore:p{}", i)}, {"prompt", "more"}}));
                }
                std::vector<Op> follow;
                for (const auto& c : again) {
                    follow.push_back(asio::co_spawn(ex2, tool.run(c, ctx), asio::deferred));
                }
                auto group =
                    co_await asio::experimental::make_parallel_group(std::move(follow))
                        .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
                std::vector<std::string> v;
                for (auto& o : std::get<2>(group)) {
                    v.push_back(o.result.content);
                }
                const auto resident = hive->resident();
                co_await hive->shutdown();
                co_return std::pair{std::move(v), resident};
            }(ex, rig, model, quiet, blocking);
        },
        4);
    pool.join();
    REQUIRE(out.first.size() == kMembers);
    for (const auto& r : out.first) {
        INFO(r);
        CHECK(r.ends_with("back with 3 messages")); // its 64 KiB answer came back with it
    }
    CHECK(out.second == kWarmMembers);
}

namespace {

// Four `task {worktree}` at once, each spawned in parallel, against the cap.
asio::awaitable<std::vector<CallOutcome>> four_at_once(std::shared_ptr<Hive> hive) {
    auto ex = co_await asio::this_coro::executor;
    std::vector<std::future<CallOutcome>> runs;
    for (const auto* name : {"w1", "w2", "w3", "w4"}) {
        runs.push_back(asio::co_spawn(
            ex,
            task(hive, {{"prompt", "busy"}, {"worktree", name}, {"background", true}}, name),
            asio::use_future));
    }
    std::vector<CallOutcome> out;
    asio::steady_timer timer(ex);
    for (auto& r : runs) {
        while (r.wait_for(0ms) != std::future_status::ready) {
            timer.expires_after(2ms);
            co_await timer.async_wait(asio::use_awaitable);
        }
        out.push_back(r.get());
    }
    co_return out;
}

} // namespace

TEST_CASE("hive: parallel worktree spawns never pass the cap together",
          "[agent][hive][concurrency]") {
    Rig rig;
    rig.max_worktrees = 2;
    rig.worktrees.open_delay = 30ms;
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            return calls({call("h", "hold", {})});
        }
        return say("Status: done");
    });
    const auto out = with_hive(rig, [&rig](std::shared_ptr<Hive> hive) {
        return [](std::shared_ptr<Hive> h, Rig& r) -> asio::awaitable<std::vector<CallOutcome>> {
            auto got = co_await four_at_once(h);
            r.release = true;
            co_return got;
        }(std::move(hive), rig);
    });
    REQUIRE(out.size() == 4);
    const auto refused = std::ranges::count_if(out, [](const CallOutcome& o) {
        return o.result.is_error && o.result.content.contains("the cap");
    });
    CHECK(refused == 2);
    CHECK(rig.worktrees.opened.size() == 2);
}

namespace {

asio::awaitable<int> merge_then_stop(std::shared_ptr<Hive> hive) {
    (void)co_await task(hive, {{"prompt", "top"}, {"worktree", "top"}});
    PrEntry pr;
    pr.number = 9;
    pr.base = "main";
    pr.head_sha = "abc1234";
    hive->merged(pr);
    co_return 0;
}

// One worker still in `hold` when the PR under it merges.
asio::awaitable<std::string> merge_while_busy(std::shared_ptr<Hive> hive, Rig& rig) {
    auto started =
        co_await task(hive, {{"prompt", "busy"}, {"worktree", "top"}, {"background", true}});
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (int i = 0; i < 1000 && rig.arrived.load() == 0; ++i) {
        timer.expires_after(2ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    PrEntry pr;
    pr.number = 8;
    pr.base = "main";
    pr.head_sha = "abc1234";
    hive->merged(pr);
    for (int i = 0; i < 50; ++i) { // the restack job's turn on the executor
        timer.expires_after(2ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    rig.release = true;
    for (int i = 0; i < 1000 && hive->running() > 0; ++i) { // its next step reads the mail
        timer.expires_after(2ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    co_return started.result.content;
}

} // namespace

TEST_CASE("hive: a restack that throws still lets the hive shut down, and says why",
          "[agent][hive][concurrency]") {
    Rig rig;
    rig.worktrees.restack_throws = true;
    rig.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    // Hangs here (shutdown waits for the job) before the fix.
    (void)with_hive(rig,
                    [](std::shared_ptr<Hive> hive) { return merge_then_stop(std::move(hive)); });
    CHECK(std::ranges::any_of(rig.observer.notices, [](const std::string& n) {
        return n == "#9 merged; following it in the worktrees failed: git vanished";
    }));
}

TEST_CASE("hive: a busy worker is told to merge the base, never merged under",
          "[agent][hive][concurrency]") {
    Rig rig;
    auto main_box = rig.post.join("main");
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            return calls({call("h", "hold", {})});
        }
        return say("Status: done");
    });
    const auto started = with_hive(
        rig, [&rig](std::shared_ptr<Hive> hive) { return merge_while_busy(std::move(hive), rig); });
    CHECK(started.starts_with("started agent worker:top in the background"));
    CHECK(rig.worktrees.restacked.empty());
    bool told = false;
    for (const auto& r : rig.provider.requests()) {
        told =
            told ||
            all_text(r.messages)
                .contains("#8 merged into main: if your branch is built on it, merge first its "
                          "last head abc1234 (yours may have an earlier one), then origin/main, at "
                          "a clean point (all committed), then push");
    }
    CHECK(told);
}

TEST_CASE("hive: a blocked worker's PR line keeps the cause beside it", "[agent][hive]") {
    Rig rig;
    rig.shell.heads[rig.dir.path() / ".claude/worktrees/auth"] = "aaaaaaaaaaaaaaaaaaaa";
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            return calls({call("p", "pr_write", {{"number", 4}})});
        }
        return say("Status: blocked\nChanged: auth\nNot done:   the deploy key lacks the scope; "
                   "collided with worker:billing on src/b.cpp");
    });
    const auto out = with_hive(rig, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::string> {
        co_return (co_await task(hive, {{"prompt", "land auth"}, {"worktree", "auth"}}))
            .result.content;
    });
    INFO(out);
    CHECK(out.contains("PR #4 merged base=main head=aaaaaaa"));
    CHECK(out.contains("Status: blocked"));
    CHECK(
        out.contains("the deploy key lacks the scope; collided with worker:billing on src/b.cpp"));
}

namespace {

// Two worktree workers finish one after the other, then both get a follow-up at once.
asio::awaitable<std::vector<CallOutcome>> follow_up_both(std::shared_ptr<Hive> hive, Rig& rig) {
    (void)co_await task(hive, {{"prompt", "one"}, {"worktree", "w1"}}, "a");
    (void)co_await task(hive, {{"prompt", "two"}, {"worktree", "w2"}}, "b");
    rig.arrived = 0;
    auto ex = co_await asio::this_coro::executor;
    std::vector<std::future<CallOutcome>> runs;
    for (const auto* id : {"worker:w1", "worker:w2"}) {
        runs.push_back(
            asio::co_spawn(ex,
                           task(hive, {{"id", id}, {"prompt", "again"}, {"background", true}}, id),
                           asio::use_future));
    }
    std::vector<CallOutcome> out;
    asio::steady_timer timer(ex);
    for (auto& r : runs) {
        while (r.wait_for(0ms) != std::future_status::ready) {
            timer.expires_after(2ms);
            co_await timer.async_wait(asio::use_awaitable);
        }
        out.push_back(r.get());
    }
    rig.release = true;
    co_return out;
}

} // namespace

TEST_CASE("hive: a follow-up in a worktree counts against the cap like a spawn",
          "[agent][hive][concurrency]") {
    Rig rig;
    rig.max_worktrees = 1;
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        if (last_text(req).contains("again")) {
            return calls({call("h", "hold", {})});
        }
        return say("Status: done");
    });
    const auto out = with_hive(
        rig, [&rig](std::shared_ptr<Hive> hive) { return follow_up_both(std::move(hive), rig); });
    REQUIRE(out.size() == 2);
    const auto refused = std::ranges::count_if(out, [](const CallOutcome& o) {
        return o.result.is_error && o.result.content.contains("the cap");
    });
    CHECK(refused == 1);
}

namespace {

// A worktree worker finishes; while its branch is being merged with the base, main follows up.
asio::awaitable<std::pair<CallOutcome, CallOutcome>>
follow_up_while_restacking(std::shared_ptr<Hive> hive, Rig& rig) {
    (void)co_await task(hive, {{"prompt", "top"}, {"worktree", "top"}});
    rig.worktrees.restack_gate = std::make_shared<std::promise<void>>();
    PrEntry pr;
    pr.number = 5;
    pr.base = "main";
    pr.head_sha = "abc1234";
    hive->merged(pr);
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (int i = 0; i < 1000 && rig.worktrees.restacking.load() == 0; ++i) {
        timer.expires_after(2ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    auto during = co_await task(hive, {{"id", "worker:top"}, {"prompt", "more"}});
    // A fresh worker in that worktree is refused as well.
    auto fresh = co_await task(hive, {{"prompt", "other"}, {"worktree", "top"}}, "t3");
    rig.worktrees.restack_gate->set_value();
    co_return std::pair{during, fresh};
}

} // namespace

TEST_CASE("hive: no follow-up starts while a merged base is merged into the worker's branch",
          "[agent][hive][concurrency]") {
    Rig rig;
    rig.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    const auto [during, fresh] = with_hive(rig, [&rig](std::shared_ptr<Hive> hive) {
        return follow_up_while_restacking(std::move(hive), rig);
    });
    CHECK(fresh.result.is_error);
    CHECK(fresh.result.content.starts_with("worktree top is in use by another worker"));
    CHECK(during.result.is_error);
    CHECK(
        during.result.content.starts_with("worker:top is having its base merged into its branch"));
}

namespace {

// Seven members finish (the first ones are evicted); the modes of the spill dir and its files,
// read while the hive still holds them.
asio::awaitable<std::vector<fs::perms>> spill_modes(std::shared_ptr<Hive> hive, fs::path dir) {
    for (int i = 0; i < 7; ++i) {
        (void)co_await task(hive, {{"prompt", std::format("job {}", i)}});
    }
    std::vector<fs::perms> modes;
    if (fs::is_directory(dir)) {
        modes.push_back(fs::status(dir).permissions() & fs::perms::all);
        for (const auto& e : fs::directory_iterator(dir)) {
            modes.push_back(e.status().permissions() & fs::perms::all);
        }
    }
    co_return modes;
}

} // namespace

TEST_CASE("hive: an evicted member's history is saved private to its owner, per session",
          "[agent][hive]") {
    Rig rig;
    rig.id = "s-1";
    rig.session = "secret-key-material"; // hashed into cache keys: never a path
    rig.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    const auto dir = rig.dir.path() / "tmp/lol/agents/s-1";
    const auto modes = with_hive(
        rig, [dir](std::shared_ptr<Hive> hive) { return spill_modes(std::move(hive), dir); });
    CHECK_FALSE(fs::exists(rig.dir.path() / "tmp/lol/agents/secret-key-material"));
    REQUIRE(modes.size() >= 2); // the directory, then at least one spill
    CHECK(modes.front() == fs::perms::owner_all);
    for (std::size_t i = 1; i < modes.size(); ++i) {
        CHECK(modes[i] == (fs::perms::owner_read | fs::perms::owner_write));
    }
}

namespace {

// Six members finish, so the first is evicted; then the one pool thread is held, so its
// follow-up waits for its history, and an Esc lands while it waits.
asio::awaitable<CallOutcome> esc_during_reload(std::shared_ptr<Hive> hive,
                                               asio::thread_pool& pool,
                                               std::shared_ptr<std::promise<void>> held) {
    for (int i = 0; i < 6; ++i) {
        (void)co_await task(hive, {{"prompt", std::format("job {}", i)}});
    }
    auto gate = held->get_future().share();
    asio::post(pool, [gate] { gate.wait(); });
    auto ex = co_await asio::this_coro::executor;
    auto follow =
        asio::co_spawn(ex, task(hive, {{"id", "worker:1"}, {"prompt", "more"}}), asio::use_future);
    asio::steady_timer timer(ex);
    for (int i = 0; i < 50; ++i) { // a no-op until the follow-up is admitted, then its Esc
        hive->cancel_all();
        timer.expires_after(2ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    held->set_value();
    while (follow.wait_for(0ms) != std::future_status::ready) {
        timer.expires_after(2ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    co_return follow.get();
}

} // namespace

TEST_CASE("hive: an Esc while an evicted member's history is read back stops its follow-up",
          "[agent][hive][concurrency]") {
    Rig rig;
    asio::thread_pool pool{1};
    auto held = std::make_shared<std::promise<void>>();
    rig.blocking = pool.get_executor();
    rig.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    const auto out = with_hive(rig, [&pool, held](std::shared_ptr<Hive> hive) {
        return esc_during_reload(std::move(hive), pool, held);
    });
    pool.join();
    INFO(out.result.content);
    CHECK(out.result.is_error);
    CHECK(out.result.content.contains("cancelled"));
}

namespace {

struct StoppedReload {
    bool at_once = false; // it ended while the only slot was still another's
    std::string report;
};

// The only slot is taken by one that works on; the follow-up of an evicted member is stopped while
// its history is read back.
asio::awaitable<StoppedReload> stop_during_reload(std::shared_ptr<Hive> hive,
                                                  Rig& rig,
                                                  asio::thread_pool& pool,
                                                  std::shared_ptr<std::promise<void>> held) {
    for (int i = 0; i < 6; ++i) {
        (void)co_await task(hive, {{"prompt", std::format("job {}", i)}});
    }
    (void)co_await task(hive, {{"prompt", "hold"}, {"background", true}}, "h");
    if (!co_await wait_until([&rig] { return rig.arrived.load() > 0; })) {
        co_return StoppedReload{.at_once = false, .report = "nobody took the only slot"};
    }
    auto ex = co_await asio::this_coro::executor;
    asio::steady_timer timer(ex);
    auto gate = held->get_future().share();
    asio::post(pool, [gate] { gate.wait(); });
    const auto main_box = rig.post.join("main");
    (void)main_box->drain();
    auto follow = asio::co_spawn(
        ex, task(hive, {{"id", "worker:1"}, {"prompt", "more"}}, "f"), asio::use_future);
    bool stopped = false; // an error until the follow-up is admitted
    for (int i = 0; i < 2000 && !stopped; ++i) {
        timer.expires_after(2ms);
        co_await timer.async_wait(asio::use_awaitable);
        stopped = !(co_await task(hive, {{"id", "worker:1"}, {"stop", true}}, "s")).result.is_error;
    }
    held->set_value();
    StoppedReload out;
    for (int i = 0; i < 500 && !out.at_once; ++i) {
        timer.expires_after(2ms);
        co_await timer.async_wait(asio::use_awaitable);
        for (const auto& mail : main_box->drain()) {
            if (mail.from == "worker:1") {
                out.at_once = true;
                out.report = mail.text;
            }
        }
    }
    rig.release = true;
    (void)co_await asio::co_spawn(
        ex,
        [](std::future<CallOutcome>& f) -> asio::awaitable<void> {
            asio::steady_timer t(co_await asio::this_coro::executor);
            while (f.wait_for(0ms) != std::future_status::ready) {
                t.expires_after(2ms);
                co_await t.async_wait(asio::use_awaitable);
            }
        }(follow),
        asio::as_tuple(asio::use_awaitable));
    co_return out;
}

} // namespace

TEST_CASE("hive: a follow-up stopped while its history is read back waits for no slot",
          "[agent][hive][concurrency]") {
    Rig rig;
    rig.width = 1;
    asio::thread_pool pool{1};
    auto held = std::make_shared<std::promise<void>>();
    rig.blocking = pool.get_executor();
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        return first_text(req).starts_with("hold") && req.messages.size() == 1
                   ? calls({call("h", "hold", {})})
                   : say("Status: done");
    });
    const auto out = with_hive(rig, [&](std::shared_ptr<Hive> hive) {
        return stop_during_reload(std::move(hive), rig, pool, held);
    });
    pool.join();
    INFO(out.report);
    CHECK(out.at_once);
    CHECK(out.report.contains("cancelled before it started"));
}

namespace {

// git, asked once the worker has said its last word: main's follow-up comes just then.
class FollowUpDuringAudit final : public Shell {
public:
    explicit FollowUpDuringAudit(Shell& inner) : inner_(inner) {}

    asio::awaitable<std::expected<ShellResult, std::string>> run(std::string command,
                                                                 fs::path cwd) override {
        if (const auto hive = main_of.lock();
            hive && command.starts_with("git status") && answered && !asked_.exchange(true)) {
            said = (co_await task(hive, {{"id", "worker:src"}, {"prompt", "and the docs"}}, "f"))
                       .result;
        }
        co_return co_await inner_.run(std::move(command), std::move(cwd));
    }

    std::weak_ptr<Hive> main_of;
    std::atomic<bool> answered{false};
    lol::provider::ToolResult said;

private:
    Shell& inner_;
    std::atomic<bool> asked_{false};
};

asio::awaitable<CallOutcome> owner_of_src(std::shared_ptr<Hive> hive) {
    co_return co_await task(hive, {{"prompt", "x"}, {"files_owned", boost::json::array{"src/**"}}});
}

// To worker:1, which rests, while another agent has the only slot: a follow-up, then a word more.
// What main was told of that word, and what mail came in the end.
asio::awaitable<std::vector<std::string>> word_to_one_in_line(std::shared_ptr<Hive> hive,
                                                              Rig& rig) {
    const auto box = rig.post.join("main");
    std::vector<std::string> out;
    (void)co_await task(hive, {{"prompt", "job"}});
    (void)co_await task(hive, {{"prompt", "hold"}, {"background", true}}, "h");
    if (!co_await wait_until([&rig] { return rig.arrived.load() > 0; })) {
        co_return std::vector<std::string>{"nobody took the only slot", ""};
    }
    // The only slot is taken: this one stands in line.
    (void)co_await task(hive, {{"id", "worker:1"}, {"prompt", "more"}, {"background", true}}, "f");
    const auto word = co_await task(hive, {{"id", "worker:1"}, {"prompt", "use b"}}, "w");
    out.push_back(word.result.content);
    rig.release = true;
    (void)co_await wait_until([&box] { return box->expected() == 0; });
    std::string mail;
    for (const auto& m : box->drain()) {
        mail += m.text + "\n";
    }
    out.push_back(mail);
    co_return out;
}

} // namespace

TEST_CASE("hive: a follow-up to one whose work is being looked over is told so", "[agent][hive]") {
    Rig rig;
    FollowUpDuringAudit git(rig.shell);
    rig.git = &git;
    rig.provider.respond([&git](const auto&) {
        git.answered = true;
        return FakeProvider::Reply(say("Status: done"));
    });
    (void)with_hive(rig, [&git](std::shared_ptr<Hive> hive) {
        git.main_of = hive;
        return owner_of_src(std::move(hive));
    });
    INFO(git.said.content);
    CHECK(git.said.is_error);
    // Failure first: "no agent named worker:src", of one that still holds its files.
    CHECK(git.said.content.contains("worker:src has just ended"));
    CHECK_FALSE(git.said.content.contains("no agent"));
}

TEST_CASE("hive: a word to one whose follow-up waits for a slot is read when it starts",
          "[agent][hive][concurrency]") {
    Rig rig;
    rig.width = 1;
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        return first_text(req).starts_with("hold") && req.messages.size() == 1
                   ? calls({call("h", "hold", {})})
                   : say("Status: done, told: " + last_text(req));
    });
    const auto said = with_hive(rig, [&rig](std::shared_ptr<Hive> hive) {
        return word_to_one_in_line(std::move(hive), rig);
    });
    INFO(said.at(0));
    // Failure first: "no agent named worker:1; live: main, worker:2".
    CHECK(said.at(0).starts_with("delivered at worker:1's next tool boundary"));
    INFO(said.at(1));
    const bool read = std::ranges::any_of(rig.provider.requests(), [](const auto& r) {
        return first_text(r).starts_with("job") && all_text(r.messages).contains("use b");
    });
    CHECK((read || said.at(1).contains("use b")));
}

namespace {

// One slot, held by one; four more wait for it: two workers, a reader, and a follow-up.
asio::awaitable<void> fill_the_line(std::shared_ptr<Hive> hive, Rig& rig) {
    const auto box = rig.post.join("main");
    (void)co_await task(hive, {{"prompt", "began"}, {"files_owned", {"o/**"}}});
    (void)co_await task(hive,
                        {{"prompt", "hold"}, {"files_owned", {"h/**"}}, {"background", true}});
    (void)co_await wait_until([&] { return rig.arrived.load() == 1; });
    const auto order = [](std::shared_ptr<Hive> to,
                          boost::json::object args) -> asio::awaitable<void> {
        args["background"] = true;
        (void)co_await task(to, std::move(args));
    };
    co_await order(hive, {{"prompt", "first"}, {"files_owned", {"a/**"}}});
    co_await order(hive, {{"prompt", "second"}, {"files_owned", {"b/**"}}});
    co_await order(hive, {{"prompt", "stopped"}, {"files_owned", {"c/**"}}});
    co_await order(hive, {{"prompt", "reader"}, {"role", "explore"}});
    co_await order(hive, {{"id", "worker:o"}, {"prompt", "follow-up"}});
    co_await order(hive, {{"prompt", "third"}, {"files_owned", {"d/**"}}});
    (void)co_await task(hive, {{"id", "worker:c"}, {"stop", true}});
    rig.release = true;
    (void)co_await wait_until([&box] { return box->expected() == 0; });
}

} // namespace

TEST_CASE("hive: of those that wait, a slice under way goes first, then readers, then main's order",
          "[agent][hive][concurrency]") {
    Rig rig;
    rig.width = 1;
    std::vector<std::string> ran; // one at a time
    rig.provider.respond([&ran](const auto& req) -> FakeProvider::Reply {
        ran.push_back(last_text(req));
        return ran.back() == "hold" ? calls({call("h", "hold", {})}) : say("Status: done");
    });
    (void)with_hive(rig, [&rig](std::shared_ptr<Hive> hive) {
        return [](std::shared_ptr<Hive> h, Rig& r) -> asio::awaitable<int> {
            co_await fill_the_line(std::move(h), r);
            co_return 0;
        }(std::move(hive), rig);
    });
    // Failure first: as they came, so the follow-up and the reader waited for every worker.
    CHECK(ran == std::vector<std::string>{
                     "began", "hold", "held\n", "follow-up", "reader", "first", "second", "third"});
}

TEST_CASE("hive: new work for a cheap worker is no failed check, and brings no dearer model",
          "[agent][hive][staff]") {
    Rig rig;
    rig.staff.main_is("main-m");
    rig.staff.offer({.main = Pick{.ref = "main-m", .family = "main", .score = {}, .price = 1},
                     .plan = "smart-m",
                     .worker = "cheap-m",
                     .explore = "cheap-m",
                     .compact = "cheap-m",
                     .judges = {},
                     .choices = {}});
    rig.staff.run_on(rig.staff.base());
    std::string status = "Status: done";
    rig.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        if (first_text(req).starts_with("review")) {
            return say("Status: done\nFindings:   src/a.cpp:3: it leaks");
        }
        if (last_text(req) == "dies") {
            return std::unexpected(fake_error(400, "no"));
        }
        return say(last_text(req) == "no key" ? "Status:     blocked (needs one)" : status);
    });
    const auto main_ran = [&rig] {
        rig.commands.record(CommandRecord{.agent = "main", .command = "make test", .exit_code = 0});
        // No check: it found nothing.
        rig.commands.record(
            CommandRecord{.agent = "main", .command = "grep -rn old src", .exit_code = 1});
    };
    const auto models = with_hive(rig, [&](std::shared_ptr<Hive> hive) {
        return [](std::shared_ptr<Hive> h,
                  Rig& r,
                  const auto& ran,
                  std::string& says) -> asio::awaitable<std::vector<std::string>> {
            const auto next = [](std::shared_ptr<Hive> to,
                                 std::string prompt) -> asio::awaitable<void> {
                (void)co_await task(to, {{"id", "worker:src"}, {"prompt", std::move(prompt)}});
            };
            (void)co_await task(h, {{"prompt", "slice 1"}, {"files_owned", {"src/**"}}});
            // Failure first: the third of these ran on the planner's model, 40 times as dear, and
            // the user was told of two failed checks.
            for (const auto* prompt :
                 {"slice 2", "slice 3", "dies", "slice 4", "no key", "slice 5"}) {
                ran();
                co_await next(h, prompt);
            }
            says = "Status:     partial (half done)";
            co_await next(h, "slice 6");
            says = "Status: done";
            co_await next(h, "the red one"); // a first failure: it said so itself
            (void)co_await task(h, {{"role", "review"}, {"prompt", "review src"}});
            co_await next(h, "it leaks"); // the second: a reviewer did
            std::vector<std::string> out;
            for (const auto& asked : r.provider.requests()) {
                out.push_back(asked.model);
            }
            co_return out;
        }(std::move(hive), rig, main_ran, status);
    });
    REQUIRE(models.size() >= 11);
    CHECK(std::ranges::count(models, "smart-m") == 1);
    CHECK(models.back() == "smart-m");
    REQUIRE(rig.observer.notices.size() >= 1);
    CHECK(rig.observer.notices.back() ==
          "worker:src failed its check 2 times on cheap-m: smart-m takes over");
}

TEST_CASE(
    "hive: a worker whose slice turned main's own check red twice goes to the planner's model",
    "[agent][hive][staff]") {
    Rig rig;
    rig.staff.main_is("main-m");
    rig.staff.offer({.main = Pick{.ref = "main-m", .family = "main", .score = {}, .price = 1},
                     .plan = "smart-m",
                     .worker = "cheap-m",
                     .explore = "cheap-m",
                     .compact = "cheap-m",
                     .judges = {},
                     .choices = {}});
    rig.staff.run_on(rig.staff.base());
    rig.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    (void)with_hive(rig, [&rig](std::shared_ptr<Hive> hive) {
        return [](std::shared_ptr<Hive> h, Rig& r) -> asio::awaitable<int> {
            (void)co_await task(h, {{"prompt", "x"}, {"files_owned", {"src/**"}}});
            for (int i = 0; i < 2; ++i) {
                r.commands.record(CommandRecord{.agent = "main",
                                                .command = "make test",
                                                .exit_code = 1,
                                                .output = "src/a.cpp:3: error: no"});
                (void)co_await task(h, {{"id", "worker:src"}, {"prompt", "still red"}});
            }
            co_return 0;
        }(std::move(hive), rig);
    });
    const auto asked = rig.provider.requests();
    REQUIRE(asked.size() == 3);
    CHECK(asked[1].model == "cheap-m");
    CHECK(asked[2].model == "smart-m");
}

TEST_CASE("hive: a worker answers for its own files, not for what another broke",
          "[agent][hive][staff]") {
    Rig rig;
    rig.staff.main_is("main-m");
    rig.staff.offer({.main = Pick{.ref = "main-m", .family = "main", .score = {}, .price = 1},
                     .plan = "smart-m",
                     .worker = "cheap-m",
                     .explore = "cheap-m",
                     .compact = "cheap-m",
                     .judges = {},
                     .choices = {}});
    rig.staff.run_on(rig.staff.base());
    std::string found;
    std::vector<std::string> ran; // worker:a's model, slice by slice
    rig.provider.respond([&](const auto& req) -> FakeProvider::Reply {
        if (first_text(req).starts_with("review")) {
            return say("Status:     done\nFindings:   " + found + "\nNot done:   none");
        }
        ran.push_back(req.model);
        return say("Status:     done");
    });
    (void)with_hive(rig, [&](std::shared_ptr<Hive> hive) {
        return [](std::shared_ptr<Hive> h, Rig& r, std::string& finding) -> asio::awaitable<int> {
            (void)co_await task(h, {{"prompt", "slice 1"}, {"files_owned", {"a/**"}}});
            const auto red = [](Rig& on, std::string output) {
                on.commands.record(CommandRecord{.agent = "main",
                                                 .command = "make test",
                                                 .exit_code = 2,
                                                 .output = std::move(output)});
            };
            // Failure first: two of these, and the best cheap worker went to the dearest model.
            for (const auto* other : {"b/x.py:3: it leaks", "None", "none", "None of note"}) {
                finding = other;
                (void)co_await task(h, {{"role", "review"}, {"prompt", "review b"}});
                red(r, "b/x.py:3: error: no");
                (void)co_await task(h, {{"id", "worker:a"}, {"prompt", "new work"}});
            }
            finding = "a/x.py:7: it leaks";
            (void)co_await task(h, {{"role", "review"}, {"prompt", "review a"}});
            (void)co_await task(h, {{"id", "worker:a"}, {"prompt", "it leaks"}});
            red(r, "FAILED (" + (r.dir.path() / "a/x.py").string() + ":7): no");
            (void)co_await task(h, {{"id", "worker:a"}, {"prompt", "still red"}});
            co_return 0;
        }(std::move(hive), rig, found);
    });
    CHECK(ran == std::vector<std::string>{
                     "cheap-m", "cheap-m", "cheap-m", "cheap-m", "cheap-m", "cheap-m", "smart-m"});
}

// ---- one big ask -------------------------------------------------------------------------------

namespace {

// Opened once; a tool that waits for it gives up after 10 s, so a miss fails and never hangs.
class Latch {
public:
    void open() {
        {
            const std::scoped_lock lock(mu_);
            open_ = true;
        }
        cv_.notify_all();
    }

    bool wait() {
        std::unique_lock lock(mu_);
        return cv_.wait_for(lock, 10s, [this] { return open_; });
    }

private:
    std::mutex mu_;
    std::condition_variable cv_;
    bool open_ = false;
};

lol::provider::ToolCall order(std::string id, std::string_view task, std::string_view files) {
    return call(
        std::move(id),
        "task",
        {{"prompt", std::format("TASK={}", task)}, {"files_owned", boost::json::array{files}}});
}

// A run of main with the `task` tool, on eight threads, as `model` plays it. `types`: the user at
// the keyboard, on a thread of its own that ends before the agent does, as the session sees to it.
struct Played {
    TurnEnd end;
    std::string read; // its whole history
    std::vector<Mail> unread;
    bool all_stopped = false; // by the end of the run, before the hive is shut down
};

Played play_main(Rig& rig, Model& model, std::function<void(Agent&)> types = {}) {
    return run_async(
        [&](auto ex) {
            return [](auto ex2,
                      Rig& field,
                      Model& plays,
                      std::function<void(Agent&)> user) -> asio::awaitable<Played> {
                auto hive = field.make(ex2);
                const auto box = field.post.join("main");
                ToolSet tools(field.tools, {hive->task_tool()});
                AgentSpec spec;
                spec.name = "main";
                spec.models = {"main-m"};
                spec.system = "system";
                Agent main_agent(ex2,
                                 spec,
                                 Services{plays,
                                          tools,
                                          field.observer,
                                          field.dir.path(),
                                          field.dir.path() / "tmp/lol",
                                          box,
                                          nullptr,
                                          nullptr,
                                          nullptr});
                main_agent.on_cancel([hive] { hive->cancel_all(); }); // as the app wires an Esc
                const std::jthread keyboard([&main_agent, &user] {
                    if (user) {
                        user(main_agent);
                    }
                });
                Played out;
                out.end = co_await main_agent.run("one big ask");
                out.read = all_text(main_agent.history());
                out.unread = box->drain();
                out.all_stopped = co_await wait_until([&hive] { return hive->running() == 0; });
                co_await hive->shutdown();
                co_return out;
            }(ex, rig, model, std::move(types));
        },
        8);
}

// Four workers: `early` ends at once, `dying` loses its model after an edit, `greedy` runs a
// command that changes a file of `long`'s, which works on until main has all three reports. Main
// answers each report with the next order, as its scripted model plays it.
struct BigAsk {
    Rig rig;
    FakeProvider main_model;
    Latch long_in;      // the last of the four is at work: until then nobody dies
    Latch orders_given; // main gave the next slice, and the dead one's to another
    Latch greedy_in;    // main has its report
    std::set<std::string> handled;

    BigAsk() {
        rig.width = 8;
        rig.tools.add("edit", [this](const auto& c, const auto& ctx) {
            const std::string rel(c.args.at("path").as_string());
            const auto path = ctx.cwd / rel;
            if (!long_in.wait()) {
                return lol::provider::ToolResult{c.id, "the four never were at work", true};
            }
            if (auto allowed = rig.ownership.authorize(ctx.agent, path); !allowed) {
                return lol::provider::ToolResult{c.id, allowed.error(), true};
            }
            fs::create_directories(path.parent_path());
            std::ofstream(path) << "half\n";
            rig.ownership.landed(ctx.agent, path, entry_fingerprint(path));
            rig.shell.dirty("?? " + rel);
            return ok(c, "ok: 1 edits");
        });
        rig.tools.add("bash", [this](const auto& c, const auto&) {
            const bool in_time = orders_given.wait();
            rig.shell.dirty(" M long/x.cpp");
            return ok(c, in_time ? "exit=0 (1 ms)" : "exit=1 (1 ms)\nmain gave no order");
        });
        rig.tools.add("hold", [this](const auto& c, const auto&) {
            long_in.open();
            return ok(c, greedy_in.wait() ? "held" : "main never had greedy's report");
        });
        rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
            const auto what = first_text(req);
            const bool begins = req.messages.size() == 1;
            if (what.contains("TASK=dying")) {
                if (begins) {
                    return calls({call("e", "edit", {{"path", "dying/half.cpp"}})});
                }
                return std::unexpected(fake_error(400, "the model is gone"));
            }
            if (begins && what.contains("TASK=greedy")) {
                return calls({call("b", "bash", {{"command", "make fmt"}})});
            }
            if (begins && what.contains("TASK=long")) {
                return calls({call("h", "hold", {})});
            }
            return say("Status: done");
        });
        main_model.respond([this](const auto& req) { return orders(all_text(req.messages)); });
    }

    // Main's next reply to all it has read so far.
    FakeProvider::Reply orders(const std::string& read) {
        if (handled.insert("ask").second) {
            return calls({order("1", "early", "early/**"),
                          order("2", "dying", "dying/**"),
                          order("3", "greedy", "greedy/**"),
                          order("4", "long", "long/**")});
        }
        std::vector<lol::provider::ToolCall> next;
        if (read.contains("agent worker:early · ") && handled.insert("early").second) {
            next.push_back(order("5", "next", "early/**"));
        }
        if (read.contains("agent worker:dying · ") && handled.insert("dying").second) {
            next.push_back(order("6", "again", "dying/**"));
        }
        if (handled.contains("early") && handled.contains("dying")) {
            orders_given.open();
        }
        if (read.contains("agent worker:greedy · ")) {
            greedy_in.open();
        }
        return next.empty() ? FakeProvider::Reply(say("waiting")) : calls(std::move(next));
    }

    // What main read by the end of its run.
    std::string run() {
        const auto played = play_main(rig, main_model);
        CHECK(played.end.status == TurnEnd::Status::end_turn);
        return all_text(main_model.requests().back().messages);
    }
};

} // namespace

TEST_CASE("hive: main uses each report as it lands: one early, one dead, one over its files",
          "[agent][hive][concurrency]") {
    BigAsk ask;
    const auto read = ask.run();
    INFO(read);
    // The early one's report came with the others still out, and the next slice went out on its
    // files at once: beside them, not in front of main.
    CHECK(read.contains("started agent worker:early:1 in the background"));
    // The dead one: what it left, and its files free for another, though it held them.
    CHECK(read.contains("stopped early (still at work: "));
    CHECK(read.contains("failed: "));
    CHECK(read.contains("lol: it left changes, maybe half done, in dying/half.cpp; its files are "
                        "free again. task {id: \"worker:dying\", prompt} goes on with all it "
                        "knows, or give the slice to another"));
    CHECK(read.contains("started agent worker:dying:1 in the background"));
    // The one over its files: named to main, and to the agent whose file it was, while that one
    // was still at work. Only the one that ran a command is blamed.
    const std::string blamed = "long/x.cpp (in worker:long's set)";
    REQUIRE(read.contains("files changed outside worker:greedy's set"));
    CHECK(read.contains(blamed));
    CHECK(read.find(blamed) == read.rfind(blamed));
    CHECK_FALSE(read.contains("main gave no order"));
    bool told = false;
    for (const auto& r : ask.rig.provider.requests()) {
        told = told || (first_text(r).contains("TASK=long") &&
                        all_text(r.messages)
                            .contains("a command changed files in your set while worker:greedy "
                                      "ran: long/x.cpp. If it was none of yours, read them again"));
    }
    CHECK(told);
    CHECK_FALSE(read.contains("main never had greedy's report"));
}

namespace {

// Has main written `text` to someone yet? Waited for in a tool, up to 10 s.
bool written(const RecordingObserver& observer, std::string_view text) {
    for (int i = 0; i < 2000; ++i) {
        for (const auto& e : observer.events()) {
            if (e.starts_with("✉ main → ") && e.ends_with(text)) {
                return true;
            }
        }
        std::this_thread::sleep_for(5ms);
    }
    return false;
}

struct Nagged {
    std::vector<std::string> answers;
    std::size_t unread = 0; // main's mail when it had the third answer
};

// Main writes three times to a worker that says nothing: the first two while it still waits for
// the only slot, which another worker holds, the third once it is at work. Each worker's command
// goes on until the message it waits for is out. `read`: main has read the holder's report by then.
asio::awaitable<Nagged> nag(std::shared_ptr<Hive> hive, Rig& rig, bool read) {
    const auto box = rig.post.join("main");
    (void)co_await task(hive, {{"prompt", "holder"}, {"background", true}}, "h");
    (void)co_await task(hive, {{"prompt", "silent"}, {"background", true}}, "s");
    Nagged out;
    for (const auto* text : {"first", "second"}) {
        const auto told = co_await task(hive, {{"id", "worker:2"}, {"prompt", text}}, text);
        out.answers.push_back(told.result.content);
    }
    asio::steady_timer timer(co_await asio::this_coro::executor);
    // It is at work, and the holder's report, the one other mail, is in.
    for (int i = 0; i < 2000 && (rig.arrived.load() == 0 || box->empty()); ++i) {
        timer.expires_after(5ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    if (read) {
        (void)box->drain();
    }
    const auto told = co_await task(hive, {{"id", "worker:2"}, {"prompt", "third"}}, "third");
    out.answers.push_back(told.result.content);
    out.unread = box->count();
    co_return out;
}

} // namespace

TEST_CASE("hive: main's third message to a silent worker is answered when there is news",
          "[agent][hive][concurrency]") {
    const bool read = GENERATE(true, false);
    Rig rig;
    rig.width = 1;
    rig.tools.add("work", [&rig](const auto& c, const auto& ctx) {
        const bool holds = ctx.agent == "worker:1";
        rig.arrived += holds ? 0 : 1;
        return ok(c, written(rig.observer, holds ? "second" : "third") ? "worked" : "no word");
    });
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        if (req.messages.size() == 1) {
            return calls({call("w", "work", {})});
        }
        return say("Status: done");
    });
    const auto out =
        with_hive(rig, [&](std::shared_ptr<Hive> hive) { return nag(std::move(hive), rig, read); });
    REQUIRE(out.answers.size() == 3);
    for (const auto& answer : out.answers) {
        CHECK(answer.starts_with("delivered at worker:2's next tool boundary"));
        // Failure first: one with no slot yet was "at one step" since the machine started.
        CHECK_FALSE(answer.contains("at one step"));
    }
    CHECK_FALSE(out.answers[1].contains("waited for news"));
    // Failure first: each answer came at once, and main asked again, eight times in one run; then
    // what main wrote before the run began was not counted.
    CHECK(out.answers[2].contains("this answer waited for news") == read);
    if (read) {
        CHECK(out.unread == 1); // its report
    } // else a report main had not read yet was news enough: no wait for another
}

namespace {

struct Stopped {
    bool files_free = false;
    std::string report;   // while the slot was still taken
    std::string followed; // what the follow-up after it read
};

// Two workers and one slot: the second gets mail, then is stopped, while it waits for the slot.
asio::awaitable<Stopped> stop_the_queued(std::shared_ptr<Hive> hive, Rig& rig, Latch& go_on) {
    const auto box = rig.post.join("main");
    (void)co_await task(hive, {{"prompt", "holder"}, {"background", true}}, "h");
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (int i = 0; i < 2000 && rig.arrived.load() == 0; ++i) {
        timer.expires_after(5ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    (void)co_await task(
        hive, {{"prompt", "x"}, {"files_owned", {"b/**"}}, {"background", true}}, "q");
    (void)co_await task(hive, {{"id", "worker:b"}, {"prompt", "use the pool"}}, "m");
    (void)co_await task(hive, {{"id", "worker:b"}, {"stop", true}}, "s");
    Stopped out;
    out.files_free = rig.ownership.claim("another", {"b/**"}).has_value();
    rig.ownership.release("another");
    for (int i = 0; i < 1000 && out.report.empty(); ++i) {
        for (const auto& mail : box->drain()) {
            out.report = mail.text;
        }
        timer.expires_after(5ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    go_on.open();
    (void)co_await next_mail(box); // the holder's
    (void)co_await task(
        hive, {{"id", "worker:b"}, {"prompt", "start over"}, {"background", true}}, "f");
    (void)co_await next_mail(box);
    out.followed = all_text(rig.provider.requests().back().messages);
    co_return out;
}

} // namespace

TEST_CASE("hive: an agent stopped while it waits for a slot ends at once, with its unread mail",
          "[agent][hive][concurrency]") {
    Rig rig;
    rig.width = 1;
    Latch go_on;
    rig.tools.add("work", [&](const auto& c, const auto&) {
        ++rig.arrived;
        return ok(c, go_on.wait() ? "worked" : "nobody let it go on");
    });
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        return req.messages.size() == 1 ? FakeProvider::Reply(calls({call("w", "work", {})}))
                                        : FakeProvider::Reply(say("Status: done"));
    });
    const auto out = with_hive(rig, [&](std::shared_ptr<Hive> hive) {
        return stop_the_queued(std::move(hive), rig, go_on);
    });
    // Failure first: all of it waited until the one at work ended, however long it hung.
    CHECK(out.files_free);
    INFO(out.report);
    CHECK(out.report.contains("agent worker:b cancelled before it started"));
    CHECK(out.report.contains("lol: mail worker:b never read:\n- from main: use the pool"));
    INFO(out.followed);
    CHECK(out.followed.contains("start over"));
    CHECK_FALSE(out.followed.contains("use the pool")); // told once, not again as news
}

namespace {

// One slot: `worker:one` stands in line for it once. Then main calls it again, and an Esc comes
// before that run begins.
asio::awaitable<std::vector<std::string>> esc_on_the_second_call(std::shared_ptr<Hive> hive,
                                                                 Rig& rig) {
    const auto box = rig.post.join("main");
    (void)co_await task(hive, {{"prompt", "hang"}, {"background", true}}, "h");
    (void)co_await wait_until([&rig] { return rig.provider.requests().size() == 1; });
    (void)co_await task(hive, {{"prompt", "land"}, {"worktree", "one"}, {"background", true}}, "l");
    (void)co_await task(hive, {{"id", "worker:1"}, {"stop", true}}, "s");
    std::vector<std::string> said;
    said.push_back(co_await next_mail(box, "agent worker:one"));
    rig.worktrees.on_open = [hive = hive.get()] { hive->cancel_all(); };
    for (const auto* prompt : {"again", "and again"}) {
        auto got = co_await task(hive, {{"id", "worker:one"}, {"prompt", prompt}}, prompt);
        said.push_back(std::move(got.result.content));
    }
    co_return said;
}

} // namespace

TEST_CASE("hive: an Esc on a worker that once stood in line reaches nothing of that wait",
          "[agent][hive][concurrency]") {
    Rig rig;
    rig.width = 1;
    rig.shell.heads[rig.dir.path() / ".claude/worktrees/one"] = std::string(40, 'c');
    rig.provider.push_hang();
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        // Landed, its worktree is let go: the next call opens it anew, a moment for the Esc.
        return last_text(req) == "land"
                   ? FakeProvider::Reply(calls({call("p", "pr_write", {{"number", 7}})}))
                   : FakeProvider::Reply(say("Status: done"));
    });
    // Failure first, for a sanitizer or valgrind: the slot kept the handler of the wait that was
    // over, and the Esc called it on a channel that was gone. One thread: no race is needed.
    const auto said = with_hive(
        rig,
        [&rig](std::shared_ptr<Hive> hive) { return esc_on_the_second_call(std::move(hive), rig); },
        1);
    REQUIRE(said.size() == 3);
    INFO(said[0]);
    CHECK(said[0].contains("PR #7 merged")); // it did stand in line, and got its turn
    INFO(said[1]);
    CHECK(said[1].contains("cancelled before it started"));
    INFO(said[2]);
    CHECK(said[2].contains("Status: done"));
}

namespace {

// A background worker has ended, but its report waits for the history of another to be saved: what
// `task` answers main meanwhile.
asio::awaitable<std::string> task_before_the_report(std::shared_ptr<Hive> hive,
                                                    Rig& rig,
                                                    asio::thread_pool& pool,
                                                    std::shared_ptr<std::promise<void>> held) {
    for (int i = 0; i < 4; ++i) { // as many as stay in memory
        (void)co_await task(hive, {{"prompt", std::format("job {}", i)}});
    }
    auto gate = held->get_future().share();
    asio::post(pool, [gate] { gate.wait(); });
    (void)co_await task(hive, {{"prompt", "last"}, {"background", true}}, "b");
    // It has run, and rests.
    (void)co_await wait_until(
        [&] { return rig.provider.requests().size() == 5 && hive->running() == 0; });
    auto out = co_await task(hive, {{"prompt", "next"}, {"role", "advisor"}}, "n");
    held->set_value();
    co_return out.result.content;
}

} // namespace

TEST_CASE("hive: main is not held by a new agent while a report is still on its way",
          "[agent][hive][concurrency]") {
    Rig rig;
    asio::thread_pool pool{1};
    auto held = std::make_shared<std::promise<void>>();
    rig.blocking = pool.get_executor();
    rig.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    const auto out = with_hive(rig, [&](std::shared_ptr<Hive> hive) {
        return task_before_the_report(std::move(hive), rig, pool, held);
    });
    pool.join();
    CHECK(out.starts_with("started agent "));
}

namespace {

// A worker whose reply never ends: main hears of it, stops it, and has its report.
asio::awaitable<std::vector<std::string>>
stop_the_stuck(std::shared_ptr<Hive> hive, Rig& rig, bool background) {
    const auto box = rig.post.join("main");
    const auto sent = co_await task(
        hive, {{"prompt", "x"}, {"files_owned", {"a/**"}}, {"background", background}});
    CHECK(sent.result.content.starts_with("started agent worker:a in the background"));
    std::vector<std::string> out;
    out.push_back(co_await next_mail(box));
    const auto stopped = co_await task(hive, {{"id", "worker:a"}, {"stop", true}}, "s");
    out.push_back(stopped.result.content);
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (int i = 0; i < 2000 && box->expected() > 0; ++i) { // it may be told of once more first
        timer.expires_after(5ms);
        co_await timer.async_wait(asio::use_awaitable);
    }
    std::string last;
    for (const auto& mail : box->drain()) {
        last = mail.text;
    }
    out.push_back(std::move(last));
    const auto again = co_await task(hive, {{"id", "worker:a"}, {"stop", true}}, "s2");
    out.push_back(again.result.content);
    const auto whom = co_await task(hive, {{"stop", true}}, "s3");
    out.push_back(whom.result.content);
    co_return out;
}

} // namespace

TEST_CASE("hive: main hears of an agent stuck at one step, and can stop it",
          "[agent][hive][concurrency]") {
    // Failure first: main could only write to it, and a run waited for it without end; then the
    // call it was told to make was refused for want of a prompt, and the agent went on. A lone one
    // in the foreground held main for as long as it hung, and nobody was told.
    const bool background = GENERATE(true, false);
    Rig rig;
    rig.long_step = 30ms;
    rig.provider.push_hang();
    const auto out = with_hive(rig, [&](std::shared_ptr<Hive> hive) {
        return stop_the_stuck(std::move(hive), rig, background);
    });
    REQUIRE(out.size() == 5);
    CHECK(out[0].starts_with("worker:a is at one step (a reply or a command) for "));
    CHECK(out[0].contains("task {id: \"worker:a\", stop: true} ends it"));
    CHECK(out[1].starts_with("stopping worker:a; its report says what it left"));
    CHECK(out[2].starts_with("stopped early (nobody else at work):\nagent worker:a · "));
    CHECK(out[2].contains("cancelled before it finished"));
    CHECK(out[3] == "worker:a is not running: nothing to stop");
    CHECK(out[4] == "task {stop: true} needs the id of the agent to end, or \"all\"");
    CHECK(rig.ownership.claim("another", {"a/**"}).has_value()); // its files are free
}

TEST_CASE("hive: a task with neither a prompt nor a stop is asked for its prompt",
          "[agent][hive]") {
    Rig rig;
    const auto [bare, wrong] = with_hive(
        rig,
        [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::pair<CallOutcome, CallOutcome>> {
            auto first = co_await task(hive, {{"role", "worker"}, {"stop", false}});
            // A bad field beside a good prompt: the call offered instead still has the prompt.
            auto second = co_await task(hive, {{"prompt", "fix it"}, {"thinking", "max"}}, "t2");
            co_return std::pair{std::move(first), std::move(second)};
        });
    CHECK(bare.result.is_error);
    CHECK(bare.result.content == "task needs a prompt: the brief for the agent");
    INFO(wrong.result.content);
    CHECK(wrong.result.is_error);
    CHECK(wrong.result.content.contains("thinking must be one of"));
    CHECK(wrong.result.content.contains(R"(Try: task {"prompt":"fix it"})"));
    CHECK(rig.provider.requests().empty());
}

namespace {

// A worktree worker lands its PR, then gets a follow-up.
asio::awaitable<std::pair<bool, std::string>> land_then_follow(std::shared_ptr<Hive> hive,
                                                               Rig& rig) {
    (void)co_await task(hive, {{"prompt", "TASK=land"}, {"worktree", "one"}});
    const bool let_go = rig.worktrees.holds.at("one").expired();
    auto more = co_await task(hive, {{"id", "worker:one"}, {"prompt", "one more thing"}}, "t2");
    co_return std::pair{let_go, more.result.content};
}

} // namespace

TEST_CASE("hive: a worktree is let go once its PR landed, and opened again for a follow-up",
          "[agent][hive]") {
    Rig rig;
    const auto tree = rig.dir.path() / ".claude/worktrees/one";
    rig.shell.heads[tree] = std::string(40, 'c');
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        return req.messages.size() == 1
                   ? FakeProvider::Reply(calls({call("p", "pr_write", {{"number", 12}})}))
                   : FakeProvider::Reply(say("Status: done"));
    });
    // Failure first: a run of many PRs kept every one's build dir from being pruned to its end.
    const auto [let_go, more] = with_hive(
        rig, [&rig](std::shared_ptr<Hive> hive) { return land_then_follow(std::move(hive), rig); });
    CHECK(let_go);
    INFO(more);
    CHECK(rig.worktrees.opened == std::vector<std::string>{"one", "one"});
    CHECK(all_text(rig.provider.requests().back().messages)
              .contains("lol: your PR landed, so your worktree was let go; it is open again on "
                        "lol/one, maybe a fresh branch: look at it first.\n\none more thing"));
}

TEST_CASE("hive: a PR whose head the forge moved is still the one of the worker that opened it",
          "[agent][hive]") {
    Rig rig;
    rig.shell.heads[rig.dir.path() / ".claude/worktrees/one"] = std::string(40, 'c');
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        return req.messages.size() == 1
                   ? FakeProvider::Reply(
                         calls({call("p", "pr_write", {{"number", 12}, {"moved", true}})}))
                   : FakeProvider::Reply(say("Status: done\nChanged: auth"));
    });

    struct Said {
        std::string first;
        std::string second;
        bool let_go = false;
    };

    const auto said = with_hive(rig, [&rig](std::shared_ptr<Hive> hive) {
        return [](std::shared_ptr<Hive> h, Rig& r) -> asio::awaitable<Said> {
            Said out;
            auto got = co_await task(h, {{"prompt", "land"}, {"worktree", "one"}});
            out.first = got.result.content;
            out.let_go = r.worktrees.holds.at("one").expired();
            got = co_await task(h, {{"id", "worker:one"}, {"prompt", "and more"}}, "t2");
            out.second = got.result.content;
            co_return out;
        }(std::move(hive), rig);
    });
    // Failure first: main read of no PR, and the worktree was held to the end of the run.
    INFO(said.first);
    CHECK(said.first.contains("PR #12 merged base=main head=ffffffffffff"));
    CHECK(said.first.contains("Changed: auth")); // whole: work may be in no PR yet
    CHECK(said.let_go);
    INFO(said.second);
    CHECK_FALSE(said.second.contains("PR #12")); // told once: what came after is not in it
}

TEST_CASE("hive: a worker has no part in what a namesake landed before it", "[agent][hive]") {
    // As after a resume: the ledger is the run's, the workers are new.
    Rig rig;
    rig.shell.heads[rig.dir.path() / ".claude/worktrees/one"] = std::string(40, 'c');
    const auto of_the_old_one = [&rig](int number, std::string state) {
        rig.ledger.upsert(PrEntry{.number = number,
                                  .base = "main",
                                  .head_sha = "ffffffffffff",
                                  .state = std::move(state),
                                  .by = "worker:one"});
    };
    of_the_old_one(12, "merged");
    of_the_old_one(9, "open");
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        return last_text(req) == "land 9"
                   ? FakeProvider::Reply(
                         calls({call("p", "pr_write", {{"number", 9}, {"moved", true}})}))
                   : FakeProvider::Reply(say("Status: done\nChanged: auth"));
    });

    struct Said {
        std::string first;
        std::string second;
        bool let_go = false;
    };

    const auto said = with_hive(rig, [&rig](std::shared_ptr<Hive> hive) {
        return [](std::shared_ptr<Hive> h, Rig& r) -> asio::awaitable<Said> {
            Said out;
            auto got = co_await task(h, {{"prompt", "look"}, {"worktree", "one"}});
            out.first = got.result.content;
            out.let_go = r.worktrees.holds.at("one").expired();
            got = co_await task(h, {{"id", "worker:one"}, {"prompt", "land 9"}}, "t2");
            out.second = got.result.content;
            co_return out;
        }(std::move(hive), rig);
    });
    // Failure first: its first report was "PR #12 merged", and its worktree was let go at work.
    INFO(said.first);
    CHECK_FALSE(said.first.contains("PR #12"));
    CHECK(said.first.contains("PR #9 open")); // its branch's, for main to know
    CHECK_FALSE(said.let_go);
    INFO(said.second);
    CHECK(said.second.contains("PR #9 merged")); // whatever landed before it has a higher number
    CHECK_FALSE(said.second.contains("PR #12"));
}

TEST_CASE("hive: a report in the shape workers are shown is one line per PR, too",
          "[agent][hive]") {
    Rig rig;
    rig.shell.heads[rig.dir.path() / ".claude/worktrees/one"] = std::string(40, 'c');
    rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        return req.messages.size() == 1
                   ? FakeProvider::Reply(calls({call("p", "pr_write", {{"number", 12}})}))
                   : FakeProvider::Reply(say("Status:     done\nChanged:    a long story"));
    });
    const auto out = with_hive(rig, [](std::shared_ptr<Hive> hive) -> asio::awaitable<std::string> {
        co_return (co_await task(hive, {{"prompt", "land"}, {"worktree", "one"}})).result.content;
    });
    // Failure first: only `Status: done` with one space was known, and main paid for the story.
    INFO(out);
    CHECK(out.contains("PR #12 merged base=main head=cccccccccccc"));
    CHECK(out.contains("Status:     done"));
    CHECK_FALSE(out.contains("a long story"));
}

TEST_CASE("hive: a key in a worktree's name is refused before the branch exists", "[agent][hive]") {
    Rig rig;
    const lol::config::Scrubber known{std::vector<std::string>{"k3y-of-mine"}};
    rig.scrubber = [&known] { return &known; };
    const auto out = with_hive(rig, [](std::shared_ptr<Hive> hive) -> asio::awaitable<CallOutcome> {
        co_return co_await task(hive, {{"prompt", "x"}, {"worktree", "try-k3y-of-mine"}});
    });
    CHECK(out.result.is_error);
    CHECK(out.result.content.contains("the worktree name holds a key"));
    CHECK_FALSE(out.result.content.contains("k3y-of-mine"));
    CHECK(rig.worktrees.opened.empty());
}

namespace {

std::size_t times(std::string_view text, std::string_view what) {
    std::size_t n = 0;
    for (auto at = text.find(what); at != text.npos; at = text.find(what, at + what.size())) {
        ++n;
    }
    return n;
}

// Main sends one worker and nothing else. `typed` is a line of the user's that main has not read
// when its model is asked: it answers and ends its turn.
struct Alone {
    Rig rig;
    FakeProvider main_model;
    Latch answered; // main has read the line

    Alone() {
        main_model.respond([this](const auto& req) -> FakeProvider::Reply {
            if (req.messages.size() == 1) {
                return calls({order("1", "alone", "a/**")});
            }
            if (last_text(req).contains("use the pool")) {
                answered.open();
            }
            return say("heard");
        });
    }

    void type() { std::ignore = rig.post.send("user", "main", "use the pool"); }
};

} // namespace

TEST_CASE("hive: a line typed while main runs one agent alone reaches main at once",
          "[agent][hive][concurrency]") {
    Alone alone;
    alone.rig.tools.add("work", [&alone](const auto& c, const auto&) {
        alone.type();
        return ok(c, alone.answered.wait() ? "worked" : "main never heard the line");
    });
    alone.rig.provider.respond([](const auto& req) -> FakeProvider::Reply {
        return req.messages.size() == 1 ? FakeProvider::Reply(calls({call("w", "work", {})}))
                                        : FakeProvider::Reply(say(last_text(req)));
    });
    const auto out = play_main(alone.rig, alone.main_model);
    INFO(out.read);
    CHECK(out.end.status == TurnEnd::Status::end_turn);
    // Failure first: main heard the line only with the report, however long the agent took.
    CHECK_FALSE(out.read.contains("main never heard the line"));
    CHECK(out.read.contains("started agent worker:a in the background"));
    CHECK(times(out.read, "✉ from user: use the pool") == 1);
    CHECK(times(out.read, "agent worker:a · ") == 1); // its report, as mail
    CHECK(out.read.contains("finished (nobody else at work):\nagent worker:a · "));
    CHECK(out.unread.empty());
    CHECK(alone.main_model.requests().size() == 3); // the task, the line, the report
}

TEST_CASE("hive: one agent alone, and nobody types: its report is the call's result",
          "[agent][hive][concurrency]") {
    Alone alone;
    alone.rig.provider.respond([&alone](const auto&) {
        // What the agents say to each other is no reason for a turn of main's.
        std::ignore = alone.rig.post.send("worker:a", "main", "halfway there");
        // Nor is what a `!cmd` of the user printed: it asks for nothing.
        std::ignore =
            alone.rig.post.box("main")->post({.from = "user", .text = "$ ls\na.cpp", .note = true});
        return FakeProvider::Reply(say("Status: done"));
    });
    const auto out = play_main(alone.rig, alone.main_model);
    INFO(out.read);
    CHECK(out.read.contains("Status: done"));
    CHECK_FALSE(out.read.contains("in the background"));
    CHECK_FALSE(alone.rig.observer.saw("✉ worker:a → main: finished"));
    CHECK(out.unread.empty());
    CHECK(alone.main_model.requests().size() == 2);
}

TEST_CASE("hive: a line that comes as a lone agent ends: line and report arrive once each",
          "[agent][hive][concurrency]") {
    Alone alone;
    alone.rig.provider.respond([&alone](const auto&) {
        alone.type(); // its last reply: whichever is first, neither is lost nor told twice
        return FakeProvider::Reply(say("Status: done"));
    });
    const auto out = play_main(alone.rig, alone.main_model);
    INFO(out.read);
    CHECK(out.end.status == TurnEnd::Status::end_turn);
    CHECK(times(out.read, "✉ from user: use the pool") == 1);
    CHECK(times(out.read, "agent worker:a · ") == 1);
    CHECK(out.unread.empty());
}

TEST_CASE("hive: an Esc stops main and its lone agent, before and after a typed line",
          "[agent][hive][concurrency]") {
    const bool typed = GENERATE(false, true);
    Alone alone;
    alone.rig.provider.push_hang();
    if (typed) {
        alone.main_model.push(calls({order("1", "alone", "a/**")}));
        alone.main_model.push_hang();
    }
    const auto out = play_main(alone.rig, alone.main_model, [&](Agent& agent) {
        const auto asked = [](const FakeProvider& model, std::size_t n) {
            for (int i = 0; i < 2000 && model.requests().size() < n; ++i) {
                std::this_thread::sleep_for(5ms);
            }
        };
        asked(alone.rig.provider, 1);
        if (typed) {
            alone.type();
            asked(alone.main_model, 2); // main reads it
        }
        agent.cancel();
    });
    INFO(out.read);
    CHECK(out.end.status == TurnEnd::Status::cancelled);
    CHECK(out.all_stopped);
    // Stopped with the call still waiting, its report is the call's; else it is mail.
    CHECK(times(out.read, "cancelled before it finished") == (typed ? 0 : 1));
    CHECK(out.read.contains("started agent worker:a in the background") == typed);
}

TEST_CASE("hive: a set that others hold a part of is granted, and main and the agent are told",
          "[agent][hive]") {
    Rig rig;
    rig.dir.write("docs/idea/10-ui.md", "");
    REQUIRE(rig.ownership.claim("worker:src/ui", {"docs/idea/10-ui.md"}));
    rig.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    const auto said = with_hive(rig, [&rig](std::shared_ptr<Hive> hive) {
        return in_background(std::move(hive),
                             rig,
                             {Order{{"prompt", "x"}, {"files_owned", {"docs/**"}}},
                              Order{{"prompt", "y"}, {"files_owned", {"docs/idea/10-ui.md"}}}});
    });
    // Failure first: refused, a turn of main's for each glob that only might meet another.
    INFO(said.at(0));
    CHECK(said.at(0).starts_with("started agent worker:docs in the background."));
    CHECK(said.at(0).ends_with("\ndocs/idea/10-ui.md stays with worker:src/ui"));
    CHECK(said.at(1) == "files_owned docs/idea/10-ui.md overlaps docs/idea/10-ui.md held by "
                        "worker:src/ui; two agents never write one file");
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 1);
    CHECK(reqs[0].system.contains("docs/** (but docs/idea/10-ui.md stays with worker:src/ui)"));
}

TEST_CASE("hive: a follow-up is told what others took of its files since", "[agent][hive]") {
    Rig rig;
    rig.provider.respond([&rig](const auto& req) {
        if (req.messages.size() == 3) { // while it goes on
            CHECK_FALSE(rig.ownership.authorize("worker:lib", "lib/a.cpp"));
            CHECK(rig.ownership.authorize("worker:lib", "lib/b.cpp"));
        }
        return FakeProvider::Reply(say("Status: done"));
    });
    const auto said = with_hive(rig, [&rig](std::shared_ptr<Hive> hive) {
        return [](std::shared_ptr<Hive> hv, Rig& r) -> asio::awaitable<std::string> {
            // Named, not braced in the call: GCC 13 crashes on such a list inside a co_await.
            std::vector<Order> first{Order{{"prompt", "x"}, {"files_owned", {"lib/**"}}}};
            std::vector<Order> next{Order{{"id", "worker:lib"}, {"prompt", "more"}}};
            (void)co_await in_background(hv, r, std::move(first));
            (void)r.ownership.claim("worker:other", {"lib/a.cpp"}).value();
            co_return (co_await in_background(hv, r, std::move(next))).at(0);
        }(std::move(hive), rig);
    });
    INFO(said);
    CHECK(said.ends_with("\nlib/a.cpp stays with worker:other"));
    const auto reqs = rig.provider.requests();
    REQUIRE(reqs.size() == 2);
    CHECK(text_of(reqs[1].messages.back())
              .starts_with("lol: lib/a.cpp stays with worker:other: not yours to edit.\n\nmore"));
}

TEST_CASE("hive: globs in a directory that is not there are said, and name no agent",
          "[agent][hive]") {
    Rig rig;
    rig.dir.write("src/app/repl.cpp", "");
    rig.provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    const auto said = with_hive(rig, [&rig](std::shared_ptr<Hive> hive) {
        return in_background(
            std::move(hive),
            rig,
            {Order{{"prompt", "x"},
                   {"files_owned",
                    boost::json::array{"src/commands/**",
                                       "src/app/repl*",
                                       "src/app/new.cpp",
                                       "src/{app,none}/*.hpp",
                                       "src/{no,none}/*.hpp",
                                       "tools/new.cpp",
                                       "**/*.md"}}},
             Order{{"id", "worker:src/app/repl"}, {"prompt", "go on"}}, // once is enough
             Order{{"role", "plan"}, {"prompt", "plan it"}},
             Order{{"prompt", "y"}, {"files_owned", {"src/fresh/**"}}}});
    });
    INFO(said.at(0));
    // Failure first: `worker:src/commands`, after a directory that main made up.
    CHECK(said.at(0).starts_with("started agent worker:src/app/repl in the background."));
    CHECK(said.at(0).ends_with(
        "\nno such path yet: src/commands/**, src/{no,none}/*.hpp, tools/new.cpp"));
    CHECK_FALSE(said.at(1).contains("no such path"));
    CHECK_FALSE(said.at(2).contains("no such path")); // a plan's directory is new by design
    CHECK(said.at(3).starts_with("started agent worker:src/fresh ")); // nothing better to say
}

TEST_CASE("hive: a fault while an agent's work is looked over is its error, not the end of lol",
          "[agent][hive]") {
    const bool background = GENERATE(false, true);
    Rig rig;
    rig.provider.respond([&rig](const auto&) { // from here on: the audit after its last reply
        rig.shell.broken = true;
        return FakeProvider::Reply(say("Status: done"));
    });
    const auto [text, running] = with_hive(rig, [&](std::shared_ptr<Hive> hive) {
        return [](std::shared_ptr<Hive> hv,
                  Rig& r,
                  bool beside) -> asio::awaitable<std::pair<std::string, std::size_t>> {
            const auto box = r.post.join("main");
            const auto out = co_await task(
                hv, {{"prompt", "x"}, {"files_owned", {"a/**"}}, {"background", beside}});
            // Not `beside ? co_await …` in the pair: GCC waits for the mail in both cases.
            auto said = out.result.content;
            if (beside) {
                said = co_await next_mail(box);
            }
            co_return std::pair{std::move(said), hv->running()};
        }(std::move(hive), rig, background);
    });
    CHECK(text.ends_with("agent worker:a failed inside lol: git vanished"));
    CHECK(running == 0);
    CHECK(rig.ownership.claim("another", {"a/**"}).has_value()); // its files are free
}

TEST_CASE("hive: an agent that lol had to stop is no finished one", "[agent][hive]") {
    Rig rig;
    int n = 0;
    rig.provider.respond([&n](const auto&) { // never finds a tool's name
        ++n;
        return FakeProvider::Reply(
            calls({call(std::format("u{}", n), std::format("tool_{}", n), {})}));
    });
    const auto out = with_hive(rig, [](std::shared_ptr<Hive> hive) -> asio::awaitable<CallOutcome> {
        co_return co_await task(hive, {{"prompt", "x"}, {"files_owned", {"a/**"}}});
    });
    INFO(out.result.content);
    // Failure first: main read "finished", and took the slice for done.
    CHECK(out.result.is_error);
    CHECK(out.result.content.contains("stopped: no call ran"));
    CHECK(out.result.content.contains("prompt} goes on with all it knows"));
}
