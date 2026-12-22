// SHA256_Init and its kin are deprecated in favour of EVP, whose start-up cost they are used to
// avoid here (digest.hpp); nothing else in this file is.
#define OPENSSL_SUPPRESS_DEPRECATED

#include "lol/net/digest.hpp"

#include <openssl/evp.h>
#include <openssl/sha.h>

#include <algorithm>
#include <memory>

namespace lol::net {

namespace {

struct MdFree {
    void operator()(EVP_MD* md) const { EVP_MD_free(md); }
};

using Md = std::unique_ptr<EVP_MD, MdFree>;

using Block = std::array<unsigned char, SHA256_CBLOCK>;

Sha256 hash(std::string_view head, std::string_view tail) {
    SHA256_CTX ctx{}; // the three calls fail only on a null argument
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, head.data(), head.size());
    SHA256_Update(&ctx, tail.data(), tail.size());
    Sha256 out{};
    SHA256_Final(out.data(), &ctx);
    return out;
}

template <std::size_t N>
std::string_view view(const std::array<unsigned char, N>& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), N};
}

Block xored(const Block& key, unsigned char pad) {
    Block out{};
    std::ranges::transform(
        key, out.begin(), [pad](unsigned char c) { return static_cast<unsigned char>(c ^ pad); });
    return out;
}

} // namespace

Sha256 sha256_of(std::string_view bytes) {
    return hash(bytes, {});
}

Sha256 hmac_sha256(std::string_view key, std::string_view bytes) {
    constexpr unsigned char kInner = 0x36;
    constexpr unsigned char kOuter = 0x5c;
    Block block{};
    if (key.size() > block.size()) {
        std::ranges::copy(sha256_of(key), block.begin());
    } else {
        std::ranges::copy(key, block.begin());
    }
    const Sha256 inner = hash(view(xored(block, kInner)), bytes);
    return hash(view(xored(block, kOuter)), view(inner));
}

// Function-local statics: C++ runs the fetch once, and every other caller waits for it. Freed
// at exit before OpenSSL's own cleanup, which it registered first.
const EVP_MD* sha1() {
    static const Md md{EVP_MD_fetch(nullptr, "SHA1", nullptr)};
    return md.get();
}

const EVP_MD* sha256() {
    static const Md md{EVP_MD_fetch(nullptr, "SHA256", nullptr)};
    return md.get();
}

} // namespace lol::net
