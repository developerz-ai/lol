#pragma once

#include "lol/store/clock.hpp"
#include "lol/store/db.hpp"
#include "lol/store/error.hpp"
#include "lol/store/process.hpp"

#include <cstdint>
#include <string>
#include <vector>

// Registry of the process groups lol starts (bash, background tasks, MCP servers). A record is
// written before the child is used and deleted when its owner reaps it; if lol dies first
// (kill -9), the next start finds the record and kills the group (docs/idea/16 § FS and process
// essentials: "Pgids recorded in lol.db; the next start reaps leftovers").
namespace lol::store::procs {

struct Proc {
    std::int64_t id = 0;
    ProcessId owner; // the lol process that started it
    pid_t pgid = 0;
    ProcessId child; // the group leader, with its start time, so a reused pid is never killed
    std::string cmd;
    TimePoint started_at;
};

[[nodiscard]] Result<std::int64_t> record(Db& db,
                                          const ProcessId& owner,
                                          pid_t pgid,
                                          const ProcessId& child,
                                          std::string_view cmd,
                                          TimePoint now);

[[nodiscard]] Result<void> forget(Db& db, std::int64_t id);

// Records of this host whose owner is dead while the leader or any member of its group lives.
// Rows with nothing left running are deleted on the way: nothing is left to reap. The caller kills
// each returned group, then forget()s it.
[[nodiscard]] Result<std::vector<Proc>> orphans(Db& db);

} // namespace lol::store::procs
