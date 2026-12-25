#include "lol/ui/text.hpp"

#include "lol/simd/simd.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <vector>

namespace lol::ui::text {

namespace {

constexpr std::string_view kReset = "\x1b[0m";

struct Range {
    constexpr Range(char32_t first, char32_t last) : lo(first), hi(last) {}

    char32_t lo;
    char32_t hi;
};

// Zero-width: combining marks, joiners, variation selectors.
constexpr std::array kZeroWidth{
    Range{0x0300, 0x036F},
    Range{0x0483, 0x0489},
    Range{0x0591, 0x05BD},
    Range{0x0610, 0x061A},
    Range{0x064B, 0x065F},
    Range{0x0E31, 0x0E31},
    Range{0x0E34, 0x0E3A},
    Range{0x1AB0, 0x1AFF},
    Range{0x1DC0, 0x1DFF},
    Range{0x200B, 0x200F},
    Range{0x2028, 0x202E},
    Range{0x2060, 0x2064},
    Range{0x20D0, 0x20FF},
    Range{0xFE00, 0xFE0F},
    Range{0xFE20, 0xFE2F},
    Range{0xFEFF, 0xFEFF},
    Range{0x1F3FB, 0x1F3FF},
    Range{0xE0100, 0xE01EF},
};

// Wide: every East Asian Wide or Fullwidth code point of Unicode 17 (EastAsianWidth.txt), and the
// unassigned ones of the CJK blocks, which default to wide. The terminal and isocline (its port's
// wcwidth patch holds the same list) draw these in two cells; one count off leaves a stale copy of
// the row. Made with Python's unicodedata: east_asian_width(c) in ('W', 'F').
constexpr std::array kWide{
    Range{0x1100, 0x115F},   Range{0x231A, 0x231B},   Range{0x2329, 0x232A},
    Range{0x23E9, 0x23EC},   Range{0x23F0, 0x23F0},   Range{0x23F3, 0x23F3},
    Range{0x25FD, 0x25FE},   Range{0x2614, 0x2615},   Range{0x2630, 0x2637},
    Range{0x2648, 0x2653},   Range{0x267F, 0x267F},   Range{0x268A, 0x268F},
    Range{0x2693, 0x2693},   Range{0x26A1, 0x26A1},   Range{0x26AA, 0x26AB},
    Range{0x26BD, 0x26BE},   Range{0x26C4, 0x26C5},   Range{0x26CE, 0x26CE},
    Range{0x26D4, 0x26D4},   Range{0x26EA, 0x26EA},   Range{0x26F2, 0x26F3},
    Range{0x26F5, 0x26F5},   Range{0x26FA, 0x26FA},   Range{0x26FD, 0x26FD},
    Range{0x2705, 0x2705},   Range{0x270A, 0x270B},   Range{0x2728, 0x2728},
    Range{0x274C, 0x274C},   Range{0x274E, 0x274E},   Range{0x2753, 0x2755},
    Range{0x2757, 0x2757},   Range{0x2795, 0x2797},   Range{0x27B0, 0x27B0},
    Range{0x27BF, 0x27BF},   Range{0x2B1B, 0x2B1C},   Range{0x2B50, 0x2B50},
    Range{0x2B55, 0x2B55},   Range{0x2E80, 0x2E99},   Range{0x2E9B, 0x2EF3},
    Range{0x2F00, 0x2FD5},   Range{0x2FF0, 0x303E},   Range{0x3041, 0x3096},
    Range{0x3099, 0x30FF},   Range{0x3105, 0x312F},   Range{0x3131, 0x318E},
    Range{0x3190, 0x31E5},   Range{0x31EF, 0x321E},   Range{0x3220, 0x3247},
    Range{0x3250, 0xA48C},   Range{0xA490, 0xA4C6},   Range{0xA960, 0xA97C},
    Range{0xAC00, 0xD7A3},   Range{0xF900, 0xFAFF},   Range{0xFE10, 0xFE19},
    Range{0xFE30, 0xFE52},   Range{0xFE54, 0xFE66},   Range{0xFE68, 0xFE6B},
    Range{0xFF01, 0xFF60},   Range{0xFFE0, 0xFFE6},   Range{0x16FE0, 0x16FE4},
    Range{0x16FF0, 0x16FF6}, Range{0x17000, 0x18CD5}, Range{0x18CFF, 0x18D1E},
    Range{0x18D80, 0x18DF2}, Range{0x1AFF0, 0x1AFF3}, Range{0x1AFF5, 0x1AFFB},
    Range{0x1AFFD, 0x1AFFE}, Range{0x1B000, 0x1B122}, Range{0x1B132, 0x1B132},
    Range{0x1B150, 0x1B152}, Range{0x1B155, 0x1B155}, Range{0x1B164, 0x1B167},
    Range{0x1B170, 0x1B2FB}, Range{0x1D300, 0x1D356}, Range{0x1D360, 0x1D376},
    Range{0x1F004, 0x1F004}, Range{0x1F0CF, 0x1F0CF}, Range{0x1F18E, 0x1F18E},
    Range{0x1F191, 0x1F19A}, Range{0x1F200, 0x1F202}, Range{0x1F210, 0x1F23B},
    Range{0x1F240, 0x1F248}, Range{0x1F250, 0x1F251}, Range{0x1F260, 0x1F265},
    Range{0x1F300, 0x1F320}, Range{0x1F32D, 0x1F335}, Range{0x1F337, 0x1F37C},
    Range{0x1F37E, 0x1F393}, Range{0x1F3A0, 0x1F3CA}, Range{0x1F3CF, 0x1F3D3},
    Range{0x1F3E0, 0x1F3F0}, Range{0x1F3F4, 0x1F3F4}, Range{0x1F3F8, 0x1F43E},
    Range{0x1F440, 0x1F440}, Range{0x1F442, 0x1F4FC}, Range{0x1F4FF, 0x1F53D},
    Range{0x1F54B, 0x1F54E}, Range{0x1F550, 0x1F567}, Range{0x1F57A, 0x1F57A},
    Range{0x1F595, 0x1F596}, Range{0x1F5A4, 0x1F5A4}, Range{0x1F5FB, 0x1F64F},
    Range{0x1F680, 0x1F6C5}, Range{0x1F6CC, 0x1F6CC}, Range{0x1F6D0, 0x1F6D2},
    Range{0x1F6D5, 0x1F6D8}, Range{0x1F6DC, 0x1F6DF}, Range{0x1F6EB, 0x1F6EC},
    Range{0x1F6F4, 0x1F6FC}, Range{0x1F7E0, 0x1F7EB}, Range{0x1F7F0, 0x1F7F0},
    Range{0x1F90C, 0x1F93A}, Range{0x1F93C, 0x1F945}, Range{0x1F947, 0x1F9FF},
    Range{0x1FA70, 0x1FA7C}, Range{0x1FA80, 0x1FA8A}, Range{0x1FA8E, 0x1FAC6},
    Range{0x1FAC8, 0x1FAC8}, Range{0x1FACD, 0x1FADC}, Range{0x1FADF, 0x1FAEA},
    Range{0x1FAEF, 0x1FAF8}, Range{0x20000, 0x2FFFD}, Range{0x30000, 0x3FFFD},
};

template <std::size_t N>
bool in(const std::array<Range, N>& table, char32_t cp) noexcept {
    const auto* it = std::ranges::lower_bound(table, cp, {}, &Range::hi);
    return it != table.end() && it->lo <= cp;
}

struct Decoded {
    char32_t cp;
    std::size_t len;
};

// One code point at `s[i]`; an invalid or truncated sequence decodes as one byte U+FFFD.
Decoded decode(std::string_view s, std::size_t i) noexcept {
    const auto b0 = static_cast<unsigned char>(s[i]);
    if (b0 < 0x80) {
        return {.cp = b0, .len = 1};
    }
    std::size_t len = 0;
    char32_t cp = 0;
    if ((b0 & 0xE0U) == 0xC0U) {
        len = 2;
        cp = b0 & 0x1FU;
    } else if ((b0 & 0xF0U) == 0xE0U) {
        len = 3;
        cp = b0 & 0x0FU;
    } else if ((b0 & 0xF8U) == 0xF0U) {
        len = 4;
        cp = b0 & 0x07U;
    } else {
        return {.cp = 0xFFFD, .len = 1};
    }
    if (i + len > s.size()) {
        return {.cp = 0xFFFD, .len = 1};
    }
    for (std::size_t k = 1; k < len; ++k) {
        const auto b = static_cast<unsigned char>(s[i + k]);
        if ((b & 0xC0U) != 0x80U) {
            return {.cp = 0xFFFD, .len = 1};
        }
        cp = (cp << 6U) | (b & 0x3FU);
    }
    return {.cp = cp, .len = len};
}

// Embeddings, overrides and isolates: invisible, and a terminal that obeys them shows the text
// around them in another order than it has.
bool reorders(char32_t cp) noexcept {
    return (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069);
}

// `(` in `ESC ( B`: more of the sequence follows.
bool intermediate(char c) noexcept {
    return c >= 0x20 && c <= 0x2F;
}

// Length of the escape sequence starting at `s[i]` (s[i] == ESC).
std::size_t escape_len(std::string_view s, std::size_t i) noexcept {
    if (i + 1 >= s.size()) {
        return 1;
    }
    const char kind = s[i + 1];
    if (kind == '[') {
        std::size_t j = i + 2;
        while (j < s.size()) {
            const auto c = static_cast<unsigned char>(s[j]);
            ++j;
            if (c >= 0x40 && c <= 0x7E) {
                break;
            }
        }
        return j - i;
    }
    if (kind == ']') {
        std::size_t j = i + 2;
        while (j < s.size()) {
            if (s[j] == '\a') {
                return j + 1 - i;
            }
            if (s[j] == '\x1b' && j + 1 < s.size() && s[j + 1] == '\\') {
                return j + 2 - i;
            }
            ++j;
        }
        return j - i;
    }
    if (intermediate(kind)) {
        auto j = i + 2;
        while (j < s.size() && intermediate(s[j])) {
            ++j;
        }
        const bool ends = j < s.size() && s[j] >= 0x30 && s[j] < 0x7F;
        return j + (ends ? 1 : 0) - i;
    }
    return 2;
}

bool plain(char c) noexcept {
    const auto b = static_cast<unsigned char>(c);
    return b >= 0x20 && b < 0x7F;
}

// Length of the printable-ASCII run at `s[i]`. A run right after a multi-byte character is often
// a byte or two long (CJK, box drawing), so the SIMD scan starts only once a run is under way.
std::size_t plain_run(std::string_view s, std::size_t i) noexcept {
    if (i == s.size() || !plain(s[i])) {
        return 0;
    }
    const auto rest = s.substr(i + 1);
    const auto end = simd::find_non_text(rest);
    return 1 + (end == simd::kNpos ? rest.size() : end);
}

constexpr char32_t kJoiner = 0x200D;
constexpr char32_t kAsEmoji = 0xFE0F;

// Whether the selector after `cp` makes a picture of it, two columns wide: `⚠️`, `1️⃣`.
bool can_be_emoji(char32_t cp) noexcept {
    return cp >= 0xA9 || (cp >= '0' && cp <= '9') || cp == '#' || cp == '*';
}

struct Cluster {
    std::size_t len = 0;
    std::size_t cols = 0;
};

// What of `s` a terminal draws as one character from `s[i]` on, no escape: a code point with its
// marks. A selector makes a picture of a sign, and pictures that are joined are one
// (`👩‍💻`), as in tmux, kitty, Ghostty, WezTerm, iTerm2 and Windows Terminal; see
// `uncertain`.
Cluster cluster(std::string_view s, std::size_t i) noexcept {
    const auto [base, len] = decode(s, i);
    Cluster out{.len = len, .cols = static_cast<std::size_t>(codepoint_width(base))};
    if (out.cols == 0) {
        return out;
    }
    while (i + out.len < s.size() && static_cast<unsigned char>(s[i + out.len]) >= 0x80) {
        const auto mark = decode(s, i + out.len);
        if (codepoint_width(mark.cp) != 0 || mark.cp < 0xA0) {
            break;
        }
        out.len += mark.len;
        if (mark.cp == kAsEmoji && can_be_emoji(base)) {
            out.cols = 2;
        } else if (mark.cp == kJoiner && out.cols == 2 && i + out.len < s.size()) {
            const auto joined = decode(s, i + out.len);
            out.len += joined.cp >= 0x2600 && codepoint_width(joined.cp) != 0 ? joined.len : 0;
        }
    }
    return out;
}

// Bytes of the longest prefix of plain `s` that fits in `max` columns, and its width.
std::pair<std::size_t, std::size_t> prefix_fitting(std::string_view s, std::size_t max) noexcept {
    std::size_t i = 0;
    std::size_t cols = 0;
    while (i < s.size()) {
        const auto one = cluster(s, i);
        if (cols + one.cols > max) {
            break;
        }
        cols += one.cols;
        i += one.len;
    }
    return {i, cols};
}

} // namespace

void append(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0U | (cp >> 6U));
        out += static_cast<char>(0x80U | (cp & 0x3FU));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0U | (cp >> 12U));
        out += static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU));
        out += static_cast<char>(0x80U | (cp & 0x3FU));
    } else {
        out += static_cast<char>(0xF0U | (cp >> 18U));
        out += static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU));
        out += static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU));
        out += static_cast<char>(0x80U | (cp & 0x3FU));
    }
}

