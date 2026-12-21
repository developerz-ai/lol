#include "lol/app/plan_handover.hpp"

#include "lol/agent/commands.hpp"
#include "lol/app/log.hpp"
#include "lol/ui/format.hpp"

#include <algorithm>
#include <format>
#include <vector>

namespace lol::app {

namespace {

std::string numbers(const std::vector<int>& prs) {
    std::string out;
    for (const int n : prs) {
        out += std::format("{}#{}", out.empty() ? "" : ", ", n);
    }
    return out;
}

} // namespace

boost::asio::awaitable<bool> PlanHandover::committed(std::string dir) {
    // Exit 0 = yes. Without a remote any branch will do. With one it is the default branch, pushed
    // to the branch's own remote (else origin, else the first): a plan on another branch still
    // waits for its PR. A branch that tracks a local one has `.` for its remote: no remote of its
    // own.
    const auto plan = agent::shell_quote(dir);
    const auto asked = co_await shell_.run(
        std::format(
            "git ls-files --error-unmatch -- {0} > /dev/null 2>&1 && "
            "test -z \"$(git status --porcelain -- {0})\" || exit 1\n"
            "remote=$(git config --get \"branch.$(git symbolic-ref -q --short HEAD).remote\")\n"
            "test \"$remote\" != . || remote=\n"
            "test -n \"$remote\" || remote=$(git remote | grep -x origin || "
            "git remote | head -n 1)\n"
            "test -n \"$remote\" || exit 0\n"
            "branch=$(git symbolic-ref -q --short HEAD) || exit 1\n"
            "default=$(git symbolic-ref -q --short \"refs/remotes/$remote/HEAD\") || "
            "case $branch in main | master) default=$remote/$branch ;; *) exit 1 ;; esac\n"
            "test \"$remote/$branch\" = \"$default\" && "
            "git rev-parse -q --verify \"$default\" > /dev/null && "
            "test -z \"$(git rev-list \"$default..HEAD\" -- {0})\"",
            plan),
        root_);
    co_return asked && asked->exit_code == 0;
}

boost::asio::awaitable<std::optional<std::string>> PlanHandover::due() {
    if (ledger_ != nullptr && !std::exchange(seeded_, true)) {
        // What had merged before the first look (a resumed run's ledger) was handed over by the
        // run that saw it merge, or never needs one: only merges from here on hand over.
        for (const auto& entry : ledger_->entries()) {
            if (entry.state == "merged") {
                handed_.insert(entry.number);
            }
        }
    }
    if (auto brief = co_await plan_due()) {
        phase_ = "the plan has landed";
        co_return brief;
    }
    co_return merge_due();
}

std::optional<std::string> PlanHandover::merge_due() {
    if (ledger_ == nullptr) {
        return std::nullopt;
    }
    const auto plan = facts_.plan();
    handed_.insert(plan.merged_prs.begin(), plan.merged_prs.end()); // the plan's hand-over's
    std::vector<agent::PrEntry> merged;
    for (auto& entry : ledger_->entries()) {
        if (entry.state == "merged" && handed_.insert(entry.number).second) {
            merged.push_back(std::move(entry));
        }
    }
    if (merged.empty()) {
        return std::nullopt;
    }
    std::vector<int> numbers_of;
    std::string lines;
    for (const auto& entry : merged) {
        numbers_of.push_back(entry.number);
        lines += std::format("- {}\n", agent::ledger_line(entry));
    }
    phase_ = std::format("PR {} merged", numbers(numbers_of));
    return std::format(
        "PR {} merged: its work is on the default branch, and from here on each merged PR is its "
        "ledger line below, nothing more: do not carry its detail.{}\nMerged:\n{}{}",
        numbers(numbers_of),
        plan.dir.empty()
            ? std::string{}
            : std::format(" Read the plan again from the updated default branch before the next "
                          "slice: {}/ is the memory of this run, and where this summary and the "
                          "plan disagree, the plan is right.",
                          plan.dir),
        lines,
        live_());
}

boost::asio::awaitable<std::optional<std::string>> PlanHandover::plan_due() {
    const auto plan = facts_.plan();
    if (plan.dir.empty() || plan.built || plan.handed_over) {
        co_return std::nullopt;
    }
    if (!plan.landed) {
        const auto commands = facts_.commands();
        if (std::exchange(asked_, commands) == commands || !co_await committed(plan.dir)) {
            co_return std::nullopt;
        }
        facts_.plan_landed();
    }
    if (!facts_.hand_over()) {
        co_return std::nullopt; // an agent in the background began to build meanwhile
    }
    co_return std::format(
        "The plan has landed{}: {}/. If the goal goes on to build it, the build starts now: read "
        "the plan again from the updated default branch before the first slice: it is the memory "
        "of this run, and where this "
        "summary and the plan disagree, the plan is right.\n{}",
        plan.merged_prs.empty() ? std::string{}
                                : std::format(" (PR {} merged)", numbers(plan.merged_prs)),
        plan.dir,
        live_());
}

void PlanHandover::done(std::int64_t before, std::expected<std::int64_t, agent::Failure> after) {
    const bool plan = phase_ == "the plan has landed";
    if (!after) {
        if (plan) {
            log::warn("compacting after the plan: {}", after.error().message);
        } else {
            log::warn("compacting after a merge: {}", after.error().message);
        }
        told_(std::format("{}; could not compact {}, going on with the full history",
                          phase_,
                          plan ? "before the build" : "at the hand-over"));
        return;
    }
    const auto shown = [](std::int64_t n) {
        return ui::show::tokens(static_cast<std::uint64_t>(std::max<std::int64_t>(n, 0)));
    };
    told_(std::format("{}: compacted {} to {} tokens{}",
                      phase_,
                      shown(before),
                      shown(*after),
                      plan ? " before the build" : ""));
}

} // namespace lol::app
