#include "lol/app/work_elsewhere.hpp"

#include "lol/app/log.hpp"
#include "lol/app/pulser.hpp"
#include "lol/app/session.hpp"
#include "lol/app/worktree.hpp"
#include "lol/app/worktree_git.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <span>
#include <string_view>

namespace lol::app {

namespace fs = std::filesystem;

namespace {

bool inside(const fs::path& path, const fs::path& dir) {
    const auto rel = path.lexically_normal().lexically_relative(dir.lexically_normal());
    return !rel.empty() && *rel.begin() != "..";
}

// Whether a command that wrote `named` meant the worktree at `path`. Where it ran is not known, so
// `../x` and `x` are any worktree that ends in `/x`.
bool means(const std::string& named, const fs::path& path) {
    auto text = fs::path{named}.lexically_normal().generic_string();
    for (const std::string_view up : {"~/", "../", "./"}) {
        while (text.starts_with(up)) {
            text.erase(0, up.size());
        }
    }
    while (text.ends_with('/')) {
        text.pop_back();
    }
    const auto full = path.generic_string();
    return !text.empty() &&
           (full == text || full.ends_with(text.starts_with('/') ? text : "/" + text));
}

} // namespace

std::string work_elsewhere(Session& session, const fs::path& here) {
    const RunCommand run = [&session](std::span<const std::string> argv, const fs::path& cwd) {
        return run_command(argv, cwd, probe_limit(), session.harness_owner());
    };
    const auto& tree = session.repo_root();
    std::string own; // the session's worktree
    if (tree.string().contains("/.claude/worktrees/") && !inside(here, tree)) {
        if (const auto left = work_left(tree, run)) {
            own = std::format("The work is in {}. This checkout has none of it.", *left);
        }
    }
    const auto named = session.facts()->trees();
    if (named.empty()) {
        return own;
    }
    const auto listed = worktrees::list_worktrees(tree, run);
    if (!listed) {
        log::warn("worktrees: {}", listed.error().message);
        return own;
    }
    const auto prs = session.facts()->ledger().entries();
    std::string others;
    for (const auto& wt : *listed | std::views::drop(1)) { // the main checkout is first
        const bool opened =
            std::ranges::any_of(named, [&wt](const std::string& n) { return means(n, wt.path); });
        if (!opened || inside(here, wt.path) || (!own.empty() && inside(tree, wt.path))) {
            continue;
        }
        // Its PR says where the work is, but for what is not committed.
        if (std::ranges::any_of(prs, [&wt](const agent::PrEntry& pr) {
                return !pr.head_sha.empty() && wt.head.starts_with(pr.head_sha);
            })) {
            const std::array<std::string, 4> status{
                "git", "status", "--porcelain", "--untracked-files=normal"};
            if (const auto dirty = run(status, wt.path); !dirty || dirty->out.empty()) {
                continue;
            }
        }
        if (const auto left = work_left(wt.path, run)) {
            others += (others.empty() ? "" : "; ") + *left;
        }
    }
    if (others.empty()) {
        return own;
    }
    return own.empty() ? std::format("Not in this checkout: {}.", others)
                       : std::format("{} Nor of what is in {}.", own, others);
}

} // namespace lol::app
