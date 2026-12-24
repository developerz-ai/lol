#include "lol/provider/session_key.hpp"

#include "lol/net/digest.hpp"

#include <algorithm>
#include <array>
#include <cstddef>

namespace lol::provider {

namespace {

constexpr std::size_t kIdBytes = 16; // of the MAC that are sent, as 32 hex characters
// With the id and the colon 57 characters: OpenAI answers 400 to a `prompt_cache_key` over 64. 96
// bits still tell any two agents of a session apart.
constexpr std::size_t kAgentBytes = 12;

// HMAC-SHA256(secret, text), its first `bytes` bytes in hex.
std::string mac_hex(std::string_view secret, std::string_view text, std::size_t bytes) {
    const auto mac = net::hmac_sha256(secret, text);
    static constexpr std::string_view kHex = "0123456789abcdef";
    std::string hex;
    hex.reserve(2 * bytes);
    for (std::size_t i = 0; i < bytes; ++i) {
        hex += kHex[mac.at(i) >> 4U];
        hex += kHex[mac.at(i) & 0x0FU];
    }
    return hex;
}

} // namespace

std::string session_group(std::string_view secret, std::string_view host) {
    return secret.empty() ? std::string{} : mac_hex(secret, host, kIdBytes);
}

std::string session_key(std::string_view secret, std::string_view host, std::string_view agent) {
    const auto id = session_group(secret, host);
    if (id.empty()) {
        return {};
    }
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
    return id + ':' + mac_hex(secret, named, kAgentBytes);
}

} // namespace lol::provider
