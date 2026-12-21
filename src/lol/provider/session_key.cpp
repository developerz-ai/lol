#include "lol/provider/session_key.hpp"

#include "lol/net/digest.hpp"

#include <openssl/hmac.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>

namespace lol::provider {

namespace {

constexpr std::size_t kHalf = 16; // bytes of the MAC that are sent, as 32 hex characters

// HMAC-SHA256(secret, text), its first kHalf bytes in hex; none if OpenSSL fails.
std::optional<std::string> mac_hex(std::string_view secret, std::string_view text) {
    std::array<unsigned char, 32> mac{};
    unsigned int length = 0;
    const auto* const ok = HMAC(net::sha256(),
                                secret.data(),
                                static_cast<int>(secret.size()),
                                reinterpret_cast<const unsigned char*>(text.data()),
                                text.size(),
                                mac.data(),
                                &length);
    if (ok == nullptr || length < kHalf) {
        return std::nullopt;
    }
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
    if (!id) {
        return {};
    }
    if (agent.empty()) {
        agent = "main";
    }
    // lol's own fixed agents say nothing about the user's work; any other name can (a worker's
    // topic is a path, a role file's name a client's): it goes as a keyed hash of host and name.
    static constexpr std::array<std::string_view, 3> kPlain{"main", "judge", "pulse"};
    if (std::ranges::contains(kPlain, agent)) {
        return *id + ':' + std::string{agent};
    }
    std::string named{host};
    named += '\n';
    named += agent;
    const auto suffix = mac_hex(secret, named);
    return suffix ? *id + ':' + *suffix : std::string{};
}

} // namespace lol::provider
