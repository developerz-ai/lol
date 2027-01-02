#pragma once

#include "lol/store/db.hpp"
#include "lol/store/error.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The lines a person entered at the prompt, for ↑ in a later lol (docs/idea/07-storage.md § Typed
// lines). Each goes with its session.
namespace lol::store::typed {

// What ↑ reaches: isocline keeps no more lines, and they hold this much text at most.
inline constexpr std::size_t kLines = 200;
inline constexpr std::size_t kBytes = std::size_t{4} << 20U;
// How much is read to find them, repeated lines included; a row counts as kRow at least.
inline constexpr std::size_t kRead = std::size_t{16} << 20U;
inline constexpr std::size_t kRow = 1024;

// Stores a line of the session, as the newest; its id. `line_json` is opaque to the store.
[[nodiscard]] Result<std::int64_t>
add(Db& db, std::int64_t session_id, std::string_view repo, std::string_view line_json);

// The lines entered in the repository, newest first, each once, but for the rows in `except`. One
// that has no room any more is passed over: the shorter ones behind it still come.
[[nodiscard]] Result<std::vector<std::string>>
lines(Db& db, std::string_view repo, std::span<const std::int64_t> except = {});

// What was entered in the session, oldest first, up to `bytes` of it: for a search over sessions.
[[nodiscard]] Result<std::vector<std::string>>
of_session(Db& db, std::int64_t session_id, std::size_t bytes);

} // namespace lol::store::typed
