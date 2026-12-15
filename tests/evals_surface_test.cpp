// The tool-selection eval (evals/tool_selection.py) scores the model's first call over the surface
// the main agent really offers. That surface is built here from the production code, never typed
// by hand: the slice 06 registry (forge on, the agent's own done_when instead of the registry's),
// the four MCP gateway tools (constant, whatever is connected) and the agent-layer tools of a
// judged run (done_when, task, send), and the system prompt as prompt assembly renders it for a
// fixed environment. The test compares the result with the committed
// evals/tool-selection/surface.json, so a renamed tool, a reworded description or a changed schema
// fails here until the snapshot is regenerated (and the eval re-run) in the same PR:
// LOL_UPDATE_EVAL_SURFACE=1 ctest --preset debug -R tool-selection
//
// `set_models` is left out on purpose: it is offered only when the message names a model.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wnull-dereference"
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
#include "lol/agent/context.hpp"
#include "lol/agent/run.hpp"
#include "lol/agent/subagents.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/mcp/gateway.hpp"
#include "lol/tools/mcp/manager.hpp"

#include "support/agent_fakes.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
namespace json = boost::json;

std::filesystem::path snapshot_path() {
    return std::filesystem::path(__FILE__).parent_path().parent_path() / "evals" /
           "tool-selection" / "surface.json";
}

class NoModels final : public ModelResolver {
public:
    std::expected<std::string, std::string> resolve(std::string_view ref) const override {
        return std::string(ref);
    }

    bool mentions_model(std::string_view) const override { return false; }
};

// The pieces a Hive borrows; only its tool definitions are read, no member ever runs.
struct HiveRig {
    FakeProvider provider;
    FakeTools tools;
    FakeShell shell;
    RecordingObserver observer;
    TempDir dir;
    NoModels resolver;
    imports::RoleCatalog roles;
    PostOffice post{observer};
    Ownership ownership{dir.path()};
    StaffBoard staff{Staff{"main-m", {"worker-m"}, "explore-m", "judge-m", "compact-m"},
                     resolver,
                     [](const Staff&) { return std::expected<void, std::string>{}; }};
};

json::object
tool_json(std::string_view name, std::string_view description, const json::object& schema) {
    return json::object{{"name", name}, {"description", description}, {"input_schema", schema}};
}

std::string build_surface() {
    lol::tools::Registry registry;
    auto registered = lol::tools::register_builtins(registry, {.done_when = false, .forge = true});
    REQUIRE(registered.has_value());
    boost::asio::io_context io;
    lol::tools::mcp::Manager mcp(
        io.get_executor(), lol::tools::mcp::ManagerOptions{}, nullptr, nullptr);
    for (auto& tool : lol::tools::mcp::gateway_tools(mcp, lol::tools::Tier::main)) {
        const auto added = registry.add(std::move(tool));
        REQUIRE(added.has_value());
    }

    json::array tools = registry.definitions();
    Goal goal("eval");
    const auto done_when = done_when_tool(goal);
    tools.push_back(tool_json(done_when.def.name, done_when.def.description, done_when.def.schema));

    HiveRig rig;
    HiveSetup setup;
    setup.system = "SYSTEM";
    auto hive = Hive::create(io.get_executor(),
                             HiveDeps{rig.provider,
                                      rig.tools,
                                      rig.observer,
                                      rig.shell,
                                      rig.post,
                                      rig.ownership,
                                      rig.staff,
                                      rig.resolver,
                                      rig.roles,
                                      rig.dir.path(),
                                      rig.dir.path() / "tmp/lol",
                                      nullptr,
                                      nullptr},
                             setup);
    for (const auto& local : {hive->task_tool(), hive->send_tool("main")}) {
        tools.push_back(tool_json(local.def.name, local.def.description, local.def.schema));
    }

    const Environment env{.cwd = "/work/repo",
                          .tree = "src/\nREADME.md",
                          .git = "branch main, clean",
                          .os = "Linux",
                          .date = "2026-12-15",
                          .model = "eval-model",
                          .staff = "main=eval-model"};
    auto system = system_prompt(lol::prompt::Library::builtin(), env, ProjectContext{}, "tmp/lol");
    REQUIRE(system.has_value());

    // One tool per line, so a change reads as a small diff.
    std::ostringstream out;
    out << "{\n  \"system\": " << json::serialize(json::value(*system)) << ",\n  \"tools\": [\n";
    for (std::size_t i = 0; i < tools.size(); ++i) {
        out << "    " << json::serialize(tools[i]) << (i + 1 < tools.size() ? ",\n" : "\n");
    }
    out << "  ]\n}\n";
    return out.str();
}

} // namespace

TEST_CASE("the tool-selection eval's surface is the agent's real surface", "[evals]") {
    const std::string surface = build_surface();
    const auto path = snapshot_path();
    const char* update =
        std::getenv("LOL_UPDATE_EVAL_SURFACE"); // NOLINT(concurrency-mt-unsafe): read-only use
    if (update != nullptr && std::string_view(update) == "1") {
        std::ofstream(path, std::ios::binary) << surface;
    }
    const std::ifstream in(path, std::ios::binary);
    REQUIRE(in.good());
    std::ostringstream committed;
    committed << in.rdbuf();
    INFO("the tool surface changed: regenerate the snapshot with LOL_UPDATE_EVAL_SURFACE=1 "
         "ctest --preset debug -R tool-selection, then re-run evals/run.sh tools");
    CHECK(committed.str() == surface);
}
