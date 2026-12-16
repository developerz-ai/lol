#pragma once

#include "lol/agent/ports.hpp"

#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace lol::app {

// What the run in progress has done so far, from the tool calls: never from what a model says
// about it. Any thread.
class RunFacts final : public agent::Observer {
public:
    // A run starts, or goes on.
    void begin();

    void on_tool(std::string_view agent, const provider::ToolCall& call) override;
    void on_tool_result(std::string_view agent, const provider::ToolResult& result) override;

    // A change of main's went through since begin(): an edit, a worker, a branch, a commit or a PR.
    [[nodiscard]] bool work_begun() const;

private:
    mutable std::mutex mutex_;
    // Calls in flight that begin the work if they succeed: by agent and call id.
    std::set<std::pair<std::string, std::string>> changing_;
    bool begun_ = false;
};

} // namespace lol::app
