#include "lol/tools/edit_match.hpp"

#include "lol/tools/fs.hpp"
#include "lol/tools/result.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <system_error>
#include <unordered_map>
#include <utility>

namespace lol::tools::edit {

namespace {

constexpr std::size_t kHintLines = 12;
constexpr std::size_t kHintLineChars = 400;     // of one line shown in a hint
constexpr std::size_t kMaxLineOccurrences = 64; // a line seen more often votes for nothing
constexpr std::size_t kMaxVoteWork = 1UZ << 20; // occurrence visits per miss hint

struct Line {
    std::size_t begin = 0; // first byte
    std::size_t end = 0;   // one past the content (before '\n')
    std::size_t next = 0;  // one past the '\n' (== end on a last line without one)
};

std::vector<Line> split_lines(std::string_view text) {
    std::vector<Line> lines;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto nl = text.find('\n', pos);
        if (nl == std::string_view::npos) {
            lines.push_back({.begin = pos, .end = text.size(), .next = text.size()});
            break;
        }
        lines.push_back({.begin = pos, .end = nl, .next = nl + 1});
        pos = nl + 1;
    }
    return lines;
}

bool is_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v';
}

std::string rstrip(std::string_view s) {
    while (!s.empty() && is_space(s.back())) {
        s.remove_suffix(1);
    }
    return std::string(s);
}

std::string collapse(std::string_view s) {
    std::string out;
    bool space = false;
    for (const char c : s) {
        if (is_space(c)) {
            space = !out.empty();
            continue;
        }
        if (space) {
            out.push_back(' ');
            space = false;
        }
        out.push_back(c);
    }
    return out;
}

// Decodes one UTF-8 code point at s[i]; returns {code point, byte length}. Invalid bytes decode
// as themselves with length 1 (never folded).
std::pair<char32_t, std::size_t> decode(std::string_view s, std::size_t i) {
    const auto c = static_cast<unsigned char>(s[i]);
    auto cont = [&](std::size_t k) {
        return i + k < s.size() && (static_cast<unsigned char>(s[i + k]) & 0xC0U) == 0x80U;
    };
    auto byte = [&](std::size_t k) {
        return static_cast<char32_t>(static_cast<unsigned char>(s[i + k]) & 0x3FU);
    };
    if (c < 0x80U) {
        return {c, 1};
    }
    if ((c & 0xE0U) == 0xC0U && cont(1)) {
        return {(static_cast<char32_t>(c & 0x1FU) << 6U) | byte(1), 2};
    }
    if ((c & 0xF0U) == 0xE0U && cont(1) && cont(2)) {
        return {(static_cast<char32_t>(c & 0x0FU) << 12U) | (byte(1) << 6U) | byte(2), 3};
    }
    if ((c & 0xF8U) == 0xF0U && cont(1) && cont(2) && cont(3)) {
        return {(static_cast<char32_t>(c & 0x07U) << 18U) | (byte(1) << 12U) | (byte(2) << 6U) |
                    byte(3),
                4};
    }
    return {0xFFFD, 1};
}

char fold_char(char32_t cp) noexcept {
    switch (cp) {
    case 0x2018:
    case 0x2019:
    case 0x201A:
    case 0x201B:
    case 0x2032:
        return '\'';
    case 0x201C:
    case 0x201D:
    case 0x201E:
    case 0x201F:
    case 0x2033:
        return '"';
    case 0x2010:
    case 0x2011:
    case 0x2012:
    case 0x2013:
    case 0x2014:
    case 0x2015:
    case 0x2212:
        return '-';
    case 0x00A0:
    case 0x2002:
    case 0x2003:
    case 0x2004:
    case 0x2005:
    case 0x2006:
    case 0x2007:
    case 0x2008:
    case 0x2009:
    case 0x200A:
    case 0x202F:
    case 0x3000:
        return ' ';
    default:
        return '\0';
    }
}

// Folded text + for every folded byte the raw offset it came from (one extra entry: the end).
struct Folded {
    std::string text;
    std::vector<std::size_t> origin;
    bool changed = false;
};

Folded fold(std::string_view s) {
    Folded f;
    f.text.reserve(s.size());
    f.origin.reserve(s.size() + 1);
    for (std::size_t i = 0; i < s.size();) {
        const auto [cp, len] = decode(s, i);
        if (const char c = len > 1 ? fold_char(cp) : '\0'; c != '\0') {
            f.text.push_back(c);
            f.origin.push_back(i);
            f.changed = true;
        } else {
            for (std::size_t k = 0; k < len; ++k) {
                f.text.push_back(s[i + k]);
                f.origin.push_back(i + k);
            }
        }
        i += len;
    }
    f.origin.push_back(s.size());
    return f;
}

