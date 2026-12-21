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

// The real filesystem probe.
[[nodiscard]] bool path_exists(const std::string& path, bool dir);

} // namespace lol::net
