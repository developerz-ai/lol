#pragma once

// The encoding of a text file that is no UTF-8, for a tool that writes a part of it: an é goes in
// as the rest of the file has it, and never as UTF-8 into a file that is none, which then is valid
// in neither.

#include <array>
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
    unknown,     // another one, or maybe another one: no byte of it says which
};

// Told of a file a piece at a time, in order. feed() allocates nothing and only reads: a mapped
// file's windows may go in (MappedFile::scan).
class CharsetScan {
public:
    void feed(std::string_view bytes) noexcept;
    [[nodiscard]] Charset result() const noexcept;

private:
    // Told of the byte behind them: of one from 0x80 to 0x9F, and of two past that in a row.
    void weigh(unsigned char behind) noexcept;
    void weigh_pair(unsigned char behind) noexcept;

    std::size_t mark_ = 0; // of UTF-8's mark, EF BB BF, the file began with so many bytes
    bool at_start_ = true; // and with nothing else

    std::size_t characters_ = 0; // of UTF-8, past ASCII
    std::size_t broken_ = 0;     // bytes past ASCII that are none
    std::size_t run_ = 0;        // bytes past ASCII in a row, up to here
    std::size_t letters_ = 0;    // those among them that are letters, where the text is Latin
    bool other_ = false;         // more in a row than Latin text has
    std::size_t left_ = 0;       // bytes the character that has begun still wants
    std::size_t had_ = 0;        // and those it has
    unsigned char low_ = 0x80;
    unsigned char high_ = 0xBF; // what its next byte may be
    // The bytes from 0x80 to 0x9F, where Latin-1 has no character, Windows-1252 quotes, dashes and
    // a few more, and CP850, MacRoman and Shift-JIS their letters. Told by what stands around them,
    // and by how many say so: an honest text has an odd one, another encoding mostly those.
    std::array<unsigned char, 3> seen_{'\n', '\n', '\n'}; // the last bytes
    unsigned char open_ = 0;                              // a quote that waits for its end
    unsigned char inner_ = 0;                             // and a single one, in it or around it
    bool apart_ = false;                                  // a blank stands behind the last one
    bool any_ = false;
    std::size_t sure_ = 0;    // where only Windows-1252 has something to say
    std::size_t odd_ = 0;     // where Western text has nothing to
    std::size_t accents_ = 0; // one letter with an accent beside a plain one
};

[[nodiscard]] std::string_view to_string(Charset charset) noexcept;

// `text`, which is UTF-8, as a file in `charset` has it; nullopt: a character of it is not in
// there.
[[nodiscard]] std::optional<std::string> in_charset(std::string_view text, Charset charset);

// The first character of `text` that is not in `charset`; empty: each is.
[[nodiscard]] std::string_view not_in_charset(std::string_view text, Charset charset);

} // namespace lol::tools
