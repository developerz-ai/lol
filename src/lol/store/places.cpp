#include "lol/store/places.hpp"

#include "lol/os/file.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sql.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <format>
#include <iterator>
#include <string>
#include <system_error>
#include <utility>

// kv `place:<session id>.<its created_at>` = "<inode> <when that was made>", and behind it the path
// the session was made at, while it is at another one with its directory. The time is in the key
// because SQLite gives the number of the newest session again once that was deleted. A macro, so
// the SQL stays a literal.
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define LOL_PLACE_KEY "'place:' || s.id || '.' || s.created_at"

namespace lol::store::places {

namespace fs = std::filesystem;

using detail::guard;

namespace {

// Its inode and when it was made, which a rename both keeps. A new one at the same path may get the
// inode again, never the time. The device is left out: its number can be another one after a
// reboot. Empty: nothing is there, or the file system does not say when a file was made.
std::string mark_of(const fs::path& path) {
    struct stat st{};
    const auto born = os::born(path);
    if (!born || ::lstat(path.c_str(), &st) != 0) {
        return {};
    }
    return std::format("{} {}.{:09}", st.st_ino, born->tv_sec, born->tv_nsec);
}

struct Directory {
    std::string git; // empty outside a repo
    std::string itself;

    // One that was made before its `git init` has the other mark.
    [[nodiscard]] bool is(const std::string& mark) const { return mark == git || mark == itself; }
};

Directory directory_at(const fs::path& scope) {
    return {.git = mark_of(scope / ".git"), .itself = mark_of(scope)};
}

struct Placed {
    std::int64_t id = 0;
    std::string scope;
    std::string mark;    // of the directory it was made in
    std::string made_at; // the path of that then, when it is not `scope`
};

// `q` has id, scope and the place of each.
std::vector<Placed> read_placed(Stmt& q) {
    std::vector<Placed> out;
    while (q->executeStep()) {
        const auto place = q->getColumn(2).getString();
        const auto path = place.find('/');
        out.push_back({.id = q->getColumn(0).getInt64(),
                       .scope = q->getColumn(1).getString(),
                       .mark = place.substr(0, path == std::string::npos ? path : path - 1),
                       .made_at = path == std::string::npos ? std::string{} : place.substr(path)});
    }
    return out;
}

// The sessions made in `here`, and each that is not where it was made; the newest first.
Result<std::vector<Placed>> candidates(Db& db, const Directory& here) {
    return guard([&] {
        auto q = db.stmt("SELECT s.id, s.scope, p.value FROM kv p CROSS JOIN sessions s"
                         " ON s.id = CAST(substr(p.key, 7) AS INTEGER)"
                         " WHERE p.key > 'place:' AND p.key < 'place;'"
                         " AND (p.value IN (?1, ?2) OR instr(p.value, '/') > 0)"
                         " AND p.key = " LOL_PLACE_KEY " AND s.parent_id IS NULL"
                         " ORDER BY s.updated_at DESC");
        q->bind(1, here.git);
        q->bind(2, here.itself);
        return read_placed(q);
    });
}

Result<std::vector<Placed>> below(Db& db, const std::string& path) {
    return guard([&] {
        auto q = db.stmt("SELECT s.id, s.scope, p.value"
                         " FROM sessions s INDEXED BY sessions_by_scope CROSS JOIN kv p"
                         " ON p.key = " LOL_PLACE_KEY " WHERE s.parent_id IS NULL"
                         " AND s.scope > ?1 || '/' AND s.scope < ?1 || '0'"); // '0' is next to '/'
        q->bind(1, path);
        return read_placed(q);
    });
}

// Where `s` belongs as a lol starts at `scope`, which is the directory `here`. Empty: where it is.
std::string place_of(const Placed& s, std::string_view scope, const Directory& here) {
    if (s.scope == scope) {
        return here.is(s.mark) ? std::string{} : s.made_at;
    }
    if (!here.is(s.mark)) {
        return {};
    }
    const auto there = directory_at(s.scope);
    if (there.is(s.mark)) {
        return {}; // one directory with two paths
    }
    std::error_code ec;
    const bool left = gone(s.scope)
                          ? fs::exists(fs::path{s.scope}.parent_path(), ec) || s.made_at == scope
                          // It only followed the directory to that path, which has another one now.
                          : !s.made_at.empty() && !there.itself.empty();
    return left ? std::string{scope} : std::string{};
}

// `s` is at `to` from now on. False: a lol has it open, or moved it meanwhile. `cwd` stays, so that
// a resume tells the model where its paths pointed.
Result<bool> move(Db& db, const Placed& s, const std::string& to, const fs::path& locks_dir) {
    const auto claim = SessionLock::acquire(locks_dir, s.id);
    if (!claim) {
        return false;
    }
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    const auto moved = guard([&] {
        auto session = db.stmt("UPDATE sessions SET scope = ?2,"
                               " repo_root = CASE WHEN repo_root = '' THEN '' ELSE ?2 END"
                               " WHERE id = ?1 AND scope = ?3");
        session->bind(1, s.id);
        session->bind(2, to);
        session->bind(3, s.scope);
        if (session->exec() == 0) {
            return false;
        }
        const auto& made_at = s.made_at.empty() ? s.scope : s.made_at;
        auto place = db.stmt("UPDATE kv SET value = ?2 WHERE key ="
                             " (SELECT " LOL_PLACE_KEY " FROM sessions s WHERE s.id = ?1)");
        place->bind(1, s.id);
        place->bind(2, made_at == to ? s.mark : std::format("{} {}", s.mark, made_at));
        place->exec();
        // A worktree's lines are its checkout's: what the two paths end in alike did not move.
        fs::path was = s.scope;
        fs::path is = to;
        while (was.has_relative_path() && was.filename() == is.filename()) {
            was = was.parent_path();
            is = is.parent_path();
        }
        auto typed = db.stmt("UPDATE typed SET repo = ?3 || substr(repo, length(?2) + 1)"
                             " WHERE session_id = ?1"
                             " AND (repo = ?2 OR substr(repo, 1, length(?2) + 1) = ?2 || '/')");
        typed->bind(1, s.id);
        typed->bind(2, was == was.root_path() ? "" : was.string());
        typed->bind(3, is == is.root_path() ? "" : is.string());
        typed->exec();
        return true;
    });
    if (!moved || !*moved) {
        return moved;
    }
    return txn->commit().transform([] { return true; });
}

} // namespace

bool gone(const fs::path& path) {
    std::error_code ec;
    return fs::status(path, ec).type() == fs::file_type::not_found;
}

Result<void> note(Db& db, std::int64_t id, std::string_view scope) {
    const auto directory = directory_at(scope);
    return guard([&] {
        const auto& mark = directory.git.empty() ? directory.itself : directory.git;
        if (mark.empty()) {
            auto q = db.stmt("DELETE FROM kv WHERE key ="
                             " (SELECT " LOL_PLACE_KEY " FROM sessions s WHERE s.id = ?1)");
            q->bind(1, id);
            q->exec();
            return;
        }
        auto q = db.stmt("INSERT INTO kv (key, value)"
                         " SELECT " LOL_PLACE_KEY ", ?2 FROM sessions s WHERE s.id = ?1"
                         " ON CONFLICT(key) DO UPDATE SET value = excluded.value");
        q->bind(1, id);
        q->bind(2, mark);
        q->exec();
    });
}

Result<void> forget_deleted(Db& db) {
    return guard([&] {
        auto q = db.stmt("DELETE FROM kv WHERE key > 'place:' AND key < 'place;' AND NOT EXISTS"
                         " (SELECT 1 FROM sessions s WHERE s.id = CAST(substr(key, 7) AS INTEGER)"
                         "  AND key = " LOL_PLACE_KEY ")");
        q->exec();
    });
}

Result<std::vector<std::string>> adopt(Db& db, std::string_view scope, const fs::path& locks_dir) {
    const auto here = directory_at(scope);
    const auto known = candidates(db, here);
    if (!known) {
        return std::unexpected(known.error());
    }
    std::vector<std::string> names;
    std::vector<std::pair<std::string, std::string>> paths; // that the directory moved from and to
    for (const auto& s : *known) {
        const auto to = place_of(s, scope, here);
        if (to.empty()) {
            continue;
        }
        const auto moved = move(db, s, to, locks_dir);
        if (!moved) {
            return std::unexpected(moved.error());
        }
        if (!*moved) {
            continue;
        }
        if (std::pair path{s.scope, to}; !std::ranges::contains(paths, path)) {
            paths.push_back(std::move(path));
        }
        if (to == scope && s.made_at != scope && !std::ranges::contains(names, s.scope)) {
            names.push_back(s.scope);
        }
    }
    for (const auto& [from, to] : paths) {
        const auto inside = below(db, from);
        if (!inside) {
            return std::unexpected(inside.error());
        }
        for (const auto& s : *inside) {
            const auto moved_to = to + s.scope.substr(from.size());
            if ((!gone(s.scope) && s.made_at.empty()) || !directory_at(moved_to).is(s.mark)) {
                continue;
            }
            if (const auto moved = move(db, s, moved_to, locks_dir); !moved) {
                return std::unexpected(moved.error());
            }
        }
    }
    return names;
}

Result<std::vector<Session>> sessions_of_gone(Db& db, std::string_view scope, std::size_t limit) {
    const auto scopes = sessions::scopes(db);
    if (!scopes) {
        return std::unexpected(scopes.error());
    }
    std::vector<Session> out;
    for (const auto& other : *scopes) {
        if (!gone(other)) {
            continue;
        }
        auto there = sessions::latest(db, other);
        if (!there) {
            return there;
        }
        std::ranges::move(*there, std::back_inserter(out));
    }
    const auto here = directory_at(scope);
    const auto known = candidates(db, here);
    if (!known) {
        return std::unexpected(known.error());
    }
    std::ranges::sort(out, std::ranges::greater{}, [&](const Session& s) {
        const auto it = std::ranges::find(*known, s.id, &Placed::id);
        return std::pair{it != known->end() && here.is(it->mark), s.updated_at};
    });
    out.resize(std::min(out.size(), limit));
    return out;
}

Result<void> move_session(Db& db,
                          std::int64_t id,
                          std::string_view scope,
                          std::string_view repo_root,
                          std::string_view typed_repo) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    auto moved = guard([&] {
        auto q = db.stmt("UPDATE sessions SET scope = ?, repo_root = ? WHERE id = ?");
        q->bind(1, std::string{scope});
        q->bind(2, std::string{repo_root});
        q->bind(3, id);
        q->exec();
        auto typed = db.stmt("UPDATE typed SET repo = ? WHERE session_id = ?");
        typed->bind(1, std::string{typed_repo});
        typed->bind(2, id);
        typed->exec();
    });
    return moved ? txn->commit() : moved;
}

} // namespace lol::store::places