std::vector<Span> find_all(std::string_view text, std::string_view needle) {
    std::vector<Span> out;
    if (needle.empty()) {
        return out;
    }
    std::size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string_view::npos) {
        out.push_back({.begin = pos, .end = pos + needle.size()});
        pos += needle.size();
    }
    return out;
}

template <typename Norm>
std::vector<Span> find_lines(std::string_view text, std::string_view old, Norm norm) {
    const bool old_nl = old.ends_with('\n');
    if (old_nl) {
        old.remove_suffix(1);
    }
    std::vector<std::string> want;
    bool any = false;
    for (const auto& l : split_lines(old)) {
        want.push_back(norm(old.substr(l.begin, l.end - l.begin)));
        any = any || !want.back().empty();
    }
    if (old.ends_with('\n')) {
        want.emplace_back(); // `a\n\n`: the blank last line is part of what must match
    }
    if (old.empty() || !any) {
        return {};
    }
    const auto lines = split_lines(text);
    std::vector<std::string> have;
    have.reserve(lines.size());
    for (const auto& l : lines) {
        have.push_back(norm(text.substr(l.begin, l.end - l.begin)));
    }
    std::vector<Span> out;
    const auto n = want.size();
    for (std::size_t i = 0; i + n <= lines.size();) {
        if (std::equal(want.begin(), want.end(), have.begin() + static_cast<std::ptrdiff_t>(i))) {
            const auto& last = lines[i + n - 1];
            out.push_back({.begin = lines[i].begin, .end = old_nl ? last.next : last.end});
            i += n;
        } else {
            ++i;
        }
    }
    return out;
}

