// RegistryToolbox: per-agent tool state, the turn that the MCP loop guards key on, and which
// tools may run beside each other.

#include "lol/agent/toolset.hpp"
#include "lol/app/toolbox.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/mcp/gateway.hpp"
#include "lol/tools/mcp/manager.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_mcp_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>
#include <string_view>

using namespace lol;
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
        mcp.start({test::fake_stdio("fake")});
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

TEST_CASE("toolbox: a tool with nothing to work on is not offered, but still answers", "[app]") {
    test::ToolHarness h;
    tools::mcp::Manager none{h.io.get_executor(), {}, nullptr, nullptr};
    tools::Registry registry;
    REQUIRE(registry.add(tools::read_tool()));
    REQUIRE(registry.add(tools::mcp::gateway_tool(none, tools::Tier::main)));
    tools::LocalExecutor executor{registry};
    bool configured = false;
    app::RegistryToolbox box{
        registry,
        executor,
        h.services,
        {.repo_root = {},
         .scratch_dir = h.dir.path(),
         .session_id = "s",
         .offered = [&configured](std::string_view name) { return name != "mcp" || configured; }}};
    CHECK(box.defs().size() == 1);
    provider::ToolCall call;
    call.id = "c";
    call.name = "mcp";
    agent::CallContext ctx;
    ctx.agent = "main";
    ctx.cwd = h.cwd;
    CHECK(test::run(h.io, box.call(call, ctx)).result.content ==
          "no MCP servers are configured (.mcp.json, ~/.lol/mcp.json)");

    // A run's tool set keeps the list it started with; the next run's has the new one.
    const agent::ToolSet running(box, {});
    configured = true;
    CHECK(running.defs().size() == 1);
    CHECK(agent::ToolSet(box, {}).defs().size() == 2);
}
