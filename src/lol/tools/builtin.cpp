#include "lol/tools/builtin.hpp"

#include "lol/tools/services.hpp"

#include <array>
#include <format>
#include <string_view>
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

std::vector<std::string> unmet_needs(const Registry& registry, const Services& services) {
    struct Need {
        std::string_view tool;
        std::string_view service;
        bool met;
    };

    const std::array needs{
        Need{"bash", "the heavy queue", services.heavy != nullptr || services.bash.external_heavy},
        Need{"skill", "the skills index", services.skills != nullptr},
        Need{"undo", "snapshots", services.snapshots != nullptr},
        Need{"web", "an HTTP client", services.http != nullptr},
        Need{"web", "a search backend", services.search != nullptr},
        Need{"web", "a summarizer", services.summarizer != nullptr},
        Need{"pr", "gh", services.gh != nullptr},
        Need{"pr_write", "gh", services.gh != nullptr},
    };
    std::vector<std::string> missing;
    for (const auto& need : needs) {
        if (!need.met && registry.find(need.tool) != nullptr) {
            missing.push_back(std::format("{} needs {}", need.tool, need.service));
        }
    }
    return missing;
}

} // namespace lol::tools