// A loose rung must not land on a span far larger than what the model sent.
bool too_large(std::string_view text, Span s, std::string_view old) {
    const auto old_lines = std::max<std::size_t>(count_lines(old), 1);
    const auto span = text.substr(s.begin, s.end - s.begin);
    return count_lines(span) >= std::max(old_lines + 3, 2 * old_lines) ||
           span.size() > std::max(old.size() + 500, 4 * old.size());
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && is_space(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && is_space(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

} // namespace

std::string_view to_string(Rung r) noexcept {
    switch (r) {
    case Rung::exact:
        return "exact";
    case Rung::typographic:
        return "ignoring typographic quotes and dashes";
    case Rung::trailing_ws:
        return "ignoring trailing whitespace";
    case Rung::whitespace:
        return "ignoring indentation and whitespace";
    }
    return "exact";
}

std::optional<Match> find(std::string_view text, std::string_view old) {
    if (old.empty()) {
        return std::nullopt;
    }
    if (auto spans = find_all(text, old); !spans.empty()) {
        return Match{.rung = Rung::exact, .spans = std::move(spans)};
    }
    auto keep = [&](std::vector<Span> spans) {
        std::erase_if(spans, [&](Span s) { return too_large(text, s, old); });
        return spans;
    };
    {
        const auto ft = fold(text);
        const auto fo = fold(old);
        if (ft.changed || fo.changed) {
            std::vector<Span> spans;
            for (const auto s : find_all(ft.text, fo.text)) {
                spans.push_back({.begin = ft.origin[s.begin], .end = ft.origin[s.end]});
            }
            if (auto k = keep(std::move(spans)); !k.empty()) {
                return Match{.rung = Rung::typographic, .spans = std::move(k)};
            }
        }
    }
    if (auto k = keep(find_lines(text, old, rstrip)); !k.empty()) {
        return Match{.rung = Rung::trailing_ws, .spans = std::move(k)};
    }
    if (auto k = keep(find_lines(text, old, collapse)); !k.empty()) {
        return Match{.rung = Rung::whitespace, .spans = std::move(k)};
    }
    return std::nullopt;
}

std::optional<std::string> xml_unescape(std::string_view s) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 7> kEntities{{
        {"&lt;", "<"},
        {"&gt;", ">"},
        {"&quot;", "\""},
        {"&apos;", "'"},
        {"&#39;", "'"},
        {"&#10;", "\n"},
        {"&amp;", "&"},
    }};
    std::string out;
    bool changed = false;
    for (std::size_t i = 0; i < s.size();) {
        bool hit = false;
        if (s[i] == '&') {
            for (const auto& [from, to] : kEntities) {
                if (s.substr(i).starts_with(from)) {
                    out += to;
                    i += from.size();
                    hit = changed = true;
                    break;
                }
            }
        }
        if (!hit) {
            out.push_back(s[i++]);
        }
    }
    if (!changed) {
        return std::nullopt;
    }
    return out;
}

std::string
keep_typography(std::string_view matched, std::string_view old, std::string_view replacement) {
    const auto fm = fold(matched);
    const auto fo = fold(old);
    const auto fn = fold(replacement);
    if (fm.text != fo.text) {
        return std::string(replacement); // not a typographic match: nothing to keep
    }
    const std::string_view o = fo.text;
    const std::string_view n = fn.text;
    // A character is unchanged only when old and new spell it alike: `-` in old and `–` in new
    // fold the same, yet new asks for the en dash.
    const auto same = [&](std::size_t at_o, std::size_t at_n) {
        return o[at_o] == n[at_n] &&
               old.substr(fo.origin[at_o], fo.origin[at_o + 1] - fo.origin[at_o]) ==
                   replacement.substr(fn.origin[at_n], fn.origin[at_n + 1] - fn.origin[at_n]);
    };
    std::size_t p = 0;
    while (p < o.size() && p < n.size() && same(p, p)) {
        ++p;
    }
    std::size_t s = 0;
    while (s < o.size() - p && s < n.size() - p && same(o.size() - 1 - s, n.size() - 1 - s)) {
        ++s;
    }
    std::string out(matched.substr(0, fm.origin[p]));
    out += replacement.substr(fn.origin[p], fn.origin[n.size() - s] - fn.origin[p]);
    out += matched.substr(fm.origin[o.size() - s]);
    return out;
}

std::optional<Reindented>
reindent(std::string_view matched, std::string_view old, std::string_view replacement) {
    const auto lead = [](std::string_view line) {
        return line.substr(0, line.find_first_not_of(" \t"));
    };
    const auto blank = [](std::string_view line) { return trim(line).empty(); };
    const auto file_lines = split_lines(matched);
    const auto old_lines = split_lines(old);
    // The one run every non-blank line differs by: added (the file = run + old) or removed.
    std::optional<std::string_view> added;
    std::optional<std::string_view> removed;
    bool first = true;
    for (std::size_t i = 0; i < file_lines.size() && i < old_lines.size(); ++i) {
        const auto f = matched.substr(file_lines[i].begin, file_lines[i].end - file_lines[i].begin);
        const auto o = old.substr(old_lines[i].begin, old_lines[i].end - old_lines[i].begin);
        if (blank(f) || blank(o)) {
            continue;
        }
        const auto lf = lead(f);
        const auto lo = lead(o);
        const auto add =
            lf.ends_with(lo) ? std::optional(lf.substr(0, lf.size() - lo.size())) : std::nullopt;
        const auto remove =
            lo.ends_with(lf) ? std::optional(lo.substr(0, lo.size() - lf.size())) : std::nullopt;
        if (first) {
            added = add;
            removed = remove;
            first = false;
        } else {
            if (added != add) {
                added.reset();
            }
            if (removed != remove) {
                removed.reset();
            }
        }
        if (!added && !removed) {
            return std::nullopt;
        }
    }
    Reindented out;
    if (added && !added->empty()) {
        out.shift = std::string(*added);
    } else if (removed && !removed->empty()) {
        out.unshift = std::string(*removed);
    } else {
        out.text = std::string(replacement);
        return out;
    }
    for (const auto& l : split_lines(replacement)) {
        auto line = replacement.substr(l.begin, l.next - l.begin);
        if (!blank(replacement.substr(l.begin, l.end - l.begin))) {
            if (!out.shift.empty()) {
                out.text += out.shift;
            } else if (line.starts_with(out.unshift)) {
                line.remove_prefix(out.unshift.size());
            } else {
                return std::nullopt; // a line of `new` less indented than the run to remove
            }
        }
        out.text += line;
    }
    return out;
}

std::size_t line_of(std::string_view text, std::size_t offset) {
    offset = std::min(offset, text.size());
    return static_cast<std::size_t>(
               std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(offset), '\n')) +
           1;
}

