#pragma once

#include "lol/store/clock.hpp"
#include "lol/store/db.hpp"
#include "lol/store/error.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/usage.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::store {

// Retention (docs/idea/07-storage.md, decision 020): every top-level session used in the last 7
// days, then the latest 4 per repo (per cwd outside a repo). Subagent sessions hang off their
// parent and go with it.
inline constexpr int kSessionsKept = 4;
inline constexpr std::chrono::days kRecentKept{7};
// latest()'s limit: every session retention keeps.
inline constexpr int kAllKept = -1;
// An unfinished judged run is days of work a resume picks up: it is never pruned while it was
// used in the last 14 days, and it does not count against the 4.
inline constexpr std::chrono::days kUnfinishedKept{14};
// What compactions rewrote away stays in messages_archive, up to this much JSON per session; the
// oldest goes first.
inline constexpr std::int64_t kArchiveBytes = std::int64_t{8} << 20U;

// Defaults are spelled out so designated initializers may omit fields under GCC's
// -Wmissing-field-initializers.
// NOLINTBEGIN(readability-redundant-member-init)
struct NewSession {
    std::optional<std::int64_t> parent_id = {}; // set for a subagent's session
    std::string cwd = {};
    std::string repo_root = {}; // empty outside a repo
    std::string branch = {};
    std::string title = {};
    std::string model = {};
    std::string models_json = "[]";
};

// NOLINTEND(readability-redundant-member-init)

struct Session {
    std::int64_t id = 0;
    std::optional<std::int64_t> parent_id;
    std::string cwd;
    std::string repo_root;
    std::string branch;
    std::string scope;
    std::string title;
    std::string models_json;
    std::string model;
    TimePoint created_at;
    TimePoint updated_at;
    std::string status;
    std::int64_t message_count = 0;
    Tokens tokens;                  // own
    std::int64_t tokens_subs = 0;   // all descendants' in + out + cached
    std::optional<double> cost_usd; // own + descendants; nullopt = no known price yet
    std::string run_json;           // set_run()'s; empty = nothing unfinished was ever stored
};

struct Created {
    std::int64_t id = 0;
    std::vector<std::int64_t> pruned; // sessions deleted by retention
    std::optional<SessionLock> lock;  // the new session's, when a `locks_dir` was given
};

// NOLINTBEGIN(readability-redundant-member-init)
struct NewMessage {
    std::string role = {};         // system | user | assistant | tool
    std::string content_json = {}; // the contracts § 1 Message as JSON; opaque to the store
    std::string model = {};
    Tokens tokens = {};
    bool complete = true; // false while a streamed message is still arriving
};

// NOLINTEND(readability-redundant-member-init)

struct StoredMessage {
    std::int64_t id = 0;
    std::int64_t seq = 0;
    std::string role;
    std::string content_json;
    std::string model;
    Tokens tokens;
    bool complete = true;
    TimePoint created_at;
    // list() found bytes that are not UTF-8 (a row of a lol before v1.1) and replaced them with
    // U+FFFD, here only: the row stays as it is, and is found again, until the caller replaces the
    // history (clear, append), as what was signed after other bytes has to go with it.
    bool repaired = false;
};

// The retention key: repo root when in a repo, else the cwd.
[[nodiscard]] std::string scope_of(std::string_view cwd, std::string_view repo_root);

} // namespace lol::store

