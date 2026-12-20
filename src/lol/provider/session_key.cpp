#include "lol/provider/session_key.hpp"

#include "lol/net/digest.hpp"

#include <openssl/hmac.h>

#include <array>
#include <cstddef>

namespace lol::provider {

std::string session_key(std::string_view secret, std::string_view host, std::string_view agent) {
    if (secret.empty()) {
        return {};
    }
    std::array<unsigned char, 32> mac{};
    unsigned int length = 0;
    const auto* const ok = HMAC(net::sha256(),
                                secret.data(),
                                static_cast<int>(secret.size()),
                                reinterpret_cast<const unsigned char*>(host.data()),
                                host.size(),
                                mac.data(),
                                &length);
    if (ok == nullptr || length < 16) {
        return {};
    }
    static constexpr std::string_view kHex = "0123456789abcdef";
    std::string key;
    key.reserve(33 + agent.size());
    for (std::size_t i = 0; i < 16; ++i) {
        key += kHex[mac[i] >> 4U];
        key += kHex[mac[i] & 0x0FU];
    }
    key += ':';
    key += agent.empty() ? std::string_view{"main"} : agent;
    return key;
}

} // namespace lol::provider
