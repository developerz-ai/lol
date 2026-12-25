#pragma once

#include "lol/os/fd.hpp"
#include "lol/store/error.hpp"

#include <cstdint>
#include <filesystem>
#include <vector>

namespace lol::store {

// One process per session (docs/idea/07-storage.md): resuming takes ~/.lol/locks/<id>.lock. A
// second `lol -r 1` gets Code::locked naming the live pid and opens nothing.
//
// The lock is an flock on the file, which the kernel drops when the holder dies, so a kill -9
// never leaves a stale lock and PID reuse cannot fake a live one. The file holds "pid start" so
// the refusal can name the holder. Released (unlinked, then closed) by the destructor.
class SessionLock {
public:
    [[nodiscard]] static Result<SessionLock> acquire(const std::filesystem::path& locks_dir,
                                                     std::int64_t session_id);

    // Whether another SessionLock holds the session right now (a non-blocking flock probe that
    // takes nothing). Retention asks it so a window idle in a long tool call keeps its session.
    [[nodiscard]] static bool held(const std::filesystem::path& locks_dir, std::int64_t session_id);

    // The ids of all sessions held right now, lowest first. It looks at the lock files, of which
    // there are a few, however many sessions lol.db has.
    [[nodiscard]] static Result<std::vector<std::int64_t>>
    all_held(const std::filesystem::path& locks_dir);

    // Whether this process is the one that holds the session (the pid in its file is ours).
    [[nodiscard]] static bool held_by_me(const std::filesystem::path& locks_dir,
                                         std::int64_t session_id);

    SessionLock(SessionLock&&) noexcept = default;
    SessionLock& operator=(SessionLock&&) = delete;
    SessionLock(const SessionLock&) = delete;
    SessionLock& operator=(const SessionLock&) = delete;
    ~SessionLock();

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
    SessionLock(std::filesystem::path path, os::Fd fd);
    std::filesystem::path path_;
    os::Fd fd_; // empty once moved from
};

} // namespace lol::store
