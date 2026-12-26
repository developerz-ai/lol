#pragma once

#include <cstddef>
#include <string>
#include <string_view>

// Text that leaves lol (a request body, a stored message, a JSON event) must be UTF-8: a strict
// API refuses anything else, and a stored row that is not UTF-8 no longer parses. This is the one
// place that rule is kept (RFC 3629: no overlong form, no surrogate, nothing past U+10FFFF).
namespace lol::simd {

struct Character {
    char32_t code = 0;
    std::size_t size = 0; // in bytes
};

// The character `s` starts with; size 0 when it starts with none.
[[nodiscard]] Character character_at(std::string_view s) noexcept;

// `s` with every byte that starts no valid character replaced by U+FFFD. Already valid text (the
// common case) is returned as is, without a copy: ASCII runs are skipped with the SIMD scan.
[[nodiscard]] std::string valid_utf8(std::string s);

// The largest cut <= n (and <= s.size()) that does not split a character: s.substr(0, cut) is
// valid where s was. Bytes that are no character count as one each, so a cut is never pushed
// back past one.
[[nodiscard]] std::size_t utf8_floor(std::string_view s, std::size_t n) noexcept;

} // namespace lol::simd
