#include "lol/store/sessions.hpp"

#include "lol/store/session_lock.hpp"
#include "lol/store/sql.hpp"

#include <filesystem>
#include <format>
#include <string>

namespace lol::store {

namespace fs = std::filesystem;

using detail::guard;

std::string scope_of(std::string_view cwd, std::string_view repo_root) {
    return std::string(repo_root.empty() ? cwd : repo_root);
}

namespace {

// A macro so the column list joins the SQL literals at compile time (stmt keys stay literals).
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define LOL_SESSION_COLUMNS                                                                        \
    "id, parent_id, cwd, repo_root, branch, scope, title, models_json, model, created_at, "        \
    "updated_at, status, message_count, tokens_in, tokens_out, tokens_cached, tokens_subs, "       \
    "cost_usd"

Session read_session(SQLite::Statement& q) {
    const auto parent = q.getColumn(1);
    const auto cost = q.getColumn(17);
    return Session{
        .id = q.getColumn(0).getInt64(),
        .parent_id = parent.isNull() ? std::nullopt : std::optional(parent.getInt64()),
        .cwd = q.getColumn(2).getString(),
        .repo_root = q.getColumn(3).getString(),
        .branch = q.getColumn(4).getString(),
        .scope = q.getColumn(5).getString(),
        .title = q.getColumn(6).getString(),
        .models_json = q.getColumn(7).getString(),
        .model = q.getColumn(8).getString(),
        .created_at = from_ms(q.getColumn(9).getInt64()),
        .updated_at = from_ms(q.getColumn(10).getInt64()),
        .status = q.getColumn(11).getString(),
        .message_count = q.getColumn(12).getInt64(),
        .tokens = Tokens{.in = q.getColumn(13).getInt64(),
                         .out = q.getColumn(14).getInt64(),
                         .cached = q.getColumn(15).getInt64()},
        .tokens_subs = q.getColumn(16).getInt64(),
        .cost_usd = cost.isNull() ? std::nullopt : std::optional(cost.getDouble()),
    };
}

std::vector<Session> read_sessions(SQLite::Statement& q) {
    std::vector<Session> out;
    while (q.executeStep()) {
        out.push_back(read_session(q));
    }
    return out;
}

// The session and all its descendants, root first.
std::vector<std::int64_t> subtree(Db& db, std::int64_t id) {
    auto q = db.stmt("WITH RECURSIVE down(id) AS (SELECT ?1"
                     " UNION SELECT s.id FROM sessions s JOIN down ON s.parent_id = down.id)"
                     " SELECT id FROM down");
    q->bind(1, id);
    std::vector<std::int64_t> ids;
    while (q->executeStep()) {
        ids.push_back(q->getColumn(0).getInt64());
    }
    return ids;
}

// Rolls usage up, then deletes the root; ON DELETE CASCADE takes subagents, messages, usage.
// Runs inside the caller's transaction.
Result<std::vector<std::int64_t>> remove_in_txn(Db& db, std::int64_t id) {
    auto ids = guard([&] { return subtree(db, id); });
    if (!ids) {
        return ids;
    }
    if (auto rolled = usage::roll_up(db, *ids); !rolled) {
        return std::unexpected(rolled.error());
    }
    auto deleted = guard([&] {
        auto q = db.stmt("DELETE FROM sessions WHERE id = ?");
        q->bind(1, id);
        return q->exec();
    });
    if (!deleted) {
        return std::unexpected(deleted.error());
    }
    if (*deleted == 0) {
        return fail(Code::not_found, std::format("session {} does not exist", id));
    }
    return ids;
}

// `claims` keeps every candidate's lock until the caller commits.
Result<std::vector<std::int64_t>> prune_in_txn(Db& db,
                                               std::string_view scope,
                                               int keep,
                                               const fs::path& locks_dir,
                                               std::vector<SessionLock>& claims) {
    auto victims = guard([&] {
        auto q = db.stmt("SELECT id FROM sessions WHERE scope = ? AND parent_id IS NULL"
                         " ORDER BY updated_at DESC, id DESC LIMIT -1 OFFSET ?");
        q->bind(1, std::string(scope));
        q->bind(2, keep);
        std::vector<std::int64_t> ids;
        while (q->executeStep()) {
            ids.push_back(q->getColumn(0).getInt64());
        }
        return ids;
    });
    if (!victims) {
        return victims;
    }
    std::vector<std::int64_t> pruned;
    for (const std::int64_t id : *victims) {
        if (!locks_dir.empty()) {
            auto claim = SessionLock::acquire(locks_dir, id);
            if (!claim) {
                continue; // open in another window (or a doubt): deleting it would lose its work
            }
            claims.push_back(std::move(*claim));
        }
        auto removed = remove_in_txn(db, id);
        if (!removed) {
            return removed;
        }
        pruned.insert(pruned.end(), removed->begin(), removed->end());
    }
    return pruned;
}

Result<void> update_column(Db& db, std::string_view sql, std::int64_t id, std::string_view value) {
    auto changed = guard([&] {
        auto q = db.stmt(sql);
        q->bind(1, std::string(value));
        q->bind(2, id);
        return q->exec();
    });
    if (!changed) {
        return std::unexpected(changed.error());
    }
    if (*changed == 0) {
        return fail(Code::not_found, std::format("session {} does not exist", id));
    }
    return {};
}

} // namespace

} // namespace lol::store

