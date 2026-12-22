#pragma once

#include "lol/app/gate_baseline.hpp"
#include "lol/app/shell.hpp"
#include "lol/guards/guards.hpp"

#include <boost/asio/awaitable.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// What a run did to the checks that grade it (09 § No gate loosening): a test skipped, a warning
// silenced, a floor lowered.
namespace lol::app {

// The checks the tree loosens against `commit` (09 § No gate loosening), nullopt when git does
// not say. The diff is scanned file by file as git streams it, however large; the new files one
// at a time.
[[nodiscard]] boost::asio::awaitable<std::optional<std::vector<guards::Loosening>>>
loosened_since(ProcessShell& shell, std::filesystem::path cwd, std::string commit);

// What the run loosened since `start`, a `- file:line what` row each: not what it took in with a
// merge, a pull or a rebase (gate_baseline), nor what `before` holds, the tree's own at the start.
// Empty when it is nothing, or git does not say (nullopt: nor did it then).
[[nodiscard]] boost::asio::awaitable<std::string>
loosened_rows(ProcessShell& shell,
              std::filesystem::path cwd,
              RunStart start,
              std::optional<std::vector<guards::Loosening>> before);

} // namespace lol::app
