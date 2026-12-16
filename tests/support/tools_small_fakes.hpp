#pragma once

// Doubles for the skill tool's collaborator.

#include "lol/tools/skill.hpp"

#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lol::test {

class FakeSkills final : public tools::SkillSource {
public:
    void add(std::string name, std::string text, std::filesystem::path dir = {}) {
        skills_[std::move(name)] = tools::SkillBody{.text = std::move(text), .dir = std::move(dir)};
    }

    [[nodiscard]] std::optional<tools::SkillBody> find(std::string_view name) const override {
        const auto it = skills_.find(std::string(name));
        return it == skills_.end() ? std::nullopt : std::optional(it->second);
    }

    [[nodiscard]] std::vector<std::string> names() const override {
        std::vector<std::string> out;
        out.reserve(skills_.size());
        for (const auto& [n, unused] : skills_) {
            out.push_back(n);
        }
        return out;
    }

private:
    std::map<std::string, tools::SkillBody> skills_;
};

} // namespace lol::test