namespace lol::store::sessions {

Result<Created>
create(Db& db, const NewSession& session, TimePoint now, const fs::path& locks_dir) {
    std::vector<SessionLock> claims; // released after the commit (or the rollback)
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    const std::string scope = scope_of(session.cwd, session.repo_root);
    auto id = guard([&] {
        auto q = db.stmt("INSERT INTO sessions (parent_id, cwd, repo_root, branch, scope, title,"
                         " models_json, model, created_at, updated_at)"
                         " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
        if (session.parent_id) {
            q->bind(1, *session.parent_id);
        } else {
            q->bind(1);
        }
        q->bind(2, session.cwd);
        q->bind(3, session.repo_root);
        q->bind(4, session.branch);
        q->bind(5, scope);
        q->bind(6, session.title);
        q->bind(7, session.models_json);
        q->bind(8, session.model);
        q->bind(9, to_ms(now));
        q->bind(10, to_ms(now));
        q->exec();
        return db.raw().getLastInsertRowid();
    });
    if (!id) {
        return std::unexpected(id.error());
    }
    Created created{.id = *id, .pruned = {}};
    if (!session.parent_id) {
        auto pruned = prune_in_txn(db, scope, kSessionsKept, locks_dir, claims);
        if (!pruned) {
            return std::unexpected(pruned.error());
        }
        created.pruned = std::move(*pruned);
    }
    if (auto committed = txn->commit(); !committed) {
        return std::unexpected(committed.error());
    }
    return created;
}

Result<Session> get(Db& db, std::int64_t id) {
    return guard([&]() -> Result<Session> {
        auto q = db.stmt("SELECT " LOL_SESSION_COLUMNS " FROM sessions WHERE id = ?");
        q->bind(1, id);
        if (!q->executeStep()) {
            return fail(Code::not_found, std::format("session {} does not exist", id));
        }
        return read_session(*q);
    });
}

Result<std::vector<Session>> latest(Db& db, std::string_view scope, int limit) {
    return guard([&] {
        auto q = db.stmt("SELECT " LOL_SESSION_COLUMNS " FROM sessions"
                         " WHERE scope = ? AND parent_id IS NULL"
                         " ORDER BY updated_at DESC, id DESC LIMIT ?");
        q->bind(1, std::string(scope));
        q->bind(2, limit);
        return read_sessions(*q);
    });
}

Result<std::vector<Session>> children(Db& db, std::int64_t id) {
    return guard([&] {
        auto q = db.stmt("SELECT " LOL_SESSION_COLUMNS " FROM sessions WHERE parent_id = ?"
                         " ORDER BY id");
        q->bind(1, id);
        return read_sessions(*q);
    });
}

Result<std::vector<std::string>> scopes(Db& db) {
    return guard([&] {
        auto q = db.stmt("SELECT DISTINCT scope FROM sessions WHERE parent_id IS NULL"
                         " ORDER BY scope");
        std::vector<std::string> out;
        while (q->executeStep()) {
            out.push_back(q->getColumn(0).getString());
        }
        return out;
    });
}

Result<std::vector<std::string>> repo_roots(Db& db) {
    return guard([&] {
        auto q = db.stmt("SELECT DISTINCT repo_root FROM sessions WHERE repo_root != ''"
                         " ORDER BY repo_root");
        std::vector<std::string> out;
        while (q->executeStep()) {
            out.push_back(q->getColumn(0).getString());
        }
        return out;
    });
}

Result<void> set_title(Db& db, std::int64_t id, std::string_view title) {
    return update_column(db, "UPDATE sessions SET title = ? WHERE id = ?", id, title);
}

Result<void> set_status(Db& db, std::int64_t id, std::string_view status) {
    return update_column(db, "UPDATE sessions SET status = ? WHERE id = ?", id, status);
}

Result<void>
set_model(Db& db, std::int64_t id, std::string_view model, std::string_view models_json) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    if (auto done = update_column(db, "UPDATE sessions SET model = ? WHERE id = ?", id, model);
        !done) {
        return done;
    }
    if (auto done =
            update_column(db, "UPDATE sessions SET models_json = ? WHERE id = ?", id, models_json);
        !done) {
        return done;
    }
    return txn->commit();
}

Result<std::vector<std::int64_t>>
prune(Db& db, std::string_view scope, int keep, const fs::path& locks_dir) {
    std::vector<SessionLock> claims; // released after the commit (or the rollback)
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    auto pruned = prune_in_txn(db, scope, keep, locks_dir, claims);
    if (!pruned) {
        return pruned;
    }
    if (auto committed = txn->commit(); !committed) {
        return std::unexpected(committed.error());
    }
    return pruned;
}

Result<std::vector<std::int64_t>> remove(Db& db, std::int64_t id) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    auto removed = remove_in_txn(db, id);
    if (!removed) {
        return removed;
    }
    if (auto committed = txn->commit(); !committed) {
        return std::unexpected(committed.error());
    }
    return removed;
}

} // namespace lol::store::sessions

