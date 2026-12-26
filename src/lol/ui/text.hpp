#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Terminal text geometry: how many columns a UTF-8 string takes, and how to cut it to fit.
// Every width in the UI goes through here, so a CJK goal or an emoji never breaks a row.
namespace lol::ui::text {

// `cp` at the end of `out`, as UTF-8.
void append(std::string& out, char32_t cp);

// Columns one code point takes: 0 (combining, zero-width), 1, or 2 (East Asian wide, emoji).
[[nodiscard]] int codepoint_width(char32_t cp) noexcept;

// Columns of `s`, skipping ANSI escape sequences (CSI and OSC). Invalid UTF-8 bytes count 1. `⚠️`
// and `👩‍💻` take 2, as in most terminals of today.
[[nodiscard]] std::size_t width(std::string_view s) noexcept;

// Whether `s` has a character that terminals do not agree on how wide it is.
[[nodiscard]] bool uncertain(std::string_view s) noexcept;

// Whether every terminal gives this one character the columns that `width` does: not a sign that is
// wide only since a late Unicode (`☰`) or in some fonts (`㉏`), nor a letter with marks on it.
[[nodiscard]] bool same_everywhere(std::string_view glyph) noexcept;

// `s` cut to at most `max` columns; a cut ends in `…`. Plain text only (no escapes).
[[nodiscard]] std::string truncate(std::string_view s, std::size_t max);

// The same for an action that may end in a path (`edit src/a/b.cpp`): the path loses its first
// directories (`edit …/b.cpp`), as its name says the most.
[[nodiscard]] std::string truncate_path(std::string_view s, std::size_t max);

// `s` padded with spaces to exactly `cols` columns (truncated first when wider).
[[nodiscard]] std::string fit(std::string_view s, std::size_t cols);

// `s` right-aligned in `cols` columns (truncated first when wider).
[[nodiscard]] std::string fit_right(std::string_view s, std::size_t cols);

// `n` copies of `s` (for rules and bars made of multi-byte glyphs).
[[nodiscard]] std::string repeat(std::string_view s, std::size_t n);

// What of `s`, plain text, fills one row of `cols` columns: at least one character, however wide.
// Reads no further than that row, so cutting a long word into rows costs its length once.
[[nodiscard]] std::string_view first_row(std::string_view s, std::size_t cols) noexcept;

// Greedy word wrap of plain text to `cols` columns; a word longer than a line is split.
[[nodiscard]] std::vector<std::string> wrap(std::string_view s, std::size_t cols);

// One line of prose (escapes allowed) broken at its spaces into rows of at most `cols` columns,
// the rows after the first `indent` spaces in. A word wider than a row stays whole, for the
// terminal to wrap, so a copied URL is all of it.
[[nodiscard]] std::vector<std::string>
wrap_line(std::string_view s, std::size_t cols, std::size_t indent);

// Rows of one sentence (escapes allowed, each at most `cols` - 1 columns) as one line: each but the
// last is filled with blanks up to the window's edge, where the terminal goes on in the next row by
// itself. So a copy has the sentence without lol's breaks. Any two rows have a blank between them,
// also when a word longer than a row ends in the last column. After an `uncertain` row, whose edge
// is not known, a line break stands: a blank too few would tear the next word.
[[nodiscard]] std::string soft_rows(std::span<const std::string> rows, std::size_t cols);

// Hard-splits a line (escapes allowed) into rows of at most `cols` columns, the way the terminal
// would wrap it; escape sequences stay with the text that follows them.
[[nodiscard]] std::vector<std::string> split_cols(std::string_view s, std::size_t cols);

// The same rows, each to be drawn alone: it turns on the attributes (SGR) that the one before it
// left on, and off what it leaves on itself.
[[nodiscard]] std::vector<std::string> styled_rows(std::string_view line, std::size_t cols);

// Command output as a terminal shows it: a carriage return goes back to the start of the line and
// what follows overwrites, character by character; what it did not reach stays, unless ESC[K
// erased it (a progress bar's final state). A CR right before the newline (CRLF) leaves the line
// whole.
[[nodiscard]] std::string overprinted(std::string_view s);

// `row` without the blanks it ends in, those under a colour too: a copy would have them.
[[nodiscard]] std::string without_end_blanks(std::string_view row);

// Splits on '\n'; a trailing newline does not add an empty last line.
[[nodiscard]] std::vector<std::string_view> lines(std::string_view s);

// Text from a model, a tool or a file made safe to print: escape sequences dropped, a tab expanded
// to four spaces (so measured width is drawn width), other control characters (except newline) and
// C1 controls replaced with U+FFFD, so nothing it says can move the cursor, retitle the window or
// rewrite the screen. The same for the invisible characters that reorder text (U+202A..202E,
// U+2066..2069), so a command or a diff reads as it is; right-to-left letters and marks stay.
[[nodiscard]] std::string sanitize(std::string_view s);

// Where the first of those invisible characters is, 3 bytes long; npos without one.
[[nodiscard]] std::size_t find_reordering(std::string_view s) noexcept;

// `s` with colours and other text attributes (SGR) kept and everything else sanitize() stops
// stopped: for lines lol styled itself.
[[nodiscard]] std::string printable(std::string_view s);

// Where an escape sequence starts that `s`, a chunk of a stream, ends in the middle of; else its
// size.
[[nodiscard]] std::size_t open_escape(std::string_view s) noexcept;

// Drops ANSI escape sequences (CSI and OSC) from `s`.
[[nodiscard]] std::string strip_ansi(std::string_view s);

} // namespace lol::ui::text
