#pragma once

#include "lol/ui/highlight.hpp"
#include "lol/ui/style.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Assistant text → terminal lines: md4c parses, this renders ANSI (10-ui § Scrollback).
// Streaming: what is complete is rendered once, a block, an item of a top-level list or a line of a
// top-level code block at a time; what is open is rendered for a look at it, as if it ended there.
namespace lol::ui {

// A whole markdown document rendered to lines for a terminal of `width` columns, made to be copied
// from it: a sentence is one line, broken between words by filling its rows with blanks
// (text::soft_rows), but for the rows of a quote and a table, which are lines. A line of code and a
// word wider than the window stay whole, for the terminal to wrap. Code stands at the margin.
// Top-level blocks, and code anywhere but in a quote, are set off by a blank line.
[[nodiscard]] std::vector<std::string>
render_markdown(std::string_view markdown, std::size_t width, const Style& style);

// Words of lol's own, with names in them, as markdown that shows them letter by letter: what it
// would take for a mark (`__init__.py`, `src/*.ts`) stands in a code span, and what stands in one
// already stays. For a line that goes where the model's text goes: the screen, a page, GitHub.
[[nodiscard]] std::string literal(std::string_view text);

// Finds where finished top-level blocks end in growing markdown, scanning each line once.
// A block ends at a top-level code fence, opening or closing, after a top-level ATX heading, or at
// a blank line once the next line shows the block cannot go on: it is not indented and does not
// start another list item. An item of a top-level list ends where the next one starts.
class BlockScanner {
public:
    // Scans the complete lines added since the last call; `markdown` only ever grows at the end.
    void scan(std::string_view markdown) noexcept;

    // Bytes at the front that form complete blocks; 0 when none is complete yet.
    [[nodiscard]] std::size_t done() const noexcept { return done_; }

    // The text goes on at done() with the next item of the list that ends there.
    [[nodiscard]] bool between_items() const noexcept { return between_items_; }

    // The last block is an open code fence at column 0: its line starts at done().
    [[nodiscard]] bool in_code() const noexcept { return fence_ && fence_top_; }

    // The caller removed the first `n` (≤ done()) bytes.
    void drop(std::size_t n) noexcept;

private:
    // The open item of a top-level list, as long as the lines leave no doubt.
    struct Item {
        char kind = 0;        // of the list's marks
        std::size_t text = 0; // a line indented less is not in it
    };

    void read_line(std::string_view line, std::size_t start) noexcept;
    void ends(std::size_t at, bool between_items = false) noexcept;

    std::size_t pos_ = 0;                               // start of the first unscanned line
    std::size_t searched_ = 0;                          // bytes already searched for a newline
    std::size_t done_ = 0;                              // end of the last complete block
    std::optional<std::size_t> blank_end_;              // after a run of blank lines: where it ends
    std::optional<std::pair<char, std::size_t>> fence_; // an open fence: its char and length
    bool fence_top_ = false;                            // ... opened at column 0
    std::size_t fence_indent_ = 0;                      // ... in an item: its lines' indent
    bool list_ = false;                                 // the open block holds a list
    std::optional<Item> item_;
    bool between_items_ = false;
};

// Bytes at the front of `markdown` that form complete blocks (see BlockScanner).
[[nodiscard]] std::size_t complete_prefix(std::string_view markdown) noexcept;

// Where a text stopped in the middle of a list.
struct ListEnd {
    unsigned number = 1; // of the next item
    bool blank = false;  // a blank row comes before that
};

class MarkdownStream {
public:
    MarkdownStream(std::size_t width, Style style) noexcept;

    // Appends a text delta; returns the lines of every block and list item, and of the open code
    // block, that it completed (often none).
    [[nodiscard]] std::vector<std::string> feed(std::string_view delta);

    // The lines of what is open, as finish() would render them now but for marks that wait for
    // their end: what a live preview shows, and what then stands in its place, are the same. Costs
    // no more than a few KB of text do: for each frame, not for each delta.
    [[nodiscard]] std::vector<std::string> preview() const;

    // Renders what is still open and resets for the next message.
    [[nodiscard]] std::vector<std::string> finish();

    void set_width(std::size_t width) noexcept { width_ = width; }

private:
    [[nodiscard]] std::vector<std::string> render(std::string_view markdown, bool list_goes_on);
    // Takes the complete lines of the open code block out of the buffer, up to its closing fence.
    void feed_code(std::vector<std::string>& out);

    std::string buffer_;
    BlockScanner scanner_;
    // An open top-level code block: its fence and what colours its lines.
    std::optional<std::pair<std::pair<char, std::size_t>, Highlighter>> code_;
    bool code_shown_ = false;  // a line of it is out
    std::size_t searched_ = 0; // bytes of its open line already searched for a newline
    std::size_t width_;
    Style style_;
    bool emitted_ = false;
    std::optional<ListEnd> list_; // the open block goes on a list
};

} // namespace lol::ui
