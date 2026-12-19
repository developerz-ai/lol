#include "lol/update/crypto.hpp"

#include "lol/net/digest.hpp"

#include <openssl/evp.h>

#include <array>
#include <memory>
#include <span>

namespace lol::update {

namespace {

struct PkeyFree {
    void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); }
};

struct MdCtxFree {
    void operator()(EVP_MD_CTX* p) const { EVP_MD_CTX_free(p); }
};

using Pkey = std::unique_ptr<EVP_PKEY, PkeyFree>;
using MdCtx = std::unique_ptr<EVP_MD_CTX, MdCtxFree>;

const unsigned char* bytes(std::string_view s) {
    return reinterpret_cast<const unsigned char*>(s.data()); // NOLINT(*-reinterpret-cast)
}

} // namespace

std::expected<std::string, Error> sha256_hex(std::string_view data) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    if (EVP_Digest(data.data(), data.size(), digest.data(), &size, net::sha256(), nullptr) != 1) {
        return std::unexpected(
            Error{.code = Code::io, .message = "SHA-256 failed (OpenSSL)", .fix = {}});
    }
    static constexpr std::string_view kHex = "0123456789abcdef";
    std::string out;
    out.reserve(std::size_t{size} * 2U);
    for (const unsigned char byte : std::span{digest}.first(size)) {
        out += kHex[byte >> 4U];
        out += kHex[byte & 0xfU];
    }
    return out;
}

bool ed25519_verify(std::span<const unsigned char, 32> public_key,
                    std::string_view message,
                    std::string_view signature) {
    const Pkey key{EVP_PKEY_new_raw_public_key(
        EVP_PKEY_ED25519, nullptr, public_key.data(), public_key.size())};
    const MdCtx ctx{EVP_MD_CTX_new()};
    if (!key || !ctx) {
        return false;
    }
    if (EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) != 1) {
        return false;
    }
    return EVP_DigestVerify(
               ctx.get(), bytes(signature), signature.size(), bytes(message), message.size()) == 1;
}

} // namespace lol::update