namespace lol::store::messages {

using detail::guard;

Result<std::int64_t>
append(Db& db, std::int64_t session_id, const NewMessage& message, TimePoint now) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    auto id = guard([&]() -> Result<std::int64_t> {
        auto bump = db.stmt("UPDATE sessions SET message_count = message_count + 1,"
                            " updated_at = ? WHERE id = ? RETURNING message_count");
        bump->bind(1, to_ms(now));
        bump->bind(2, session_id);
        if (!bump->executeStep()) {
            return fail(Code::not_found, std::format("session {} does not exist", session_id));
        }
        // seq = the new message_count: the counter cache doubles as the sequence.
        const std::int64_t seq = bump->getColumn(0).getInt64();
        bump->reset();

        auto q = db.stmt("INSERT INTO messages (session_id, seq, role, content_json, model,"
                         " tokens_in, tokens_out, tokens_cached, snapshot_tree, complete,"
                         " created_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
        q->bind(1, session_id);
        q->bind(2, seq);
        q->bind(3, message.role);
        q->bind(4, message.content_json);
        q->bind(5, message.model);
        q->bind(6, message.tokens.in);
        q->bind(7, message.tokens.out);
        q->bind(8, message.tokens.cached);
        if (message.snapshot_tree) {
            q->bind(9, *message.snapshot_tree);
        } else {
            q->bind(9);
        }
        q->bind(10, message.complete ? 1 : 0);
        q->bind(11, to_ms(now));
        q->exec();
        return db.raw().getLastInsertRowid();
    });
    if (!id) {
        return id;
    }
    if (auto committed = txn->commit(); !committed) {
        return std::unexpected(committed.error());
    }
    return id;
}

Result<void> update(Db& db,
                    std::int64_t message_id,
                    std::string_view content_json,
                    bool complete,
                    const Tokens& tokens,
                    TimePoint now) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    auto done = guard([&]() -> Result<void> {
        auto q = db.stmt("UPDATE messages SET content_json = ?, complete = ?, tokens_in = ?,"
                         " tokens_out = ?, tokens_cached = ? WHERE id = ? RETURNING session_id");
        q->bind(1, std::string(content_json));
        q->bind(2, complete ? 1 : 0);
        q->bind(3, tokens.in);
        q->bind(4, tokens.out);
        q->bind(5, tokens.cached);
        q->bind(6, message_id);
        if (!q->executeStep()) {
            return fail(Code::not_found, std::format("message {} does not exist", message_id));
        }
        const std::int64_t session_id = q->getColumn(0).getInt64();
        q->reset();
        auto touch = db.stmt("UPDATE sessions SET updated_at = ? WHERE id = ?");
        touch->bind(1, to_ms(now));
        touch->bind(2, session_id);
        touch->exec();
        return {};
    });
    if (!done) {
        return done;
    }
    return txn->commit();
}

