#pragma once

#include "lol/store/clock.hpp"
#include "lol/store/db.hpp"
#include "lol/store/error.hpp"
#include "lol/store/process.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The machine-wide heavy queue (contracts § 8, docs/idea/06-worktrees-and-queues.md): heavy
// commands (gates, builds, full test runs) take one of a few slots in the heavy_slots ledger,
// waiting FIFO in heavy_queue; single-file tests do the same in a second, larger pool. A slot or a
// ticket is a row owned by an RAII object; a holder that dies (kill -9) is swept by the next
// acquire because its pid is gone or reused.
namespace lol::store::heavy {

// Slots = max(1, min(cores / 4, (RAM_GB - 4) / 8)): 8 GB per gate, 4 GB kept for the desktop.
[[nodiscard]] int slots_for(unsigned cores, std::uint64_t ram_bytes);

// slots_for() of this machine.
[[nodiscard]] int machine_slots();

// The pool of light queued commands (a single test file, one filtered test): a few GB each, so
// max(2, min(cores / 2, (RAM_GB - 4) / 2)).
[[nodiscard]] int small_slots_for(unsigned cores, std::uint64_t ram_bytes);
[[nodiscard]] int machine_small_slots();

// Pools are counted apart: a small command never waits for a gate, nor a gate for it.
inline constexpr std::string_view kHeavyPool = "heavy";
inline constexpr std::string_view kSmallPool = "small";

struct Request {
    std::string repo;
    std::string cmd;
    std::string pool{kHeavyPool};
};

struct Holder {
    std::int64_t id = 0;
    ProcessId process;
    std::string repo;
    std::string cmd;
    TimePoint started_at;
};

// A held slot. Releasing it (destructor) deletes the ledger row. Must not outlive its Db.
class Slot {
public:
    Slot(Slot&& other) noexcept;
    Slot& operator=(Slot&&) = delete;
    Slot(const Slot&) = delete;
    Slot& operator=(const Slot&) = delete;
    ~Slot();

    [[nodiscard]] std::int64_t id() const { return id_; }

private:
    friend class Ticket;
    Slot(Db& db, std::int64_t id);
    Db* db_;
    std::int64_t id_;
};

// A place in the FIFO queue. try_take() turns it into a Slot once fewer than `slots` commands
// run and nobody queued earlier still waits. Destroying a waiting ticket leaves the queue.
class Ticket {
public:
    [[nodiscard]] static Result<Ticket>
    enqueue(Db& db, const Request& request, int slots, TimePoint now);

    Ticket(Ticket&& other) noexcept;
    Ticket& operator=(Ticket&&) = delete;
    Ticket(const Ticket&) = delete;
    Ticket& operator=(const Ticket&) = delete;
    ~Ticket();

    // nullopt = still waiting: the caller parks on a 2 s timer and tries again.
    [[nodiscard]] Result<std::optional<Slot>> try_take(TimePoint now);

    // For whoever is told that it waits: how many tickets of its pool wait ahead of this one, and
    // who holds a slot there the longest. nullopt: nobody does by now.
    [[nodiscard]] Result<int> ahead();
    [[nodiscard]] Result<std::optional<Holder>> held_by();

private:
    Ticket(Db& db, std::int64_t id, int slots, Request request);
    Db* db_;
    std::int64_t id_; // 0 once taken
    int slots_;
    Request request_;
};

// Deletes ledger and queue rows of this host whose process is dead; returns how many.
[[nodiscard]] Result<int> sweep(Db& db);

// Slots held on this host, oldest first.
[[nodiscard]] Result<std::vector<Holder>> holders(Db& db);

} // namespace lol::store::heavy
