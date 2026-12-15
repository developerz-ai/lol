// skill (contracts § 3): loads a skill body by name, with {{scratch_dir}} filled.

#include "lol/tools/skill.hpp"

#include "lol/tools/builtin.hpp"
#include "lol/tools/services.hpp"

#include <format>
#include <string_view>

namespace lol::tools {

namespace {

constexpr std::string_view kScratch = "{{scratch_dir}}";

boost::asio::awaitable<ToolResult> run_skill(const Args& args, Ctx& ctx) {
    const std::string_view name = args.at("name").as_string();
    const auto* skills = ctx.services.skills;
    if (skills == nullptr) {
        co_return fail("skill: no skills index loaded");
    }
    auto body = skills->find(name);
    if (!body) {
        std::string names;
        for (const auto& n : skills->names()) {
            names += names.empty() ? "" : ", ";
            names += n;
        }
        co_return fail(
            std::format("unknown skill {}; available: {}", name, names.empty() ? "(none)" : names));
    }
    std::string text = std::move(body->text);
    const auto scratch = ctx.scratch_dir.string();
    for (auto pos = text.find(kScratch); pos != std::string::npos;
         pos = text.find(kScratch, pos + scratch.size())) {
        text.replace(pos, kScratch.size(), scratch);
    }
    if (!body->dir.empty()) {
        text = std::format(
            "[skill {}: relative paths resolve against {}]\n\n{}", name, body->dir.string(), text);
    }
    co_return ok(std::move(text));
}

} // namespace

Tool skill_tool() {
    return Tool{
        .name = "skill",
        .description =
            "Load a skill's full instructions by name (the skills index in the system prompt lists "
            "name + one line each). Load it when its trigger matches the task, then follow it.",
        .schema = schema(R"({
            "type": "object",
            "properties": {
                "name": {"type": "string", "description": "the skill's name from the index"}
            },
            "required": ["name"]
        })"),
        .run = run_skill,
    };
}

} // namespace lol::tools
