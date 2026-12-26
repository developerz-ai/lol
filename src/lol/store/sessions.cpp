#include "lol/store/sessions.hpp"

#include "lol/os/process.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sql.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <utility>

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
    "cost_usd, run_json"

// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define LOL_SESSION_USED "(message_count > 0 OR run_json != '')"

// The top-level sessions of scope ?1. The index by name: from the sample PRAGMA optimize takes,
// SQLite holds the one on parent_id for the better one, and reads every session of every repo.
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define LOL_SESSIONS_OF_SCOPE                                                                      \
    "sessions INDEXED BY sessions_by_scope WHERE scope = ?1 AND parent_id IS NULL"

// When a session was last used, for its age at ?5 (ms). updated_at is an order first (LOL_USED_AT):
// after one time from a clock that was years ahead, all that follow in the repo stand behind it,
// and none would ever grow old. A time that has not come yet is no age, the last message's own is.
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define LOL_LAST_USE                                                                               \
    "CASE WHEN updated_at > ?5 THEN COALESCE((SELECT m.created_at FROM messages m"                 \
    " WHERE m.session_id = sessions.id ORDER BY m.seq DESC LIMIT 1), updated_at)"                  \
    " ELSE updated_at END"

// The used top-level sessions of scope ?1, ranked: `newest` (the one used last), `open` (a run that
// is not done) and `kept` (such a run, judged, used since ?3 in ms; an unbound ?3 keeps none).
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define LOL_SESSIONS_RANKED                                                                        \
    "SELECT id, updated_at, last_use, newest, open, open AND judged AND last_use >= ?3 AS kept"    \
    " FROM (SELECT id, updated_at, " LOL_LAST_USE " AS last_use,"                                  \
    " ROW_NUMBER() OVER (ORDER BY updated_at DESC, id DESC) = 1 AS newest,"                        \
    " CASE WHEN status != 'done' AND json_valid(run_json)"                                         \
    " THEN json_extract(run_json, '$.run.goal') IS NOT NULL ELSE 0 END AS open,"                   \
    " CASE WHEN json_valid(run_json) THEN json_extract(run_json, '$.run.judged') IS 1"             \
    " ELSE 0 END AS judged"                                                                        \
    " FROM " LOL_SESSIONS_OF_SCOPE " AND " LOL_SESSION_USED ")"

// Ranked in the order they are kept: the newest, whatever it is, then the runs that are not done,
// then the rest. Retention and the resume list go by it alike.
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define LOL_SESSIONS_ORDER " ORDER BY newest DESC, open DESC, updated_at DESC, id DESC"

// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define LOL_SESSIONS_KEPT_FIRST "SELECT id FROM (" LOL_SESSIONS_RANKED ")" LOL_SESSIONS_ORDER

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
        .run_json = q.getColumn(18).getString(),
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

// A session retention lets go of, as it was when it was listed.
struct Victim {
    std::int64_t id = 0;
    std::int64_t updated_at = 0;
    bool used = false;
};

std::vector<Victim> victims_of(Db& db, std::string_view scope, TimePoint now, int keep) {
    // An unfinished judged run used in the last 14 days is out of the count: the cap is on the
    // rest.
    auto q = db.stmt("SELECT id, updated_at, 1 FROM (SELECT id, updated_at, last_use FROM"
                     " (" LOL_SESSIONS_RANKED ") WHERE NOT kept" LOL_SESSIONS_ORDER
                     " LIMIT -1 OFFSET ?2) WHERE last_use < ?4"
                     " UNION ALL SELECT id, updated_at, 0 FROM " LOL_SESSIONS_OF_SCOPE
                     " AND NOT " LOL_SESSION_USED);
    q->bind(1, std::string(scope));
    q->bind(2, keep);
    q->bind(3, to_ms(now - kUnfinishedKept));
    q->bind(4, to_ms(now - kRecentKept));
    q->bind(5, to_ms(now));
    std::vector<Victim> out;
    while (q->executeStep()) {
        out.push_back({.id = q->getColumn(0).getInt64(),
                       .updated_at = q->getColumn(1).getInt64(),
                       .used = q->getColumn(2).getInt() != 0});
    }
    return out;
}

