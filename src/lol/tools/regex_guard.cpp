#include "lol/tools/regex_guard.hpp"

#include "lol/simd/utf8.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lol::tools::search {

namespace {

struct Frame {
    std::size_t open = 0;   // index of '('
    bool unbounded = false; // an unbounded quantifier somewhere inside
};

// The atom a quantifier would apply to. A plain struct with `present` rather than an optional:
// GCC's -Wmaybe-uninitialized misreads std::optional<Atom> here under -O2 -fsanitize=thread.
struct Atom {
    bool present = false; // false: nothing a quantifier could repeat
    bool group = false;
    bool inner_unbounded = false;
    std::size_t start = 0;
};

// Digits → value; an overflow counts as "many".
unsigned long number(std::string_view digits) {
    unsigned long v = 0;
    const auto r = std::from_chars(digits.data(), digits.data() + digits.size(), v);
    return r.ec == std::errc{} ? v : ~0UL;
}

// At p[i]: a quantifier? Sets `repeats` (may match the atom more than once) and `unbounded`
// (no upper limit) and returns its length; 0 when p[i] does not start one.
std::size_t quantifier(std::string_view p, std::size_t i, bool& repeats, bool& unbounded) {
    const char c = p[i];
    if (c == '*' || c == '+') {
        repeats = unbounded = true;
        return 1;
    }
    if (c == '?') {
        repeats = unbounded = false;
        return 1;
    }
    if (c != '{') {
        return 0;
    }
    std::size_t j = i + 1;
    std::size_t lo_digits = 0;
    unsigned long hi = 0;
    while (j < p.size() && std::isdigit(static_cast<unsigned char>(p[j])) != 0) {
        ++j;
        ++lo_digits;
    }
    if (lo_digits == 0) {
        return 0; // a literal '{'
    }
    hi = number(p.substr(i + 1, lo_digits));
    bool open = false;
    if (j < p.size() && p[j] == ',') {
        ++j;
        const auto hs = j;
        while (j < p.size() && std::isdigit(static_cast<unsigned char>(p[j])) != 0) {
            ++j;
        }
        if (hs == j) {
            open = true;
        } else {
            hi = number(p.substr(hs, j - hs));
        }
    }
    if (j >= p.size() || p[j] != '}') {
        return 0;
    }
    unbounded = open;
    repeats = open || hi > 1;
    return j - i + 1;
}

// Skips a group's "(?…" header; returns the index of the group's first content char.
std::size_t group_body(std::string_view p, std::size_t i) {
    if (i + 1 >= p.size() || p[i + 1] != '?') {
        return i + 1;
    }
    std::size_t j = i + 2;
    if (j < p.size() && (p[j] == ':' || p[j] == '=' || p[j] == '!' || p[j] == '>')) {
        return j + 1;
    }
    if (j < p.size() && p[j] == '<') {
        if (j + 1 < p.size() && (p[j + 1] == '=' || p[j + 1] == '!')) {
            return j + 2;
        }
        while (j < p.size() && p[j] != '>') {
            ++j;
        }
        return j + 1;
    }
    while (j < p.size() && p[j] != ':' && p[j] != ')') {
        ++j; // inline flags: (?i) or (?i:…)
    }
    return j < p.size() && p[j] == ':' ? j + 1 : j;
}

// p[i] == '[': the index after the class.
std::size_t class_end(std::string_view p, std::size_t i) {
    ++i;
    if (i < p.size() && p[i] == '^') {
        ++i;
    }
    if (i < p.size() && p[i] == ']') {
        ++i;
    }
    while (i < p.size() && p[i] != ']') {
        if (p.substr(i).starts_with("[:")) { // `[[:alpha:]]`: its first `]` ends the name alone
            const auto end = p.find(":]", i + 2);
            i = end == std::string_view::npos ? i + 1 : end + 2;
        } else {
            i += p[i] == '\\' ? 2U : 1U;
        }
    }
    return i + 1;
}

// p[i] == '(': the index after its ')', or npos when it has none.
std::size_t group_end(std::string_view p, std::size_t i) {
    std::size_t depth = 0;
    while (i < p.size()) {
        switch (p[i]) {
        case '\\':
            i += 2;
            continue;
        case '[':
            i = class_end(p, i);
            continue;
        case '(':
            ++depth;
            break;
        case ')':
            if (--depth == 0) {
                return i + 1;
            }
            break;
        default:
            break;
        }
        ++i;
    }
    return std::string_view::npos;
}

} // namespace

