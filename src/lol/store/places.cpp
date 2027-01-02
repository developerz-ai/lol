#include "lol/store/places.hpp"

#include "lol/os/file.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/sql.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <format>
#include <iterator>
#include <system_error>
#include <utility>

namespace lol::store::places {

namespace fs = std::filesystem;

using detail::guard;

namespace {

std::string key_of(std::string_view scope) {
    return std::format("place:{}", scope);
}

// The inode of the checkout's `.git` (of the directory itself outside a repo) and when it was made.
// A rename keeps both. A new clone at the same place may get the inode again, never the time. The
// device is left out: its number can be another one after a reboot. Empty: the file system does not
// say when a file was made.
std::string identity_of(const fs::path& scope) {
    std::error_code none;
    const auto git = scope / ".git";
    const auto path = fs::exists(fs::symlink_status(git, none)) ? git : scope;
    struct stat st{};
    const auto born = os::born(path);
    if (!born || ::lstat(path.c_str(), &st) != 0) {
        return {};
    }
    return std::format("{} {}.{:09}", st.st_ino, born->tv_sec, born->tv_nsec);
}

// What else was this directory.
std::vector<std::string> other_names(Db& db, std::string_view scope, const std::string& identity) {
    auto q = db.stmt("SELECT substr(key, 7) FROM kv"
                     " WHERE key > 'place:' AND key < 'place;' AND value = ?1 AND key != ?2");
    q->bind(1, identity);
    q->bind(2, key_of(scope));
    std::vector<std::string> out;
    while (q->executeStep()) {
        out.push_back(q->getColumn(0).getString());
    }
    return out;
}

bool below(std::string_view path, std::string_view dir) {
    return path.starts_with(dir) && (path.size() == dir.size() || path[dir.size()] == '/');
}

// Everything of `from` and the directories in it: a worktree of `lol -w` moved with its checkout.
// `cwd` stays, so that a resume tells the model where its paths pointed.
void move_all(Db& db, const std::string& from, const std::string& to) {
    // '0' comes right after '/': the range has `from`, all below it, and names like `from-2`.
    auto sessions = db.stmt("UPDATE sessions SET scope = ?2 || substr(scope, length(?1) + 1),"
                            " repo_root = CASE WHEN repo_root = '' THEN ''"
                            "  ELSE ?2 || substr(scope, length(?1) + 1) END"
                            " WHERE id IN (SELECT id FROM sessions INDEXED BY sessions_by_scope"
                            "  WHERE parent_id IS NULL AND scope >= ?1 AND scope < ?1 || '0'"
                            "  AND (scope = ?1 OR substr(scope, 1, length(?1) + 1) = ?1 || '/'))");
    sessions->bind(1, from);
    sessions->bind(2, to);
    sessions->exec();
    auto typed = db.stmt("UPDATE typed SET repo = ?2 || substr(repo, length(?1) + 1)"
                         " WHERE repo >= ?1 AND repo < ?1 || '0'"
                         " AND (repo = ?1 OR substr(repo, 1, length(?1) + 1) = ?1 || '/')");
    typed->bind(1, from);
    typed->bind(2, to);
    typed->exec();
}

} // namespace

bool gone(const fs::path& path) {
    std::error_code ec;
    return fs::status(path, ec).type() == fs::file_type::not_found;
}

Result<void> note(Db& db, std::string_view scope) {
    const auto identity = identity_of(scope);
    const auto key = key_of(scope);
    const auto known = kv::get(db, key);
    if (!known) {
        return std::unexpected(known.error());
    }
    if (identity.empty() || *known == identity) {
        return {};
    }
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    if (auto ok = kv::set(db, key, identity); !ok) {
        return ok;
    }
    return txn->commit();
}

Result<void> forget_empty(Db& db) {
    return guard([&] {
        auto q = db.stmt("DELETE FROM kv WHERE key > 'place:' AND key < 'place;' AND NOT EXISTS"
                         " (SELECT 1 FROM sessions INDEXED BY sessions_by_scope"
                         "  WHERE scope = substr(key, 7) AND parent_id IS NULL)");
        q->exec();
    });
}

Result<std::optional<std::string>>
adopt(Db& db, std::string_view scope, const fs::path& locks_dir) {
    const auto identity = identity_of(scope);
    const auto known = kv::get(db, key_of(scope));
    if (!known) {
        return std::unexpected(known.error());
    }
    if (identity.empty() || *known == identity) {
        return std::nullopt;
    }
    const auto names = guard([&] { return other_names(db, scope, identity); });
    if (!names) {
        return std::unexpected(names.error());
    }
    if (names->empty()) {
        return note(db, scope).transform([] { return std::optional<std::string>{}; });
    }
    const auto& from = names->front();
    if (names->size() > 1 || !gone(from)) {
        return std::nullopt;
    }
    const auto open = sessions::held(db, locks_dir);
    if (!open) {
        return std::unexpected(open.error());
    }
    if (std::ranges::any_of(*open, [&](const Session& s) { return below(s.scope, from); })) {
        return std::nullopt;
    }
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    if (auto ok = guard([&] { move_all(db, from, std::string{scope}); }); !ok) {
        return std::unexpected(ok.error());
    }
    for (auto ok : {kv::erase(db, key_of(from)), note(db, scope)}) {
        if (!ok) {
            return std::unexpected(std::move(ok.error()));
        }
    }
    if (auto ok = txn->commit(); !ok) {
        return std::unexpected(ok.error());
    }
    return from;
}

Result<std::vector<Session>> sessions_of_gone(Db& db, std::size_t limit) {
    const auto scopes = sessions::scopes(db);
    if (!scopes) {
        return std::unexpected(scopes.error());
    }
    std::vector<Session> out;
    for (const auto& scope : *scopes) {
        if (!gone(scope)) {
            continue;
        }
        auto there = sessions::latest(db, scope);
        if (!there) {
            return there;
        }
        std::ranges::move(*there, std::back_inserter(out));
    }
    std::ranges::sort(out, std::ranges::greater{}, &Session::updated_at);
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
