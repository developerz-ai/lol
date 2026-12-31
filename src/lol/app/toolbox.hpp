#pragma once

#include "lol/agent/ownership.hpp"
#include "lol/agent/ports.hpp"
#include "lol/tools/executor.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/tool.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <stop_token>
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
        // Why a registered tool is not offered to the model now, and what to do instead (an agent
        // that calls it all the same is told so); "" = it is offered. Empty = every one is.
        std::function<std::string(std::string_view)> withheld{};
        // Before each model step of an agent, on the blocking pool: the session's look at what
        // changed on disk (08 § When a change takes effect). Empty = none.
        std::function<void(std::string_view agent)> at_step{};
        std::filesystem::path scratchpad{}; // set with the session
        // Around a `bash` or `pr` call, on the blocking pool, `result` once it has ended: the
        // run's record reads the files a check runs on. Empty = none.
        std::function<void(const std::string& agent,
                           const std::string& call,
                           const std::filesystem::path& cwd,
                           const std::string* result,
                           const std::stop_token& stop)>
            around{};
        // agent::Toolbox::files_now() for the checkout `cwd` is in, on the blocking pool. Empty =
        // nobody can ever tell.
        std::function<std::string(const std::filesystem::path& cwd,
                                  const std::string& since,
                                  const std::stop_token& stop)>
            files_now{};
    };

    RegistryToolbox(const tools::Registry& registry,
                    tools::Executor& executor,
                    tools::Services& services,
                    Where where);

    [[nodiscard]] std::vector<provider::ToolDef> defs() const override;
    [[nodiscard]] std::string why_not(std::string_view name) const override;
    [[nodiscard]] bool parallel_safe(const provider::ToolCall& call) const override;
    // web, pr and mcp wait on the network, not on the blocking pool: the per-core cap skips them.
    [[nodiscard]] bool own_bound(const provider::ToolCall& call) const override;
    boost::asio::awaitable<agent::CallOutcome> call(const provider::ToolCall& call,
                                                    const agent::CallContext& ctx) override;

    // Children see it as LOL_SESSION_ID. Before the first call.
    void set_session(std::string id, std::filesystem::path scratchpad) {
        where_.session_id = std::move(id);
        where_.scratchpad = std::move(scratchpad);
    }

    // The hive's file sets (docs/idea/05): from here on every write of an edit tool, by whatever
    // name the model called it (`Edit`, `str_replace`, `write_file`), checks the calling agent's
    // claim. `ownership` outlives the toolbox's calls. Before the first call.
    void set_ownership(agent::Ownership& ownership) { ownership_ = &ownership; }

    // The named agent's per-turn tool guards start over; every other agent's stay.
    void begin_turn(std::string_view agent) override;

    // Before every model request: a file the agent read that changed on disk becomes a reminder.
    // On the blocking pool when the services have one.
    boost::asio::awaitable<void> begin_step(std::string_view agent) override;
    // A spilled result's reads are forgotten: an edit of those files asks for a read first.
    void forget_reads(std::string_view agent,
                      std::span<const std::filesystem::path> paths) override;
    // Gone from its history: a `write` over a file that only these calls showed asks for its text.
    void forget_shown(std::string_view agent, std::span<const std::string> calls) override;
    boost::asio::awaitable<std::string>
    files_now(std::string_view agent, std::filesystem::path start, std::string since) override;

    [[nodiscard]] std::filesystem::path cwd(std::string_view agent,
                                            const std::filesystem::path& start) override;
    [[nodiscard]] std::shared_ptr<tools::Reminders> reminders(std::string_view agent) override;

    // The state of one agent (main's reminders are drained by the REPL between turns too).
    [[nodiscard]] tools::AgentState& state(std::string_view agent);

private:
    boost::asio::awaitable<bool> look_around(const provider::ToolCall& call,
                                             std::string_view agent,
                                             const std::filesystem::path& cwd,
                                             const std::string* result);

    const tools::Registry& registry_;
    tools::Executor& executor_;
    tools::Services& services_;
    Where where_;
    agent::Ownership* ownership_ = nullptr; // null = no hive: anyone writes anywhere
    std::mutex mutex_;
    std::map<std::string, std::unique_ptr<tools::AgentState>, std::less<>> states_;
};

// The root a call's tools see as the project's: the worktree an agent works in
// (`<repo>/.claude/worktrees/<name>`, from its start directory), else `repo_root`.
[[nodiscard]] std::filesystem::path project_root(const std::filesystem::path& repo_root,
                                                 const std::filesystem::path& cwd);

// Calls that only read: the agent may run them beside each other inside one model step.
[[nodiscard]] bool only_reads(const provider::ToolCall& call);

} // namespace lol::app
