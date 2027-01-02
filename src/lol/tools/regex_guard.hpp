#pragma once

// What a pattern says about itself, read without an engine, and what an engine of bytes needs to
// see characters. check_regex refuses patterns a backtracking engine cannot finish (mcp-fs-tricks
// FS/OS 36): a repeated group that itself repeats, `(a+)+`, `(\w*)*`, `(x+y?)+$`. Boost.Regex
// cannot be interrupted mid-match, so one such pattern would pin a core. rg is linear-time and
// needs no guard. It also refuses what means another thing to Boost.Regex over bytes than to rg,
// which would match the wrong text: `\p{L}`, `\u2014`, `\xE9`.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools::search {

// ok, or the reason with what to write instead.
[[nodiscard]] std::expected<void, std::string> check_regex(std::string_view pattern);

// The pattern for Boost.Regex: `\'` and `` \` `` are those characters, as rg, Perl and a model have
// it, and not the ends of the text.
[[nodiscard]] std::string with_quotes_as_text(std::string_view pattern);

// The longest text that every match of the pattern holds as it stands, for a case-sensitive search:
// a line without it cannot match, and finding it is many times as fast as the engine. "" when there
// is none, or none this can be sure of (`a|b`, inline flags).
[[nodiscard]] std::string required_literal(std::string_view pattern);

// Whether a pattern asks for text it has matched before: `(.)\1`, `\g{-1}`, `\k<name>`.
[[nodiscard]] bool refers_back(std::string_view pattern);

// Whether a pattern asks for a carriage return by name: `\r`, `\x0d`.
[[nodiscard]] bool names_cr(std::string_view pattern);

// Whether case is ignored for a part of a pattern only: `(?i:…)`, `(?-i)`, or a `(?i)` that is not
// its start. An Alphabet folds the letters outside ASCII for all of it or for nothing.
[[nodiscard]] bool ignores_case_in_part(std::string_view pattern);

// For a pattern that refers back, matched where different characters may look the same (Alphabet):
// whether finding nothing means that there is nothing, and a match whose groups are ASCII is a true
// one. Not when something must not match (`(?!\1)`), gives nothing back (`(?>…)`, `\1*+`) or
// captures more than once (`(?:(.)\1)+`).
[[nodiscard]] bool refers_back_plainly(std::string_view pattern);

// Whether an engine that takes a byte for a character finds the same as one that does not:
// literals,
// `|`, plain groups and anchors, and no quantifier behind a character outside ASCII.
[[nodiscard]] bool exact_in_bytes(std::string_view pattern);

// Why a pattern is refused that Alphabet::of has none for, and that is not exact_in_bytes.
inline constexpr std::string_view kTooManyOwn =
    "it holds more than 31 different characters outside ASCII, which only plain words (`a|b`) may; "
    "use a part of it";

// Boost.Regex over char takes a byte for a character: `f.o` does not find `féo`, and `x.` replaced
// leaves half an `é`. Here every character outside ASCII gets a byte of its own from 0x80 on, in
// the order of the code points: those of the pattern one each, all others the byte of the gap they
// fall into, letters apart from the rest. So `.`, `[^a]`, `[а-я]` and `{2}` mean characters, and
// the pattern says `\w` and `\b` with those letters in them.
class Alphabet {
public:
    // nullopt: more characters than there are bytes for (over 31 different ones). Those of `text`
    // get bytes of their own as well, for a pattern that refers back: two that share the byte of a
    // gap are the same to `(.)\1`.
    [[nodiscard]] static std::optional<Alphabet>
    of(std::string_view pattern, bool ignore_case, std::string_view text = {});

    // The pattern to match against narrowed text.
    [[nodiscard]] const std::string& pattern() const noexcept { return pattern_; }

    // One byte for each character of `text` into `out`, whose room is used again, and into `starts`
    // where in `text` each of them starts (one more: its end).
    void narrow(std::string_view text,
                std::string& out,
                std::vector<std::uint32_t>* starts = nullptr) const;

private:
    [[nodiscard]] char byte_of(char32_t code) const;

    std::vector<char32_t> own_; // the pattern's, sorted
    bool ignore_case_ = false;
    std::string pattern_;
};

[[nodiscard]] bool is_ascii(std::string_view s) noexcept;

// Where the character with `before` others before it starts.
[[nodiscard]] std::size_t offset_of(std::string_view text, std::size_t before) noexcept;

} // namespace lol::tools::search
