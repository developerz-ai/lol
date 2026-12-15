#pragma once

#include "lol/update/error.hpp"

#include <expected>
#include <span>
#include <string>
#include <string_view>

namespace lol::update {

// Lowercase hex SHA-256 of `data` (OpenSSL EVP).
[[nodiscard]] std::expected<std::string, Error> sha256_hex(std::string_view data);

// True when `signature` is a valid Ed25519 signature of `message` under the raw 32-byte key.
[[nodiscard]] bool ed25519_verify(std::span<const unsigned char, 32> public_key,
                                  std::string_view message,
                                  std::string_view signature);

} // namespace lol::update