namespace lol::store::sessions {

// Creates a session. A top-level one also enforces retention on its scope in the same
// transaction: of the used ones not used in the last 7 days, all but the latest 4 go, what is done
// before an unfinished run (their usage rolled up into usage_daily first), and so does every other
// unused one. An unfinished judged run used in the
// last 14 days stays and is not one of the 4. Used = it has a message or a run; the new one is not,
// yet.
// With `locks_dir`, each candidate's SessionLock is taken before its delete and held until the
// commit: a session open in another window is skipped, and a resume cannot take one between the
// check and the delete. The new session's lock is taken before the commit too, or another lol could
// take it for a left-over. An empty `locks_dir` claims nothing (no window can be live: tests).
[[nodiscard]] Result<Created> create(Db& db,
                                     const NewSession& session,
                                     TimePoint now,
                                     const std::filesystem::path& locks_dir = {});

[[nodiscard]] Result<Session> get(Db& db, std::int64_t id);

// The used top-level sessions of a scope, most recently used first, at most `limit` (kAllKept: all
// of them): /resume, lol -r N, lol -c. Retention runs at every new session and daily, so what is
// left is what it keeps: the week's, then the latest 4. The first `limit` are those retention
// would keep longest.
[[nodiscard]] Result<std::vector<Session>>
latest(Db& db, std::string_view scope, int limit = kAllKept);

// A session's direct subagents, oldest first (status line: per-subagent counters).
[[nodiscard]] Result<std::vector<Session>> children(Db& db, std::int64_t id);

// Every scope that has a top-level session: the repos lol has seen.
[[nodiscard]] Result<std::vector<std::string>> scopes(Db& db);

// The top-level sessions a lol holds open right now (SessionLock::held), oldest first: whose
// spills, worktree and run are in use.
[[nodiscard]] Result<std::vector<Session>> held(Db& db, const std::filesystem::path& locks_dir);

// Every repo root a session was started in.
[[nodiscard]] Result<std::vector<std::string>> repo_roots(Db& db);

// The session's 128-bit random secret as 32 hex chars, made and stored on the first ask, the same
// on every later one and after a resume: the key its provider session id is hashed with (RT1).
// Two processes asking at once get the same one.
[[nodiscard]] Result<std::string> secret(Db& db, std::int64_t id);

// Where the session runs now: a resume from another directory of the repo, or on another branch,
// writes it, so the next resume and /resume's list say where it was (GX5, GX6). The scope stays.
[[nodiscard]] Result<void>
set_place(Db& db, std::int64_t id, std::string_view cwd, std::string_view branch);

[[nodiscard]] Result<void> set_title(Db& db, std::int64_t id, std::string_view title);

[[nodiscard]] Result<void> set_status(Db& db, std::int64_t id, std::string_view status);

// The run in progress or left unfinished, opaque to the store.
[[nodiscard]] Result<void> set_run(Db& db, std::int64_t id, std::string_view run_json);

[[nodiscard]] Result<void>
set_model(Db& db, std::int64_t id, std::string_view model, std::string_view models_json);

// Keeps every used top-level session of a scope used since `now` - 7 days, and `keep` in all, the
// newest and then those with an unfinished run first, besides every unfinished judged run used
// since `now` - 14 days, and any one another window holds (claimed as in create()); returns every
// deleted id.
[[nodiscard]] Result<std::vector<std::int64_t>> prune(Db& db,
                                                      std::string_view scope,
                                                      TimePoint now,
                                                      int keep = kSessionsKept,
                                                      const std::filesystem::path& locks_dir = {});

// Deletes a session with its subagents, messages and usage (usage rolled up first); returns
// every deleted id.
[[nodiscard]] Result<std::vector<std::int64_t>> remove(Db& db, std::int64_t id);

// Deletes the session when it was never used; whether it did. `lock` is let go before the commit:
// SQLite gives the id to the next session, whose lock must be free by then.
[[nodiscard]] Result<bool>
remove_if_unused(Db& db, std::int64_t id, std::optional<SessionLock>& lock);

} // namespace lol::store::sessions

namespace lol::store::messages {

// Appends with the next seq and bumps the session's message_count and updated_at in one txn.
// Returns the message id.
[[nodiscard]] Result<std::int64_t>
append(Db& db, std::int64_t session_id, const NewMessage& message, TimePoint now);

// Rewrites a message's content (a streamed message's checkpoint, or its final form).
[[nodiscard]] Result<void> update(Db& db,
                                  std::int64_t message_id,
                                  std::string_view content_json,
                                  bool complete,
                                  const Tokens& tokens,
                                  TimePoint now);

// Deletes a session's messages (a compacted history replaces them, in the caller's Txn). The
// complete ones move to messages_archive first. The tail the last compaction kept (found as the
// end of the history the last clear archived) is not stored again, however many compactions keep
// it; a message said twice at different points is archived twice. Past kArchiveBytes of JSON the
// session's oldest go.
[[nodiscard]] Result<void> clear(Db& db, std::int64_t session_id);

// A session's messages in seq order, partial ones included (complete == false).
[[nodiscard]] Result<std::vector<StoredMessage>> list(Db& db, std::int64_t session_id);

// What compactions took out of a session's messages, oldest first (`seq` as it was then).
[[nodiscard]] Result<std::vector<StoredMessage>> archived(Db& db, std::int64_t session_id);

} // namespace lol::store::messages