Result<void> set_snapshot(Db& db, std::int64_t message_id, std::string_view tree) {
    auto changed = guard([&] {
        auto q = db.stmt("UPDATE messages SET snapshot_tree = ? WHERE id = ?");
        q->bind(1, std::string(tree));
        q->bind(2, message_id);
        return q->exec();
    });
    if (!changed) {
        return std::unexpected(changed.error());
    }
    if (*changed == 0) {
        return fail(Code::not_found, std::format("message {} does not exist", message_id));
    }
    return {};
}

Result<void> clear(Db& db, std::int64_t session_id) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    auto done = guard([&]() -> Result<void> {
        auto gone = db.stmt("DELETE FROM messages WHERE session_id = ?");
        gone->bind(1, session_id);
        gone->exec();
        auto count = db.stmt("UPDATE sessions SET message_count = 0 WHERE id = ?");
        count->bind(1, session_id);
        count->exec();
        return {};
    });
    if (!done) {
        return done;
    }
    return txn->commit();
}

Result<std::vector<StoredMessage>> list(Db& db, std::int64_t session_id) {
    return guard([&] {
        auto q = db.stmt("SELECT id, seq, role, content_json, model, tokens_in, tokens_out,"
                         " tokens_cached, snapshot_tree, complete, created_at FROM messages"
                         " WHERE session_id = ? ORDER BY seq");
        q->bind(1, session_id);
        std::vector<StoredMessage> out;
        while (q->executeStep()) {
            const auto tree = q->getColumn(8);
            out.push_back(StoredMessage{
                .id = q->getColumn(0).getInt64(),
                .seq = q->getColumn(1).getInt64(),
                .role = q->getColumn(2).getString(),
                .content_json = q->getColumn(3).getString(),
                .model = q->getColumn(4).getString(),
                .tokens = Tokens{.in = q->getColumn(5).getInt64(),
                                 .out = q->getColumn(6).getInt64(),
                                 .cached = q->getColumn(7).getInt64()},
                .snapshot_tree = tree.isNull() ? std::nullopt : std::optional(tree.getString()),
                .complete = q->getColumn(9).getInt() != 0,
                .created_at = from_ms(q->getColumn(10).getInt64()),
            });
        }
        return out;
    });
}

} // namespace lol::store::messages

#undef LOL_SESSION_COLUMNS
