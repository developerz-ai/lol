#pragma once

#include <cstdint>
#include <string>

namespace lol::config {

enum class Code : std::uint8_t {
    io,             // a file could not be read, written or watched
    invalid,        // config.toml (or a key spec) is malformed; the message names file:line:col
    missing_key,    // a `$ENV` key names an unset or empty variable
    command_failed, // a `!command` key exited non-zero or printed nothing
    timed_out,      // a `!command` key did not end in its time
    no_match,       // a model name matched nothing in the catalog
    not_a_repo,     // no git repository above the directory
};

// The internal error shape of 15-contracts § 13: `lol: <message>` and, when known, `fix: <fix>`.
// A message never contains a key value.
struct Error {
    Code code;
    std::string message;
    std::string fix;
};

} // namespace lol::config
