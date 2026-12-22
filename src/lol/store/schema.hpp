#pragma once

// Store-internal: the forward-only migrations run by Db::open.

#include <span>

namespace SQLite { // NOLINT(readability-identifier-naming): SQLiteCpp's namespace
class Database;
} // namespace SQLite

namespace lol::store::detail {

// Migration i (0-based) moves user_version from i to i + 1. Never edit a shipped one: append.
using Migration = void (*)(SQLite::Database& db);

// From this version on every table and column the code uses is there; the migrations after it only
// make look-ups faster. One that adds something raises this.
inline constexpr int kEnough = 5;

[[nodiscard]] std::span<const Migration> migrations();

} // namespace lol::store::detail