std::string required_literal(std::string_view p) {
    std::string best;
    std::string run;
    const auto end_run = [&] {
        if (run.size() > best.size()) {
            best = run;
        }
        run.clear();
    };
    for (std::size_t i = 0; i < p.size();) {
        std::string_view literal;
        switch (p[i]) {
        case '|': // one side or the other
        case ')':
        case '*':
        case '+':
        case '?':
        case '{': // with nothing before it to repeat, engines differ
            return {};
        case '(':
            if (p.substr(i).starts_with("(?") && !p.substr(i).starts_with("(?:")) {
                return {}; // flags change what follows, a look-ahead may ask for the opposite
            }
            i = group_end(p, i);
            if (i == std::string_view::npos) {
                return {};
            }
            break;
        case '[':
            i = class_end(p, i);
            break;
        case '.':
        case '^':
        case '$':
            ++i;
            break;
        case '\\': {
            if (i + 1 >= p.size()) {
                return {};
            }
            const char c = p[i + 1];
            if (std::string_view("wWsSdDbBAzZtrfvae<>`'").find(c) == std::string_view::npos) {
                if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
                    return {}; // `\Q`, `\x41`, a back-reference
                }
                literal = p.substr(i + 1, 1);
            }
            i += 2;
            break;
        }
        default: // a character whole: a quantifier after `é` is for both its bytes
            literal = p.substr(i, std::max(simd::character_at(p.substr(i)).size, 1UZ));
            i += literal.size();
        }
        bool repeats = false;
        bool unbounded = false;
        const auto quantified = i < p.size() ? quantifier(p, i, repeats, unbounded) : 0;
        const bool once = quantified == 0 || p[i] == '+'; // else it may be there no time at all
        if (once) {
            run += literal;
        }
        if (literal.empty() || quantified > 0) {
            end_run();
        }
        i += quantified;
        if (quantified > 0 && i < p.size() && (p[i] == '?' || p[i] == '+')) {
            ++i; // lazy / possessive
        }
    }
    end_run();
    return best;
}

namespace {

// What `\w` leaves out from U+0080 on: punctuation, symbols, emoji, private use. The few such
// characters inside the blocks of single scripts count as letters.
constexpr std::array<std::pair<char32_t, char32_t>, 38> kNoLetters{{
    {0x80, 0xA9},     {0xAB, 0xB4},     {0xB6, 0xB9},       {0xBB, 0xBF},     {0xD7, 0xD7},
    {0xF7, 0xF7},     {0x2C2, 0x2C5},   {0x2D2, 0x2DF},     {0x2000, 0x200B}, {0x200E, 0x203E},
    {0x2041, 0x2053}, {0x2055, 0x2070}, {0x2074, 0x207E},   {0x2080, 0x208E}, {0x20A0, 0x20CF},
    {0x2100, 0x2101}, {0x2103, 0x2106}, {0x2190, 0x24B5},   {0x24EA, 0x2BFF}, {0x2E00, 0x2E7F},
    {0x3000, 0x3004}, {0x3008, 0x3020}, {0x3030, 0x3030},   {0x303D, 0x3040}, {0x30FB, 0x30FB},
    {0x3200, 0x33FF}, {0x4DC0, 0x4DFF}, {0xD800, 0xF8FF},   {0xFE10, 0xFE19}, {0xFE30, 0xFE32},
    {0xFE35, 0xFE4C}, {0xFE50, 0xFE6F}, {0xFEFF, 0xFF0F},   {0xFF1A, 0xFF20}, {0xFF3B, 0xFF3E},
    {0xFF40, 0xFF40}, {0xFF5B, 0xFF65}, {0x1F000, 0x1FAFF},
}};

bool is_letter(char32_t code) {
    const auto* const after =
        std::ranges::upper_bound(kNoLetters, code, {}, &std::pair<char32_t, char32_t>::first);
    return after == kNoLetters.begin() || std::prev(after)->second < code;
}

// For a search that ignores case: Latin, Greek and Cyrillic.
char32_t lower_of(char32_t c) {
    if ((c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3A9) ||
        (c >= 0x410 && c <= 0x42F)) {
        return c + 0x20;
    }
    if (c >= 0x400 && c <= 0x40F) {
        return c + 0x50;
    }
    const bool even = (c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177);
    const bool odd = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
    return (even && c % 2 == 0) || (odd && c % 2 == 1) ? c + 1 : c;
}

constexpr std::size_t kMostOwn = 31; // each needs a slot and one for the gap after it

} // namespace

bool is_ascii(std::string_view s) noexcept {
    return std::ranges::none_of(s, [](char c) { return static_cast<unsigned char>(c) >= 0x80U; });
}

// Two bytes a slot from 0x80 on: a letter, or not.
char Alphabet::byte_of(char32_t code) const {
    code = ignore_case_ ? lower_of(code) : code;
    const auto at = std::ranges::lower_bound(own_, code);
    const auto slot = (2 * (at - own_.begin())) + (at != own_.end() && *at == code ? 1 : 0);
    return static_cast<char>(0x80 + (2 * slot) + (is_letter(code) ? 0 : 1));
}

