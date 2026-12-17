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
    // Exit 0 = yes. Without a remote any branch will do. With one it is the default branch, pushed:
    // a plan on another branch still waits for its PR.
    const auto plan = agent::shell_quote(dir);
    const auto asked = co_await shell_.run(
        std::format("git ls-files --error-unmatch -- {0} > /dev/null 2>&1 && "
                    "test -z \"$(git status --porcelain -- {0})\" || exit 1\n"
                    "remote=$(git remote | head -n 1)\n"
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
    if (!after) {
        log::warn("compacting after the plan: {}", after.error().message);
        told_("the plan has landed; could not compact before the build, going on with the full "
              "history");
        return;
    }
    const auto shown = [](std::int64_t n) {
        return ui::show::tokens(static_cast<std::uint64_t>(std::max<std::int64_t>(n, 0)));
    };
    told_(std::format("the plan has landed: compacted {} to {} tokens before the build",
                      shown(before),
                      shown(*after)));
}

} // namespace lol::app