std::size_t count_lines(std::string_view s) noexcept {
    if (s.empty()) {
        return 0;
    }
    return static_cast<std::size_t>(std::ranges::count(s, '\n')) + (s.back() == '\n' ? 0 : 1);
}

namespace {

// How much a line says about where it stands: `}` nothing, a call or a sentence a lot.
std::size_t telling(std::string_view line) {
    return static_cast<std::size_t>(std::ranges::count_if(line, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
               static_cast<unsigned char>(c) >= 0x80U;
    }));
}

// The file line most like `want` with whitespace left out: a typo, a changed argument, or only a
// part of the line quoted. Judged by the pairs of neighbouring characters they share, so one pass
// over the file is enough. nullopt when none is close.
class LineLike {
public:
    LineLike() : last_seen_(kPairs, 0) {}

    std::optional<std::size_t>
    find(std::string_view text, std::span<const Line> lines, std::string_view want) {
        std::vector<bool> wanted(kPairs, false);
        std::size_t distinct = 0;
        each_pair(want, [&](std::size_t pair) {
            distinct += wanted[pair] ? 0UZ : 1UZ;
            wanted[pair] = true;
        });
        constexpr std::size_t kFewest = 6; // shorter ones are like too much
        if (distinct < kFewest) {
            return std::nullopt;
        }
        const auto longest = 8 * want.size() + 200;
        constexpr double kClose = 0.6;
        double best = 0;
        std::optional<std::size_t> at;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const auto line = text.substr(lines[i].begin, lines[i].end - lines[i].begin);
            if (line.size() > longest || line.size() < want.size() / 3) {
                continue;
            }
            ++round_;
            std::size_t shared = 0;
            std::size_t total = 0;
            each_pair(line, [&](std::size_t pair) {
                if (last_seen_[pair] == round_) {
                    return;
                }
                last_seen_[pair] = round_;
                ++total;
                shared += wanted[pair] ? 1UZ : 0UZ;
            });
            // Most of `want` must be there; of such lines, the one with the least else in it.
            const auto there = static_cast<double>(shared) / static_cast<double>(distinct);
            const auto alike =
                2 * static_cast<double>(shared) / static_cast<double>(distinct + total);
            if (there >= kClose && there + alike > best) {
                best = there + alike;
                at = i;
            }
        }
        return at;
    }

private:
    static constexpr std::size_t kPairs = 1UZ << 16U;

    template <typename F>
    static void each_pair(std::string_view s, F&& on_pair) {
        std::optional<unsigned char> last;
        for (const char c : s) {
            if (is_space(c)) {
                continue;
            }
            const auto byte = static_cast<unsigned char>(c);
            if (last) {
                on_pair((static_cast<std::size_t>(*last) << 8U) | byte);
            }
            last = byte;
        }
    }

    std::vector<std::uint32_t> last_seen_; // the round a pair was last counted in
    std::uint32_t round_ = 0;
};

// Where `old` was most likely meant to go: the line of the file its first line falls on (before
// the file's start when that part of `old` is not there). Every line of `old` found in the file
// votes, weighted by how much it says and how rare it is; its longest lines that are nowhere vote
// for the line most like them.
struct Region {
    std::optional<std::ptrdiff_t> at{};
    bool too_common = false; // some line of `old` is in the file, too often to say where
};

Region region_of(std::string_view text,
                 std::span<const Line> lines,
                 std::string_view old,
                 std::span<const Line> old_lines) {
    std::unordered_map<std::string, std::vector<std::size_t>> where;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        auto n = collapse(text.substr(lines[i].begin, lines[i].end - lines[i].begin));
        if (!n.empty()) {
            where[std::move(n)].push_back(i);
        }
    }
    Region out;
    constexpr std::size_t kUnit = 1024; // a vote is telling · kUnit / occurrences
    std::map<std::ptrdiff_t, std::size_t> votes;
    std::vector<std::size_t> absent; // lines of `old` the file does not have
    std::size_t work = 0;
    for (std::size_t j = 0; j < old_lines.size() && work < kMaxVoteWork; ++j) {
        const auto n =
            collapse(old.substr(old_lines[j].begin, old_lines[j].end - old_lines[j].begin));
        if (n.empty()) {
            continue;
        }
        const auto it = where.find(n);
        if (it == where.end()) {
            absent.push_back(j);
            continue;
        }
        // A line that occurs everywhere says nothing about where `old` was meant to go, and voting
        // with it costs lines × occurrences: such lines are skipped, and the work is bounded.
        if (it->second.size() > kMaxLineOccurrences) {
            out.too_common = true;
            continue;
        }
        work += it->second.size();
        if (const auto weight = telling(n) * kUnit / it->second.size(); weight > 0) {
            for (const auto i : it->second) {
                votes[static_cast<std::ptrdiff_t>(i) - static_cast<std::ptrdiff_t>(j)] += weight;
            }
        }
    }
    constexpr std::size_t kTries = 3;
    std::ranges::stable_sort(absent, std::greater{}, [&](std::size_t j) {
        return old_lines[j].end - old_lines[j].begin;
    });
    absent.resize(std::min(absent.size(), kTries));
    LineLike like;
    for (const auto j : absent) {
        const auto want = old.substr(old_lines[j].begin, old_lines[j].end - old_lines[j].begin);
        if (const auto i = like.find(text, lines, want)) {
            // Half a vote: like it, not it.
            votes[static_cast<std::ptrdiff_t>(*i) - static_cast<std::ptrdiff_t>(j)] +=
                telling(want) * kUnit / 2;
        }
    }
    if (!votes.empty()) {
        out.at = std::ranges::max_element(votes, {}, [](const auto& v) { return v.second; })->first;
    }
    return out;
}

} // namespace

