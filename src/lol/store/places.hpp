#pragma once

#include "lol/store/db.hpp"
#include "lol/store/error.hpp"
#include "lol/store/sessions.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// Which directory a session was made in, whatever that is called now: a checkout that was renamed
// or moved keeps its sessions and typed lines (docs/idea/07-storage.md § A directory that moved).
namespace lol::store::places {

// True only when the path is known to be absent: an unreadable parent (EACCES) is not "gone".
[[nodiscard]] bool gone(const std::filesystem::path& path);

// Remembers that session `id` is at work in the directory that is at `scope` now. Of the session,
// not of the path: several directories may take turns at one path, and only the session that was
// made in one of them may follow it. Kept in kv, as an older lol works with the same lol.db.
[[nodiscard]] Result<void> note(Db& db, std::int64_t id, std::string_view scope);

// Forgets that of each session that is no more.
[[nodiscard]] Result<void> forget_deleted(Db& db);

// What a start at `scope` does first. The sessions of the directory there that were made under
// another name are at `scope` from now on, with their typed lines and those of the worktrees in
// it; those names. One that had followed another directory to this path goes back to where it was
// made. Only without a doubt: one in the wrong project is worse than one that is opened by its
// number. So a session stays when nothing says which directory it is of, when something else is at
// its path, when that path cannot be seen from here (its parent is not there: a container, a disk
// not mounted), and while a lol has it open (`locks_dir`): the next start asks again.
[[nodiscard]] Result<std::vector<std::string>>
adopt(Db& db, std::string_view scope, const std::filesystem::path& locks_dir);

// The sessions of directories that are gone, at most `limit`: first those made in the directory
// that is at `scope` now, and each kind in the order they were used, newest first.
[[nodiscard]] Result<std::vector<Session>>
sessions_of_gone(Db& db, std::string_view scope, std::size_t limit);

// Session `id` belongs to `scope` from now on, and its typed lines to `typed_repo`.
[[nodiscard]] Result<void> move_session(Db& db,
                                        std::int64_t id,
                                        std::string_view scope,
                                        std::string_view repo_root,
                                        std::string_view typed_repo);

} // namespace lol::store::places
