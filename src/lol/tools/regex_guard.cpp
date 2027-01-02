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
unsigned long number(std::string_view digits, int base = 10) {
    unsigned long v = 0;
    const auto r = std::from_chars(digits.data(), digits.data() + digits.size(), v, base);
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

// `\Q` at p[i]: the index after its `\E`; what lies between is text.
std::size_t quoted_end(std::string_view p, std::size_t i) {
    const auto end = p.find("\\E", i + 2);
    return end == std::string_view::npos ? p.size() : end + 2;
}

// Calls each(the pattern behind the backslash) for every escape, in a class or not, until it
// returns false.
template <class Each>
void each_escape(std::string_view p, Each&& each) {
    for (std::size_t i = 0; i + 1 < p.size();) {
        if (p[i] != '\\') {
            ++i;
        } else if (p[i + 1] == 'Q') {
            i = quoted_end(p, i);
        } else if (each(p.substr(i + 1))) {
            i += 2;
        } else {
            return;
        }
    }
}

// Why an escape is refused: it means another thing to Boost.Regex over bytes than to rg, or looks
// into the bytes that stand for characters. "": it is not.
std::string_view refused(std::string_view escape) {
    switch (escape.front()) {
    case 'p': // `\p{L}` was `[[:lower:]]`
    case 'P':
        return "`\\p{…}` is not known to this engine: write `\\w`, or the characters themselves "
               "(`[a-zà-ÿ]`)";
    case 'u': // an upper-case letter
    case 'U':
        return "`\\u…` is not known to this engine: write the character itself";
    case 'l':
    case 'L':
        return "`\\l` is not known to this engine: write `[a-z]`";
    case 'x':
    case '0': {
        const bool hex = escape.front() == 'x';
        const auto digits = !hex                       ? escape.substr(0, 4)
                            : escape.starts_with("x{") ? escape.substr(2)
                                                       : escape.substr(1, 2);
        return number(digits, hex ? 16 : 8) < 0x80
                   ? std::string_view()
                   : "a character over 7F is not known to this engine by its number: write the "
                     "character itself (`[^\\x00-\\x7F]` is any of them)";
    }
    default:
        return {};
    }
}

constexpr std::string_view kFlagLetters = "imsx-";

// Whether the whole pattern ignores case: it starts with `(?i)`, other flags beside it or not.
bool starts_ignoring_case(std::string_view p) {
    if (!p.starts_with("(?")) {
        return false;
    }
    const auto end = std::min(p.find_first_not_of(kFlagLetters, 2), p.size());
    const auto flags = p.substr(2, end - 2);
    return flags.contains('i') && !flags.contains('-') && p.substr(end).starts_with(')');
}

} // namespace

bool ignores_case_in_part(std::string_view p) {
    // Two backslashes are one that is meant, and escape nothing behind them.
    const auto escaped = [p](std::size_t at) {
        const auto before = p.substr(0, at);
        return (at - (before.find_last_not_of('\\') + 1)) % 2 == 1;
    };
    const std::size_t from = starts_ignoring_case(p) ? 2 : 0;
    for (auto at = p.find("(?", from); at != std::string_view::npos; at = p.find("(?", at + 2)) {
        const auto end = std::min(p.find_first_not_of(kFlagLetters, at + 2), p.size());
        if (!escaped(at) && p.substr(at + 2, end - at - 2).contains('i')) {
            return true;
        }
    }
    return false;
}

bool refers_back(std::string_view pattern) {
    bool found = pattern.contains("(?P=");
    each_escape(pattern, [&found](std::string_view escape) {
        const char c = escape.front();
        found = found || (c >= '1' && c <= '9') || c == 'g' || c == 'k';
        return !found;
    });
    return found;
}