int codepoint_width(char32_t cp) noexcept {
    if (cp == 0 || in(kZeroWidth, cp)) {
        return 0;
    }
    if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) {
        return 0;
    }
    return in(kWide, cp) ? 2 : 1;
}

std::size_t width(std::string_view s) noexcept {
    std::size_t cols = 0;
    std::size_t i = 0;
    while (i < s.size()) {
        const auto run = plain_run(s, i); // printable ASCII: one column a byte
        cols += run;
        i += run;
        if (i == s.size()) {
            break;
        }
        if (s[i] == '\x1b') {
            i += escape_len(s, i);
            continue;
        }
        const auto one = cluster(s, i);
        // `1️⃣`: its digit ended the run, a column of it.
        cols += run > 0 && decode(s, i).cp == kAsEmoji &&
                        can_be_emoji(static_cast<unsigned char>(s[i - 1]))
                    ? 1
                    : one.cols;
        i += one.len;
    }
    return cols;
}

bool uncertain(std::string_view s) noexcept {
    return s.contains("\uFE0F") || s.contains("\u200D");
}

std::string_view first_row(std::string_view s, std::size_t cols) noexcept {
    const auto bytes = prefix_fitting(s, cols).first;
    return s.substr(0, bytes == 0 && !s.empty() ? cluster(s, 0).len : bytes);
}

