#pragma once
// The agent layer's tool definitions as app::Session adds them after the registry and the MCP
// gateway: task, send, done_when, set_models and ask (in every mode: decision 017). Built from the
// production code, never typed by hand, for the tests that measure or snapshot the whole tool block
// (tools_surface_test, evals_surface_test). Only definitions are read: no agent ever runs.
#include "lol/agent/ask.hpp"
#include "lol/agent/run.hpp"
#include "lol/agent/subagents.hpp"

#include "support/agent_fakes.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>

#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace lol::agent::test {

// Every ref is taken as written: the surface does not depend on a model list.
class EchoResolver final : public ModelResolver {
public:
    std::expected<std::string, std::string> resolve(std::string_view ref) const override {
        return std::string(ref);
    }
};

// Nobody answers: the definitions are all that is read.
class SilentAsker final : public Asker {
public:
    boost::asio::awaitable<std::vector<Decision>> ask(std::vector<Question> /*questions*/,
                                                      bool /*waits*/) override {
        co_return std::vector<Decision>{};
    }

    void decided(const std::vector<Decision>& /*decisions*/) override {}
};

// What the agent-layer tools borrow, owned in one place for the length of a test.
struct SurfaceRig {
    FakeProvider provider;
    FakeTools tools;
    FakeShell shell;
    RecordingObserver observer;
    TempDir dir;
    EchoResolver resolver;
    imports::RoleCatalog roles;
    PostOffice post{observer};
    Ownership ownership{dir.path()};
    StaffBoard staff{Staff{.main = "main-m",
                           .worker = Lineup::one("worker-m"),
                           .explore = Lineup::one("explore-m"),
                           .judge = Lineup::one("judge-m"),
                           .compact = Lineup::one("compact-m")},
                     resolver,
                     [](const Staff&, bool) { return std::expected<void, std::string>{}; }};
    Goal goal{"surface"};
    SilentAsker asker;
    Asking asking{&asker,
                  AskMode::screen,
                  {},
                  [] { return false; },
                  [](std::string_view t) { return std::string(t); }};
};

// One tool as the registry hands it to a dialect: {name, description, input_schema}.
inline boost::json::object definition_of(const LocalTool& tool) {
    return boost::json::object{{"name", tool.def.name},
                               {"description", tool.def.description},
                               {"input_schema", tool.def.schema}};
}

// The agent layer's definitions, in app::Session's order.
inline boost::json::array agent_layer_tools(SurfaceRig& rig,
                                            const boost::asio::any_io_executor& ex) {
    auto hive = Hive::create(ex,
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
                             HiveSetup{});
    boost::json::array out;
    for (const auto& tool :
         {hive->task_tool(), hive->send_tool("main"), done_when_tool(rig.goal), rig.staff.tool()}) {
        out.emplace_back(definition_of(tool));
    }
    out.emplace_back(definition_of(rig.asking.tool()));
    return out;
}

} // namespace lol::agent::test
