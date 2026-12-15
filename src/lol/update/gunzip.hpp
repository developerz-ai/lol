#pragma once

#include "lol/update/error.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

namespace lol::update {

// Decompresses a single-member gzip file (RFC 1952) and checks its CRC-32 and size trailer.
// Fails with Code::corrupt on a bad header, bad deflate data, a trailer mismatch or output
// past `max_size`. Uses Beast's zlib port, so lol needs no zlib dependency.
[[nodiscard]] std::expected<std::string, Error> gunzip(std::string_view gz, std::size_t max_size);

[[nodiscard]] std::uint32_t crc32(std::string_view data);

} // namespace lol::update
