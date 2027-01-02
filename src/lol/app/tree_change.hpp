#pragma once

#include "lol/app/gate_baseline.hpp"
#include "lol/app/shell.hpp"
#include "lol/guards/guards.hpp"
#include "lol/guards/hosts.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// What changed in a checkout, for all who ask it something: which checks it loosened
// (loosened.hpp), whom the code calls now (new_hosts.hpp). Git walks every file to answer, half a
// second in a big repository, so one look serves them all.
namespace lol::app {

struct TreeChange {
    std::vector<guards::Loosening> loosened{}; // the checks its diff loosens
    std::vector<guards::FloorMove> floors{};   // the coverage floors it moves, up or down
    guards::HostScanner::Change hosts{};       // whom it adds and takes out
    std::filesystem::path top{};               // the checkout, which the files are named from
    std::vector<std::string> fresh{};          // the files git does not track, which no diff holds
    bool every_fresh = true;                   // `fresh` names them all
};

// The files as they are against `commit` (empty: nothing). The diff is scanned as git streams it,
// however large. nullopt when git does not say; the log tells why.
[[nodiscard]] boost::asio::awaitable<std::optional<TreeChange>>
tree_change(ProcessShell& shell, std::filesystem::path cwd, std::string commit);

// What a run changed since its start, others' merged work left out.
struct RunChange {
    std::string since{}; // the commit of the start; empty: there was no repository
    std::expected<GateBaseline, std::string> baseline{};
    // Against the baseline's tree: the files as they are, and, where the run committed, HEAD. What
    // a commit holds and the tree does not is what a PR would bring. nullopt: git does not say.
    std::optional<TreeChange> now{};
    TreeChange committed{};
};

[[nodiscard]] boost::asio::awaitable<RunChange>
run_change(ProcessShell& shell, std::filesystem::path cwd, RunStart start);

} // namespace lol::app
