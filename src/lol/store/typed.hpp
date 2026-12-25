#pragma once

#include "lol/store/db.hpp"
#include "lol/store/error.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The lines a person entered at the prompt, for ↑ in a later lol (docs/idea/07-storage.md § Typed
// lines). Each goes with its session.
namespace lol::store::typed {

// What ↑ reaches: isocline keeps no more lines, and this much text is read at most.
inline constexpr std::size_t kLines = 200;
inline constexpr std::size_t kBytes = std::size_t{4} << 20U;

// The repository a session's scope is of: a worktree of lol's (`lol -w`) belongs to the checkout it
// stands in.
[[nodiscard]] std::string_view repo_of(std::string_view scope) noexcept;

// Stores a line of the session, as the newest; its id. `line_json` is opaque to the store.
[[nodiscard]] Result<std::int64_t>
add(Db& db, std::int64_t session_id, std::string_view scope, std::string_view line_json);

// The lines entered in the scope's repository, newest first, each once; `before`: only those with
// a lower id.
[[nodiscard]] Result<std::vector<std::string>>
lines(Db& db, std::string_view scope, std::optional<std::int64_t> before = {});

} // namespace lol::store::typed
