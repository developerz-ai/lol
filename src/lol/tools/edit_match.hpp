#pragma once

// Pure text matching for the edit tool (16 § Data structures, research coding-agents § 2): the
// matching ladder, the miss hint and the file-convention helpers. No I/O; table-tested.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::tools {
class MappedFile;
} // namespace lol::tools

namespace lol::tools::edit {

// A byte range [begin, end) of the text that was searched. Always a literal slice of it.
struct Span {
    std::size_t begin = 0;
    std::size_t end = 0;
};

// The ladder, loosest last. A looser rung only runs when every stricter one found nothing.
enum class Rung : std::uint8_t {
    exact,       // byte for byte
    typographic, // curly quotes, dashes, NBSP folded to ASCII; characters nobody sees left out
    trailing_ws, // whole lines, trailing whitespace ignored
    whitespace,  // whole lines, indentation and inner whitespace runs ignored
};

[[nodiscard]] std::string_view to_string(Rung r) noexcept;

struct Match {
    Rung rung = Rung::exact;
    std::vector<Span> spans; // non-overlapping, in order; never empty
};

// Every non-overlapping occurrence of `old` in `text` on the strictest rung that finds one.
// nullopt: no rung matched. Fuzzy matches whose span is far larger than `old` are dropped
// (a loose comparison must never land on a region the model never saw whole).
[[nodiscard]] std::optional<Match> find(std::string_view text, std::string_view old);

// After a whitespace-rung match of `old` on `matched` (the file's lines, line for line): `new`
// indented as the file is, when one rule turns the indentation of every line of `old` into the
// file's: one run added (`old` written dedented) or removed, or tabs for so many spaces each, or
// back. `old` may start after the indentation of its first line. nullopt when there is no such rule
// (lines shifted by different amounts): the caller refuses rather than guess.
[[nodiscard]] std::optional<std::string>
reindent(std::string_view matched, std::string_view old, std::string_view replacement);

// After a whole-line match of `old` on `matched` with blanks ignored: `written` (`new`, line for
// line, indented as the file is) with the file's own bytes where the model changed nothing. That is
// every line of `new` that is a line of `old`, and in a changed one what stands before and after
// the change. nullopt: the change takes in blanks inside a line that the file has otherwise than
// `old`, and `new` repeats them. In a string they are data and nothing says which are meant, so the
// caller refuses.
[[nodiscard]] std::optional<std::string> keep_blanks(std::string_view matched,
                                                     std::string_view old,
                                                     std::string_view replacement,
                                                     std::string_view written);

// After a typographic-rung match of `old` on `matched`: `new` with the file's own bytes kept
// where `old` and `new` agree (its curly quotes, dashes and NBSPs, line by line before and after
// the change), so only what the model changed is written in its spelling.
[[nodiscard]] std::string
keep_typography(std::string_view matched, std::string_view old, std::string_view replacement);

// The model sent XML-escaped text (&lt; &gt; &amp; &quot; &apos; &#39; &#10;); nullopt when
// there is nothing to unescape.
[[nodiscard]] std::optional<std::string> xml_unescape(std::string_view s);

// Whether a line of `text` starts at `at`: where text that was shown with a line number has to.
[[nodiscard]] constexpr bool starts_line(std::string_view text, std::size_t at) noexcept {
    return at == 0 || text[at - 1] == '\n';
}

// `old` pasted with the line numbers it was shown with (read's `N: text`, grep's `N:text`, every
// line, counting up by one) and found without them, and `new` without the same numbers.
struct Unnumbered {
    Match match;
    std::string old;
    std::string replacement;
};

// For an `old` that is not in the text as it is: text that starts with a number of its own is never
// touched. nullopt: it carries no line numbers, or is not there without them either. An error: a
// line of `new` starts with what may be a line number or the text; it is named, not guessed at, and
// cut through no key of `known`.
[[nodiscard]] std::expected<std::optional<Unnumbered>, std::string>
find_unnumbered(std::string_view text,
                std::string_view old,
                std::string_view replacement,
                const config::Scrubber* known = nullptr);

// Why an edit missed, phrased as the next move: "already applied" when `new_text` is where `old`
// was meant to go (or nothing says where that is), else the numbered lines (at most 12) around
// what differs in the region `old` comes closest to, so the next `old` needs no read. `other`: a
// file that does hold `old`, named (empty: none is known). `known`: whose keys no line that is cut
// goes through (Services).
[[nodiscard]] std::string miss_hint(std::string_view text,
                                    std::string_view old,
                                    std::string_view new_text,
                                    std::string_view other = {},
                                    const config::Scrubber* known = nullptr);

// 1-based line number of a byte offset.
[[nodiscard]] std::size_t line_of(std::string_view text, std::size_t offset);

// "+a −b" line counts of replacing `removed` by `added`.
[[nodiscard]] std::size_t count_lines(std::string_view s) noexcept;

// The file's conventions, kept across an edit: BOM, dominant line ending.
struct Conventions {
    bool bom = false;
    bool crlf = false;
};

// The conventions alone, in one pass over the bytes and with no copy of them (Normalized also
// builds the LF text).
[[nodiscard]] Conventions conventions_of(std::string_view raw) noexcept;

// Splits raw file bytes into conventions + LF text, and remembers where each removed CR was, so
// unedited regions are copied back byte for byte.
class Normalized {
public:
    explicit Normalized(std::string_view raw);

