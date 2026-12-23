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

// Is a run's work proven, and in no commit yet (agent::Services::proven)? A whole suite passed on
// the files as they are now, the closing report would name no check as red or unknown, and the run
// left files in the checkout at `repo` uncommitted. False when any of it is not known, as without
// git (`repo` empty) or before the user's own changes were looked at.
class UncommittedProof {
public:
    // Reads the files on `pool`.
    UncommittedProof(std::shared_ptr<RunFacts> facts,
                     agent::Shell& shell,
                     boost::asio::any_io_executor pool,
                     std::filesystem::path repo);

    // Asked at every step, it reads the files and asks git once for the same results of the
    // checks: only another result can prove what these did not.
    [[nodiscard]] boost::asio::awaitable<bool> holds(std::optional<guards::UserWork> had);

private:
    std::shared_ptr<RunFacts> facts_;
    agent::Shell& shell_;
    boost::asio::any_io_executor pool_;
    std::filesystem::path repo_;
    std::vector<std::string> asked_with_; // the results it last looked with
};

} // namespace lol::app
