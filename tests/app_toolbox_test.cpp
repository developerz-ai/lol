// RegistryToolbox: per-agent tool state, the turn that the MCP loop guards key on, and which
// tools may run beside each other.

#include "lol/agent/mailbox.hpp"
#include "lol/agent/ownership.hpp"
#include "lol/agent/toolset.hpp"
#include "lol/app/toolbox.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/mcp/gateway.hpp"
#include "lol/tools/mcp/manager.hpp"

#include "support/app_fakes.hpp"
#include "support/tools_fakes.hpp"
#include "support/tools_mcp_fakes.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/system/system_error.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol;
namespace asio = boost::asio;
namespace json = boost::json;

namespace {

// The gateway tools over one fake server, called the way an agent calls them.
struct Box {
    test::ToolHarness h;
    tools::mcp::Manager mcp{h.io.get_executor(),
                            {.cwd = std::filesystem::current_path(), .stdio = {}},
                            nullptr,
                            nullptr};
    tools::Registry registry;
    tools::LocalExecutor executor{registry};
    app::RegistryToolbox box{registry, executor, h.services, {{}, h.dir.path(), "s"}};

    Box() {
        mcp.reconcile({test::fake_stdio("fake")});
        const auto added = registry.add(tools::mcp::gateway_tool(mcp, tools::Tier::main));
        REQUIRE(added);
    }

    Box(const Box&) = delete;
    Box& operator=(const Box&) = delete;
    Box(Box&&) = delete;
    Box& operator=(Box&&) = delete;

    ~Box() { test::run(h.io, mcp.shutdown()); }

    // The same echo call every time, as `agent`.
    provider::ToolResult echo(std::string_view agent) {
        provider::ToolCall call;
        call.id = "c";
        call.name = "mcp";
        call.args = {
            {"action", "call"}, {"server", "fake"}, {"tool", "echo"}, {"args", {{"text", "a"}}}};
        agent::CallContext ctx;
        ctx.agent = agent;
        ctx.cwd = h.cwd;
        return test::run(h.io, box.call(call, ctx)).result;
    }
};

} // namespace