    [[nodiscard]] const std::string& text() const noexcept { return text_; }

    [[nodiscard]] Conventions conventions() const noexcept { return conv_; }

    // Offset in the raw bytes of a text offset (a span's begin or end).
    [[nodiscard]] std::size_t raw_offset(std::size_t text_offset) const;

private:
    std::string text_;
    Conventions conv_;
    std::vector<std::size_t> cr_before_; // text offsets of '\n's that had a CR before them
};

// The replacement as the file spells line endings.
[[nodiscard]] std::string with_endings(std::string_view lf_text, bool crlf);

// "npm install" for package-lock.json, …; nullopt when the file is not a lockfile.
[[nodiscard]] std::optional<std::string_view> lockfile_command(const std::filesystem::path& p);

// Any component is `.git`: git executes what lives there (hooks, config); edit/write refuse.
[[nodiscard]] bool inside_git_dir(const std::filesystem::path& p);

// The refusal both edit and write give for a path inside .git/ or a lockfile; nullopt = writable.
[[nodiscard]] std::optional<std::string> refuse_path(const std::filesystem::path& p);
// The paths a write to `p` touches: `p`, plus where its symlinks lead when that differs. Every
// one must pass the ownership check (files_owned).
[[nodiscard]] std::vector<std::filesystem::path> write_targets(const std::filesystem::path& p);

// A model may write a mark of the scrubber (config::kRedacted, config::kHeaderNamed) where the file
// has a key: `read` shows one for a key over several lines, a history restored from lol.db for any,
// and for all that follows a private key's header. No text puts one in the place of a key: that is,
// has more of them than what it replaces, where a key is in that.
//
// The mark that `text` has more often than `replaced`; empty: none.
[[nodiscard]] std::string_view added_mark(std::string_view text, std::string_view replaced);
[[nodiscard]] std::expected<std::string_view, std::string> added_mark(std::string_view text,
                                                                      const MappedFile& replaced);
// What the scrubber takes out of a text or a file, in its order, the header of a private key that
// is only named, too. `known`: whose keys; null: the key shapes alone.
[[nodiscard]] std::vector<Span> keys_in(std::string_view text, const config::Scrubber* known);
[[nodiscard]] std::expected<std::vector<Span>, std::string> keys_in(const MappedFile& file,
                                                                    const config::Scrubber* known);
// Whether `replaced` has a part of one of them.
[[nodiscard]] bool touches(const std::vector<Span>& keys, Span replaced);

// Lines like `// ... rest of code` or `# ... existing code ...`: an omission the model left in
// place of real content. Returns the first such line (1-based), or 0.
[[nodiscard]] std::size_t omission_placeholder(std::string_view content);

// A run of >= 3 lines carrying the read tool's `N: ` prefix (pasted read output). 1-based line of
// the run's start, or 0.
[[nodiscard]] std::size_t pasted_read_prefix(std::string_view content);

// The first line of `content` (1-based) that is line N of `old` as read shows it, `N: text`; 0:
// none.
[[nodiscard]] std::size_t pasted_line_of(std::string_view content, std::string_view old);

} // namespace lol::tools::edit