std::string miss_hint(std::string_view text, std::string_view old, std::string_view new_text) {
    const auto lines = split_lines(text);
    const auto old_lines = split_lines(old);
    const auto [region, too_common] = region_of(text, lines, old, old_lines);
    const auto line_text = [&](std::size_t i) {
        return text.substr(lines[i].begin, lines[i].end - lines[i].begin);
    };
    const auto shown = [&](std::size_t i) {
        const auto line = line_text(i);
        const auto head = utf8_prefix(line, kHintLineChars);
        return std::format("{}: {}{}\n", i + 1, head, head.size() < line.size() ? " …" : "");
    };
    // `new` in the file proves the edit landed only when it is no part of `old` (a deletion's
    // `new` is in the file whether or not it was applied), it is there once, and `old` does not
    // point somewhere else.
    std::string elsewhere;
    if (!new_text.empty() && old.find(new_text) == std::string_view::npos) {
        if (const auto hit = find(text, new_text); hit && hit->spans.size() == 1) {
            const auto first = line_of(text, hit->spans.front().begin);
            const auto last = first + std::max<std::size_t>(count_lines(new_text), 1) - 1;
            const auto from = region.value_or(static_cast<std::ptrdiff_t>(first) - 1) + 1;
            const auto to = from + static_cast<std::ptrdiff_t>(old_lines.size()) - 1;
            if (from <= static_cast<std::ptrdiff_t>(last) &&
                static_cast<std::ptrdiff_t>(first) <= to) {
                return std::format("already applied: `new` is in the file at line {} and `old` is "
                                   "not; nothing to do",
                                   first);
            }
            elsewhere = std::format("(`new` is in the file at line {}, another place)\n", first);
        }
    }
    if (!region) {
        return too_common ? "`old` not found, and its lines are too common in the file to "
                            "locate a region; read the file again around the place you mean"
                          : "`old` not found, and none of its lines occur in the file; read the "
                            "file again";
    }
    // The lines around what differs, not the whole region: the rest of `old` is right.
    const auto differs = [&](std::size_t j) {
        const auto i = *region + static_cast<std::ptrdiff_t>(j);
        return i < 0 || i >= static_cast<std::ptrdiff_t>(lines.size()) ||
               collapse(line_text(static_cast<std::size_t>(i))) !=
                   collapse(old.substr(old_lines[j].begin, old_lines[j].end - old_lines[j].begin));
    };
    std::size_t first = 0;
    while (first + 1 < old_lines.size() && !differs(first)) {
        ++first;
    }
    std::size_t last = old_lines.size() - 1;
    while (last > first && !differs(last)) {
        --last;
    }
    constexpr std::ptrdiff_t kAround = 2;
    const auto clamped = [&](std::ptrdiff_t i) {
        return static_cast<std::size_t>(
            std::clamp<std::ptrdiff_t>(i, 0, static_cast<std::ptrdiff_t>(lines.size()) - 1));
    };
    const auto start = clamped(*region + static_cast<std::ptrdiff_t>(first) - kAround);
    const auto end = std::min(clamped(*region + static_cast<std::ptrdiff_t>(last) + kAround) + 1,
                              start + kHintLines);
    std::string out = std::format(
        "`old` not found; the closest region is lines {}-{}, different from line {} on (fix `old` "
        "to match it exactly):\n{}",
        clamped(*region) + 1,
        clamped(*region + static_cast<std::ptrdiff_t>(old_lines.size()) - 1) + 1,
        clamped(*region + static_cast<std::ptrdiff_t>(first)) + 1,
        elsewhere);
    for (std::size_t i = start; i < end; ++i) {
        out += shown(i);
    }
    out.pop_back();
    return out;
}

