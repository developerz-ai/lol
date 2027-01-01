#pragma once

// The encoding of a text file that is no UTF-8, for a tool that writes a part of it: an é goes in
// as the rest of the file has it, and never as UTF-8 into a file that is none, which then is valid
// in neither.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace lol::tools {

enum class Charset : std::uint8_t {
    utf8, // ASCII alone is as well, and so is UTF-8 with a few bytes of it broken
    latin1,
    windows1252, // Latin-1 with characters where that has none: €, curly quotes, dashes
    unknown,     // another one: no byte of it says which
};

// Told of a file a piece at a time, in order. feed() allocates nothing and only reads: a mapped
// file's windows may go in (MappedFile::scan).
class CharsetScan {
public:
    void feed(std::string_view bytes) noexcept;
    [[nodiscard]] Charset result() const noexcept;

private:
    std::size_t characters_ = 0; // of UTF-8, past ASCII
    std::size_t broken_ = 0;     // bytes past ASCII that are none
    std::size_t run_ = 0;        // bytes past ASCII in a row, up to here
    std::size_t letters_ = 0;    // those among them that are letters, where the text is Latin
    bool other_ = false;         // more in a row than Latin text has
    std::size_t left_ = 0;       // bytes the character that has begun still wants
    std::size_t had_ = 0;        // and those it has
    unsigned char low_ = 0x80;
    unsigned char high_ = 0xBF; // what its next byte may be
    bool c1_ = false;           // one of 0x80 to 0x9F, where Latin-1 has no character
    bool hole_ = false;         // one of the five that Windows-1252 has none for either
};

[[nodiscard]] std::string_view to_string(Charset charset) noexcept;

// `text`, which is UTF-8, as a file in `charset` has it; nullopt: a character of it is not in
// there.
[[nodiscard]] std::optional<std::string> in_charset(std::string_view text, Charset charset);

// The first character of `text` that is not in `charset`; empty: each is.
[[nodiscard]] std::string_view not_in_charset(std::string_view text, Charset charset);

} // namespace lol::tools
