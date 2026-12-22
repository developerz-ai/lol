#pragma once

#include "lol/ui/style.hpp"

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace lol::ui {

// Light colour for one code block or diff, a line at a time (10-ui § Code and diffs): what a line
// leaves open (a block comment, a `"""` string) goes on in the next one, so a block streams and no
// line is looked at twice. Keywords, strings, numbers and comments by a table per language; a
// diff's additions green, removals red, hunk headers dim. No parser: what the table cannot tell
// stays plain. Taking the colours out gives back the line as it was.
class Highlighter {
public:
    // `info` is the fence's info string: `cpp`, `ts title=x`, `src/x.py`, `diff`. A block without
    // one, or of a language not in the table, is plain, unless its first line opens a diff.
    Highlighter(std::string_view info, const Style& style);

    // One line without its newline, made safe to print before (text::sanitize).
    [[nodiscard]] std::string line(std::string_view text);

private:
    enum class Kind : std::uint8_t {
        unknown, // no language: the first line may still show a diff
        plain,
        diff,
        code,
    };

    // A language's row of the table (highlight.cpp), split.
    struct Language {
        std::string_view comments;    // what opens a comment to the line's end, space-separated
        std::string_view block_open;  // of a comment over lines
        std::string_view block_close; //
        std::string_view quotes;      // each character opens a string that it closes
        std::string_view options;     // see the table
        std::string_view keywords;    // space-separated

        [[nodiscard]] bool has(char option) const noexcept { return options.contains(option); }
    };

    // What to do at a byte: most only pass by.
    enum class At : std::uint8_t { skip, word, digit, quote, mark };

    [[nodiscard]] std::string diff_line(std::string_view s);
    [[nodiscard]] std::string code_line(std::string_view s);
    [[nodiscard]] bool keyword(std::string_view word) const;
    // Where the comment, string or character that starts at `i` ends; `i` when none does.
    [[nodiscard]] std::size_t comment_end(std::string_view s, std::size_t i);
    [[nodiscard]] std::size_t string_end(std::string_view s, std::size_t i);
    // The end of the `closing` that ends what is open, from `i` on; else the line's, still open.
    [[nodiscard]] std::size_t close(std::string_view s, std::size_t i);

    Style style_;
    Kind kind_ = Kind::plain;
    Language language_;
    std::array<At, 256> at_{};
    std::bitset<256> hashes_;  // of the keywords: most words are none, and are not searched for
    std::string_view closing_; // what ends the comment or string an earlier line opened
    Tone open_tone_ = Tone::dim;
    std::size_t old_left_ = 0; // lines the diff's hunk still has: in one, `--- x` is a removal
    std::size_t new_left_ = 0;
};

} // namespace lol::ui
