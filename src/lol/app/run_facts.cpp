#include "lol/app/run_facts.hpp"

#include "lol/app/tool_facts.hpp"

namespace lol::app {

void RunFacts::begin() {
    const std::scoped_lock lock(mutex_);
    changing_.clear();
    begun_ = false;
}

void RunFacts::on_tool(std::string_view agent, const provider::ToolCall& call) {
    if (agent != "main" || !changes_something(call)) {
        return;
    }
    const std::scoped_lock lock(mutex_);
    changing_.emplace(agent, call.id);
}

void RunFacts::on_tool_result(std::string_view agent, const provider::ToolResult& result) {
    const std::scoped_lock lock(mutex_);
    if (changing_.erase({std::string{agent}, result.call_id}) > 0 && !result.is_error) {
        begun_ = true;
    }
}

bool RunFacts::work_begun() const {
    const std::scoped_lock lock(mutex_);
    return begun_;
}

} // namespace lol::app
