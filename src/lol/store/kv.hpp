#pragma once

#include "lol/store/db.hpp"
#include "lol/store/error.hpp"

#include <optional>
#include <string>
#include <string_view>

// Small persistent settings: default_model, last_session:<repo>, update_check_at,
// maintenance_at, autocompact, cached MCP tools/list keyed by config hash.
namespace lol::store::kv {

[[nodiscard]] Result<std::optional<std::string>> get(Db& db, std::string_view key);

[[nodiscard]] Result<void> set(Db& db, std::string_view key, std::string_view value);

[[nodiscard]] Result<void> erase(Db& db, std::string_view key);

// Sets key to `value` only when it still holds `expected` (nullopt = absent). Returns whether it
// did: the compare-and-swap two processes use to claim a once-a-day job.
[[nodiscard]] Result<bool> replace_if(Db& db,
                                      std::string_view key,
                                      const std::optional<std::string>& expected,
                                      std::string_view value);

} // namespace lol::store::kv
