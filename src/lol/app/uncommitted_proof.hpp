#pragma once

#include "lol/agent/ports.hpp"
#include "lol/app/run_facts.hpp"
#include "lol/guards/user_work.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace lol::app {

// The files in the checkout of `cwd` that are uncommitted now and not as the user `had` them. The
// reason when that is not known.
[[nodiscard]] boost::asio::awaitable<std::expected<std::vector<std::string>, std::string>>
uncommitted_since(agent::Shell& shell, std::filesystem::path cwd, guards::UserWork had);

// Is the run's work proven, and in no commit yet (agent::Services::proven)? A whole suite passed on
// the files as they are now, no check that stands is red or unknown, and the run left files in the
// checkout at `repo` uncommitted. False when any of it is not known, as without git (`repo` empty)
// or before the user's own changes were looked at. The files are read last, on `pool`.
[[nodiscard]] boost::asio::awaitable<bool> proven_uncommitted(std::shared_ptr<RunFacts> facts,
                                                              agent::Shell& shell,
                                                              boost::asio::any_io_executor pool,
                                                              std::filesystem::path repo,
                                                              std::optional<guards::UserWork> had);

} // namespace lol::app
