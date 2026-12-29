#pragma once

// What people said about trust in certificates on this machine: trust_macos.cpp. Linux has no such
// settings, there an administrator adds to the certificate files. See process.hpp for the rule.

#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::os {

// One setting of a certificate as the system keeps it, by the system's own names: a number in
// decimals, a policy by its object identifier. It holds where all its conditions are met, so with
// none of them everywhere.
using TrustSetting = std::map<std::string, std::string>;

// In place of a name or a value that lol cannot read.
inline constexpr std::string_view kUnreadable = "?";

struct TrustRecord {
    std::string certificate; // DER
    bool admin = false;      // the administrator's, for every user; else this user's own
    // Empty: trusted for every use. nullopt: there are some, and they cannot be read.
    std::optional<std::vector<TrustSetting>> settings;
};

using TrustReader = std::expected<std::vector<TrustRecord>, std::string> (*)();

#if defined(__APPLE__)

// All that this user and the administrator set; a certificate that is only in a keychain is not
// among it. Or why there is no telling. It asks a service of the system, which takes some
// milliseconds and may hang: for a thread of its own.
[[nodiscard]] std::expected<std::vector<TrustRecord>, std::string> trust_records();
inline constexpr TrustReader kTrustReader = trust_records;

// Goes on from "set SSL_CERT_FILE to the CA that signed it" with what else a user can do here.
inline constexpr std::string_view kOrTrustTheCa = ", or trust that CA in Keychain Access";

#else

inline constexpr TrustReader kTrustReader = nullptr;
inline constexpr std::string_view kOrTrustTheCa;

#endif

} // namespace lol::os
