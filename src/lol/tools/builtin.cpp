#include "lol/tools/builtin.hpp"

#include <utility>

namespace lol::tools {

std::expected<void, std::string> register_builtins(Registry& registry, BuiltinOptions options) {
    // The order is part of the cached prompt prefix: never reorder, only append.
    const bool main = options.tier == Tier::main;
    std::vector<Tool> tools;
    // read_only (explore and review subagents) gets read tools only. bash is not among them: a
    // shell can change anything, so no schema could keep it read-only.
    if (main) {
        tools.push_back(bash_tool());
    }
    tools.push_back(read_tool());
    if (main) {
        tools.push_back(edit_tool());
        tools.push_back(write_tool());
    }
    tools.push_back(grep_tool());
    tools.push_back(glob_tool());
    if (main) {
        tools.push_back(todo_tool());
    }
    tools.push_back(web_tool());
    tools.push_back(skill_tool());
    if (main) {
        tools.push_back(undo_tool());
        if (options.done_when) {
            tools.push_back(done_when_tool());
        }
    }
    if (options.forge) {
        tools.push_back(forge::pr_tool());
        if (main) {
            tools.push_back(forge::pr_write_tool());
        }
    }
    for (auto& t : tools) {
        if (auto r = registry.add(std::move(t)); !r) {
            return r;
        }
    }
    return {};
}

} // namespace lol::tools
