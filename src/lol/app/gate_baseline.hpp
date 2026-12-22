#pragma once

#include "lol/app/shell.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <expected>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

// What the run's changes are told from (09 § No gate loosening). Not the commit it started on: a
// run merges the base in, pulls, rebases, lands its own PR, and what others changed meanwhile is
// theirs.
namespace lol::app {

// Where a run began.
struct RunStart {
    std::string commit{}; // HEAD then (the empty tree in a repo without commits)
    std::chrono::system_clock::time_point at{}; // the reflog tells what was made here since
    std::vector<std::string> landed{};          // heads of the PRs of the run
};

struct GateBaseline {
    std::string tree{};   // for `git diff <tree>`: the files as they would be without the run
    bool commits = false; // HEAD is not the commit of the start
    // Files that one side deleted and the other changed: nothing is said about them.
    std::set<std::string, std::less<>> unknown{};
};

// Which commits are the run's is what git recorded, never a guess from names or dates: the entries
// of this checkout's reflog that made a commit since the start, those of the repository's other
// branches that no remote's default branch holds (a worker's), and the PRs in `start.landed`, which
// came back as a merge, as one squashed commit or as copies that kept their author line. Every
// other commit counts as taken in. Git puts the sides together (`git merge-tree`, 2.38 or newer);
// what it writes are objects no ref names. An error says why it cannot be told: a rebase that is
// not finished, a cherry-pick whose conflict was settled by hand, a reflog that is off.
[[nodiscard]] boost::asio::awaitable<std::expected<GateBaseline, std::string>>
gate_baseline(ProcessShell& shell, std::filesystem::path cwd, RunStart start);

} // namespace lol::app