std::string truncate(std::string_view s, std::size_t max) {
    if (width(s) <= max) {
        return std::string{s};
    }
    if (max == 0) {
        return {};
    }
    const auto [bytes, cols] = prefix_fitting(s, max - 1);
    std::string out{s.substr(0, bytes)};
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    out += "…";
    return out;
}

std::string truncate_path(std::string_view s, std::size_t max) {
    const auto path = s.rfind(' ') + 1; // 0 without a space
    const auto name = s.rfind('/');
    if (width(s) <= max || name == std::string_view::npos || name < path || name + 1 == s.size()) {
        return truncate(s, max);
    }
    const auto lead = std::string{s.substr(0, path)} + "…";
    for (auto at = s.find('/', path); at < name; at = s.find('/', at + 1)) {
        if (width(lead) + width(s.substr(at)) <= max) {
            return lead + std::string{s.substr(at)};
        }
    }
    // Its name does not fit either: its start does, unless that is only a few letters.
    return width(lead) + 8 <= max ? truncate(lead + std::string{s.substr(name)}, max)
                                  : truncate(s, max);
}

std::string fit(std::string_view s, std::size_t cols) {
    auto out = truncate(s, cols);
    out.append(cols - width(out), ' ');
    return out;
}

std::string fit_right(std::string_view s, std::size_t cols) {
    auto cut = truncate(s, cols);
    std::string out(cols - width(cut), ' ');
    out += cut;
    return out;
}

