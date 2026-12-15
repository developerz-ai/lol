#include "lol/tools/regex_guard.hpp"

#include <cctype>
#include <charconv>
#include <format>
#include <string>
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

} // namespace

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
        case '[': {
            const auto start = i;
            ++i;
            if (i < p.size() && p[i] == '^') {
                ++i;
            }
            if (i < p.size() && p[i] == ']') {
                ++i;
            }
            while (i < p.size() && p[i] != ']') {
                i += p[i] == '\\' ? 2U : 1U;
            }
            ++i;
            last = Atom{.present = true, .group = false, .inner_unbounded = false, .start = start};
            continue;
        }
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
