#pragma once

#include <openssl/types.h>

#include <array>
#include <string_view>

namespace lol::net {

using Sha256 = std::array<unsigned char, 32>;

// SHA-256 and HMAC-SHA256 (RFC 2104) of bytes in hand: the plain hash function, without OpenSSL's
// provider layer. A process's first EVP digest names every algorithm OpenSSL has and reads
// openssl.cnf, 5 M instructions a run's first request would wait for. Any thread.
[[nodiscard]] Sha256 sha256_of(std::string_view bytes);
[[nodiscard]] Sha256 hmac_sha256(std::string_view key, std::string_view bytes);

// SHA-1 and SHA-256, fetched from OpenSSL's default provider once per process and kept until
// exit, for a hash fed piece by piece. Pass them to EVP_Digest / EVP_DigestInit_ex instead of
// EVP_sha1() / EVP_sha256(): those fetch on every call, and the first fetches, made on two threads
// at once, fill OpenSSL's name table while the other thread reads it. Its readers are ordered by
// atomics TSan cannot see in an uninstrumented OpenSSL, so that is a race report whenever the
// suppression cannot name the frame (tests/canary/tsan_suppressions.cpp). A fetched digest never
// looks a name up again, and the first fetch here completes before any other thread uses it. Null
// when OpenSSL has no such digest: EVP_Digest then fails, as it does for any digest error. Any
// thread.
[[nodiscard]] const EVP_MD* sha1();
[[nodiscard]] const EVP_MD* sha256();

} // namespace lol::net