std::string repeat(std::string_view s, std::size_t n) {
    std::string out;
    out.reserve(s.size() * n);
    for (std::size_t k = 0; k < n; ++k) {
        out += s;
    }
    return out;
}

std::vector<std::string> wrap(std::string_view s, std::size_t cols) {
    std::vector<std::string> out;
    if (cols == 0) {
        return out;
    }
    std::string line;
    std::size_t line_cols = 0;
    const auto flush = [&] {
        out.push_back(std::move(line));
        line.clear();
        line_cols = 0;
    };
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && s[i] == ' ') {
            ++i;
        }
        std::size_t j = i;
        while (j < s.size() && s[j] != ' ') {
            ++j;
        }
        std::string_view word = s.substr(i, j - i);
        i = j;
        if (word.empty()) {
            break;
        }
        auto word_cols = width(word);
        if (line_cols > 0 && line_cols + 1 + word_cols > cols) {
            flush();
        }
        if (word_cols > cols) {
            if (line_cols > 0) {
                flush();
            }
            while (word_cols > cols) {
                const auto row = first_row(word, cols);
                out.emplace_back(row);
                word.remove_prefix(row.size());
                word_cols -= std::min(width(row), word_cols);
            }
        }
        if (word.empty()) {
            continue;
        }
        if (line_cols > 0) {
            line += ' ';
            ++line_cols;
        }
        line += word;
        line_cols += word_cols;
    }
    if (!line.empty() || out.empty()) {
        flush();
    }
    return out;
}

