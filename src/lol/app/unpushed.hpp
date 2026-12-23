#pragma once

#include "lol/app/gate_baseline.hpp"
#include "lol/app/shell.hpp"

#include <boost/asio/awaitable.hpp>

#include <filesystem>
#include <string>
#include <string_view>

// What a run committed and kept to itself: "nothing to push" in a report is easily said.
namespace lol::app {

// `Committed, not pushed: 04af8fc (main, origin).`: the run's commits on this branch that no
// remote-tracking branch holds, nor a PR in `start.landed`. Empty: none, no remote to push to, or
// git does not say.
[[nodiscard]] boost::asio::awaitable<std::string>
not_pushed(ProcessShell& shell, std::filesystem::path cwd, RunStart start);

// `don't push`, `no push`, `without pushing`: the user wants the commits to stay here.
[[nodiscard]] bool says_not_to_push(std::string_view said);

} // namespace lol::app
