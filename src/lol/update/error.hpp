#pragma once

#include <cstdint>
#include <string>

namespace lol::update {

// Contracts § 13 shape: a user-facing error prints `lol: <message>` and, when set, `fix: <fix>`.
enum class Code : std::uint8_t {
    network,         // the releases API or an asset download failed
    bad_release,     // the release JSON or SHA256SUMS is malformed
    no_asset,        // the release has no asset for this os/arch
    bad_signature,   // SHA256SUMS.sig does not verify against the compiled-in key
    bad_checksum,    // the asset's SHA-256 is not the signed one
    corrupt,         // the .gz does not decompress
    package_managed, // the binary lives under a package manager's prefix
    not_writable,    // the binary's directory is not writable
    io,              // a filesystem call failed
    smoke_failed,    // the new binary did not print the expected version
    other_major,     // nobody asked for the update, and the release may break something
    overtaken,       // another update put its binary in place first
};

struct Error {
    Code code;
    std::string message;
    std::string fix;
};

} // namespace lol::update
