#pragma once

#include <openssl/types.h>

namespace lol::net {

// SHA-1 and SHA-256, fetched from OpenSSL's default provider once per process and kept until
// exit. Pass them to EVP_Digest / EVP_DigestInit_ex instead of EVP_sha1() / EVP_sha256(): those
// fetch on every call, and the first fetches, made on two threads at once, fill OpenSSL's name
// table while the other thread reads it. Its readers are ordered by atomics TSan cannot see in an
// uninstrumented OpenSSL, so that is a race report whenever the suppression cannot name the frame
// (tests/canary/tsan_suppressions.cpp). A fetched digest never looks a name up again, and the
// first fetch here completes before any other thread uses it. Null when OpenSSL has no such
// digest: EVP_Digest then fails, as it does for any digest error. Any thread.
[[nodiscard]] const EVP_MD* sha1();
[[nodiscard]] const EVP_MD* sha256();

} // namespace lol::net
