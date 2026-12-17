#include "lol/agent/toolset.hpp"

#include <algorithm>
#include <format>

namespace lol::agent {

ToolSet::ToolSet(Toolbox& base, std::vector<LocalTool> local)
    : base_(base), base_defs_(base.defs()), local_(std::move(local)) {
}

void ToolSet::allow_only(std::set<std::string, std::less<>> names) {
    allow_ = std::move(names);
}

void ToolSet::deny(std::set<std::string, std::less<>> names) {
    deny_.insert(names.begin(), names.end());
}

bool ToolSet::visible(std::string_view name) const {
    if (deny_.contains(name)) {
        return false;
    }
    return allow_.empty() || allow_.contains(name);
}

std::vector<provider::ToolDef> ToolSet::defs() const {
    std::vector<provider::ToolDef> out;
    for (const auto& d : base_defs_) {
        if (visible(d.name) && std::ranges::none_of(local_, [&](const LocalTool& t) {
                return t.def.name == d.name;
            })) {
            out.push_back(d);
        }
    }
    for (const auto& t : local_) {
        if (visible(t.def.name)) {
            out.push_back(t.def);
        }
    }
    return out;
}

bool ToolSet::parallel_safe(const provider::ToolCall& call) const {
    auto it = std::ranges::find(
        local_, call.name, [](const LocalTool& t) -> std::string_view { return t.def.name; });
    return it != local_.end() ? it->parallel_safe : base_.parallel_safe(call);
}

boost::asio::awaitable<CallOutcome> ToolSet::call(const provider::ToolCall& call,
                                                  const CallContext& ctx) {
    if (!visible(call.name)) {
        std::string names;
        for (const auto& d : defs()) {
            names += names.empty() ? d.name : ", " + d.name;
        }
        co_return CallOutcome{
            provider::ToolResult{
                call.id,
                std::format(
                    "tool {} is not available to this agent; available: {}", call.name, names),
                true},
            true};
    }
    auto it = std::ranges::find(
        local_, call.name, [](const LocalTool& t) -> std::string_view { return t.def.name; });
    if (it != local_.end()) {
        co_return co_await it->run(call, ctx);
    }
    co_return co_await base_.call(call, ctx);
}

bool is_edit_tool(std::string_view name) {
    return name == "edit" || name == "write";
}

} // namespace lol::agent
