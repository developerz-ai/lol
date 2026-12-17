#pragma once

#include "lol/agent/ports.hpp"
#include "lol/tools/executor.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/tool.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace lol::app {

// agent::Toolbox over slice 06: the registry gives the definitions, the executor runs a call
// (repair, validation, output caps, reminders). Each agent name gets its own tools::AgentState
// (file-state guard, todo, reminders), created on its first call and kept for the session.
class RegistryToolbox final : public agent::Toolbox {
public:
    struct Where {
        std::filesystem::path repo_root;
        std::filesystem::path scratch_dir;
        std::string session_id;
        // Whether a registered tool is offered to the model now; empty = every one. One that is not
        // still answers a call, saying why there is nothing to do with it.
        std::function<bool(std::string_view)> offered{};
    };

    RegistryToolbox(const tools::Registry& registry,
                    tools::Executor& executor,
                    tools::Services& services,
                    Where where);

    [[nodiscard]] std::vector<provider::ToolDef> defs() const override;
    [[nodiscard]] bool parallel_safe(const provider::ToolCall& call) const override;
    boost::asio::awaitable<agent::CallOutcome> call(const provider::ToolCall& call,
                                                    const agent::CallContext& ctx) override;

    // Children see it as LOL_SESSION_ID. Before the first call.
    void set_session(std::string id) { where_.session_id = std::move(id); }

    // The named agent's per-turn tool guards start over; every other agent's stay.
    void begin_turn(std::string_view agent) override;
    [[nodiscard]] std::filesystem::path cwd(std::string_view agent,
                                            const std::filesystem::path& start) override;
    [[nodiscard]] std::shared_ptr<tools::Reminders> reminders(std::string_view agent) override;

    // The state of one agent (main's reminders are drained by the REPL between turns too).
    [[nodiscard]] tools::AgentState& state(std::string_view agent);

private:
    const tools::Registry& registry_;
    tools::Executor& executor_;
    tools::Services& services_;
    Where where_;
    std::mutex mutex_;
    std::map<std::string, std::unique_ptr<tools::AgentState>, std::less<>> states_;
};

// Calls that only read: the agent may run them beside each other inside one model step.
[[nodiscard]] bool only_reads(const provider::ToolCall& call);

} // namespace lol::app
