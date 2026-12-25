#pragma once

#include "lol/store/db.hpp"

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

} // namespace lol::app
