#pragma once

#include "lol/agent/ports.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/app/run_facts.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <utility>

namespace lol::app {

// One run's turns from one phase to the next (docs/idea/03 § Compaction), for its main agent:
// from its plan to the build, and at every merge of one of its PRs, where the merged PR shrinks to
// its ledger line and the plan is read again.
class PlanHandover final : public agent::HandOver {
public:
    // `live` = the work under way (todo list, background), for the brief.
    // `told` = the one line the user gets. `ledger` = the run's PRs; null = no hand-over at merges.
    PlanHandover(RunFacts& facts,
                 agent::Shell& shell,
                 std::filesystem::path root,
                 std::function<std::string()> live,
                 std::function<void(std::string)> told,
                 const agent::PrLedger* ledger = nullptr)
        : facts_(facts)
        , shell_(shell)
        , root_(std::move(root))
        , live_(std::move(live))
        , told_(std::move(told))
        , ledger_(ledger) {}

    boost::asio::awaitable<std::optional<std::string>> due() override;
    void done(std::int64_t before, std::expected<std::int64_t, agent::Failure> after) override;

private:
    // Is the plan committed where the build starts from: the default branch, pushed when there is
    // a remote?
    [[nodiscard]] boost::asio::awaitable<bool> committed(std::string dir);
    [[nodiscard]] boost::asio::awaitable<std::optional<std::string>> plan_due();
    // The run's PRs merged since the last hand-over, not the plan's own: one brief for them all.
    [[nodiscard]] std::optional<std::string> merge_due();

    RunFacts& facts_;
    agent::Shell& shell_;
    std::filesystem::path root_;
    std::function<std::string()> live_;
    std::function<void(std::string)> told_;
    std::optional<std::size_t> asked_; // facts_.commands() when git was asked last
    const agent::PrLedger* ledger_;
    std::set<int> handed_; // merged PRs a hand-over has named (or the plan's own)
    bool seeded_ = false;  // handed_ holds what had merged when merge_due() first looked
    std::string phase_ = "the plan has landed"; // what the last brief was for, said to the user
};

} // namespace lol::app
