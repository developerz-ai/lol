#pragma once

#include "lol/net/proxy.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace lol::net {

struct CaSource {
    enum class Kind : std::uint8_t { file, dir };

    Kind kind;
    std::string path; // for `dir`: one or more directories, ':'-separated like SSL_CERT_DIR

    friend bool operator==(const CaSource&, const CaSource&) = default;
};

// True when `path` exists as a regular file (dir=false) or directory (dir=true).
using PathProbe = std::function<bool(const std::string& path, bool dir)>;

// A statically linked OpenSSL's OPENSSLDIR points into the build tree, so the
// system CA store has to be found by hand (research cpp-stack.md § 8):
// `configured` (ClientOptions::ca_file) → $SSL_CERT_FILE → $SSL_CERT_DIR → the distro
// bundles. nullopt = nothing found; the caller falls back to OpenSSL defaults.
[[nodiscard]] std::optional<CaSource>
find_ca_bundle(const std::string& configured, const EnvLookup& env, const PathProbe& exists);

// Whether the environment names what to trust ($SSL_CERT_FILE, $SSL_CERT_DIR).
[[nodiscard]] bool names_ca(const EnvLookup& env);

// The distro's directory of certificates named by subject hash (`<hash>.0`, one file each, as
// `openssl rehash` makes them), when `hashed` says one holds any. OpenSSL reads from it only the
// certificates a server's chain asks for, where a bundle is parsed whole: ~110 certificates, 39 M
// instructions, before the first handshake.
[[nodiscard]] std::optional<std::string>
find_ca_dir(const std::function<bool(const std::string& dir)>& hashed);

// Whether `dir` holds a certificate named by hash: the real probe of find_ca_dir.
[[nodiscard]] bool holds_hashed_certificates(const std::string& dir);

// The real filesystem probe.
[[nodiscard]] bool path_exists(const std::string& path, bool dir);

} // namespace lol::net
