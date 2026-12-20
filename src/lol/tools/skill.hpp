#pragma once

// Where the skill tool finds skill bodies. The agent's imports build the index (project > user >
// built-in, 08 § Skills) and the app hands it over as a SkillSource.

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools {

struct SkillBody {
    std::string text;          // SKILL.md as written, placeholders unfilled
    std::filesystem::path dir; // the skill's dir: relative paths inside resolve against it
};

// The built-in commands the skill tool loads by name when no skill has it (`skill {name:
// "planx ship the v2 api"}`): their prompt with `{{args}}` filled by the rest of the name. The
// skills index lists them beside the skills, each with its one line.
struct CommandSkill {
    std::string_view name;
    std::string_view line;
};

[[nodiscard]] std::span<const CommandSkill> command_skills() noexcept;

class SkillSource {
public:
    SkillSource() = default;
    SkillSource(const SkillSource&) = delete;
    SkillSource& operator=(const SkillSource&) = delete;
    SkillSource(SkillSource&&) = delete;
    SkillSource& operator=(SkillSource&&) = delete;
    virtual ~SkillSource() = default;

    [[nodiscard]] virtual std::optional<SkillBody> find(std::string_view name) const = 0;
    [[nodiscard]] virtual std::vector<std::string> names() const = 0;
};

} // namespace lol::tools
