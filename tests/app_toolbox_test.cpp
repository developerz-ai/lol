// RegistryToolbox: per-agent tool state, the turn that the MCP loop guards key on, and which
// tools may run beside each other.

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
        for (auto& tool : tools::mcp::gateway_tools(mcp, tools::Tier::main)) {
            const auto added = registry.add(std::move(tool));
            REQUIRE(added);
        }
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
        call.name = "mcp_call";
        call.args = {{"server", "fake"}, {"tool", "echo"}, {"args", {{"text", "a"}}}};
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
        REQUIRE(
            tools::register_builtins(registry, {.done_when = true, .forge = true, .tier = tier}));
        for (auto& tool : tools::mcp::gateway_tools(mcp, tier)) {
            const auto added = registry.add(std::move(tool));
            REQUIRE(added);
        }
        return registry.names();
    };
    const auto reading = names(tools::Tier::read_only);
    for (const auto& name : names(tools::Tier::main)) {
        INFO(name);
        // mcp_call is in both tiers, but what it runs is up to the server.
        const bool reads = name != "mcp_call" && std::ranges::find(reading, name) != reading.end();
        CHECK(app::is_read_only_tool(name) == reads);
    }
}