std::vector<std::string> wrap_line(std::string_view s, std::size_t cols, std::size_t indent) {
    std::vector<std::string> out(1);
    std::size_t used = 0; // columns of the open row
    for (std::size_t from = 0; from < s.size();) {
        // The spaces before a word go with it, unless it opens a row.
        const auto word = std::min(s.find_first_not_of(' ', from), s.size());
        if (word == s.size()) {
            break;
        }
        const auto end = std::min(s.find(' ', word), s.size());
        const auto gap = word - from;
        const auto wide = width(s.substr(word, end - word));
        if (from > 0 && used + gap + wide > cols) {
            out.emplace_back(indent, ' ');
            used = indent + wide;
        } else {
            out.back().append(gap, ' ');
            used += gap + wide;
        }
        out.back() += s.substr(word, end - word);
        from = end;
    }
    return out;
}

std::string soft_rows(std::span<const std::string> rows, std::size_t cols) {
    std::string out;
    std::size_t used = 0; // columns of the window's row the last one ends in
    bool sure = true;     // the terminal counts as many
    for (const auto& row : rows) {
        std::size_t lead = 0;
        if (!std::exchange(sure, !uncertain(row))) {
            out += '\n';
        } else if (&row != &rows.front()) {
            const auto left =
                cols - std::min(cols, used); // a wide character can be wider than cols
            lead = left == 0 && !strip_ansi(row).starts_with(' ') ? 1 : 0;
            out.append(left + lead, ' ');
        }
        out += row;
        used = lead + width(row);
        if (used > cols) { // the terminal wraps it, and cuts no wide character in two
            used = width(split_cols(std::string(lead, ' ') + row, cols).back());
        }
    }
    return out;
}

