#pragma once

// What a pattern says about itself, read without an engine, and what an engine of bytes needs to
// see characters. check_regex refuses patterns a backtracking engine cannot finish (mcp-fs-tricks
// FS/OS 36): a repeated group that itself repeats, `(a+)+`, `(\w*)*`, `(x+y?)+$`. Boost.Regex
// cannot be interrupted mid-match, so one such pattern would pin a core. rg is linear-time and
// needs no guard.

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools::search {

// ok, or the reason with what to write instead.
[[nodiscard]] std::expected<void, std::string> check_regex(std::string_view pattern);

// The longest text that every match of the pattern holds as it stands, for a case-sensitive search:
// a line without it cannot match, and finding it is many times as fast as the engine. "" when there
// is none, or none this can be sure of (`a|b`, inline flags).
[[nodiscard]] std::string required_literal(std::string_view pattern);

// Text with one byte for each character, and where in the text each of them starts (one more entry:
// the end).
struct Narrow {
    std::string text;
    std::vector<std::uint32_t> at;
};

// Boost.Regex over char takes a byte for a character: `f.o` does not find `féo`, and `x.` replaced
// leaves half an `é`. Here every character outside ASCII gets a byte of its own from 0x80 on, in
// the order of the code points: those of the pattern one each, all others the byte of the gap they
// fall into, letters apart from the rest. So `.`, `[^a]`, `[а-я]` and `{2}` mean characters, and
// the pattern says `\w` and `\b` with those letters in them.
class Alphabet {
public:
    // nullopt: more characters than there are bytes for (over 31 different ones).
    [[nodiscard]] static std::optional<Alphabet> of(std::string_view pattern, bool ignore_case);

    // The pattern to match against narrowed text.
    [[nodiscard]] const std::string& pattern() const noexcept { return pattern_; }

    // Into `out`, whose room is used again.
    void narrow(std::string_view text, Narrow& out) const;

private:
    [[nodiscard]] char byte_of(char32_t code) const;

    std::vector<char32_t> own_; // the pattern's, sorted
    bool ignore_case_ = false;
    std::string pattern_;
};

[[nodiscard]] bool is_ascii(std::string_view s) noexcept;

} // namespace lol::tools::search
