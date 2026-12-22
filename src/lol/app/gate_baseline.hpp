#pragma once

#include "lol/app/shell.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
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
    std::chrono::system_clock::time_point at{}; // what was written before it is not the run's
    std::vector<std::string> landed{};          // heads of the PRs the run opened or merged
};

struct GateBaseline {
    std::string tree{};   // for `git diff <tree>`: the files as they would be without the run
    bool commits = false; // HEAD holds commits the start did not
    // Files both sides changed in a way lol could not put together: nothing is said about them.
    std::set<std::string, std::less<>> unknown{};
};

// Every commit HEAD took in since it left the line of `start` is replayed onto their common
// ancestor, but for the run's own. A commit is the run's when it was written in this checkout (or
// on one of `start.landed`, or on a branch no remote has) after the start; one that GitHub made of
// it, when its files are what the run had committed. The tree is written to the repository's
// objects, where git's gc drops it; no ref, index or file of the checkout changes. An error when
// git does not say.
[[nodiscard]] boost::asio::awaitable<std::expected<GateBaseline, std::string>>
gate_baseline(ProcessShell& shell, std::filesystem::path cwd, RunStart start);

} // namespace lol::app
