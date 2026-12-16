#include "lol/agent/context.hpp"

#include <sys/utsname.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <format>
#include <ranges>
#include <string_view>
#include <system_error>
#include <vector>

namespace lol::agent {

namespace fs = std::filesystem;

namespace {

constexpr std::array kOpaqueDirs = {
    std::string_view{".git"},
    std::string_view{"node_modules"},
    std::string_view{"tmp"},
    std::string_view{"build"},
    std::string_view{"target"},
    std::string_view{".venv"},
    std::string_view{"dist"},
    std::string_view{"__pycache__"},
};

struct Listing {
    std::vector<std::string> dirs;
    std::vector<std::string> files;
};

Listing list_dir(const fs::path& dir) {
    Listing l;
    std::error_code ec;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator();
         it.increment(ec)) {
        std::error_code tec;
        auto name = it->path().filename().string();
        if (it->is_directory(tec)) {
            l.dirs.push_back(std::move(name));
        } else {
            l.files.push_back(std::move(name));
        }
    }
    std::ranges::sort(l.dirs);
    std::ranges::sort(l.files);
    return l;
}

std::string os_name() {
    utsname u{};
    if (::uname(&u) != 0) {
        return "linux";
    }
    return std::format("{} {} {}",
                       std::string_view(u.sysname),
                       std::string_view(u.release),
                       std::string_view(u.machine));
}

} // namespace

std::string Environment::render() const {
    return std::format("- cwd: {}\n- OS: {}\n- date: {}\n- model: {}\n- staff: {}\n- git: {}\n"
                       "- tree (2 levels):\n{}",
                       cwd,
                       os,
                       date,
                       model,
                       staff,
                       git,
                       tree);
}

std::string list_tree(const fs::path& dir, std::size_t max_entries) {
    std::string out;
    std::size_t shown = 0;
    std::size_t hidden = 0;
    auto line = [&](std::string_view indent, std::string_view name) {
        if (shown >= max_entries) {
            ++hidden;
            return;
        }
        out += std::format("{}{}\n", indent, name);
        ++shown;
    };
    auto top = list_dir(dir);
    for (const auto& d : top.dirs) {
        line("  ", d + "/");
        if (std::ranges::find(kOpaqueDirs, d) != kOpaqueDirs.end()) {
            continue;
        }
        auto sub = list_dir(dir / d);
        for (const auto& sd : sub.dirs) {
            line("    ", sd + "/");
        }
        for (const auto& sf : sub.files) {
            line("    ", sf);
        }
    }
    for (const auto& f : top.files) {
        line("  ", f);
    }
    if (hidden > 0) {
        out += std::format("  … {} more entries (use glob)\n", hidden);
    }
    return out;
}

boost::asio::awaitable<Environment>
probe_environment(Shell& shell, fs::path cwd, std::string model, std::string staff) {
    Environment env;
    env.cwd = cwd.string();
    env.tree = list_tree(cwd);
    env.os = os_name();
    env.date = std::format("{:%Y-%m-%d}",
                           std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now()));
    env.model = std::move(model);
    env.staff = std::move(staff);
    // One git process for the branch and the counts: the first request waits for it.
    auto status = co_await shell.run("git status --porcelain=v2 --branch", cwd);
    if (!status) {
        env.git = std::format("unknown (git status: {})", status.error());
        co_return env;
    }
    if (status->exit_code != 0) {
        env.git = "not a git repository";
        co_return env;
    }
    constexpr std::string_view kHead = "# branch.head ";
    std::string_view branch = "HEAD";
    std::size_t modified = 0;
    std::size_t untracked = 0;
    for (const auto part : std::views::split(std::string_view{status->output}, '\n')) {
        const std::string_view line{part};
        if (line.starts_with(kHead)) {
            const auto name = line.substr(kHead.size());
            branch = name == "(detached)" ? "HEAD" : name;
        } else if (line.starts_with("? ")) {
            ++untracked;
        } else if (line.starts_with("1 ") || line.starts_with("2 ") || line.starts_with("u ")) {
            ++modified;
        }
    }
    env.git = std::format("branch {}, {} changed, {} untracked", branch, modified, untracked);
    co_return env;
}

ProjectContext ProjectContext::discover(const imports::Roots& roots,
                                        const prompt::Library& library) {
    return ProjectContext{roots,
                          imports::InstructionSet::discover(roots),
                          imports::discover_commands(roots),
                          imports::discover_roles(roots),
                          imports::discover_skills(roots, library),
                          imports::discover_mcp(roots)};
}

std::string model_family(std::string_view model_id) {
    auto slash = model_id.rfind('/');
    auto name = slash == std::string_view::npos ? model_id : model_id.substr(slash + 1);
    auto end = name.find_first_of("-_.:0123456789 ");
    std::string family(name.substr(0, end));
    std::ranges::transform(
        family, family.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return family;
}

std::expected<std::string, prompt::RenderError> system_prompt(const prompt::Library& library,
                                                              const Environment& env,
                                                              const ProjectContext& project,
                                                              std::string_view scratch_dir) {
    auto tmpl = library.get("prompts/system.md");
    if (!tmpl) {
        return std::unexpected(prompt::RenderError{"prompts/system.md is not embedded"});
    }
    auto environment = env.render();
    auto instructions = project.instructions.render();
    if (instructions.empty()) {
        instructions = "(none found)";
    }
    std::string problems;
    auto note = [&](std::span<const imports::Listed> list) {
        for (const auto& p : list) {
            problems += std::format("- {}: {}\n", p.path, p.why);
        }
    };
    note(project.commands.problems);
    note(project.roles.problems);
    note(project.skills.problems);
    note(project.mcp.problems);
    if (!problems.empty()) {
        instructions += "\nAgent files lol could not load:\n" + problems;
    }
    auto skills = imports::render_skill_index(project.skills.skills);
    std::array vars{prompt::Var{"environment", environment},
                    prompt::Var{"project_instructions", instructions},
                    prompt::Var{"skills_index", skills},
                    prompt::Var{"scratch_dir", scratch_dir}};
    auto out = prompt::render(*tmpl, vars);
    if (!out) {
        return out;
    }
    auto addon = library.get(std::format("prompts/models/{}.md", model_family(env.model)));
    if (addon) {
        *out += "\n\n";
        *out += *addon;
    }
    return out;
}

} // namespace lol::agent