void Alphabet::narrow(std::string_view text, Narrow& out) const {
    out.text.clear();
    out.at.clear();
    for (std::size_t i = 0; i < text.size();) {
        out.at.push_back(static_cast<std::uint32_t>(i));
        if (static_cast<unsigned char>(text[i]) < 0x80U) {
            out.text.push_back(text[i++]);
            continue;
        }
        const auto [code, size] = simd::character_at(text.substr(i));
        out.text.push_back(size == 0 ? '\xFF' : byte_of(code)); // 0xFF: part of no character
        i += std::max(size, 1UZ);
    }
    out.at.push_back(static_cast<std::uint32_t>(text.size()));
}

std::optional<Alphabet> Alphabet::of(std::string_view pattern, bool ignore_case) {
    Alphabet out;
    out.ignore_case_ = ignore_case;
    for (std::size_t i = 0; i < pattern.size();) {
        const auto [code, size] = simd::character_at(pattern.substr(i));
        if (size > 1) {
            out.own_.push_back(ignore_case ? lower_of(code) : code);
        }
        i += std::max(size, 1UZ);
    }
    std::ranges::sort(out.own_);
    out.own_.erase(std::ranges::unique(out.own_).begin(), out.own_.end());
    if (out.own_.size() > kMostOwn) {
        return std::nullopt;
    }
    // What `\w` and `\W` hold, as parts of a class.
    std::string word = "\\w";
    std::string no_word = "\\x00-/:-@\\[-\\^`{-\\x7F";
    for (std::size_t slot = 0; slot <= 2 * out.own_.size(); ++slot) {
        word.push_back(static_cast<char>(0x80 + (2 * slot)));
        no_word.push_back(static_cast<char>(0x81 + (2 * slot)));
    }
    Narrow narrowed;
    out.narrow(pattern, narrowed);
    const std::string_view p = narrowed.text;
    std::size_t class_ends = 0; // of the class `i` is in
    for (std::size_t i = 0; i < p.size(); ++i) {
        if (p[i] == '[' && i >= class_ends) {
            class_ends = class_end(p, i);
        }
        if (p[i] != '\\' || i + 1 >= p.size()) {
            out.pattern_ += p[i];
            continue;
        }
        const char c = p[++i];
        const bool in_class = i < class_ends;
        if (c == 'w') {
            out.pattern_ += in_class ? word : std::format("[{}]", word);
        } else if (c == 'W') {
            out.pattern_ += in_class ? no_word : std::format("[{}]", no_word);
        } else if (c == 'b' && !in_class) {
            out.pattern_ += std::format("(?:(?<=[{0}])(?![{0}])|(?<![{0}])(?=[{0}]))", word);
        } else if (c == 'B' && !in_class) {
            out.pattern_ += std::format("(?:(?<=[{0}])(?=[{0}])|(?<![{0}])(?![{0}]))", word);
        } else {
            out.pattern_ += {'\\', c};
        }
    }
    return out;
}

std::expected<void, std::string> check_regex(std::string_view p) {
    std::vector<Frame> frames{Frame{}};
    Atom last;
    std::size_t i = 0;
    while (i < p.size()) {
        const char c = p[i];
        bool repeats = false;
        bool unbounded = false;
        if (const auto qlen = quantifier(p, i, repeats, unbounded); qlen > 0 && last.present) {
            if (last.group && last.inner_unbounded && repeats) {
                const auto shown = p.substr(last.start, i + qlen - last.start);
                return std::unexpected(std::format(
                    "pattern part `{}` repeats a group that already repeats (a nested quantifier): "
                    "the regex fallback can backtrack forever on it. Drop the outer repeat "
                    "(`(a+)+` → `a+`, `(\\w*)*` → `\\w*`), or install ripgrep (rg), which is "
                    "linear-time",
                    shown));
            }
            if (unbounded) {
                frames.back().unbounded = true;
            }
            i += qlen;
            if (i < p.size() && (p[i] == '?' || p[i] == '+')) {
                ++i; // lazy / possessive modifier
            }
            last = Atom{};
            continue;
        }
        switch (c) {
        case '\\':
            last = Atom{.present = true, .group = false, .inner_unbounded = false, .start = i};
            i += 2;
            continue;
        case '[':
            last = Atom{.present = true, .group = false, .inner_unbounded = false, .start = i};
            i = class_end(p, i);
            continue;
        case '(':
            frames.push_back(Frame{.open = i, .unbounded = false});
            i = group_body(p, i);
            last = Atom{};
            continue;
        case ')':
            if (frames.size() > 1) {
                const auto f = frames.back();
                frames.pop_back();
                frames.back().unbounded = frames.back().unbounded || f.unbounded;
                last = Atom{.present = true,
                            .group = true,
                            .inner_unbounded = f.unbounded,
                            .start = f.open};
            } else {
                last = Atom{};
            }
            ++i;
            continue;
        case '|':
            last = Atom{};
            ++i;
            continue;
        default:
            last = Atom{.present = true, .group = false, .inner_unbounded = false, .start = i};
            ++i;
        }
    }
    return {};
}

} // namespace lol::tools::search