TEST_CASE("toolbox: a new turn clears the repeat guard of its own agent only",
          "[app][concurrency]") {
    if (test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Box b;
    b.box.begin_turn("main");
    for (int i = 0; i < 4; ++i) {
        const auto r = b.echo("main");
        INFO(r.content);
        REQUIRE_FALSE(r.is_error);
    }
    const auto refused = b.echo("main");
    CHECK(refused.is_error);
    CHECK(refused.content.contains("already ran 4 times this turn"));

    // A subagent's turn is its own: main stays refused, the subagent starts at zero.
    b.box.begin_turn("explore:auth");
    CHECK_FALSE(b.echo("explore:auth").is_error);
    CHECK(b.echo("main").is_error);

    // Main's next turn is not.
    b.box.begin_turn("main");
    CHECK_FALSE(b.echo("main").is_error);
}

TEST_CASE("toolbox: every reading tool runs in parallel, every acting one alone", "[app]") {
    boost::asio::io_context io;
    tools::mcp::Manager mcp{io.get_executor(), {}, nullptr, nullptr};
    const auto names = [&mcp](tools::Tier tier) {
        tools::Registry registry;
        REQUIRE(tools::register_builtins(registry, {.forge = true, .tier = tier}));
        const auto added = registry.add(tools::mcp::gateway_tool(mcp, tier));
        REQUIRE(added);
        return registry.names();
    };
    const auto reading = names(tools::Tier::read_only);
    for (const auto& name : names(tools::Tier::main)) {
        INFO(name);
        provider::ToolCall call;
        call.name = name;
        // batch is in both tiers and never runs as itself: the loop opens it, and each of its
        // calls is judged alone (agent/batch.hpp).
        const bool reads = name != "batch" && std::ranges::find(reading, name) != reading.end();
        CHECK(app::only_reads(call) == reads);
    }
    // mcp is in both tiers: what its call runs is up to the server, the rest only reads.
    provider::ToolCall call;
    call.name = "mcp";
    for (const auto* action : {"list", "describe", "fetch", "call"}) {
        INFO(action);
        call.args["action"] = action;
        CHECK(app::only_reads(call) == (std::string_view(action) != "call"));
    }
    call.args.clear();
    call.raw_args = R"({"action":"call",)"; // cut off: repaired later, so not known to read
    CHECK_FALSE(app::only_reads(call));
}

TEST_CASE("toolbox: a read-only command without redirects runs beside other reads", "[app]") {
    // two `git status` one after the other, each a model step's wait: they only look
    const auto bash = [](std::string_view command) {
        provider::ToolCall call;
        call.name = "bash";
        call.args = {{"command", command}};
        return app::only_reads(call);
    };
    for (const auto* reads : {"git status",
                              "git status --short",
                              "git log --oneline -5",
                              "git diff HEAD~1 -- src",
                              "git show HEAD:README.md",
                              "ls -la src",
                              "pwd",
                              "wc -l src/main.cpp",
                              "rg -n foo src",
                              "cat README.md",
                              "file -b src/main.cpp",
                              "file -m magic x.bin"}) {
        INFO(reads);
        CHECK(bash(reads));
    }
    for (const auto* acts : {"git status > out.txt",
                             "git commit -m x",
                             "git log; rm -rf x",
                             "cd src && ls",
                             "cat a | sh",
                             "ls $(rm x)",
                             "git diff --output=x",
                             "find . -delete",
                             "git branch -D main",
                             "git stash",
                             "rg --pre sh x",
                             "ls\nrm x",
                             "sed -i s/a/b/ f",
                             "git status &",
                             "echo `rm x`",
                             "file -C -m magic",
                             "file -bC -m magic",
                             "file --compile -m magic",
                             ""}) {
        INFO(acts);
        CHECK_FALSE(bash(acts));
    }
}

TEST_CASE("toolbox: a call stopped while lol looks at the files before it does not run",
          "[app][concurrency]") {
    // An Esc or SIGTERM in that moment was lost, and nothing could stop the command any more.
    test::ToolHarness h;
    asio::thread_pool pool{1};
    h.services.blocking = pool.get_executor();
    tools::Registry registry;
    REQUIRE(registry.add(tools::bash_tool()));
    tools::LocalExecutor executor{registry};
    app::test::UntilStopped look;
    app::RegistryToolbox box{registry,
                             executor,
                             h.services,
                             {.repo_root = h.cwd,
                              .scratch_dir = h.dir.path(),
                              .session_id = "s",
                              .around = [&look](const std::string&,
                                                const std::string&,
                                                const std::filesystem::path&,
                                                const std::string* result,
                                                const std::stop_token& stop) {
                                  if (result == nullptr && !look.begun()) {
                                      look(stop);
                                  }
                              }}};
    provider::ToolCall call;
    call.id = "c";
    call.name = "bash";
    call.args = {{"command", "touch ran"}};
    const agent::CallContext ctx{.agent = "main", .cwd = h.cwd}; // read when the call starts
    asio::cancellation_signal esc;
    auto over = asio::co_spawn(
        h.io, box.call(call, ctx), asio::bind_cancellation_slot(esc.slot(), asio::use_future));
    REQUIRE(test::run_until(h.io, [&look] { return look.begun(); }));
    esc.emit(asio::cancellation_type::terminal);
    REQUIRE(test::run_until(h.io, [&over] {
        return over.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }));
    CHECK_THROWS_AS(over.get(), boost::system::system_error); // as every call an Esc ends
    CHECK_FALSE(std::filesystem::exists(h.cwd / "ran"));
    const auto out = test::run(h.io, box.call(call, ctx));
    INFO(out.result.content);
    CHECK(std::filesystem::exists(h.cwd / "ran")); // with nobody to stop it, it does
}

TEST_CASE("toolbox: a call by another spelling is the tool it names, for parallel runs and "
          "the model switch",
          "[app]") {
    // A failing `Read` is a read that failed, not a malformed call: three in a row switch nothing
    test::ToolHarness h;
    tools::Registry registry;
    REQUIRE(registry.add(tools::read_tool()));
    tools::LocalExecutor executor{registry};
    app::RegistryToolbox box{registry, executor, h.services, {{}, h.dir.path(), "s"}};
    provider::ToolCall call;
    call.id = "c";
    call.name = "Read";
    call.args = {{"path", (h.dir.path() / "missing.txt").string()}};
    CHECK(box.parallel_safe(call));
    agent::CallContext ctx;
    ctx.agent = "main";
    ctx.cwd = h.cwd;
    for (int i = 0; i < 3; ++i) {
        const auto out = test::run(h.io, box.call(call, ctx));
        CHECK(out.result.is_error);
        CHECK_FALSE(out.malformed);
    }
    call.name = "launch_rocket"; // still malformed: no tool by that name
    CHECK(test::run(h.io, box.call(call, ctx)).malformed);
}

TEST_CASE("toolbox: network reads are bounded by the network, not by the cores", "[app]") {
    // nine `web` calls of one reply go out together; reads of the disk keep the per-core cap
    test::ToolHarness h;
    tools::Registry registry;
    REQUIRE(tools::register_builtins(registry, {.forge = true, .tier = tools::Tier::main}));
    tools::LocalExecutor executor{registry};
    app::RegistryToolbox box{registry, executor, h.services, {{}, h.dir.path(), "s"}};
    const auto bound = [&box](std::string name) {
        provider::ToolCall call;
        call.name = std::move(name);
        return box.own_bound(call);
    };
    CHECK(bound("web"));
    CHECK(bound("WebFetch"));
    CHECK(bound("pr"));
    CHECK(bound("mcp"));
    CHECK_FALSE(bound("read"));
    CHECK_FALSE(bound("grep"));
    CHECK_FALSE(bound("bash"));
}

TEST_CASE("toolbox: a tool with nothing to work on is not offered, and a call to it is refused",
          "[app]") {
    test::ToolHarness h;
    tools::mcp::Manager none{h.io.get_executor(), {}, nullptr, nullptr};
    tools::Registry registry;
    REQUIRE(registry.add(tools::read_tool()));
    REQUIRE(registry.add(tools::mcp::gateway_tool(none, tools::Tier::main)));
    tools::LocalExecutor executor{registry};
    bool configured = false;
    app::RegistryToolbox box{registry,
                             executor,
                             h.services,
                             {.repo_root = {},
                              .scratch_dir = h.dir.path(),
                              .session_id = "s",
                              .withheld = [&configured](std::string_view name) {
                                  return name != "mcp" || configured
                                             ? std::string{}
                                             : std::string{"no servers here"};
                              }}};
    CHECK(box.defs().size() == 1);
    provider::ToolCall call;
    call.id = "c";
    call.name = "mcp";
    agent::CallContext ctx;
    ctx.agent = "main";
    ctx.cwd = h.cwd;
    agent::ToolSet running(box, {});
    const auto refused = test::run(h.io, running.call(call, ctx));
    CHECK(refused.result.is_error);
    CHECK(refused.malformed);
    CHECK(refused.result.content == "no servers here");

    // A run's tool set keeps the list it started with, and takes a call to what is offered since,
    // unless the agent may not have it; the next run's list has it.
    agent::ToolSet narrow(box, {});
    narrow.deny({"mcp"});
    configured = true;
    CHECK(running.defs().size() == 1);
    CHECK(test::run(h.io, running.call(call, ctx)).result.content ==
          "no MCP servers are configured (.mcp.json, ~/.lol/mcp.json)");
    CHECK(test::run(h.io, narrow.call(call, ctx)).result.content ==
          "tool mcp is not available to this agent; available: read");
    agent::ToolSet next(box, {});
    CHECK(next.defs().size() == 2);
    CHECK(test::run(h.io, next.call(call, ctx)).result.content ==
          "no MCP servers are configured (.mcp.json, ~/.lol/mcp.json)");
}

TEST_CASE("toolbox: the time a call stood in the heavy queue reaches the loop", "[app]") {
    test::ToolHarness h;
    tools::Registry registry;
    REQUIRE(registry.add(
        {.name = "slow",
         .description = "waits its turn",
         .schema = {{"type", "object"}, {"properties", json::object{}}},
         .run = [](const tools::Args&, tools::Ctx&) -> boost::asio::awaitable<tools::ToolResult> {
             auto result = tools::ok("built");
             result.waited = std::chrono::seconds{90};
             co_return result;
         }}));
    tools::LocalExecutor executor{registry};
    app::RegistryToolbox box{registry, executor, h.services, {{}, h.dir.path(), "s"}};
    provider::ToolCall call;
    call.id = "c";
    call.name = "slow";
    agent::CallContext ctx;
    ctx.agent = "main";
    ctx.cwd = h.cwd;
    const auto outcome = test::run(h.io, box.call(call, ctx));
    CHECK(outcome.result.content == "built");
    CHECK(outcome.waited == std::chrono::seconds{90}); // the watchdog leaves it out
}

TEST_CASE("toolbox: every picture of a call reaches the loop", "[app]") {
    test::ToolHarness h;
    tools::Registry registry;
    REQUIRE(registry.add(
        {.name = "gallery",
         .description = "shows two",
         .schema = {{"type", "object"}, {"properties", json::object{}}},
         .run = [](const tools::Args&, tools::Ctx&) -> boost::asio::awaitable<tools::ToolResult> {
             auto result = tools::ok("two pages");
             result.image = tools::Image{.media_type = "image/png", .base64 = "Zmlyc3Q="};
             result.more_images.push_back({.media_type = "image/jpeg", .base64 = "c2Vjb25k"});
             co_return result;
         }}));
    tools::LocalExecutor executor{registry};
    app::RegistryToolbox box{registry, executor, h.services, {{}, h.dir.path(), "s"}};
    provider::ToolCall call;
    call.id = "c";
    call.name = "gallery";
    agent::CallContext ctx;
    ctx.agent = "main";
    ctx.cwd = h.cwd;
    const auto outcome = test::run(h.io, box.call(call, ctx));
    CHECK(test::must(outcome.image).base64 == "Zmlyc3Q=");
    REQUIRE(outcome.more_images.size() == 1);
    CHECK(outcome.more_images.front().media_type == "image/jpeg");
    CHECK(outcome.more_images.front().base64 == "c2Vjb25k");
}

TEST_CASE("toolbox: only a line the user typed takes an agent from its foreground command",
          "[app][concurrency]") {
    test::ToolHarness h;
    h.services.bash.line_grace = std::chrono::milliseconds{1};
    tools::Registry registry;
    REQUIRE(registry.add(tools::bash_tool()));
    tools::LocalExecutor executor{registry};
    app::RegistryToolbox box{registry, executor, h.services, {{}, h.dir.path(), "s"}};
    agent::Observer observer;
    agent::PostOffice post{observer};
    const auto inbox = post.join("main");
    test::TalkPipe gate{h.dir};
    provider::ToolCall call;
    call.id = "c";
    call.name = "bash";
    call.args = {{"command", "read -r _ < '" + gate.path() + "'"}};
    const agent::CallContext ctx{.agent = "main", .cwd = h.cwd, .inbox = inbox};
    auto ran = asio::co_spawn(h.io, box.call(call, ctx), asio::use_future);
    const auto over = [&ran] {
        return ran.wait_for(std::chrono::seconds{0}) == std::future_status::ready;
    };
    REQUIRE(post.send("worker:a", "main", "halfway there"));
    REQUIRE(inbox->post({.from = "user", .text = "The user ran `ls`", .note = true}));
    CHECK_FALSE(test::run_until(h.io, over, std::chrono::milliseconds{100}));
    REQUIRE(post.send("user", "main", "also the docs"));
    REQUIRE(test::run_until(h.io, over));
    const auto out = ran.get();
    INFO(out.result.content);
    CHECK_FALSE(out.result.is_error);
    CHECK(out.result.content.starts_with("the user wrote to you, so this went to the background"));
    CHECK(out.let_go);
    CHECK(h.tasks.running() == 1);
    CHECK(inbox->count() == 3); // the loop's to read
}

TEST_CASE("toolbox: what left an agent's history was not seen, for that agent", "[app]") {
    test::ToolHarness h;
    tools::Registry registry;
    REQUIRE(tools::register_builtins(registry, {.forge = false, .tier = tools::Tier::main}));
    tools::LocalExecutor executor{registry};
    app::RegistryToolbox box{registry, executor, h.services, {{}, h.dir.path(), "s"}};
    const auto file = std::filesystem::canonical(h.dir.path()) / "notes.txt";
    std::ofstream(file) << "one\ntwo\n";
    const auto as = [&](std::string_view agent, std::string id, std::string name, auto args) {
        provider::ToolCall call;
        call.id = std::move(id);
        call.name = std::move(name);
        call.args = std::move(args);
        agent::CallContext ctx;
        ctx.agent = agent;
        ctx.cwd = file.parent_path();
        return test::run(h.io, box.call(call, ctx)).result;
    };
    const json::object path{{"path", file.string()}};
    const json::object text{{"path", file.string()}, {"content", "mine\n"}};
    REQUIRE_FALSE(as("main", "r1", "read", path).is_error);
    REQUIRE_FALSE(as("worker:a", "r1", "read", path).is_error);
    const std::vector<std::string> gone{"r1"};
    const std::vector<std::string> others{"r2", "r3"};
    box.forget_shown("main", gone);
    // Failure first: it went over the lines that only the summary's model had seen.
    const auto refused = as("main", "w1", "write", text);
    CHECK(refused.is_error);
    CHECK(refused.content.contains("two"));
    box.forget_shown("worker:a", others); // what it read stands in the messages that were kept
    CHECK_FALSE(as("worker:a", "w2", "write", text).is_error);
}

TEST_CASE("toolbox: a write by any name outside the agent's files is refused", "[app][owner]") {
    test::ToolHarness h;
    tools::Registry registry;
    REQUIRE(tools::register_builtins(registry, {.forge = false, .tier = tools::Tier::main}));
    tools::LocalExecutor executor{registry};
    app::RegistryToolbox box{registry, executor, h.services, {{}, h.dir.path(), "s"}};
    const auto root = std::filesystem::canonical(h.dir.path());
    agent::Ownership ownership{root};
    REQUIRE(ownership.claim("worker:src/own", {"src/own/**"}));
    box.set_ownership(ownership);
    std::filesystem::create_directories(root / "src/other");
    std::filesystem::create_directories(root / "src/own");
    {
        std::ofstream(root / "src/other/a.txt") << "old\n";
    }
    const auto as = [&](std::string_view agent, std::string name, json::object args) {
        provider::ToolCall call;
        call.id = "c";
        call.name = std::move(name);
        call.args = std::move(args);
        agent::CallContext ctx;
        ctx.agent = agent;
        ctx.cwd = root;
        return test::run(h.io, box.call(call, ctx)).result;
    };
    const auto other = (root / "src/other/a.txt").string();
    const std::vector<std::pair<std::string, json::object>> writes{
        {"Edit", {{"file_path", other}, {"old_string", "old"}, {"new_string", "new"}}},
        {"str_replace", {{"path", other}, {"old_str", "old"}, {"new_str", "new"}}},
        {"edit", {{"file_path", other}, {"old", "old"}, {"new", "new"}}},
        {"write_file", {{"path", other}, {"content", "new\n"}}},
        {"write", {{"path", other}, {"content", "new\n"}}},
    };
    for (const auto& [name, args] : writes) {
        INFO(name);
        const auto r = as("worker:src/own", name, args);
        CHECK(r.is_error);
        CHECK(r.content.contains("src/other/a.txt is owned by main, report the collision instead"));
    }
    std::ifstream in(other);
    std::string text;
    std::getline(in, text);
    CHECK(text == "old");
    CHECK_FALSE(ownership.last_write(other));

    // Inside its own set it writes, and the audit can tell whose edit that was.
    const auto own = (root / "src/own/b.txt").string();
    const auto wrote = as("worker:src/own", "write_file", {{"path", own}, {"content", "x\n"}});
    INFO(wrote.content);
    CHECK_FALSE(wrote.is_error);
    CHECK(test::must(ownership.last_write(own)).agent == "worker:src/own");
    // Main may not write into a claim either.
    CHECK(as("main", "write", {{"path", own}, {"content", "y\n"}}).is_error);
}

TEST_CASE("toolbox: an agent in a worktree sees the worktree as its project root", "[app][owner]") {
    const std::filesystem::path repo = "/r/repo";
    CHECK(app::project_root(repo, repo / ".claude/worktrees/auth") ==
          repo / ".claude/worktrees/auth");
    CHECK(app::project_root(repo, repo / ".claude/worktrees/auth/src/x") ==
          repo / ".claude/worktrees/auth");
    CHECK(app::project_root(repo, repo / "src") == repo);
    CHECK(app::project_root(repo, repo / ".claude/worktrees") == repo);
    CHECK(app::project_root(repo, repo / ".claude/worktrees/.trash/1-auth") == repo);
    CHECK(app::project_root(repo, "/elsewhere") == repo);
    CHECK(app::project_root({}, repo / ".claude/worktrees/auth").empty());
}

TEST_CASE("toolbox: a denied tool is denied by any spelling the repair accepts", "[app][owner]") {
    test::ToolHarness h;
    tools::Registry registry;
    REQUIRE(tools::register_builtins(registry, {.forge = false, .tier = tools::Tier::main}));
    tools::LocalExecutor executor{registry};
    app::RegistryToolbox box{registry, executor, h.services, {{}, h.dir.path(), "s"}};
    agent::ToolSet reader(box, {});
    reader.deny({"write", "pr_write"});
    reader.refuse("task", "only main spawns agents");
    // Another harness's name for `write` ran it all the same.
    const auto as = [&](std::string name) {
        provider::ToolCall call;
        call.id = "c";
        call.name = std::move(name);
        call.args = {{"path", (h.dir.path() / "x.txt").string()}, {"content", "x\n"}};
        agent::CallContext ctx;
        ctx.agent = "explore:x";
        ctx.cwd = h.dir.path();
        return test::run(h.io, reader.call(call, ctx)).result;
    };
    for (const auto* name :
         {"Write", "WRITE", "write_file", "create_file", "PR_Write", "pr-write", "prWrite"}) {
        INFO(name);
        const auto r = as(name);
        CHECK(r.is_error);
        CHECK(r.content.contains("is not available to this agent"));
    }
    CHECK(as("Task").content == "only main spawns agents");
    // What it does have answers to those names too, and an unknown one lists only that.
    reader.allow_only({"read"});
    CHECK_FALSE(as("read_file").content.contains("is not available"));
    CHECK(as("launch").content == "tool launch is not available to this agent; available: read");
    CHECK_FALSE(std::filesystem::exists(h.dir.path() / "x.txt"));
}
