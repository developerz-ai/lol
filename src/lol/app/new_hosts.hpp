#pragma once

#include "lol/agent/user_work.hpp"
#include "lol/app/gate_baseline.hpp"
#include "lol/app/shell.hpp"
#include "lol/guards/hosts.hpp"

#include <boost/asio/awaitable.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// Whom the run's code talks to now that it did not before (03 § Never stops early): a
// fact for the judge and for whoever reads the report, never a refusal.
namespace lol::app {

using Hosts = std::vector<guards::HostUse>;

// The hosts that what is not committed on top of `commit` names, new files included, and those it
// takes out (line 0): at the start of a run, the user's own. nullopt: git does not say, or there
// are more new files than `limits` lets it read, since the run's first change waits for this.
[[nodiscard]] boost::asio::awaitable<std::optional<Hosts>>
hosts_since(ProcessShell& shell,
            std::filesystem::path cwd,
            std::string commit,
            agent::UserWorkLimits limits = {});

// `New hosts in the code: open-rates.api (rates.py:3); removed: rates.internal`: the hosts of
// strangers that the run put into the code, in the tree or only in a commit, and that the
// repository nowhere held before, nor `before`; removed are those that no code in the tree names
// any more, and `No longer in the code: rates.internal` tells them alone. What a merge or a pull
// brought in is not the run's (gate_baseline). Of new files past `limits` nothing is told. Empty
// when there is none, or git does not say (nullopt: nor did it then).
[[nodiscard]] boost::asio::awaitable<std::string> new_hosts(ProcessShell& shell,
                                                            std::filesystem::path cwd,
                                                            RunStart start,
                                                            std::optional<Hosts> before,
                                                            agent::UserWorkLimits limits = {});

} // namespace lol::app