// Deletes `victim`, in a transaction of its own; nothing when somebody used it since it was listed.
Result<std::vector<std::int64_t>> remove_unchanged(Db& db, const Victim& victim) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    const auto same = guard([&] {
        auto q = db.stmt("SELECT 1 FROM sessions WHERE id = ? AND updated_at = ?"
                         " AND " LOL_SESSION_USED " = ?");
        q->bind(1, victim.id);
        q->bind(2, victim.updated_at);
        q->bind(3, victim.used ? 1 : 0);
        return q->executeStep();
    });
    if (!same) {
        return std::unexpected(same.error());
    }
    if (!*same) {
        return std::vector<std::int64_t>{};
    }
    auto removed = remove_in_txn(db, victim.id);
    if (!removed) {
        return removed;
    }
    if (auto committed = txn->commit(); !committed) {
        return std::unexpected(committed.error());
    }
    return removed;
}

// Locks the session just inserted as `id`, the highest there is. Its lock can be taken although no
// other row has that id: by a window whose session was deleted under it, or whose lol.db was
// replaced. Then the session moves on to the next id, or no lol could start while that window
// lives.
Result<SessionLock> lock_new(Db& db, const fs::path& locks_dir, std::int64_t& id) {
    for (;;) {
        auto lock = SessionLock::acquire(locks_dir, id);
        if (lock || lock.error().code != Code::locked) {
            return lock;
        }
        auto moved = guard([&] {
            auto q = db.stmt("UPDATE sessions SET id = id + 1 WHERE id = ?");
            q->bind(1, id);
            return q->exec();
        });
        if (!moved) {
            return std::unexpected(moved.error());
        }
        ++id;
    }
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
    Created created{.id = *id, .lock = {}};
    if (!session.parent_id && !locks_dir.empty()) {
        auto lock = lock_new(db, locks_dir, created.id);
        if (!lock) {
            return std::unexpected(lock.error());
        }
        created.lock.emplace(std::move(*lock));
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
        // The first of them is the one used last, whatever the others are. Each new session asks
        // for it before its first request: ranking them all cost a million instructions there.
        auto q = db.stmt(limit == 1 ? "SELECT " LOL_SESSION_COLUMNS " FROM " LOL_SESSIONS_OF_SCOPE
                                      " AND " LOL_SESSION_USED
                                      " ORDER BY updated_at DESC, id DESC LIMIT ?2"
                                    : "SELECT " LOL_SESSION_COLUMNS " FROM sessions"
                                      " WHERE id IN (" LOL_SESSIONS_KEPT_FIRST " LIMIT ?2)"
                                      " ORDER BY updated_at DESC, id DESC");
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

Result<std::vector<Session>> held(Db& db, const fs::path& locks_dir) {
    const auto ids = SessionLock::all_held(locks_dir);
    if (!ids) {
        return std::unexpected(ids.error());
    }
    return guard([&] {
        auto q = db.stmt("SELECT " LOL_SESSION_COLUMNS " FROM sessions"
                         " WHERE id = ? AND parent_id IS NULL");
        std::vector<Session> out;
        for (const auto id : *ids) {
            q->bind(1, id);
            if (q->executeStep()) {
                out.push_back(read_session(*q));
            }
            q->reset();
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

Result<std::string> secret(Db& db, std::int64_t id) {
    auto stored = guard([&]() -> Result<std::string> {
        auto q = db.stmt("SELECT secret FROM sessions WHERE id = ?");
        q->bind(1, id);
        if (!q->executeStep()) {
            return fail(Code::not_found, std::format("session {} does not exist", id));
        }
        return q->getColumn(0).getString();
    });
    if (!stored || !stored->empty()) {
        return stored;
    }
    // The kernel's, as OpenSSL's are, without building its generator at every start (2 M
    // instructions). Up to 256 bytes come whole or not at all; a sandbox may refuse the call.
    std::array<char, 16> bytes{};
    if (!os::random_bytes(bytes) &&
        !std::ifstream("/dev/urandom", std::ios::binary).read(bytes.data(), std::ssize(bytes))) {
        return fail(Code::io, "no random bytes for the session secret");
    }
    std::string made;
    made.reserve(bytes.size() * 2);
    for (const char b : bytes) {
        made += std::format("{:02x}", static_cast<unsigned char>(b));
    }
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    // One statement: the first writer's secret wins, a later ask (or a racing process) reads it.
    auto kept = guard([&]() -> Result<std::string> {
        auto q = db.stmt("UPDATE sessions SET secret = CASE WHEN secret = '' THEN ?1 ELSE secret"
                         " END WHERE id = ?2 RETURNING secret");
        q->bind(1, made);
        q->bind(2, id);
        if (!q->executeStep()) {
            return fail(Code::not_found, std::format("session {} does not exist", id));
        }
        return q->getColumn(0).getString();
    });
    if (!kept) {
        return kept;
    }
    if (auto committed = txn->commit(); !committed) {
        return std::unexpected(committed.error());
    }
    return kept;
}

Result<void> set_place(Db& db, std::int64_t id, std::string_view cwd, std::string_view branch) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    if (auto done = update_column(db, "UPDATE sessions SET cwd = ? WHERE id = ?", id, cwd); !done) {
        return done;
    }
    if (auto done = update_column(db, "UPDATE sessions SET branch = ? WHERE id = ?", id, branch);
        !done) {
        return done;
    }
    return txn->commit();
}

Result<void> set_title(Db& db, std::int64_t id, std::string_view title) {
    return update_column(db, "UPDATE sessions SET title = ? WHERE id = ?", id, title);
}

Result<void> set_status(Db& db, std::int64_t id, std::string_view status) {
    return update_column(db, "UPDATE sessions SET status = ? WHERE id = ?", id, status);
}

Result<void> set_run(Db& db, std::int64_t id, std::string_view run_json) {
    return update_column(db, "UPDATE sessions SET run_json = ? WHERE id = ?", id, run_json);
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
prune(Db& db, std::string_view scope, TimePoint now, int keep, const fs::path& locks_dir) {
    const auto victims = guard([&] { return victims_of(db, scope, now, keep); });
    if (!victims) {
        return std::unexpected(victims.error());
    }
    std::vector<std::int64_t> pruned;
    for (const Victim& victim : *victims) {
        std::optional<SessionLock> claim; // let go of after the commit
        if (!locks_dir.empty()) {
            auto taken = SessionLock::acquire(locks_dir, victim.id);
            if (!taken) {
                continue; // open in another window (or a doubt): deleting it would lose its work
            }
            claim.emplace(std::move(*taken));
        }
        const auto removed = remove_unchanged(db, victim);
        if (!removed) {
            return removed;
        }
        pruned.insert(pruned.end(), removed->begin(), removed->end());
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

Result<bool> remove_if_unused(Db& db, std::int64_t id, std::optional<SessionLock>& lock) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    auto unused = guard([&] {
        auto q = db.stmt("SELECT 1 FROM sessions WHERE id = ? AND NOT " LOL_SESSION_USED);
        q->bind(1, id);
        return q->executeStep();
    });
    if (!unused || !*unused) {
        return unused;
    }
    if (auto removed = remove_in_txn(db, id); !removed) {
        return std::unexpected(removed.error());
    }
    lock.reset();
    if (auto committed = txn->commit(); !committed) {
        return std::unexpected(committed.error());
    }
    return true;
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
        auto bump =
            db.stmt("UPDATE sessions SET message_count = message_count + 1,"
                    " updated_at = " LOL_USED_AT("?1") " WHERE id = ?2 RETURNING message_count");
        bump->bind(1, to_ms(now));
        bump->bind(2, session_id);
        if (!bump->executeStep()) {
            return fail(Code::not_found, std::format("session {} does not exist", session_id));
        }
        // seq = the new message_count: the counter cache doubles as the sequence.
        const std::int64_t seq = bump->getColumn(0).getInt64();
        bump->reset();

        auto q = db.stmt("INSERT INTO messages (session_id, seq, role, content_json, model,"
                         " tokens_in, tokens_out, tokens_cached, complete, created_at)"
                         " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
        q->bind(1, session_id);
        q->bind(2, seq);
        q->bind(3, message.role);
        q->bind(4, simd::valid_utf8(message.content_json));
        q->bind(5, message.model);
        q->bind(6, message.tokens.in);
        q->bind(7, message.tokens.out);
        q->bind(8, message.tokens.cached);
        q->bind(9, message.complete ? 1 : 0);
        q->bind(10, to_ms(now));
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
        q->bind(1, simd::valid_utf8(std::string(content_json)));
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
        auto touch =
            db.stmt("UPDATE sessions SET updated_at = " LOL_USED_AT("?1") " WHERE id = ?2");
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

namespace {

// A message's identity for the kept-tail match: its length and a hash of its JSON.
struct Fingerprint {
    std::size_t size = 0;
    std::size_t hash = 0;
    bool operator==(const Fingerprint&) const = default;
};

Fingerprint fingerprint_of(const SQLite::Column& json) {
    const std::string_view text{json.getText(), static_cast<std::size_t>(json.getBytes())};
    return {.size = text.size(), .hash = std::hash<std::string_view>{}(text)};
}

// A message of the last cleared history, as the archive holds it.
struct Archived {
    Fingerprint print;
    std::int64_t id = 0; // the row with its content: its own, or the one it repeats
};

// What the last compaction kept: the longest run of `now` (starting within its first few
// messages: the summary and the pins come first) that equals the end of the last cleared history.
// [first, first + count) into `now`, matching [before.size() - count, before.size()); count 0 =
// none.
std::pair<std::size_t, std::size_t> kept_tail(const std::vector<Fingerprint>& now,
                                              const std::vector<Archived>& before) {
    constexpr std::size_t kLead = 8; // messages a rewrite puts before the kept tail, at most
    const auto same = [](const Archived& a, const Fingerprint& b) { return a.print == b; };
    std::pair<std::size_t, std::size_t> best{0, 0};
    for (std::size_t first = 0; first < std::min(kLead, now.size()); ++first) {
        // Longest first: the history's end must fit in what follows `first`.
        const std::size_t room = now.size() - first;
        for (std::size_t from = before.size() - std::min(before.size(), room);
             from < before.size() && before.size() - from > best.second;
             ++from) {
            if (same(before[from], now[first]) &&
                std::equal(before.begin() + static_cast<std::ptrdiff_t>(from),
                           before.end(),
                           now.begin() + static_cast<std::ptrdiff_t>(first),
                           same)) {
                best = {first, before.size() - from};
                break;
            }
        }
    }
    return best;
}

} // namespace

Result<void> clear(Db& db, std::int64_t session_id) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    auto done = guard([&]() -> Result<void> {
        const std::int64_t batch = [&] {
            auto last = db.stmt(
                "SELECT COALESCE(MAX(batch), 0) FROM messages_archive WHERE session_id = ?");
            last->bind(1, session_id);
            last->executeStep();
            return last->getColumn(0).getInt64();
        }();
        // The last cleared history, whole: a kept message is a row that names the one it repeats.
        auto before_q =
            db.stmt("SELECT COALESCE(o.id, a.id), COALESCE(o.content_json, a.content_json)"
                    " FROM messages_archive a LEFT JOIN messages_archive o ON o.id = a.same_as"
                    " WHERE a.session_id = ? AND a.batch = ? ORDER BY a.id");
        before_q->bind(1, session_id);
        before_q->bind(2, batch);
        std::vector<Archived> before;
        while (before_q->executeStep()) {
            before.push_back({.print = fingerprint_of(before_q->getColumn(1)),
                              .id = before_q->getColumn(0).getInt64()});
        }
        auto now_q = db.stmt("SELECT seq, content_json FROM messages"
                             " WHERE session_id = ? AND complete = 1 ORDER BY seq");
        now_q->bind(1, session_id);
        std::vector<std::int64_t> seqs;
        std::vector<Fingerprint> now;
        while (now_q->executeStep()) {
            seqs.push_back(now_q->getColumn(0).getInt64());
            now.push_back(fingerprint_of(now_q->getColumn(1)));
        }
        // In seq order, so the batch is the history as it was: the tail the last compaction kept
        // goes in as rows that name what they repeat, every other message with its content (a
        // message said again elsewhere included).
        const auto [first, count] = kept_tail(now, before);
        const std::size_t offset = before.size() - count;
        auto copy = db.stmt(
            "INSERT INTO messages_archive (session_id, batch, seq, role, content_json, model,"
            " tokens_in, tokens_out, tokens_cached, created_at, same_as)"
            " SELECT session_id, ?2, seq, role, CASE WHEN ?4 IS NULL THEN content_json ELSE ''"
            " END, model, tokens_in, tokens_out, tokens_cached, created_at, ?4 FROM messages"
            " WHERE session_id = ?1 AND seq = ?3");
        for (std::size_t i = 0; i < seqs.size(); ++i) {
            copy->reset();
            copy->bind(1, session_id);
            copy->bind(2, batch + 1);
            copy->bind(3, seqs[i]);
            if (i >= first && i < first + count) {
                copy->bind(4, before[offset + (i - first)].id);
            } else {
                copy->bind(4);
            }
            copy->exec();
        }
        // Only the batch just written is matched against by the next clear: older aliases name
        // nothing anyone reads, and an unchanged history cleared again and again would pile them
        // up.
        auto stale = db.stmt("DELETE FROM messages_archive WHERE session_id = ?1 AND batch < ?2"
                             " AND same_as IS NOT NULL");
        stale->bind(1, session_id);
        stale->bind(2, batch + 1);
        stale->exec();
        // In bytes, not characters: CJK text is three bytes a character. octet_length() reads the
        // row's header alone, not the megabytes behind it.
        auto cap = db.stmt("DELETE FROM messages_archive WHERE id IN (SELECT id FROM (SELECT id,"
                           " SUM(octet_length(content_json)) OVER (ORDER BY id DESC) AS upto"
                           " FROM messages_archive WHERE session_id = ?1) WHERE upto > ?2)");
        cap->bind(1, session_id);
        cap->bind(2, kArchiveBytes);
        cap->exec();
        auto gone = db.stmt("DELETE FROM messages WHERE session_id = ?");
        gone->bind(1, session_id);
        gone->exec();
        auto count_q = db.stmt("UPDATE sessions SET message_count = 0 WHERE id = ?");
        count_q->bind(1, session_id);
        count_q->exec();
        return {};
    });
    if (!done) {
        return done;
    }
    return txn->commit();
}

namespace {

std::vector<StoredMessage> read_messages(SQLite::Statement& q) {
    std::vector<StoredMessage> out;
    while (q.executeStep()) {
        out.push_back(StoredMessage{
            .id = q.getColumn(0).getInt64(),
            .seq = q.getColumn(1).getInt64(),
            .role = q.getColumn(2).getString(),
            .content_json = q.getColumn(3).getString(),
            .model = q.getColumn(4).getString(),
            .tokens = Tokens{.in = q.getColumn(5).getInt64(),
                             .out = q.getColumn(6).getInt64(),
                             .cached = q.getColumn(7).getInt64()},
            .complete = q.getColumn(8).getInt() != 0,
            .created_at = from_ms(q.getColumn(9).getInt64()),
            .repaired = false,
        });
    }
    return out;
}

// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define LOL_MESSAGES                                                                               \
    "SELECT id, seq, role, content_json, model, tokens_in, tokens_out, tokens_cached, complete,"   \
    " created_at FROM messages"

// One damaged page ends the reading of them all with an error. Asked for one at a time, by the ids
// the index has, only what lies on that page is lost: such a message comes back empty.
Result<std::vector<StoredMessage>> list_around_damage(Db& db, std::int64_t session_id) {
    auto listed = guard([&] {
        auto q = db.stmt("SELECT id, seq FROM messages WHERE session_id = ? ORDER BY seq");
        q->bind(1, session_id);
        std::vector<StoredMessage> out;
        while (q->executeStep()) {
            out.push_back(StoredMessage{.id = q->getColumn(0).getInt64(),
                                        .seq = q->getColumn(1).getInt64(),
                                        .role = {},
                                        .content_json = {},
                                        .model = {},
                                        .tokens = {},
                                        .created_at = {}});
        }
        return out;
    });
    if (!listed) {
        return listed;
    }
    for (auto& message : *listed) {
        auto row = guard([&] {
            auto q = db.stmt(LOL_MESSAGES " WHERE id = ?");
            q->bind(1, message.id);
            return read_messages(*q);
        });
        if (row && !row->empty()) {
            message = std::move(row->front());
        } else if (!row && row.error().code != Code::corrupt) {
            return row;
        }
    }
    return listed;
}

} // namespace

Result<std::vector<StoredMessage>> list(Db& db, std::int64_t session_id) {
    auto listed = guard([&] {
        auto q = db.stmt(LOL_MESSAGES " WHERE session_id = ? ORDER BY seq");
        q->bind(1, session_id);
        return read_messages(*q);
    });
    if (!listed && listed.error().code == Code::corrupt) {
        listed = list_around_damage(db, session_id);
    }
    if (!listed) {
        return listed;
    }
    // A lol before v1.1 stored bytes that are not UTF-8 (a Latin-1 file a tool read): such a row
    // no longer parses, and every resume would stop on it. valid_utf8 turns each bad byte into
    // the three of U+FFFD, so a longer result is a repaired row.
    for (auto& m : *listed) {
        auto valid = simd::valid_utf8(m.content_json);
        m.repaired = valid.size() != m.content_json.size();
        m.content_json = std::move(valid);
    }
    return listed;
}

Result<std::vector<StoredMessage>> archived(Db& db, std::int64_t session_id) {
    return guard([&] {
        auto q = db.stmt("SELECT id, seq, role, content_json, model, tokens_in, tokens_out,"
                         " tokens_cached, 1, created_at FROM messages_archive"
                         " WHERE session_id = ? AND same_as IS NULL ORDER BY id");
        q->bind(1, session_id);
        return read_messages(*q);
    });
}

} // namespace lol::store::messages

#undef LOL_MESSAGES
#undef LOL_SESSION_COLUMNS
#undef LOL_SESSIONS_KEPT_FIRST
#undef LOL_LAST_USE
#undef LOL_SESSIONS_OF_SCOPE
#undef LOL_SESSIONS_ORDER
#undef LOL_SESSIONS_RANKED
#undef LOL_SESSION_USED
