#include "lol/tools/edit_match.hpp"

#include "lol/simd/simd.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/regex_guard.hpp"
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
#include <ranges>
#include <span>
#include <system_error>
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

std::string_view text_of(std::string_view s, const Line& l) {
    return s.substr(l.begin, l.end - l.begin);
}

bool is_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v';
}

std::string_view rstrip(std::string_view s) {
    while (!s.empty() && is_space(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && is_space(s.front())) {
        s.remove_prefix(1);
    }
    return rstrip(s);
}

// Whether two lines are the same word for word: the blanks around them do not count, and a run of
// blanks inside is as good as any other.
bool same_words(std::string_view a, std::string_view b) {
    a = trim(a);
    b = trim(b);
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < a.size() && j < b.size()) {
        const bool blank = is_space(a[i]);
        if (blank != is_space(b[j]) || (!blank && a[i] != b[j])) {
            return false;
        }
        for (++i; blank && is_space(a[i]);) { // a trimmed line ends on no blank
            ++i;
        }
        for (++j; blank && is_space(b[j]);) {
            ++j;
        }
    }
    return i == a.size() && j == b.size();
}

// Equal for lines that are same_words.
std::uint64_t hash_words(std::string_view s) {
    std::uint64_t h = 0;
    bool space = false;
    for (const char c : trim(s)) {
        if (is_space(c)) {
            space = true;
            continue;
        }
        h = (h + (space ? 0x100U : 0U) + static_cast<unsigned char>(c)) * 0x9E3779B185EBCA87ULL;
        h ^= h >> 32U;
        space = false;
    }
    return h;
}

constexpr char kNothing = '\x01'; // fold_char: a character nobody sees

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
    case 0x00AD:
    case 0x200B:
    case 0x200C:
    case 0x200D:
    case 0x2060:
    case 0xFEFF:
        return kNothing;
    default:
        return '\0';
    }
}

// Folded text + for every folded byte the raw offset it came from (one extra entry: the end).
struct Folded {
    std::string text;
    std::vector<std::uint32_t> origin; // an edit planned in RAM is of a file of a few MiB
    bool changed = false;
};

Folded fold(std::string_view s) {
    Folded f;
    f.text.reserve(s.size());
    f.origin.reserve(s.size() + 1);
    for (std::size_t i = 0; i < s.size();) {
        const bool plain = static_cast<unsigned char>(s[i]) < 0x80U;
        const auto [code, size] =
            plain ? simd::Character{.code = 0, .size = 1} : simd::character_at(s.substr(i));
        const auto len = std::max(size, 1UZ); // a byte that starts no character is itself
        const char c = plain ? '\0' : fold_char(code);
        f.changed = f.changed || c != '\0';
        if (c == '\0') {
            for (std::size_t k = 0; k < len; ++k) {
                f.text.push_back(s[i + k]);
                f.origin.push_back(static_cast<std::uint32_t>(i + k));
            }
        } else if (c != kNothing) {
            f.text.push_back(c);
            f.origin.push_back(static_cast<std::uint32_t>(i));
        }
        i += len;
    }
    f.origin.push_back(static_cast<std::uint32_t>(s.size()));
    return f;
}

std::vector<Span> find_all(std::string_view text, std::string_view needle) {
    std::vector<Span> out;
    if (needle.empty()) {
        return out;
    }
    for (std::size_t pos = 0;;) {
        const auto at = simd::find_literal(text.substr(pos), needle);
        if (at == simd::kNpos) {
            return out;
        }
        out.push_back({.begin = pos + at, .end = pos + at + needle.size()});
        pos += at + needle.size();
    }
}

