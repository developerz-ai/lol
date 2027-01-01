#include "lol/app/reaper.hpp"

#include "lol/app/log.hpp"
#include "lol/os/process.hpp"
#include "lol/store/process.hpp"
#include "lol/store/procs.hpp"

#include <algorithm>
#include <csignal>
#include <cstddef>
#include <set>
#include <thread>
#include <utility>
#include <vector>

namespace lol::app {

namespace {

// Ends process groups, all at once: how long it takes, and how old the look is that found them
// ours, does not grow with how many there are. Returns those that are still there.
std::vector<pid_t> end_groups(std::vector<pid_t> groups, std::chrono::milliseconds grace) {
    const auto send = [&groups](int signal) {
        std::erase_if(groups, [signal](pid_t pgid) {
            // Never lol's own group (0) or every process (1). Gone (ESRCH), or no longer a group
            // lol may signal (EPERM: another user's, which no lol of ours started).
            return pgid <= 1 || ::kill(-pgid, signal) != 0;
        });
    };
    send(SIGTERM);
    groups = running_after(std::move(groups), grace);
    send(SIGKILL);
    return running_after(std::move(groups), std::chrono::seconds{1});
}

constexpr auto kPoll = std::chrono::milliseconds{20};
constexpr int kLookEvery = 5; // polls: a look at who runs costs more than a signal

} // namespace

std::vector<pid_t> running_after(std::vector<pid_t> groups, std::chrono::milliseconds limit) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    for (int polls = 0;; ++polls) {
        const bool last = std::chrono::steady_clock::now() >= deadline;
        const bool look = last || polls % kLookEvery == 0;
        std::erase_if(groups, [look](pid_t pgid) {
            return ::kill(-pgid, 0) != 0 || (look && !os::group_runs(pgid));
        });
        if (last || groups.empty()) {
            return groups;
        }
        std::this_thread::sleep_for(kPoll);
    }
}

std::expected<void, std::string> reap_orphans(store::Db& db, std::chrono::milliseconds grace) {
    // Without the boot, a row of an earlier one looks like this one's: its pid may be anyone's now.
    const auto booted = store::boot_time();
    if (!booted) {
        log::warn("reap: the boot time cannot be read from /proc/stat: nothing is signalled");
        return {};
    }
    auto orphans = store::procs::orphans(db, *booted);
    if (!orphans) {
        return std::unexpected(orphans.error().message);
    }
    // Each with the groups its processes made in its session (`timeout` makes one).
    std::vector<std::set<pid_t>> of_orphan;
    std::set<pid_t> groups;
    for (const auto& p : *orphans) {
        auto& its = of_orphan.emplace_back(os::groups_of_session(p.pgid));
        its.insert(p.pgid);
        groups.insert(its.begin(), its.end());
    }
    const auto left = end_groups({groups.begin(), groups.end()}, grace);
    for (std::size_t i = 0; i < orphans->size(); ++i) {
        const auto& p = (*orphans)[i];
        const auto& its = of_orphan[i];
        if (std::ranges::any_of(left, [&its](pid_t group) { return its.contains(group); })) {
            log::warn("reap: group {} ({}) survived SIGKILL", p.pgid, p.cmd);
            continue; // keep the row: the next start tries again
        }
        if (auto ok = store::procs::forget(db, p.id); !ok) {
            return std::unexpected(ok.error().message);
        }
        log::info("reaped group {} left by pid {}: {}", p.pgid, p.owner.pid, p.cmd);
    }
    return {};
}

} // namespace lol::app
