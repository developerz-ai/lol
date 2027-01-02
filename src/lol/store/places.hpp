#pragma once

#include "lol/store/db.hpp"
#include "lol/store/error.hpp"
#include "lol/store/sessions.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Which directory a session's scope is, whatever it is called now: a checkout that was renamed or
// moved keeps its sessions and typed lines (docs/idea/07-storage.md § A directory that moved).
namespace lol::store::places {

// True only when the path is known to be absent: an unreadable parent (EACCES) is not "gone".
[[nodiscard]] bool gone(const std::filesystem::path& path);

// Remembers which directory `scope` is now (kv `place:<scope>`), for the day it has another name.
// Writes only when that is news.
[[nodiscard]] Result<void> note(Db& db, std::string_view scope);

// Forgets each directory that has no session any more.
[[nodiscard]] Result<void> forget_empty(Db& db);

// Notes `scope`, and when it is a directory that had sessions under another name, they and the
// typed lines are its own from now on; that name. Only without a doubt: one such name, nothing at
// it any more, and no lol that works there still (`locks_dir`). In doubt nothing changes, and the
// next start asks again.
[[nodiscard]] Result<std::optional<std::string>>
adopt(Db& db, std::string_view scope, const std::filesystem::path& locks_dir);

// The sessions of directories that are gone, most recently used first, at most `limit`.
[[nodiscard]] Result<std::vector<Session>> sessions_of_gone(Db& db, std::size_t limit);

// Session `id` belongs to `scope` from now on, and its typed lines to `typed_repo`.
[[nodiscard]] Result<void> move_session(Db& db,
                                        std::int64_t id,
                                        std::string_view scope,
                                        std::string_view repo_root,
                                        std::string_view typed_repo);

} // namespace lol::store::places
