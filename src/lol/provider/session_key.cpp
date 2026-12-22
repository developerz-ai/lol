#include "lol/provider/session_key.hpp"

#include "lol/net/digest.hpp"

#include <algorithm>
#include <array>
#include <cstddef>

namespace lol::provider {

namespace {

constexpr std::size_t kHalf = 16; // bytes of the MAC that are sent, as 32 hex characters

// HMAC-SHA256(secret, text), its first kHalf bytes in hex.
std::string mac_hex(std::string_view secret, std::string_view text) {
    const auto mac = net::hmac_sha256(secret, text);
    static constexpr std::string_view kHex = "0123456789abcdef";
    std::string hex;
    hex.reserve(2 * kHalf);
    for (std::size_t i = 0; i < kHalf; ++i) {
        hex += kHex[mac.at(i) >> 4U];
        hex += kHex[mac.at(i) & 0x0FU];
    }
    return hex;
}

} // namespace

std::string session_key(std::string_view secret, std::string_view host, std::string_view agent) {
    if (secret.empty()) {
        return {};
    }
    const auto id = mac_hex(secret, host);
    if (agent.empty()) {
        agent = "main";
    }
    // lol's own fixed agents say nothing about the user's work; any other name can (a worker's
    // topic is a path, a role file's name a client's): it goes as a keyed hash of host and name.
    static constexpr std::array<std::string_view, 3> kPlain{"main", "judge", "pulse"};
    if (std::ranges::contains(kPlain, agent)) {
        return id + ':' + std::string{agent};
    }
    std::string named{host};
    named += '\n';
    named += agent;
    return id + ':' + mac_hex(secret, named);
}

} // namespace lol::provider
