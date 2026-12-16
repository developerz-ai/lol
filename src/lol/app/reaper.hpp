#pragma once

#include "lol/store/db.hpp"

#include <chrono>
#include <expected>
#include <string>
#include <vector>

namespace lol::app {

// What a crashed lol left running (store::procs rows whose owner is dead and whose group leader
// still runs with the recorded start time): each group gets SIGTERM, `grace` to exit, then
// SIGKILL, and its row is forgotten. Runs at start, before the first turn, so a kill -9'd run's
// dev server does not hold the port the new run needs (16 § FS and process essentials).
struct Reaped {
    pid_t pgid = 0;
    std::string cmd;
};

[[nodiscard]] std::expected<std::vector<Reaped>, std::string>
reap_orphans(store::Db& db, std::chrono::milliseconds grace = std::chrono::seconds{2});

// SIGTERM → grace → SIGKILL on a process group; true once the group is gone.
bool kill_group(pid_t pgid, std::chrono::milliseconds grace);

} // namespace lol::app
