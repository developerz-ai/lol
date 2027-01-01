#include "lol/app/reaper.hpp"

#include "lol/app/log.hpp"
#include "lol/os/process.hpp"
#include "lol/store/process.hpp"
#include "lol/store/procs.hpp"

#include <algorithm>
#include <csignal>
#include <iterator>
#include <set>
#include <thread>
#include <utility>
#include <vector>

namespace lol::app {

namespace {

constexpr auto kPoll = std::chrono::milliseconds{20};
constexpr int kLookEvery = 5; // polls: a look at who runs costs more than a signal

// The groups that still run of what `leaders` led: each one's own, and those that were made in its
// session (`timeout` makes one). None that lol may not signal: another user's, which no lol of ours
// started. A leader of whom nothing runs is dropped: nobody gets into a session from outside, so it
// is over, and its number may be a stranger's soon.
std::vector<pid_t> left_of(std::vector<pid_t>& leaders) {
    std::set<pid_t> out;
    std::erase_if(leaders, [&out](pid_t leader) {
        auto groups = os::groups_of_session(leader);
        if (os::group_runs(leader)) {
            groups.insert(leader);
        }
        // Never lol's own group (0) or every process (1).
        std::erase_if(groups, [](pid_t pgid) { return pgid <= 1 || ::kill(-pgid, 0) != 0; });
        const bool over = groups.empty();
        out.merge(groups);
        return over;
    });
    return {out.begin(), out.end()};
}

// Sends `signal` to all of it at once, and waits up to `limit` for its end: how long it takes does
// not grow with how many there are. Looks again meanwhile, as what is asked to end may first start
// another in a group of its own. `leaders` are then those of whom something still runs.
void end_all(std::vector<pid_t>& leaders, int signal, std::chrono::milliseconds limit) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    std::set<pid_t> told; // once: many a server takes a second SIGTERM for "at once"
    for (auto left = left_of(leaders); !left.empty(); left = left_of(leaders)) {
        for (const pid_t pgid : left) {
            if (told.insert(pgid).second) {
                (void)::kill(-pgid, signal);
            }
        }
        const auto rest = std::chrono::ceil<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (rest.count() <= 0) {
            return;
        }
        (void)running_after(std::move(left), std::min(rest, kPoll * kLookEvery));
    }
}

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
    std::vector<pid_t> leaders;
    std::ranges::transform(*orphans, std::back_inserter(leaders), &store::procs::Proc::pgid);
    end_all(leaders, SIGTERM, grace);
    end_all(leaders, SIGKILL, std::chrono::seconds{1});
    for (const auto& p : *orphans) {
        if (std::ranges::contains(leaders, p.pgid)) {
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
