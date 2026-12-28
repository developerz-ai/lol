#pragma once

#include "lol/store/db.hpp"

#include <sys/types.h>

#include <chrono>
#include <expected>
#include <string>
#include <vector>

namespace lol::app {

// What a crashed lol left running (store::procs rows whose owner is dead and whose group leader
// still runs with the recorded start time): SIGTERM, one `grace` for them all to exit, then
// SIGKILL, and their rows are forgotten. Runs at start, before the first turn, so a kill -9'd run's
// dev server does not hold the port the new run needs (16 § FS and process essentials).
[[nodiscard]] std::expected<void, std::string>
reap_orphans(store::Db& db, std::chrono::milliseconds grace = std::chrono::seconds{2});

// Waits for the process groups `groups` to end, `limit` at most, and returns those that still run.
// One has ended when none of its members runs, whether or not anybody waits for its zombies; one
// lol may not signal (EPERM: another user's, which no lol of ours started) is none to wait for.
[[nodiscard]] std::vector<pid_t> running_after(std::vector<pid_t> groups,
                                               std::chrono::milliseconds limit);

} // namespace lol::app