namespace {

constexpr std::string_view kReadMark = ": "; // read's `N: text`
constexpr std::string_view kGrepMark = ":";  // grep's `N:text`

// A line as it is shown with its number, without its line break.
struct ShownLine {
    std::uint64_t number = 0;
    std::string_view text;
};

std::optional<ShownLine> shown_line(std::string_view line, std::string_view mark) {
    ShownLine out;
    const auto [end, ec] = std::from_chars(line.data(), line.data() + line.size(), out.number);
    if (ec != std::errc() || out.number == 0) {
        return std::nullopt;
    }
    line.remove_prefix(static_cast<std::size_t>(end - line.data()));
    if (line.starts_with(mark)) {
        out.text = line.substr(mark.size());
        return out;
    }
    // an empty line whose trailing space was dropped
    return line == ":" ? std::optional(out) : std::nullopt;
}

std::string_view text_of(std::string_view s, const Line& l) {
    return s.substr(l.begin, l.end - l.begin);
}

// An `old` read as lines shown with their numbers.
struct ShownText {
    std::string_view mark;
    std::string text; // without the numbers
    std::uint64_t first = 0;
    std::uint64_t last = 0;
};

// nullopt unless every line has one, each one more than the last, as the lines of a file have.
std::optional<ShownText> shown_text(std::string_view s, std::string_view mark) {
    ShownText out{.mark = mark, .text = {}};
    for (const auto& l : split_lines(s)) {
        const auto line = shown_line(text_of(s, l), mark);
        if (!line || (out.last != 0 && line->number != out.last + 1)) {
            return std::nullopt;
        }
        out.first = out.last == 0 ? line->number : out.first;
        out.last = line->number;
        out.text += line->text;
        out.text += s.substr(l.end, l.next - l.end);
    }
    return out.last == 0 ? std::nullopt : std::optional(std::move(out));
}

// Whether a line of `text` starts with a number itself, so that `404: Gone` may be a line of it
// with a typo and not its line 404.
bool has_numbers_of_its_own(std::string_view text, std::string_view mark) {
    return std::ranges::any_of(split_lines(text), [&](const Line& l) {
        return shown_line(text_of(text, l), mark).has_value();
    });
}

} // namespace

std::expected<std::optional<Unnumbered>, std::string>
find_unnumbered(std::string_view text, std::string_view old, std::string_view replacement) {
    struct Reading {
        ShownText shown;
        Match match;
        bool elsewhere = false; // not at the line the number names

        [[nodiscard]] auto rank() const { return std::pair(match.rung, elsewhere); }
    };

    // Both ways to read it, the stricter match wins, then the one at the line the number names:
    // grep's `2:    x` read as `N: text` is one space short.
    std::optional<Reading> best;
    bool either = false; // nothing tells the two apart
    for (const auto mark : {kReadMark, kGrepMark}) {
        auto as = shown_text(old, mark);
        auto found = as ? find(text, as->text) : std::nullopt;
        if (!as || !found) {
            continue;
        }
        std::erase_if(found->spans, [&](const Span& s) { return !starts_line(text, s.begin); });
        if (found->spans.empty()) {
            continue;
        }
        const bool elsewhere =
            std::ranges::none_of(found->spans, [&text, first = as->first](const Span& s) {
                return line_of(text, s.begin) == first;
            });
        Reading reading{
            .shown = std::move(*as), .match = std::move(*found), .elsewhere = elsewhere};
        either = best && best->rank() == reading.rank();
        if (!best || reading.rank() < best->rank()) {
            best = std::move(reading);
        }
    }
    if (!best || either || (best->elsewhere && has_numbers_of_its_own(text, best->shown.mark))) {
        return std::nullopt;
    }
    const auto shown = std::move(best->shown);
    Unnumbered out{.match = std::move(best->match), .old = shown.text, .replacement = {}};
    std::size_t n = 0;
    for (const auto& l : split_lines(replacement)) {
        ++n;
        const auto line = text_of(replacement, l);
        const auto numbered = shown_line(line, shown.mark);
        if (numbered && numbered->number >= shown.first && numbered->number <= shown.last) {
            out.replacement += numbered->text;
        } else if (shown_line(line, kGrepMark)) {
            return std::unexpected(std::format(
                "`old` is there only without its line numbers, and line {} of `new` starts with "
                "what may be one more or the text: `{}`. Nothing was changed; send `old` and `new` "
                "without line numbers",
                n,
                utf8_prefix(line, kHintLineChars)));
        } else {
            out.replacement += line;
        }
        out.replacement += replacement.substr(l.end, l.next - l.end);
    }
    return out;
}

