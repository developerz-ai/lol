#pragma once

#include <openssl/types.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace lol::app {

// The git object id a file with exactly these bytes has (a link's bytes are its target), fed piece
// by piece: the raw bytes, before any filter git would put them through.
class BlobHash {
public:
    // `oid_size`: of the repo's ids in hex, 40 (SHA-1) or 64 (SHA-256). `size`: of all the bytes to
    // come.
    BlobHash(std::size_t oid_size, std::uint64_t size);

    void feed(std::string_view bytes);
    // Ends it: the id, "" when OpenSSL failed. Once.
    [[nodiscard]] std::string hex();

private:
    struct Free {
        void operator()(EVP_MD_CTX* p) const;
    };

    std::unique_ptr<EVP_MD_CTX, Free> ctx_;
    bool ok_ = false;
};

} // namespace lol::app