std::vector<std::string> split_cols(std::string_view s, std::size_t cols) {
    std::vector<std::string> rows(1);
    if (cols == 0) {
        rows.front() = s;
        return rows;
    }
    std::size_t used = 0;
    std::size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '\x1b') {
            const auto n = escape_len(s, i);
            rows.back() += s.substr(i, n);
            i += n;
            continue;
        }
        const auto one = cluster(s, i);
        if (used + one.cols > cols && used > 0) {
            rows.emplace_back();
            used = 0;
        }
        rows.back() += s.substr(i, one.len);
        used += one.cols;
        i += one.len;
    }
    return rows;
}

std::vector<std::string> styled_rows(std::string_view line, std::size_t cols) {
    auto rows = split_cols(line, cols);
    if (rows.size() == 1) {
        return rows;
    }
    std::string on; // what the rows so far left on
    for (auto& row : rows) {
        auto open = on;
        for (std::size_t i = row.find('\x1b'); i != std::string::npos; i = row.find('\x1b', i)) {
            const auto seq = std::string_view{row}.substr(i, escape_len(row, i));
            open = seq == kReset || seq == "\x1b[m" ? std::string{} : open + std::string{seq};
            i += seq.size();
        }
        row.insert(0, std::exchange(on, open));
        row += on.empty() ? "" : kReset;
    }
    return rows;
}

std::string_view tail_rows(std::string_view s, std::size_t rows, std::size_t cols) {
    constexpr std::size_t kMaxBytesPerColumn = 4;
    const auto cap = rows * cols * kMaxBytesPerColumn;
    std::size_t start = s.size() > cap ? s.size() - cap : 0;
    while (start < s.size() && (static_cast<unsigned char>(s[start]) & 0xC0U) == 0x80U) {
        ++start; // not into the middle of a character
    }
    auto tail = s.substr(start);
    std::size_t at = tail.size();
    for (std::size_t seen = 0; seen < rows; ++seen) {
        const auto nl = at == 0 ? std::string_view::npos : tail.rfind('\n', at - 1);
        if (nl == std::string_view::npos) {
            return tail;
        }
        at = nl;
    }
    return tail.substr(at + 1);
}

namespace {

// Bytes of the character starting at `s[i]` (UTF-8; a stray byte is one).
std::size_t char_len(std::string_view s, std::size_t i) noexcept {
    auto len = std::size_t{1};
    while (i + len < s.size() && (static_cast<unsigned char>(s[i + len]) & 0xC0U) == 0x80U) {
        ++len;
    }
    return len;
}

// One line of output as the terminal leaves it: a row of cells and a cursor. `\r` puts the cursor
// at the start, a character overwrites the cell under it (or is appended), an escape sequence goes
// with the next character and takes no cell, ESC[K drops the cells from the cursor on. Each byte
// is handled once.
std::string overprint_line(std::string_view line) {
    if (!line.contains('\r')) {
        return std::string{line};
    }
    std::vector<std::string> cells;
    std::string pending; // escapes waiting for the character they come before
    std::size_t cursor = 0;
    for (std::size_t i = 0; i < line.size();) {
        if (line[i] == '\r') {
            cursor = 0;
            ++i;
            continue;
        }
        const auto len = line[i] == '\x1b' ? escape_len(line, i) : char_len(line, i);
        const auto piece = line.substr(i, len);
        i += len;
        if (piece == "\x1b[K" || piece == "\x1b[0K") {
            cells.resize(std::min(cells.size(), cursor));
        } else if (piece.starts_with('\x1b')) {
            pending += piece;
        } else if (cursor < cells.size()) {
            cells[cursor++] = std::exchange(pending, {}) + std::string{piece};
        } else {
            cells.push_back(std::exchange(pending, {}) + std::string{piece});
            ++cursor;
        }
    }
    if (cursor < cells.size()) {
        cells[cursor].insert(0, pending);
    } else if (!pending.empty()) {
        cells.push_back(std::move(pending));
    }
    std::string out;
    for (const auto& cell : cells) {
        out += cell;
    }
    return out;
}

} // namespace

