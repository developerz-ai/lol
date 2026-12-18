#include "lol/net/digest.hpp"

#include <openssl/evp.h>

#include <memory>

namespace lol::net {

namespace {

struct MdFree {
    void operator()(EVP_MD* md) const { EVP_MD_free(md); }
};

using Md = std::unique_ptr<EVP_MD, MdFree>;

} // namespace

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
