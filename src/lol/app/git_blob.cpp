#include "lol/app/git_blob.hpp"

#include "lol/net/digest.hpp"

#include <openssl/evp.h>

#include <array>
#include <format>
#include <span>

namespace lol::app {

void BlobHash::Free::operator()(EVP_MD_CTX* p) const {
    EVP_MD_CTX_free(p);
}

BlobHash::BlobHash(std::size_t oid_size, std::uint64_t size) : ctx_(EVP_MD_CTX_new()) {
    const auto* md = oid_size == 64 ? net::sha256() : net::sha1();
    ok_ = ctx_ && EVP_DigestInit_ex(ctx_.get(), md, nullptr) == 1;
    const auto header = std::format("blob {}", size);
    feed({header.c_str(), header.size() + 1}); // git's header ends in a NUL
}

void BlobHash::feed(std::string_view bytes) {
    ok_ = ok_ && EVP_DigestUpdate(ctx_.get(), bytes.data(), bytes.size()) == 1;
}

std::string BlobHash::hex() {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    std::string out;
    if (ok_ && EVP_DigestFinal_ex(ctx_.get(), digest.data(), &size) == 1) {
        for (const auto byte : std::span{digest}.first(size)) {
            out += std::format("{:02x}", byte);
        }
    }
    ok_ = false;
    return out;
}

} // namespace lol::app