std::string overprinted(std::string_view s) {
    if (!s.contains('\r')) {
        return std::string{s};
    }
    std::string out;
    out.reserve(s.size());
    while (!s.empty()) {
        const auto nl = s.find('\n');
        auto line = s.substr(0, nl);
        while (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        out += overprint_line(line);
        if (nl == std::string_view::npos) {
            break;
        }
        out += '\n';
        s.remove_prefix(nl + 1);
    }
    return out;
}

std::vector<std::string_view> lines(std::string_view s) {
    std::vector<std::string_view> out;
    std::size_t start = 0;
    while (start < s.size()) {
        const auto nl = s.find('\n', start);
        if (nl == std::string_view::npos) {
            out.push_back(s.substr(start));
            break;
        }
        out.push_back(s.substr(start, nl - start));
        start = nl + 1;
    }
    return out;
}

std::string strip_ansi(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        const auto esc = simd::find_byte(s.substr(i), '\x1b');
        if (esc == simd::kNpos) {
            out.append(s.substr(i));
            break;
        }
        out.append(s.substr(i, esc));
        i += esc;
        i += escape_len(s, i);
    }
    return out;
}

namespace {

// `\x1b[…m` with nothing but numbers in it.
bool is_sgr(std::string_view seq) noexcept {
    return seq.size() >= 3 && seq[1] == '[' && seq.back() == 'm' &&
           seq.substr(2, seq.size() - 3).find_first_not_of("0123456789;:") ==
               std::string_view::npos;
}

std::string cleaned(std::string_view s, bool keep_sgr) {
    std::string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        const auto run = plain_run(s, i); // printable ASCII is copied as is, in bulk
        out.append(s.substr(i, run));
        i += run;
        if (i == s.size()) {
            break;
        }
        if (s[i] == '\x1b') {
            const auto seq = s.substr(i, escape_len(s, i));
            if (keep_sgr && is_sgr(seq)) {
                out += seq;
            }
            i += seq.size();
            continue;
        }
        const auto [cp, len] = decode(s, i);
        const bool control = (cp < 0x20 && cp != '\n') || (cp >= 0x7F && cp < 0xA0);
        if (cp == '\t') {
            out += "    ";
        } else if (control || reorders(cp) || (cp == 0xFFFD && len == 1)) {
            out += "\uFFFD";
        } else {
            out += s.substr(i, len);
        }
        i += len;
    }
    return out;
}

} // namespace

std::size_t open_escape(std::string_view s) noexcept {
    constexpr std::size_t kLongest = 4096; // one that never ends must not hold a stream back
    for (auto i = s.find('\x1b'); i != std::string_view::npos;) {
        const auto seq = s.substr(i, escape_len(s, i));
        if (i + seq.size() < s.size()) {
            i = s.find('\x1b', i + seq.size());
            continue;
        }
        const char kind = seq.size() > 1 ? seq[1] : '\0';
        const bool ended = kind == '['
                               ? seq.size() > 2 && seq.back() >= '\x40' && seq.back() != '\x7f'
                           : kind == ']' ? seq.back() == '\a' || seq.ends_with("\x1b\\")
                                         : seq.size() > 1 && !intermediate(seq.back());
        return ended || seq.size() > kLongest ? s.size() : i;
    }
    return s.size();
}

std::size_t find_reordering(std::string_view s) noexcept {
    auto at = s.find('\xE2'); // the first byte of each
    while (at != std::string_view::npos && !reorders(decode(s, at).cp)) {
        at = s.find('\xE2', at + 1);
    }
    return at;
}

std::string sanitize(std::string_view s) {
    return cleaned(s, false);
}

std::string printable(std::string_view s) {
    return cleaned(s, true);
}

} // namespace lol::ui::text