Conventions conventions_of(std::string_view raw) noexcept {
    Conventions conv;
    if (raw.starts_with("\xEF\xBB\xBF")) {
        conv.bom = true;
        raw.remove_prefix(3);
    }
    std::size_t crlf = 0;
    std::size_t lf = 0;
    for (auto at = raw.find('\n'); at != std::string_view::npos; at = raw.find('\n', at + 1)) {
        ++(at > 0 && raw[at - 1] == '\r' ? crlf : lf);
    }
    conv.crlf = crlf > lf;
    return conv;
}

Normalized::Normalized(std::string_view raw) {
    if (raw.starts_with("\xEF\xBB\xBF")) {
        conv_.bom = true;
        raw.remove_prefix(3);
    }
    text_.reserve(raw.size());
    std::size_t crlf = 0;
    std::size_t lf = 0;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\r' && i + 1 < raw.size() && raw[i + 1] == '\n') {
            cr_before_.push_back(text_.size());
            ++crlf;
            continue;
        }
        if (raw[i] == '\n' && (i == 0 || raw[i - 1] != '\r')) {
            ++lf;
        }
        text_.push_back(raw[i]);
    }
    conv_.crlf = crlf > lf;
}

std::size_t Normalized::raw_offset(std::size_t text_offset) const {
    const auto crs = static_cast<std::size_t>(std::ranges::lower_bound(cr_before_, text_offset) -
                                              cr_before_.begin());
    return (conv_.bom ? 3 : 0) + text_offset + crs;
}

