#pragma once

// Doubles for the skill and undo tools' collaborators.

#include "lol/tools/skill.hpp"
#include "lol/tools/undo.hpp"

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

class FakeSnapshots final : public tools::Snapshots {
public:
    std::expected<tools::Restored, std::string> next;
    std::vector<int> calls;

    std::expected<std::uint64_t, std::string>
    before_write(std::string_view /*agent*/,
                 std::uint64_t /*step*/,
                 const std::filesystem::path& /*path*/,
                 std::optional<std::string_view> /*old*/) override {
        return 0;
    }

    std::expected<void, std::string> written(std::uint64_t /*record*/,
                                             std::string_view /*bytes*/) override {
        return {};
    }

    void not_written(std::uint64_t /*record*/) override {}

    void ran_command(std::string_view /*agent*/, std::uint64_t /*step*/) override {}

    std::expected<tools::Restored, std::string> restore(int steps,
                                                        std::string_view /*agent*/) override {
        calls.push_back(steps);
        return next;
    }
};

} // namespace lol::test
