#include "lol/app/unpushed.hpp"

#include "lol/agent/history.hpp"
#include "lol/app/log.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <format>
#include <ranges>
#include <utility>
#include <vector>

namespace lol::app {

boost::asio::awaitable<std::string>
not_pushed(ProcessShell& shell, std::filesystem::path cwd, RunStart start) {
    constexpr std::size_t kShown = 5;
    constexpr std::string_view kTo = "to ";
    if (start.commit.empty()) {
        co_return std::string{};
    }
    std::string landed;
    for (const auto& sha : start.landed) { // its branch may be gone, and with it the remote's
        landed += sha.find_first_not_of("0123456789abcdef") == sha.npos ? " " + sha : "";
    }
    // One question while there is nothing to tell.
    const auto r = co_await shell.run(
        std::format(
            "c=$(git rev-list --abbrev-commit --ignore-missing --since={} {}..HEAD --not "
            "--remotes{}) || exit; [ -n \"$c\" ] || exit 0; printf '%s\\n' \"$c\"; "
            "echo \"{}$(git branch --show-current)\"; git remote | sed 's/^/{}/'",
            std::chrono::duration_cast<std::chrono::seconds>(start.at.time_since_epoch()).count(),
            start.commit,
            landed,
            kTo,
            kTo),
        std::move(cwd));
    if (!r || r->exit_code != 0) {
        log::warn("commits not pushed: git: {}", r ? r->output : r.error());
        co_return std::string{};
    }
    std::vector<std::string_view> commits;
    std::vector<std::string_view> places; // the branch, empty when HEAD is on none, then remotes
    for (const auto part : std::views::split(r->output, '\n')) {
        const std::string_view row{part};
        if (row.starts_with(kTo)) {
            places.push_back(row.substr(kTo.size()));
        } else if (!row.empty() && row.find_first_not_of("0123456789abcdef") == row.npos) {
            commits.push_back(row); // else a warning of git's
        }
    }
    if (commits.empty() || places.size() < 2) {
        co_return std::string{};
    }
    std::string out = "Committed, not pushed:";
    for (std::size_t i = 0; i < std::min(commits.size(), kShown); ++i) {
        out += std::format("{} {}", i > 0 ? "," : "", commits[i]);
    }
    if (commits.size() > kShown) {
        out += std::format(" and {} more", commits.size() - kShown);
    }
    out += " (";
    for (std::size_t i = places[0].empty() ? 1 : 0; i < places.size(); ++i) {
        out += std::format("{}{}", out.ends_with('(') ? "" : ", ", places[i]);
    }
    co_return out + ").";
}

bool says_not_to_push(std::string_view said) {
    static constexpr std::array<std::string_view, 6> kNot{
        "no push", "not push", "don't push", "dont push", "never push", "without push"};
    const auto text = agent::folded(said);
    return std::ranges::any_of(kNot, [&text](std::string_view no) { return text.contains(no); });
}

} // namespace lol::app
