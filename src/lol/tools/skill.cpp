// skill (contracts § 3): loads a skill body by name, with {{scratch_dir}} and {{scratchpad}}
// filled; a built-in command (planx, feature, init) loads the same way when no skill has its name.

#include "lol/tools/skill.hpp"

#include "lol/embedded.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/services.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace lol::tools {

namespace {

constexpr std::string_view kScratch = "{{scratch_dir}}";
constexpr std::string_view kScratchpad = "{{scratchpad}}";
constexpr std::string_view kArgs = "{{args}}";

constexpr std::array<CommandSkill, 3> kCommands{{
    {.name = "feature", .line = "take one change from idea to merged PRs: build, prove, land"},
    {.name = "init", .line = "write or refresh this repo's CLAUDE.md from the code"},
    {.name = "planx", .line = "write a plan another agent executes: findings, decisions, PRs"},
}};

void fill(std::string& text, std::string_view placeholder, std::string_view value) {
    for (auto pos = text.find(placeholder); pos != std::string::npos;
         pos = text.find(placeholder, pos + value.size())) {
        text.replace(pos, placeholder.size(), value);
    }
}

// A built-in command's prompt, embedded at build time (prompts/commands/<name>.md).
std::optional<SkillBody> command_body(std::string_view name) {
    if (!std::ranges::contains(kCommands, name, &CommandSkill::name)) {
        return std::nullopt;
    }
    const auto text = embedded::get(std::format("prompts/commands/{}.md", name));
    if (!text) {
        return std::nullopt;
    }
    return SkillBody{.text = std::string(*text), .dir = {}};
}

boost::asio::awaitable<ToolResult> run_skill(const Args& args, Ctx& ctx) {
    // "planx ship the v2 api": the name, then what a command takes as its args.
    std::string_view name = args.at("name").as_string();
    std::string_view rest;
    if (const auto space = name.find(' '); space != std::string_view::npos) {
        rest = name.substr(space + 1);
        name = name.substr(0, space);
    }
    const auto* skills = ctx.services.skills;
    auto body = skills != nullptr ? skills->find(name) : std::nullopt;
    bool command = false;
    if (!body) {
        body = command_body(name);
        command = body.has_value();
    }
    if (!body) {
        if (skills == nullptr) {
            co_return fail("skill: no skills index loaded");
        }
        std::string names;
        for (const auto& n : skills->names()) {
            names += names.empty() ? "" : ", ";
            names += n;
        }
        for (const auto& c : kCommands) {
            names += names.empty() ? "" : ", ";
            names += c.name;
        }
        co_return fail(std::format("unknown skill {}; available: {}", name, names));
    }
    std::string text = std::move(body->text);
    fill(text, kScratch, ctx.scratch_dir.string());
    fill(text, kScratchpad, ctx.scratchpad.string());
    if (command) {
        fill(text, kArgs, rest);
    }
    if (!body->dir.empty()) {
        text = std::format(
            "[skill {}: relative paths resolve against {}]\n\n{}", name, body->dir.string(), text);
    }
    co_return ok(std::move(text));
}

} // namespace

std::span<const CommandSkill> command_skills() noexcept {
    return kCommands;
}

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
