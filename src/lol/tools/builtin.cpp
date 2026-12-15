#include "lol/tools/builtin.hpp"

#include <utility>

namespace lol::tools {

std::expected<void, std::string> register_builtins(Registry& registry, BuiltinOptions options) {
    std::vector<Tool> tools;
    tools.push_back(bash_tool());
    tools.push_back(read_tool());
    tools.push_back(edit_tool());
    tools.push_back(write_tool());
    tools.push_back(grep_tool());
    tools.push_back(glob_tool());
    tools.push_back(todo_tool());
    tools.push_back(fetch_tool());
    tools.push_back(web_search_tool());
    tools.push_back(skill_tool());
    tools.push_back(undo_tool());
    if (options.done_when) {
        tools.push_back(done_when_tool());
    }
    if (options.forge) {
        tools.push_back(forge::pr_status_tool());
        tools.push_back(forge::pr_wait_tool());
        tools.push_back(forge::ci_logs_tool());
        tools.push_back(forge::pr_threads_tool());
        tools.push_back(forge::pr_reply_tool());
        tools.push_back(forge::pr_merge_tool());
        tools.push_back(forge::pr_create_tool());
    }
    for (auto& t : tools) {
        if (auto r = registry.add(std::move(t)); !r) {
            return r;
        }
    }
    return {};
}

} // namespace lol::tools
