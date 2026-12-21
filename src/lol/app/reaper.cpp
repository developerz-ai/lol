#include "lol/app/reaper.hpp"

#include "lol/app/log.hpp"
#include "lol/store/process.hpp"
#include "lol/store/procs.hpp"

#include <cerrno>
#include <csignal>
#include <thread>

namespace lol::app {

namespace {

bool group_alive(pid_t pgid) {
    return ::kill(-pgid, 0) == 0 || errno == EPERM;
}

bool wait_gone(pid_t pgid, std::chrono::milliseconds budget) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (group_alive(pgid)) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
    }
    return true;
}

} // namespace

bool kill_group(pid_t pgid, std::chrono::milliseconds grace) {
    if (pgid <= 1) {
        return false; // never signal "every process" or init's group
    }
    if (::kill(-pgid, SIGTERM) != 0) {
        // Gone (ESRCH), or no longer a group lol may signal (EPERM: another user's, which no
        // lol of ours started): either way nothing of ours is left to kill.
        return errno == ESRCH || errno == EPERM;
    }
    if (wait_gone(pgid, grace)) {
        return true;
    }
    ::kill(-pgid, SIGKILL);
    return wait_gone(pgid, std::chrono::seconds{1});
}

std::expected<std::vector<Reaped>, std::string> reap_orphans(store::Db& db,
                                                             std::chrono::milliseconds grace) {
    // Without the boot, a row of an earlier one looks like this one's: its pid may be anyone's now.
    const auto booted = store::boot_time();
    if (!booted) {
        log::warn("reap: the boot time cannot be read from /proc/stat: nothing is signalled");
        return std::vector<Reaped>{};
    }
    auto orphans = store::procs::orphans(db, *booted);
    if (!orphans) {
        return std::unexpected(orphans.error().message);
    }
    std::vector<Reaped> reaped;
    for (const auto& p : *orphans) {
        if (!kill_group(p.pgid, grace)) {
            log::warn("reap: group {} ({}) survived SIGKILL", p.pgid, p.cmd);
            continue; // keep the row: the next start tries again
        }
        if (auto ok = store::procs::forget(db, p.id); !ok) {
            return std::unexpected(ok.error().message);
        }
        log::info("reaped group {} left by pid {}: {}", p.pgid, p.owner.pid, p.cmd);
        reaped.push_back(Reaped{.pgid = p.pgid, .cmd = p.cmd});
    }
    return reaped;
}

} // namespace lol::app