bool refers_back_plainly(std::string_view p) {
    const auto named = [](std::string_view group) { // `(?<name>`, not `(?<=` nor `(?<!`
        return group.starts_with("(?<") && group.size() > 3 && group[3] != '=' && group[3] != '!';
    };
    for (std::size_t i = 0; i < p.size();) {
        const auto rest = p.substr(i);
        switch (p[i]) {
        case '\\':
            i = rest.starts_with("\\Q") ? quoted_end(p, i) : i + 2;
            continue;
        case '[':
            i = class_end(p, i);
            continue;
        case '(': {
            const bool plain = rest.starts_with("(?:");
            if (rest.starts_with("(?") && !plain && !named(rest)) {
                return false;
            }
            const auto end = group_end(p, i);
            bool repeats = false;
            bool unbounded = false;
            if (end < p.size() && quantifier(p, end, repeats, unbounded) > 0 && repeats) {
                // It captures, or something in it does.
                for (auto at = i; at != std::string_view::npos && at < end;
                     at = p.find('(', at + 1)) {
                    if (!p.substr(at).starts_with("(?:")) {
                        return false;
                    }
                }
            }
            break;
        }
        case '+': // possessive behind another quantifier
            if (i > 0 && std::string_view("*+?}").contains(p[i - 1])) {
                return false;
            }
            break;
        default:
            break;
        }
        ++i;
    }
    return true;
}

bool exact_in_bytes(std::string_view p) {
    bool wide = false; // the character before is outside ASCII
    for (std::size_t i = 0; i < p.size(); ++i) {
        bool repeats = false;
        bool unbounded = false;
        if (wide && quantifier(p, i, repeats, unbounded) > 0) {
            return false;
        }
        wide = static_cast<unsigned char>(p[i]) >= 0x80U;
        const auto rest = p.substr(i);
        if (p[i] == '\\') {
            if (i + 1 >= p.size() || std::isalnum(static_cast<unsigned char>(p[i + 1])) != 0 ||
                std::string_view("<>`'").contains(p[i + 1])) {
                return false; // `\w`, `\b`, `\1`
            }
            ++i;
        } else if (p[i] == '.' || p[i] == '[' ||
                   (rest.starts_with("(?") && !rest.starts_with("(?:"))) {
            return false;
        }
    }
    return true;
}

std::string with_quotes_as_text(std::string_view p) {
    std::string out;
    for (std::size_t i = 0; i < p.size();) {
        const auto rest = p.substr(i);
        const auto size = rest.starts_with("\\Q")  ? quoted_end(p, i) - i
                          : rest.starts_with('\\') ? std::size_t{2}
                                                   : std::size_t{1};
        const bool quote = rest.starts_with("\\'") || rest.starts_with("\\`");
        out += rest.substr(quote ? 1 : 0, quote ? 1 : size);
        i += size;
    }
    return out;
}

bool names_cr(std::string_view p) {
    bool found = p.contains('\r');
    each_escape(p, [&found](std::string_view escape) {
        constexpr std::array<std::string_view, 5> kSpelled{"r", "x0d", "x{d}", "x{0d}", "cm"};
        found = found || std::ranges::any_of(kSpelled, [escape](std::string_view cr) {
                    return std::ranges::equal(escape.substr(0, cr.size()), cr, [](char a, char b) {
                        return std::tolower(static_cast<unsigned char>(a)) == b;
                    });
                });
        return !found;
    });
    return found;
}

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

void Alphabet::narrow(std::string_view text,
                      std::string& out,
                      std::vector<std::uint32_t>* starts) const {
    out.clear();
    for (std::size_t i = 0; i < text.size();) {
        if (starts != nullptr) {
            starts->push_back(static_cast<std::uint32_t>(i));
        }
        if (static_cast<unsigned char>(text[i]) < 0x80U) {
            out.push_back(text[i++]);
            continue;
        }
        const auto [code, size] = simd::character_at(text.substr(i));
        out.push_back(size == 0 ? '\xFF' : byte_of(code)); // 0xFF: part of no character
        i += std::max(size, 1UZ);
    }
    if (starts != nullptr) {
        starts->push_back(static_cast<std::uint32_t>(text.size()));
    }
}