std::string with_endings(std::string_view lf_text, bool crlf) {
    std::string out;
    out.reserve(lf_text.size() + (crlf ? lf_text.size() / 16 : 0));
    for (std::size_t i = 0; i < lf_text.size(); ++i) {
        const char c = lf_text[i];
        if (c == '\r' && i + 1 < lf_text.size() && lf_text[i + 1] == '\n') {
            continue; // the model sent CRLF itself: normalise first, then apply the file's ending
        }
        if (c == '\n' && crlf) {
            out += "\r\n";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::optional<std::string_view> lockfile_command(const std::filesystem::path& p) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 11> kLockfiles{{
        {"package-lock.json", "npm install"},
        {"npm-shrinkwrap.json", "npm install"},
        {"bun.lock", "bun install"},
        {"bun.lockb", "bun install"},
        {"yarn.lock", "yarn install"},
        {"pnpm-lock.yaml", "pnpm install"},
        {"Cargo.lock", "cargo update -p <crate> (or cargo build)"},
        {"Gemfile.lock", "bundle install"},
        {"poetry.lock", "poetry lock"},
        {"composer.lock", "composer update"},
        {"go.sum", "go mod tidy"},
    }};
    const auto name = p.filename().string();
    for (const auto& [file, cmd] : kLockfiles) {
        if (name == file) {
            return cmd;
        }
    }
    return std::nullopt;
}

bool inside_git_dir(const std::filesystem::path& p) {
    return std::ranges::any_of(p, [](const std::filesystem::path& part) { return part == ".git"; });
}

namespace {

std::optional<std::string> refuse_one(const std::filesystem::path& p) {
    if (inside_git_dir(p)) {
        return std::format("{}: refusing to write inside .git/ (git executes hooks and config "
                           "there); use git commands through bash",
                           p.string());
    }
    if (const auto cmd = lockfile_command(p)) {
        return std::format("{} is a lockfile: never hand-edit it; change the manifest and run `{}`",
                           p.string(),
                           *cmd);
    }
    return std::nullopt;
}

} // namespace

std::optional<std::string> refuse_path(const std::filesystem::path& p) {
    if (auto r = refuse_one(p)) {
        return r;
    }
    // Judged where the write lands, with the same resolution write_atomic uses: through symlinks,
    // dangling ones included (`notes` → .git/config, `lock` → missing package-lock.json).
    const auto target = write_target(p);
    if (!target) {
        return target.error();
    }
    if (*target != p.lexically_normal()) {
        if (auto r = refuse_one(*target)) {
            return std::format("{} resolves to {}", p.string(), *r);
        }
    }
    return std::nullopt;
}

std::vector<std::filesystem::path> write_targets(const std::filesystem::path& p) {
    std::vector<std::filesystem::path> out{p};
    if (auto target = write_target(p); target && *target != p.lexically_normal()) {
        out.push_back(std::move(*target));
    }
    return out;
}

std::size_t omission_placeholder(std::string_view content) {
    static constexpr std::array<std::string_view, 12> kPhrases{
        "rest of",
        "existing code",
        "existing implementation",
        "unchanged",
        "remaining code",
        "remains the same",
        "previous code",
        "same as before",
        "other methods",
        "other code",
        "code continues",
        "omitted",
    };
    static constexpr std::array<std::string_view, 7> kComment{
        "//", "#", "/*", "<!--", "--", ";", "*"};
    std::size_t n = 0;
    for (const auto& l : split_lines(content)) {
        ++n;
        auto line = trim(content.substr(l.begin, l.end - l.begin));
        bool comment = false;
        for (const auto c : kComment) {
            if (line.starts_with(c)) {
                line.remove_prefix(c.size());
                comment = true;
                break;
            }
        }
        if (!comment) {
            continue;
        }
        for (const auto close : {std::string_view("*/"), std::string_view("-->")}) {
            if (line.ends_with(close)) {
                line.remove_suffix(close.size());
            }
        }
        const auto body = lower(trim(line));
        // A placeholder opens or closes on its ellipsis (`// ... rest of code`); prose with one in
        // the middle (a JSDoc "the rest of the options... are kept") is a real comment.
        const auto dots = [&](std::string_view e) {
            return body.starts_with(e) || body.ends_with(e);
        };
        const bool ellipsis = dots("...") || dots("\xE2\x80\xA6");
        const bool phrase =
            std::ranges::any_of(kPhrases, [&](std::string_view p) { return body.contains(p); });
        const bool bare = body == "unchanged" || body == "(unchanged)" || body == "omitted";
        if ((ellipsis && phrase) || bare) {
            return n;
        }
    }
    return 0;
}

std::size_t pasted_read_prefix(std::string_view content) {
    // The `N: ` number of a line, or nullopt.
    auto number = [](std::string_view line) -> std::optional<std::uint64_t> {
        while (!line.empty() && is_space(line.front())) {
            line.remove_prefix(1);
        }
        std::uint64_t v = 0;
        const auto [end, ec] = std::from_chars(line.data(), line.data() + line.size(), v);
        if (ec != std::errc() ||
            !std::string_view(end, line.data() + line.size()).starts_with(": ")) {
            return std::nullopt;
        }
        return v;
    };
    // Read output counts up by one; a YAML map of status codes (`200: OK`, `404: …`) does not.
    std::size_t n = 0;
    std::size_t run = 0;
    std::size_t start = 0;
    std::uint64_t last = 0;
    for (const auto& l : split_lines(content)) {
        ++n;
        const auto v = number(content.substr(l.begin, l.end - l.begin));
        if (v && run > 0 && *v == last + 1) {
            ++run;
        } else if (v) {
            run = 1;
            start = n;
        } else {
            run = 0;
        }
        last = v.value_or(0);
        if (run >= 3) {
            return start;
        }
    }
    return 0;
}

std::size_t pasted_line_of(std::string_view content, std::string_view old) {
    const auto had = split_lines(old);
    std::size_t n = 0;
    for (const auto& l : split_lines(content)) {
        ++n;
        const auto shown = shown_line(text_of(content, l), kReadMark);
        if (!shown || shown->number > had.size()) {
            continue;
        }
        const auto text = rstrip(shown->text); // a CR is no part of it
        if (text.empty() || text != rstrip(text_of(old, had[shown->number - 1]))) {
            continue;
        }
        const auto as_sent = rstrip(text_of(content, l));
        if (std::ranges::none_of(
                had, [&](const Line& h) { return rstrip(text_of(old, h)) == as_sent; })) {
            return n; // else the file holds it just so: a line of its own
        }
    }
    return 0;
}

} // namespace lol::tools::edit
