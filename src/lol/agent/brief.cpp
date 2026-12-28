#include "lol/agent/brief.hpp"

#include "lol/agent/files.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <ranges>
#include <utility>

namespace lol::agent {

namespace {

// Each run of whitespace and control characters as one space: an entry is one line of a list.
std::string one_line(std::string_view text) {
    std::string out;
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if (std::isspace(u) == 0 && std::iscntrl(u) == 0) {
            out += c;
        } else if (!out.empty() && out.back() != ' ') {
            out += ' ';
        }
    }
    if (out.ends_with(' ')) {
        out.pop_back();
    }
    return out;
}

// `entries` as lines, the newest first; those that say nothing are none.
std::vector<std::string> newest_first(const std::vector<std::string>& entries) {
    std::vector<std::string> out;
    for (const auto& entry : entries | std::views::reverse) {
        if (const auto text = one_line(entry); !text.empty()) {
            out.push_back(std::format("- {}\n", text));
        }
    }
    return out;
}

} // namespace

std::string member_skills(std::span<const imports::SkillDef> skills, bool plans) {
    static constexpr std::array<std::string_view, 6> kForMain{
        "deep-dive", "feature", "hive", "init", "planx", "status-report"};
    const auto index = imports::render_skill_index(skills);
    std::string out;
    for (std::string_view rest = index; !rest.empty();) {
        const auto line = next_piece(rest, '\n');
        const auto name = trim_chars(line.substr(0, line.find(':')), "- ");
        const bool of_repo = std::ranges::any_of(
            skills, [&](const imports::SkillDef& s) { return s.name == name && !s.builtin; });
        if (std::ranges::contains(kForMain, name) && !of_repo && !(plans && name == "planx")) {
            continue;
        }
        out += line;
        out += '\n';
    }
    return out;
}

std::expected<std::string, prompt::RenderError> render_brief(std::string_view brief_template,
                                                             const BriefFacts& facts) {
    const std::string_view why =
        facts.why.empty() ? "not stated by the coordinator: infer it from the task, and say so in "
                            "your report"
                          : facts.why;
    // Without files_owned it writes nowhere (every write is refused), but in its own worktree.
    const auto files =
        facts.read_only && !facts.files.empty()
            ? std::format("{} only: your report file. Write your findings there; your "
                          "final message is a few lines that point to it",
                          facts.files)
        : !facts.files.empty()
            ? std::string(facts.files) +
                  (facts.shared.empty() ? std::string{} : std::format(" (but {})", facts.shared))
        : !facts.worktree.empty() ? std::string("every file of your worktree")
                                  : std::string("none: you are read-only, report what you find");
    const auto worktree =
        facts.worktree.empty()
            ? std::string("none")
            : std::format(
                  "{} (branch lol/{}), at {}", facts.worktree_dir, facts.worktree, facts.cwd);
    const std::array vars{
        prompt::Var{"role", facts.role},
        prompt::Var{"why", why},
        prompt::Var{"files_owned", files},
        prompt::Var{"roster", facts.roster},
        prompt::Var{"worktree", worktree},
        prompt::Var{"environment", facts.environment},
        prompt::Var{"project_instructions",
                    facts.instructions.empty() ? "(none found)" : facts.instructions},
        prompt::Var{"skills_index", facts.skills.empty() ? "(none)" : facts.skills}};
    return prompt::render(brief_template, vars);
}

std::string learned_block(const Learned& learned, const std::filesystem::path& cwd) {
    struct List {
        std::string_view title;
        std::vector<std::string> lines;
        std::size_t shown = 0;
    };

    std::array lists{List{"Tried and failed:\n", newest_first(learned.tried_failed)},
                     List{"Works:\n", newest_first(learned.works)}};
    auto left = lists[0].lines.size() + lists[1].lines.size();
    if (left == 0) {
        return {};
    }
    const auto more = [](std::size_t n) { return std::format("({} more in that file)\n", n); };
    const auto below = learned.from.lexically_relative(cwd);
    const auto& from = below.empty() || *below.begin() == ".." ? learned.from : below;
    auto out = std::format("# What this run learned already (from {})\n", from.generic_string());
    auto used = out.size() + more(left).size();
    for (const auto& list : lists) {
        used += list.lines.empty() ? 0 : list.title.size();
    }
    // In turn, so a long list of one kind leaves room for the other. One that does not fit ends its
    // list: an older entry in its place could be the very thing it corrects.
    for (bool added = true; std::exchange(added, false);) {
        for (auto& list : lists) {
            if (list.shown < list.lines.size() &&
                used + list.lines[list.shown].size() <= kLearnedBytes) {
                used += list.lines[list.shown++].size();
                --left;
                added = true;
            }
        }
    }
    for (const auto& list : lists) {
        out += list.shown == 0 ? std::string_view{} : list.title;
        for (const auto& line : std::span(list.lines).first(list.shown)) {
            out += line;
        }
    }
    if (left > 0) {
        out += more(left);
    }
    out.pop_back(); // the last line break
    return out;
}

} // namespace lol::agent
