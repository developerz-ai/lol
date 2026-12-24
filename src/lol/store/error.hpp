#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <utility>

namespace lol::store {

// Contracts § 13: every failure carries what happened and, when known, the command that fixes it.
enum class Code : std::uint8_t {
    io,           // a file, dir or process outside SQLite failed
    sqlite,       // SQLite reported an error (message has its text)
    busy,         // another process held the write lock past busy_timeout
    full,         // no room left on the disk lol.db is on
    corrupt,      // the DB file is not a database or fails its integrity check
    newer_schema, // the DB was written by a newer lol: forward-only migrations refuse it
    not_found,    // the row the caller named does not exist
    locked,       // a session is live in another process
    command,      // an external command (git, gh) exited non-zero
    invalid,      // the caller used an object after it finished (a programming error)
    interrupted,  // a stop request cut a statement or a walk short: nothing was half-changed
};

struct Error {
    Code code;
    std::string message;
    std::string fix; // empty when there is nothing the user can run
};

template <typename T>
using Result = std::expected<T, Error>;

[[nodiscard]] inline std::unexpected<Error>
fail(Code code, std::string message, std::string fix = {}) {
    return std::unexpected(
        Error{.code = code, .message = std::move(message), .fix = std::move(fix)});
}

} // namespace lol::store
