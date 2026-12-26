#pragma once

// Store-internal: the forward-only migrations run by Db::open.

#include <span>

namespace SQLite { // NOLINT(readability-identifier-naming): SQLiteCpp's namespace
class Database;
} // namespace SQLite

namespace lol::store::detail {

// Migration i (0-based) moves user_version from i to i + 1. Never edit a shipped one: append.
using Migration = void (*)(SQLite::Database& db);

// From this version on every table and column that lol needs is there. What a later migration adds
// it does without on a disk that has no room: faster look-ups (v6), the lines ↑ reaches (v7). One
// that adds more than that raises this.
inline constexpr int kEnough = 5;

[[nodiscard]] std::span<const Migration> migrations();

} // namespace lol::store::detail