std::size_t offset_of(std::string_view text, std::size_t before) noexcept {
    std::size_t at = 0;
    for (; before > 0 && at < text.size(); --before) {
        at += std::max(simd::character_at(text.substr(at)).size, 1UZ);
    }
    return at;
}

std::optional<Alphabet>
Alphabet::of(std::string_view pattern, bool ignore_case, std::string_view text) {
    Alphabet out;
    out.ignore_case_ = ignore_case || starts_ignoring_case(pattern);
    // One more character with a byte of its own; false: there is none left.
    const auto own = [&out](char32_t code) {
        code = out.ignore_case_ ? lower_of(code) : code;
        const auto at = std::ranges::lower_bound(out.own_, code);
        if (at != out.own_.end() && *at == code) {
            return true;
        }
        if (out.own_.size() == kMostOwn) {
            return false;
        }
        out.own_.insert(at, code);
        return true;
    };
    for (const bool of_text : {false, true}) {
        const auto from = of_text ? text : pattern;
        for (std::size_t i = 0; i < from.size();) {
            if (static_cast<unsigned char>(from[i]) < 0x80U) {
                ++i;
                continue;
            }
            const auto [code, size] = simd::character_at(from.substr(i));
            // Bytes that are no character all look the same.
            if (size == 0 ? of_text : !own(code)) {
                return std::nullopt;
            }
            i += std::max(size, 1UZ);
        }
    }
    // What `\w` and `\W` hold, as parts of a class.
    std::string word = "\\w";
    std::string no_word = "\\x00-/:-@\\[-\\^`{-\\x7F";
    for (std::size_t slot = 0; slot <= 2 * out.own_.size(); ++slot) {
        word.push_back(static_cast<char>(0x80 + (2 * slot)));
        no_word.push_back(static_cast<char>(0x81 + (2 * slot)));
    }
    std::string narrowed;
    out.narrow(pattern, narrowed);
    const std::string_view p = narrowed;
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
        if (c == 'Q' && !in_class) {
            const auto end = quoted_end(p, i - 1);
            out.pattern_ += p.substr(i - 1, end - i + 1);
            i = end - 1;
        } else if (c == 'R' && !in_class) { // Boost.Regex has 0x85 in it
            out.pattern_ += "(?>\\r\\n?|[\\n\\x0B\\f])";
        } else if (c == 'w') {
            out.pattern_ += in_class ? word : std::format("[{}]", word);
        } else if (c == 'W') {
            out.pattern_ += in_class ? no_word : std::format("[{}]", no_word);
        } else if (c == 'b' && !in_class) {
            out.pattern_ += std::format("(?:(?<=[{0}])(?![{0}])|(?<![{0}])(?=[{0}]))", word);
        } else if (c == '<' && !in_class) {
            out.pattern_ += std::format("(?<![{0}])(?=[{0}])", word);
        } else if (c == '>' && !in_class) {
            out.pattern_ += std::format("(?<=[{0}])(?![{0}])", word);
        } else if (c == 'B' && !in_class) {
            out.pattern_ += std::format("(?:(?<=[{0}])(?=[{0}])|(?<![{0}])(?![{0}]))", word);
        } else {
            out.pattern_ += {'\\', c};
        }
    }
    return out;
}

std::expected<void, std::string> check_regex(std::string_view p) {
    std::string_view why;
    each_escape(p, [&why](std::string_view escape) {
        why = refused(escape);
        return why.empty();
    });
    if (why.empty() && !is_ascii(p) && ignores_case_in_part(p)) {
        why = "case is ignored in a part of a pattern with characters outside ASCII: start the "
              "pattern with `(?i)`, or write both (`[éÉ]`)";
    }
    if (!why.empty()) {
        return std::unexpected(std::string(why));
    }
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
            i = p.substr(i).starts_with("\\Q") ? quoted_end(p, i) : i + 2;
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
