#include "lol/app/unpushed.hpp"

#include "lol/agent/commands.hpp"
#include "lol/agent/history.hpp"
#include "lol/app/log.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <format>
#include <ranges>
#include <set>
#include <utility>
#include <vector>

namespace lol::app {

namespace {

// Whether a fetch refspec, `+refs/heads/*:refs/remotes/origin/*`, gives `branch` a remote-tracking
// branch: only then does a push of it leave a trace here. With HEAD on no branch nobody knows under
// which name it was pushed, so `branch` is empty and the refspec has to cover them all.
bool tracks(std::string_view refspec, std::string_view branch) {
    refspec.remove_prefix(refspec.starts_with('+') ? 1 : 0);
    const auto colon = refspec.find(':');
    if (colon == refspec.npos || !refspec.substr(colon + 1).starts_with("refs/remotes/")) {
        return false;
    }
    const auto from = refspec.substr(0, colon);
    const auto ref = std::format("refs/heads/{}", branch);
    const auto star = from.find('*');
    if (star == from.npos) {
        return from == ref;
    }
    const auto rest = from.substr(star + 1);
    return ref.size() >= star + rest.size() && ref.starts_with(from.substr(0, star)) &&
           ref.ends_with(rest);
}

bool is_sha(std::string_view word) {
    return !word.empty() && word.find_first_not_of("0123456789abcdef") == word.npos;
}

} // namespace

boost::asio::awaitable<std::vector<std::string>>
only_here(ProcessShell& shell, std::filesystem::path cwd, std::string branch, std::string head) {
    std::vector<std::string> out;
    if (!is_sha(head)) {
        co_return out;
    }
    const auto r = co_await shell.run(
        std::format("name={}; b=refs/heads/$name; h={}; "
                    "git rev-parse -q --verify \"$b\" >/dev/null || exit 0; "
                    "git cat-file -e \"$h^{{commit}}\" 2>/dev/null || h=; "
                    "[ -n \"$h$(git for-each-ref \"refs/remotes/*/$name\")\" ] || exit 0; "
                    "c=$(git log --no-merges --format='%h %H %s' \"$b\" --not $h --remotes && "
                    // A merge is work where it says what neither side does: a resolved conflict.
                    "for m in $(git rev-list --merges \"$b\" --not $h --remotes); do "
                    "[ -z \"$(git diff-tree --cc --no-commit-id \"$m\")\" ] || "
                    "git log -1 --format='%h %H %s' \"$m\"; done) || "
                    "exit; [ -n \"$c\" ] || exit 0; "
                    "[ -z \"$h\" ] || git cherry \"$h\" \"$b\" || exit; "
                    "printf '%s\\n' \"$c\"",
                    agent::shell_quote(branch),
                    head),
        std::move(cwd));
    if (!r || r->exit_code != 0) {
        log::warn("commits of {} only here: git: {}", branch, r ? r->output : r.error());
        co_return out;
    }
    // `- <sha>` of `git cherry`: the pull request has a copy, from a rebase on the forge. No work
    // is lost with it.
    std::set<std::string_view> copies;
    for (const auto part : std::views::split(r->output, '\n')) {
        const std::string_view row{part};
        const auto id = row.substr(0, row.find(' '));
        const auto rest = row.substr(std::min(row.size(), id.size() + 1));
        const auto sha = rest.substr(0, rest.find(' '));
        if (id == "-") {
            copies.insert(sha);
        } else if (is_sha(id) && is_sha(sha) && !copies.contains(sha)) { // else git's own words
            out.push_back(std::format("{}{}", id, rest.substr(sha.size())));
        }
    }
    co_return out;
}

boost::asio::awaitable<std::string>
not_pushed(ProcessShell& shell, std::filesystem::path cwd, RunStart start) {
    constexpr std::size_t kShown = 5;
    constexpr std::string_view kTo = "to ";
    constexpr std::string_view kBy = "by ";
    if (start.commit.empty()) {
        co_return std::string{};
    }
    std::string landed;
    for (const auto& sha : start.landed) { // its branch may be gone, and with it the remote's
        if (!is_sha(sha)) {
            co_return std::string{}; // nobody can tell which commits it had
        }
        landed += " " + sha;
    }
    // One question while there is nothing to tell. Nor is there with a head that is not here: the
    // forge made it, on top of commits that look as if they had stayed.
    const auto r = co_await shell.run(
        std::format(
            "c=$(git rev-list --abbrev-commit --ignore-missing --since={} {}..HEAD --not "
            "--remotes{}) || exit; [ -n \"$c\" ] || exit 0; "
            "for p in{}; do git cat-file -e \"$p^{{commit}}\" 2>/dev/null || exit 0; done; "
            "printf '%s\\n' \"$c\"; echo \"{}$(git branch --show-current)\"; "
            "git remote | sed 's/^/{}/'; "
            "git config --get-regexp '^remote\\..*\\.fetch$' | sed 's/^/{}/'",
            std::chrono::duration_cast<std::chrono::seconds>(start.at.time_since_epoch()).count(),
            start.commit,
            landed,
            landed,
            kTo,
            kTo,
            kBy),
        std::move(cwd));
    if (!r || r->exit_code != 0) {
        log::warn("commits not pushed: git: {}", r ? r->output : r.error());
        co_return std::string{};
    }
    std::vector<std::string_view> commits;
    std::vector<std::string_view> places;  // the branch, empty when HEAD is on none, then remotes
    std::vector<std::string_view> tracked; // `remote.origin.fetch` of those that track the branch
    for (const auto part : std::views::split(r->output, '\n')) {
        const std::string_view row{part};
        if (row.starts_with(kTo)) {
            places.push_back(row.substr(kTo.size()));
        } else if (row.starts_with(kBy)) {
            const auto gap = row.rfind(' ');
            if (!places.empty() && tracks(row.substr(gap + 1), places[0])) {
                tracked.push_back(row.substr(kBy.size(), gap - kBy.size()));
            }
        } else if (is_sha(row)) {
            commits.push_back(row); // else a warning of git's
        }
    }
    const auto blind = [&tracked](std::string_view remote) {
        return !std::ranges::contains(tracked, std::format("remote.{}.fetch", remote));
    };
    if (commits.empty() || places.size() < 2 ||
        std::ranges::any_of(places | std::views::drop(1), blind)) {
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
        "no push", "do not push", "don't push", "dont push", "never push", "without pushing"};
    static constexpr std::array<std::string_view, 5> kWhat{
        " to ", " the ", " anything ", " it ", " yet "};
    // Where the line ends there or goes on so: `no push notifications arrive` is another matter,
    // and so are `it did not push to origin` and `cannot push`.
    const auto says = [](std::string_view line, std::string_view no) {
        for (auto at = line.find(no); at != line.npos; at = line.find(no, at + 1)) {
            const auto next = line.substr(at + no.size());
            const bool whole = line[at - 1] == ' ' || line[at - 1] == '(';
            const bool ends = next == " " || std::string_view{".,;:!?)\"'"}.contains(next[0]);
            if (whole && (ends || std::ranges::any_of(kWhat, [next](std::string_view what) {
                              return next.starts_with(what);
                          }))) {
                return true;
            }
        }
        return false;
    };
    return std::ranges::any_of(std::views::split(said, '\n'), [&says](const auto& part) {
        const auto line = std::format(" {} ", agent::folded(std::string_view{part}));
        return std::ranges::any_of(kNot, [&](std::string_view no) { return says(line, no); });
    });
}

} // namespace lol::app
