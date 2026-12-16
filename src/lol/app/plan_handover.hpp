#pragma once

#include "lol/agent/ports.hpp"
#include "lol/app/run_facts.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>

namespace lol::app {

// One run's turn from its plan to the build (docs/idea/03 § Compaction), for its main agent.
class PlanHandover final : public agent::HandOver {
public:
    // `live` = the work under way (todo list, background), for the brief.
    // `told` = the one line the user gets.
    PlanHandover(RunFacts& facts,
                 agent::Shell& shell,
                 std::filesystem::path root,
                 std::function<std::string()> live,
                 std::function<void(std::string)> told)
        : facts_(facts)
        , shell_(shell)
        , root_(std::move(root))
        , live_(std::move(live))
        , told_(std::move(told)) {}

    boost::asio::awaitable<std::optional<std::string>> due() override;
    void done(std::int64_t before, std::expected<std::int64_t, agent::Failure> after) override;

private:
    // Is the plan committed where the build starts from: the default branch, pushed when there is
    // a remote?
    [[nodiscard]] boost::asio::awaitable<bool> committed(std::string dir);

    RunFacts& facts_;
    agent::Shell& shell_;
    std::filesystem::path root_;
    std::function<std::string()> live_;
    std::function<void(std::string)> told_;
    std::optional<std::size_t> asked_; // facts_.commands() when git was asked last
};

} // namespace lol::app