// Every run of whole lines of `text` that are, one for one, the `same` as those of `old`. One pass
// (Knuth-Morris-Pratt over lines) and nothing kept of the text: a file of 100,000 lines that all
// look like the first of `old` costs no more than any other.
std::vector<Span> find_lines(std::string_view text,
                             std::string_view old,
                             const std::function<bool(std::string_view, std::string_view)>& same) {
    const bool old_nl = old.ends_with('\n');
    if (old_nl) {
        old.remove_suffix(1);
    }
    std::vector<std::string_view> want;
    for (const auto& l : split_lines(old)) {
        want.push_back(text_of(old, l));
    }
    if (old.ends_with('\n')) {
        want.emplace_back(); // `a\n\n`: the blank last line is part of what must match
    }
    if (std::ranges::all_of(want, [](std::string_view line) { return trim(line).empty(); })) {
        return {};
    }
    const auto n = want.size();
    std::vector<std::size_t> shorter(n, 0); // of want[0..i], the longest start that also ends it
    const auto next = [&](std::size_t matched, std::string_view line) {
        while (matched > 0 && !same(line, want[matched])) {
            matched = shorter[matched - 1];
        }
        return same(line, want[matched]) ? matched + 1 : 0;
    };
    for (std::size_t i = 1; i < n; ++i) {
        shorter[i] = next(shorter[i - 1], want[i]);
    }
    std::vector<Span> out;
    std::vector<std::size_t> starts(n); // of the last n lines, line i at i % n
    std::size_t matched = 0;
    for (std::size_t at = 0, i = 0; at < text.size(); ++i) {
        const auto end = std::min(text.find('\n', at), text.size());
        starts[i % n] = at;
        matched = next(matched, text.substr(at, end - at));
        at = std::min(end + 1, text.size());
        if (matched == n) {
            out.push_back({.begin = starts[(i + 1) % n], .end = old_nl ? at : end});
            matched = 0;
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
    if (!search::is_ascii(text) || !search::is_ascii(old)) {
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
    if (auto k = keep(find_lines(text, old, [](auto a, auto b) { return rstrip(a) == rstrip(b); }));
        !k.empty()) {
        return Match{.rung = Rung::trailing_ws, .spans = std::move(k)};
    }
    if (auto k = keep(find_lines(text, old, same_words)); !k.empty()) {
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

namespace {

std::string_view lead_of(std::string_view line) {
    return line.substr(0, line.find_first_not_of(" \t"));
}

bool all(std::string_view s, char c) {
    return s.find_first_not_of(c) == std::string_view::npos;
}

// How the indentation of a line of `old` becomes that of the file's.
struct Shift {
    enum class Kind : std::uint8_t { add, remove, to_tabs, to_spaces };
    Kind kind = Kind::add;
    std::string_view run{}; // added or removed
    std::size_t width = 0;  // of a tab, in spaces

    [[nodiscard]] std::optional<std::string> of(std::string_view lead) const {
        switch (kind) {
        case Kind::add:
            return std::string(run).append(lead);
        case Kind::remove:
            return lead.starts_with(run) ? std::optional(std::string(lead.substr(run.size())))
                                         : std::nullopt;
        case Kind::to_tabs:
            return all(lead, ' ') && lead.size() % width == 0
                       ? std::optional(std::string(lead.size() / width, '\t'))
                       : std::nullopt;
        case Kind::to_spaces:
            return all(lead, '\t') ? std::optional(std::string(lead.size() * width, ' '))
                                   : std::nullopt;
        }
        return std::nullopt;
    }
};

// The indentation of a line of the file and of the same line in `old`.
struct Leads {
    std::string_view file;
    std::string_view old;
};

// The one shift that is right for every line. nullopt: there is none.
std::optional<Shift> shift_for(std::span<const Leads> lines) {
    std::vector<Shift> tries;
    if (!lines.empty()) {
        const auto [f, o] = lines.front();
        if (f.ends_with(o)) {
            tries.push_back({.kind = Shift::Kind::add, .run = f.substr(0, f.size() - o.size())});
        } else if (o.ends_with(f)) {
            tries.push_back({.kind = Shift::Kind::remove, .run = o.substr(0, o.size() - f.size())});
        }
    }
    const auto both = std::ranges::find_if(
        lines, [](const Leads& l) { return !l.file.empty() && !l.old.empty(); });
    if (both != lines.end()) {
        const auto [f, o] = *both;
        if (all(f, '\t') && all(o, ' ')) {
            tries.push_back({.kind = Shift::Kind::to_tabs, .width = o.size() / f.size()});
        } else if (all(f, ' ') && all(o, '\t')) {
            tries.push_back({.kind = Shift::Kind::to_spaces, .width = f.size() / o.size()});
        }
    }
    const auto right = std::ranges::find_if(tries, [&](const Shift& shift) {
        return (shift.width > 0 || shift.kind < Shift::Kind::to_tabs) &&
               std::ranges::all_of(lines,
                                   [&](const Leads& l) { return shift.of(l.old) == l.file; });
    });
    return right == tries.end() ? std::nullopt : std::optional(*right);
}

} // namespace

std::optional<std::string>
reindent(std::string_view matched, std::string_view old, std::string_view replacement) {
    const auto file_lines = split_lines(matched);
    const auto old_lines = split_lines(old);
    std::vector<Leads> leads;
    for (std::size_t i = 0; i < file_lines.size() && i < old_lines.size(); ++i) {
        const auto o = text_of(old, old_lines[i]);
        if (!trim(o).empty()) {
            leads.push_back({.file = lead_of(text_of(matched, file_lines[i])), .old = lead_of(o)});
        }
    }
    auto shift = shift_for(leads);
    // Quoted from its first word on, with every later line as the file has it: `old` starts after
    // the indentation of its first line, and so does `new`.
    std::string_view before_first;
    const auto as_it_is = [](const Leads& l) { return l.file == l.old; };
    if (!shift && !old.starts_with('\n') && lead_of(old).empty() && lead_of(replacement).empty() &&
        std::ranges::all_of(leads | std::views::drop(1), as_it_is)) {
        before_first = lead_of(matched);
        shift = Shift{};
    }
    if (!shift) {
        return std::nullopt;
    }
    std::string out;
    for (const auto& l : split_lines(replacement)) {
        const auto line = text_of(replacement, l);
        const auto lead = lead_of(line);
        if (!trim(line).empty()) {
            const auto with = shift->of(lead);
            if (!with) {
                return std::nullopt; // a line of `new` that this shift says nothing about
            }
            out += l.begin == 0 ? before_first : "";
            out += *with;
            out += replacement.substr(l.begin + lead.size(), l.next - l.begin - lead.size());
        } else {
            out += replacement.substr(l.begin, l.next - l.begin);
        }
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
            const auto line = text_of(text, lines[i]);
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
    // One pass over the file with the few lines of `old` in hand, not one over `old` with every
    // line of the file in a map.
    struct Wanted {
        std::uint64_t hash = 0;
        std::size_t line = 0;        // of `old`
        std::size_t seen = 0;        // how often the file has it
        std::vector<std::size_t> at; // where, up to kMaxLineOccurrences
    };

    const auto old_line = [&](std::size_t j) { return text_of(old, old_lines[j]); };
    std::vector<Wanted> wanted;
    for (std::size_t j = 0; j < old_lines.size(); ++j) {
        if (const auto line = old_line(j); !trim(line).empty()) {
            wanted.push_back({.hash = hash_words(line), .line = j, .at = {}});
        }
    }
    std::ranges::stable_sort(wanted, {}, &Wanted::hash);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto line = text_of(text, lines[i]);
        // The first of those `old` has twice stands for them all.
        const auto it = std::ranges::lower_bound(wanted, hash_words(line), {}, &Wanted::hash);
        if (it != wanted.end() && same_words(line, old_line(it->line)) &&
            ++it->seen <= kMaxLineOccurrences) {
            it->at.push_back(i);
        }
    }
    Region out;
    constexpr std::size_t kUnit = 1024; // a vote is telling · kUnit / occurrences
    std::map<std::ptrdiff_t, std::size_t> votes;
    std::vector<std::size_t> absent; // lines of `old` the file does not have
    std::size_t work = 0;
    for (const auto& each : wanted) {
        const auto& in_file = *std::ranges::lower_bound(wanted, each.hash, {}, &Wanted::hash);
        if (in_file.seen == 0) {
            absent.push_back(each.line);
            continue;
        }
        // A line that occurs everywhere says nothing about where `old` was meant to go, and voting
        // with it costs lines × occurrences: such lines are skipped, and the work is bounded.
        if (in_file.seen > kMaxLineOccurrences) {
            out.too_common = true;
            continue;
        }
        const auto weight = telling(old_line(each.line)) * kUnit / in_file.seen;
        if (weight == 0) {
            continue;
        }
        work += in_file.seen;
        if (work > kMaxVoteWork) {
            continue;
        }
        for (const auto i : in_file.at) {
            votes[static_cast<std::ptrdiff_t>(i) - static_cast<std::ptrdiff_t>(each.line)] +=
                weight;
        }
    }
    constexpr std::size_t kTries = 3;
    std::ranges::sort(absent, [&](std::size_t a, std::size_t b) { // the longest first
        const auto [x, y] = std::pair(old_line(a).size(), old_line(b).size());
        return x != y ? x > y : a < b;
    });
    absent.resize(std::min(absent.size(), kTries));
    LineLike like;
    for (const auto j : absent) {
        const auto want = old_line(j);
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

std::string miss_hint(std::string_view text,
                      std::string_view old,
                      std::string_view new_text,
                      std::string_view other) {
    const auto lines = split_lines(text);
    const auto old_lines = split_lines(old);
    const auto [region, too_common] = region_of(text, lines, old, old_lines);
    const auto line_text = [&](std::size_t i) { return text_of(text, lines[i]); };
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
    if (!region && !other.empty()) {
        return std::format(
            "`old` is not in this file but in {}: send it there, in a call of its own", other);
    }
    if (!other.empty()) {
        elsewhere += std::format("(`old` as you sent it is in {})\n", other);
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
               !same_words(line_text(static_cast<std::size_t>(i)), text_of(old, old_lines[j]));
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
        auto line = trim(text_of(content, l));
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
        const auto v = number(text_of(content, l));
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
