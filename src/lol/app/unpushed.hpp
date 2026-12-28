#pragma once

#include "lol/app/gate_baseline.hpp"
#include "lol/app/shell.hpp"

#include <boost/asio/awaitable.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// What a run committed and kept to itself: "nothing to push" in a report is easily said.
namespace lol::app {

// `Committed, not pushed: 04af8fc (main, origin).`: the run's commits on this branch that no
// remote-tracking branch holds, nor a PR in `start.landed`. Empty: none, no remote to push to, or
// git cannot tell: a push of this branch leaves no trace here (`git clone --depth 1` tracks `main`
// alone), or the head of such a PR is not here.
[[nodiscard]] boost::asio::awaitable<std::string>
not_pushed(ProcessShell& shell, std::filesystem::path cwd, RunStart start);

// The commits of `branch`, checked out here or in any worktree, that are only in this repository:
// on no remote and not in `head`, the head of its pull request; newest first, `04af8fc its subject`
// each. Merges are left out: what they bring is in the base. Empty: none, no such branch, or git
// cannot tell: `head` is not here (the forge made it) and no push of the branch left a trace.
[[nodiscard]] boost::asio::awaitable<std::vector<std::string>>
only_here(ProcessShell& shell, std::filesystem::path cwd, std::string branch, std::string head);

// `don't push`, `no push`, `without pushing`, at the end of what is said or before `to`, `the`,
// `anything`, `it`, `yet`: the user wants the commits to stay here.
[[nodiscard]] bool says_not_to_push(std::string_view said);

} // namespace lol::app
