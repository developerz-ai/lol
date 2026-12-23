#pragma once

#include "lol/store/clock.hpp"
#include "lol/store/db.hpp"
#include "lol/store/error.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace lol::store {

struct Tokens {
    std::int64_t in = 0;
    std::int64_t out = 0;
    std::int64_t cached = 0;

    friend bool operator==(const Tokens&, const Tokens&) = default;
};

// One provider response's usage, attributed to the session (main or subagent) that made it.
struct UsageRow {
    std::int64_t session_id = 0;
    std::string profile;
    std::string provider;
    std::string model;
    Tokens tokens;
    std::optional<double> cost_usd; // nullopt = price unknown: shown blank, never $0
    // Made by a worker that has no session row of its own: it counts in the session's
    // tokens_subs (the subagents' share), not in its own tokens. Its cost is the session's alike.
    bool subagent = false;
};

struct UsageTotal {
    std::string profile;
    std::string provider;
    std::string model;
    Tokens tokens;
    std::optional<double> cost_usd;
};

} // namespace lol::store

namespace lol::store::usage {

// Inserts the row and, in the same transaction, bumps the counter caches: the session's own
// tokens and cost, and every ancestor's tokens_subs and cost (docs/idea/16 § counter caches), so
// the status line reads one row instead of SUM() over thousands.
[[nodiscard]] Result<void> record(Db& db, const UsageRow& row, TimePoint now);

// /usage: totals per (profile, provider, model) since `since`, live rows plus the usage_daily
// rollups of pruned sessions (rollups count whole UTC days).
[[nodiscard]] Result<std::vector<UsageTotal>> totals(Db& db, TimePoint since);

// The session's newest row, 0 when it has none: what is recorded for it later comes after it, also
// when other sessions' rows were deleted since.
[[nodiscard]] Result<std::int64_t> newest(Db& db, std::int64_t session_id);

// What was recorded for the session after `row`, per (profile, provider, model). One with a reply
// of unknown price has no cost: a sum without that reply would pass for the whole.
[[nodiscard]] Result<std::vector<UsageTotal>>
since(Db& db, std::int64_t session_id, std::int64_t row);

// Folds these sessions' usage rows into usage_daily. Retention calls it right before deleting
// them, inside its transaction; calling it on rows that then survive would count them twice.
[[nodiscard]] Result<void> roll_up(Db& db, std::span<const std::int64_t> session_ids);

} // namespace lol::store::usage
