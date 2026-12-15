#pragma once

// Where the skill tool finds skill bodies. The agent's imports build the index (project > user >
// built-in, 08 § Skills) and the app hands it over as a SkillSource.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools {

struct SkillBody {
    std::string text;          // SKILL.md as written, placeholders unfilled
    std::filesystem::path dir; // the skill's dir: relative paths inside resolve against it
};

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
