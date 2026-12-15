#pragma once

#include "lol/agent/imports.hpp"
#include "lol/agent/ports.hpp"
#include "lol/prompt/library.hpp"
#include "lol/prompt/render.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

// System prompt assembly, cached prefix first (docs/idea/03 § Context assembly):
// lol's prompt → environment → project instructions → skill index.
namespace lol::agent {

struct Environment {
    std::string cwd;
    std::string tree; // 2-level listing
    std::string git;  // branch + status summary, or why there is none
    std::string os;
    std::string date;
    std::string model;
    std::string staff;

    [[nodiscard]] std::string render() const;
};

inline constexpr std::size_t kTreeEntries = 200;

// Two levels below `dir`, dirs first then files, sorted; VCS and dependency dirs are named but
// not entered. Past `max_entries` the rest is counted, not listed.
[[nodiscard]] std::string list_tree(const std::filesystem::path& dir,
                                    std::size_t max_entries = kTreeEntries);

[[nodiscard]] boost::asio::awaitable<Environment>
probe_environment(Shell& shell, std::filesystem::path cwd, std::string model, std::string staff);

// Everything discovered in the repo and the user's home, once per session.
struct ProjectContext {
    imports::Roots roots;
    imports::InstructionSet instructions;
    imports::CommandCatalog commands;
    imports::RoleCatalog roles;
    imports::SkillCatalog skills;
    imports::McpConfig mcp;

    [[nodiscard]] static ProjectContext discover(const imports::Roots& roots,
                                                 const prompt::Library& library);
};

// `claude-opus-5-5` → `claude`, `z-ai/glm-5.4` → `glm`: picks `prompts/models/<family>.md`.
[[nodiscard]] std::string model_family(std::string_view model_id);

[[nodiscard]] std::expected<std::string, prompt::RenderError>
system_prompt(const prompt::Library& library,
              const Environment& env,
              const ProjectContext& project,
              std::string_view scratch_dir);

} // namespace lol::agent
