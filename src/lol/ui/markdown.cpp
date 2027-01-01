#include "lol/ui/markdown.hpp"

#include "lol/simd/utf8.hpp"
#include "lol/ui/highlight.hpp"
#include "lol/ui/text.hpp"

#include <md4c.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <optional>
#include <utility>

namespace lol::ui {

namespace {

constexpr std::size_t kColumnMin = 8;   // a table's column narrower than this reads as a stripe
constexpr std::size_t kColumnWord = 24; // a word up to this keeps its column wide enough for it

// A run of text with the SGR that was active for it.
struct Piece {
    std::string text;
    std::string sgr;   // concatenated "on" codes; empty = plain
    bool code = false; // inline code: text to copy, so its blanks count
};

// A container's line prefix: the first line it contributes uses `first`, later lines `cont`.
struct Container {
    std::string first;
    std::string cont;
    bool quote = false;
    bool first_pending = true;
};

struct ListState {
    bool ordered = false;
    unsigned next = 1;
};

struct Cell {
    std::vector<Piece> pieces;
    std::size_t cols = 0; // on one line
    std::size_t word = 0; // its longest word
    std::size_t part = 0; // the longest part of one that nothing breaks
    MD_ALIGN align = MD_ALIGN_DEFAULT;
};

// One row of wrapped text.
struct Line {
    std::string text;
    std::size_t cols = 0;
    bool goes_on = false; // in the next one: the break between them is not the text's own
};

enum class Leaf : std::uint8_t {
    none,
    paragraph,
    heading,
    code,
    cell,
};

std::string decode_entity(std::string_view e) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 10> kNamed{{
        {"&amp;", "&"},
        {"&lt;", "<"},
        {"&gt;", ">"},
        {"&quot;", "\""},
        {"&apos;", "'"},
        {"&nbsp;", " "},
        {"&mdash;", "—"},
        {"&ndash;", "–"},
        {"&hellip;", "…"},
        {"&copy;", "©"},
    }};
    for (const auto& [name, value] : kNamed) {
        if (e == name) {
            return std::string{value};
        }
    }
    if (e.size() > 3 && e[1] == '#') {
        const bool hex = e[2] == 'x' || e[2] == 'X';
        const auto digits = e.substr(hex ? 3 : 2, e.size() - (hex ? 4 : 3));
        std::uint32_t cp = 0;
        const auto [ptr, ec] =
            std::from_chars(digits.data(), digits.data() + digits.size(), cp, hex ? 16 : 10);
        if (ec == std::errc{} && ptr == digits.data() + digits.size() && cp > 0 && cp < 0x110000) {
            std::string out;
            text::append(out, cp);
            return out;
        }
    }
    return std::string{e};
}

std::string paint(std::string_view sgr, std::string_view s) {
    if (sgr.empty() || s.empty()) {
        return std::string{s};
    }
    return std::string{sgr} + std::string{s} + "\x1b[0m";
}

// One line being filled, a word at a time: neighbours of one style share its codes, the space
// between them too.
class LineBuilder {
public:
    [[nodiscard]] std::size_t cols() const { return cols_; }

    void add(const std::string& sgr, std::string_view plain) {
        if (plain.empty()) {
            return;
        }
        if (runs_.empty() || runs_.back().sgr != sgr) {
            runs_.push_back({std::string{}, sgr});
        }
        runs_.back().text += plain;
        cols_ += text::width(plain);
    }

    void add_spaces(std::size_t n, const std::string& next_sgr) {
        add(!runs_.empty() && runs_.back().sgr == next_sgr ? next_sgr : std::string{},
            std::string(n, ' '));
    }

    Line take() {
        Line out{.text = {}, .cols = std::exchange(cols_, 0), .goes_on = true};
        for (const auto& run : runs_) {
            out.text += paint(run.sgr, run.text);
        }
        runs_.clear();
        return out;
    }

private:
    std::vector<Piece> runs_;
    std::size_t cols_ = 0;
};

// A word too long for its cell breaks after a `/`, or a `-` inside it: not in `--sort`.
bool breaks_after(std::string_view s, std::size_t at) {
    return s[at] == '/' || (s[at] == '-' && at > 0 && s[at - 1] != '-' && s[at - 1] != ' ');
}

// The columns of the longest stretch of `s` that a cell cannot break: not at a blank, after a `/`
// or a `-`, or at a character of two columns.
std::size_t longest_part(std::string_view s) {
    std::size_t longest = 0;
    std::size_t open = 0;
    for (std::size_t at = 0; at < s.size();) {
        const auto one = text::first_row(s.substr(at), 1);
        const auto cols = text::width(one);
        open = one == " " || cols > 1 ? 0 : open + cols;
        longest = std::max(longest, open);
        if (breaks_after(s, at)) {
            open = 0;
        }
        at += one.size();
    }
    return longest;
}

// Greedy word wrap over styled pieces; `\n` pieces are line breaks. A word wider than `cols` is cut
// there when `cut` (a table's cell), else it has a line of its own, for the terminal to wrap: a URL
// that lol cut in two cannot be clicked or copied. Text of several lines keeps the columns the
// model lined up: runs of spaces stay, and a line that opens with a label (`Changed:  a.cpp, …`)
// goes on under its text. Inside code only a single blank between two words can end a row; any
// other is part of its word.
class Wrapper {
public:
    Wrapper(std::size_t cols, bool cut) : cols_(cols), cut_(cut) {}

    std::vector<Line> wrap(const std::vector<Piece>& pieces) {
        lines_ = std::ranges::contains(pieces, "\n", &Piece::text);
        for (const auto& p : pieces) {
            if (p.text == "\n") {
                end_word();
                if (std::exchange(ended_, false)) {
                    line_.take(); // only the indent of a row that nothing came to
                } else {
                    end_row(0);
                }
                out_.back().goes_on = false;
                spaces_ = hang_ = 0;
                label_ = false;
                continue;
            }
            for (std::size_t i = 0; i < p.text.size();) {
                const bool space = p.text[i] == ' ';
                const auto end = std::min(
                    space ? p.text.find_first_not_of(' ', i) : p.text.find(' ', i), p.text.size());
                const bool literal = p.code && (end - i > 1 || i == 0 || end == p.text.size());
                if (space && !literal) {
                    end_word();
                    spaces_ += end - i;
                } else {
                    word_.push_back({p.text.substr(i, end - i), p.sgr});
                    word_cols_ += text::width(word_.back().text);
                }
                i = end;
            }
        }
        end_word();
        if (!fresh_) {
            end_row(0);
        }
        if (!out_.empty()) {
            out_.back().goes_on = false;
        }
        return std::move(out_);
    }

private:
    static constexpr std::size_t kLabelMax = 16;

    void end_row(std::size_t indent) {
        out_.push_back(line_.take());
        line_.add({}, std::string(indent, ' '));
        fresh_ = true;
    }

    void end_word() {
        if (word_.empty()) {
            return;
        }
        const auto gap = fresh_ ? 0 : lines_ ? spaces_ : std::min(spaces_, 1UZ);
        const auto at = line_.cols() + gap;
        if (label_ && at <= kLabelMax && at < cols_ / 2) {
            hang_ = at;
        }
        const bool too_wide = hang_ + word_cols_ > cols_;
        const bool alone = too_wide && !cut_;
        if (!fresh_ && (too_wide || at + word_cols_ > cols_)) {
            end_row(alone ? 0 : hang_);
        } else {
            line_.add_spaces(gap, word_.front().sgr);
        }
        if (too_wide && cut_) {
            cut_word();
        } else {
            for (const auto& part : word_) {
                line_.add(part.sgr, part.text);
            }
        }
        fresh_ = false;
        label_ = lines_ && hang_ == 0 && word_.back().text.ends_with(':');
        if (alone) {
            end_row(hang_);
        }
        ended_ = alone;
        word_.clear();
        word_cols_ = spaces_ = 0;
    }

    void cut_word() {
        for (const auto& part : word_) {
            for (std::string_view rest = part.text; !rest.empty();) {
                if (line_.cols() >= cols_) {
                    end_row(0);
                }
                const auto first = text::first_row(rest, cols_ - line_.cols());
                if (line_.cols() > 0 && text::width(first) > cols_ - line_.cols()) {
                    end_row(0); // a wide character that does not fit the row's last column
                    continue;
                }
                auto n = first.size();
                const bool goes_on = n < rest.size();
                // Between its parts, when the next one then has room.
                auto at = first.size();
                while (at > 0 && !breaks_after(first, at - 1)) {
                    --at;
                }
                const auto after =
                    text::first_row(rest.substr(at), cols_); // no further: a row's cost
                bool fits = at + after.size() == rest.size();
                for (auto k = at; !fits && k < at + after.size(); ++k) {
                    fits = breaks_after(rest, k);
                }
                if (goes_on && at > 0 && fits) {
                    n = at;
                }
                line_.add(part.sgr, rest.substr(0, n));
                rest.remove_prefix(n);
                if (goes_on) {
                    end_row(0);
                }
            }
        }
    }

    std::size_t cols_;
    bool cut_;
    std::vector<Line> out_;
    LineBuilder line_;
    std::vector<Piece> word_;
    std::size_t word_cols_ = 0;
    std::size_t spaces_ = 0; // before the word
    std::size_t hang_ = 0;   // where the rows after the first begin
    bool lines_ = false;     // the text has several
    bool label_ = false;     // the last word ended one
    bool fresh_ = true;      // no word on the open row yet
    bool ended_ = false;     // a word with a line of its own just closed it
};

std::vector<Line> wrapped(const std::vector<Piece>& pieces, std::size_t cols, bool cut) {
    return Wrapper{cols, cut}.wrap(pieces);
}

std::string_view attr(const MD_ATTRIBUTE& a) {
    return a.text == nullptr ? std::string_view{} : std::string_view{a.text, a.size};
}

class Renderer {
public:
    // `above`: something stands over the text. `list`: it begins with the next item of that one.
    Renderer(std::size_t width, const Style& style, bool above, const std::optional<ListEnd>& list)
        : width_(width), style_(style), above_(above), goes_on_(list) {
        if (list) {
            number_ = list->number;
            blank_pending_ = list->blank;
        }
    }

    std::vector<std::string> take() { return std::move(out_); }

    // Where its last list stops.
    [[nodiscard]] ListEnd list_end() const {
        return {.number = next_number_, .blank = blank_pending_};
    }

    int enter_block(MD_BLOCKTYPE type, void* detail) {
        switch (type) {
        case MD_BLOCK_DOC:
            break;
        case MD_BLOCK_QUOTE:
            flush_leaf();
            begin_block();
            containers_.push_back({.first = style_.paint(Tone::dim, "│ "),
                                   .cont = style_.paint(Tone::dim, "│ "),
                                   .quote = true});
            break;
        case MD_BLOCK_UL:
            flush_leaf();
            begin_block();
            lists_.push_back({});
            break;
        case MD_BLOCK_OL: {
            flush_leaf();
            const auto start = goes_on_ ? number_ : static_cast<MD_BLOCK_OL_DETAIL*>(detail)->start;
            begin_block();
            lists_.push_back({.ordered = true, .next = start});
            break;
        }
        case MD_BLOCK_LI: {
            flush_leaf();
            const auto* li = static_cast<MD_BLOCK_LI_DETAIL*>(detail);
            std::string marker;
            if (li->is_task != 0) {
                marker = (li->task_mark == 'x' || li->task_mark == 'X')
                             ? style_.paint(Tone::green, "✓") + " "
                             : style_.paint(Tone::dim, "○") + " ";
            } else if (!lists_.empty() && lists_.back().ordered) {
                marker = std::format("{}. ", lists_.back().next++);
            } else {
                marker = style_.paint(Tone::dim, "•") + " ";
            }
            const auto cols = text::width(marker);
            containers_.push_back({.first = std::move(marker), .cont = std::string(cols, ' ')});
            break;
        }
        case MD_BLOCK_HR:
            flush_leaf();
            begin_block();
            emit(style_.paint(Tone::dim, text::repeat("─", std::min<std::size_t>(room(), 40))));
            break;
        case MD_BLOCK_H:
            flush_leaf();
            begin_block();
            leaf_ = Leaf::heading;
            push_tone(Tone::bold);
            if (static_cast<MD_BLOCK_H_DETAIL*>(detail)->level == 1) {
                push_tone(Tone::underline);
            }
            break;
        case MD_BLOCK_CODE:
            flush_leaf();
            begin_block();
            leaf_ = Leaf::code;
            info_ = text::sanitize(attr(static_cast<MD_BLOCK_CODE_DETAIL*>(detail)->info));
            break;
        case MD_BLOCK_P:
            flush_leaf();
            begin_block();
            leaf_ = Leaf::paragraph;
            break;
        case MD_BLOCK_TABLE:
            flush_leaf();
            begin_block();
            table_.clear();
            header_rows_ = 0;
            break;
        case MD_BLOCK_THEAD:
            in_head_ = true;
            break;
        case MD_BLOCK_TBODY:
            break;
        case MD_BLOCK_TR:
            table_.emplace_back();
            if (in_head_) {
                ++header_rows_;
            }
            break;
        case MD_BLOCK_TH:
        case MD_BLOCK_TD:
            leaf_ = Leaf::cell;
            cell_align_ = static_cast<MD_BLOCK_TD_DETAIL*>(detail)->align;
            if (type == MD_BLOCK_TH) {
                push_tone(Tone::bold);
            }
            break;
        // HTML blocks are off, and so are these extensions.
        case MD_BLOCK_HTML:
        case MD_BLOCK_FOOTNOTE_DEF_SECTION:
        case MD_BLOCK_FOOTNOTE_DEF:
        case MD_BLOCK_ADMONITION:
        case MD_BLOCK_BLANK:
            break;
        }
        return 0;
    }

    int leave_block(MD_BLOCKTYPE type) {
        switch (type) {
        case MD_BLOCK_DOC:
            flush_leaf();
            break;
        case MD_BLOCK_QUOTE:
            flush_leaf();
            containers_.pop_back();
            break;
        case MD_BLOCK_UL:
        case MD_BLOCK_OL:
            flush_leaf();
            next_number_ = lists_.back().next;
            lists_.pop_back();
            break;
        case MD_BLOCK_LI:
            flush_leaf();
            containers_.pop_back();
            break;
        case MD_BLOCK_HR:
            break;
        case MD_BLOCK_H:
            flush_leaf();
            tones_.clear();
            break;
        case MD_BLOCK_CODE:
        case MD_BLOCK_P:
            flush_leaf();
            break;
        case MD_BLOCK_TABLE:
            render_table();
            break;
        case MD_BLOCK_THEAD:
            in_head_ = false;
            break;
        case MD_BLOCK_TBODY:
        case MD_BLOCK_TR:
            break;
        case MD_BLOCK_TH:
        case MD_BLOCK_TD: {
            if (!table_.empty()) {
                Cell cell{.pieces = std::move(pieces_), .align = cell_align_};
                for (const auto& line : wrapped(cell.pieces, 1, false)) {
                    cell.word = std::max(cell.word, line.cols); // a line a word
                }
                std::string whole; // a word can change its style on the way: `foo**bar**`
                for (const auto& p : cell.pieces) {
                    cell.cols += text::width(p.text);
                    whole += p.text;
                }
                cell.part = longest_part(whole);
                table_.back().push_back(std::move(cell));
            }
            pieces_.clear();
            if (type == MD_BLOCK_TH) {
                pop_tone();
            }
            leaf_ = Leaf::none;
            break;
        }
        case MD_BLOCK_HTML:
        case MD_BLOCK_FOOTNOTE_DEF_SECTION:
        case MD_BLOCK_FOOTNOTE_DEF:
        case MD_BLOCK_ADMONITION:
        case MD_BLOCK_BLANK:
            break;
        }
        return 0;
    }

    int enter_span(MD_SPANTYPE type, void* detail) {
        switch (type) {
        case MD_SPAN_EM:
            push_tone(Tone::italic);
            break;
        case MD_SPAN_STRONG:
            push_tone(Tone::bold);
            break;
        case MD_SPAN_CODE:
            push_tone(Tone::cyan);
            break;
        case MD_SPAN_DEL:
            push_tone(Tone::strike);
            break;
        case MD_SPAN_U:
            push_tone(Tone::underline);
            break;
        case MD_SPAN_A:
            links_.emplace_back(text::sanitize(attr(static_cast<MD_SPAN_A_DETAIL*>(detail)->href)),
                                "");
            push_tone(Tone::underline);
            break;
        case MD_SPAN_IMG:
            add_text("[image: ");
            push_tone(Tone::dim);
            break;
        case MD_SPAN_LATEXMATH:
        case MD_SPAN_LATEXMATH_DISPLAY:
        case MD_SPAN_WIKILINK:
        case MD_SPAN_INS: // extensions lol does not turn on: their text shows plain
        case MD_SPAN_SPOILER:
        case MD_SPAN_SUPERSCRIPT:
        case MD_SPAN_SUBSCRIPT:
        case MD_SPAN_FOOTNOTE_REF:
        case MD_SPAN_MARK:
            break;
        }
        return 0;
    }

    int leave_span(MD_SPANTYPE type, void* /*detail*/) {
        switch (type) {
        case MD_SPAN_EM:
        case MD_SPAN_STRONG:
        case MD_SPAN_CODE:
        case MD_SPAN_DEL:
        case MD_SPAN_U:
            pop_tone();
            break;
        case MD_SPAN_A: {
            pop_tone();
            auto [href, label] = std::move(links_.back());
            links_.pop_back();
            // An autolink's text is its URL: say it once.
            if (!href.empty() && href != label && "mailto:" + label != href) {
                pieces_.push_back({" (" + href + ")", std::string{style_.on(Tone::dim)}});
            }
            break;
        }
        case MD_SPAN_IMG:
            pop_tone();
            add_text("]");
            break;
        case MD_SPAN_LATEXMATH:
        case MD_SPAN_LATEXMATH_DISPLAY:
        case MD_SPAN_WIKILINK:
        case MD_SPAN_INS: // extensions lol does not turn on: their text shows plain
        case MD_SPAN_SPOILER:
        case MD_SPAN_SUPERSCRIPT:
        case MD_SPAN_SUBSCRIPT:
        case MD_SPAN_FOOTNOTE_REF:
        case MD_SPAN_MARK:
            break;
        }
        return 0;
    }

    int text(MD_TEXTTYPE type, std::string_view raw) {
        const auto clean = text::sanitize(raw); // model text never drives the terminal
        const std::string_view s = clean;
        if (leaf_ == Leaf::none) {
            leaf_ = Leaf::paragraph; // tight list items carry text without a paragraph block
        }
        switch (type) {
        case MD_TEXT_NORMAL:
        case MD_TEXT_CODE:
        case MD_TEXT_LATEXMATH:
        case MD_TEXT_HTML:
            if (leaf_ == Leaf::code) {
                raw_ += s;
            } else {
                add_text(s, type == MD_TEXT_CODE);
            }
            break;
        case MD_TEXT_ENTITY:
            add_text(text::sanitize(decode_entity(s))); // `&#27;` must not become an ESC
            break;
        case MD_TEXT_NULLCHAR:
            add_text("�");
            break;
        case MD_TEXT_BR:
        case MD_TEXT_SOFTBR: // the line as the model broke it: `Changed: …` under `Cause: …`
            pieces_.push_back({"\n", {}});
            break;
        }
        return 0;
    }

private:
    // Columns left for text after the container prefixes.
    [[nodiscard]] std::size_t room() const {
        std::size_t used = 0;
        for (const auto& c : containers_) {
            used += text::width(c.cont);
        }
        return width_ > used + 10 ? width_ - used : 10;
    }

    // A copy of a quote's rows has the bar of each: they are lines, no filled rows of one.
    [[nodiscard]] bool quoted() const {
        return std::ranges::any_of(containers_, &Container::quote);
    }

    // What text wraps at, `indent` columns in: rows of one line leave the last column blank.
    [[nodiscard]] std::size_t text_room(std::size_t indent = 0) const {
        return room() - indent - (quoted() ? 0 : 1);
    }

    void push_tone(Tone t) { tones_.push_back(t); }

    void pop_tone() {
        if (!tones_.empty()) {
            tones_.pop_back();
        }
    }

    [[nodiscard]] std::string current_sgr() const {
        std::string sgr;
        for (const auto t : tones_) {
            sgr += style_.on(t);
        }
        return sgr;
    }

    void add_text(std::string_view s, bool code = false) {
        if (!links_.empty()) {
            links_.back().second += s;
        }
        auto sgr = current_sgr();
        if (!pieces_.empty() && pieces_.back().sgr == sgr && pieces_.back().code == code &&
            pieces_.back().text != "\n") {
            pieces_.back().text += s;
        } else {
            pieces_.push_back({std::string{s}, std::move(sgr), code});
        }
    }

    // Top-level blocks are separated by one blank line; one without a line has none.
    void begin_block() {
        if (containers_.empty() && lists_.empty() && !std::exchange(goes_on_, false)) {
            blank_pending_ = above_ || !out_.empty();
        }
    }

    // Wrapped text, `indent` columns in.
    void emit_all(const std::vector<Line>& lines, std::size_t indent = 0) {
        std::vector<std::string> rows; // of the open line
        for (const auto& line : lines) {
            rows.push_back(prefixed(std::string(line.text.empty() ? 0 : indent, ' ') + line.text));
            if (!line.goes_on || quoted()) {
                push(text::soft_rows(rows, width_));
                rows.clear();
            }
        }
    }

    void emit(const std::string& line) { push(prefixed(line)); }

    // Code at the margin, whatever holds it: what stands before a line is copied with it. The
    // blank rows around it tell it from the text of a list, as the ones between blocks do.
    void emit_code() {
        Highlighter highlighter{info_, style_};
        const auto lines = text::lines(raw_);
        const bool bare = !lines.empty() && !containers_.empty() && !quoted();
        if (bare) {
            if (std::ranges::any_of(containers_, &Container::first_pending)) {
                emit({}); // the item's mark, on a row of its own
            }
            blank_pending_ = true;
        }
        for (const auto line : lines) {
            auto row = highlighter.line(line);
            push(bare ? std::move(row) : prefixed(row));
        }
        blank_pending_ = blank_pending_ || bare;
    }

    // `line` behind what the containers put before it.
    std::string prefixed(const std::string& line) {
        std::string prefix;
        for (auto& c : containers_) {
            prefix += c.first_pending ? c.first : c.cont;
            c.first_pending = false;
        }
        return line.empty() ? text::without_end_blanks(prefix) : prefix + line;
    }

    void push(std::string line) {
        if (std::exchange(blank_pending_, false)) {
            out_.emplace_back();
        }
        out_.push_back(std::move(line));
    }

    void flush_leaf() {
        switch (leaf_) {
        case Leaf::none:
        case Leaf::cell:
            return;
        case Leaf::code:
            emit_code();
            raw_.clear();
            break;
        case Leaf::paragraph:
        case Leaf::heading:
            emit_all(wrapped(pieces_, text_room(), false));
            break;
        }
        pieces_.clear();
        leaf_ = Leaf::none;
    }

    // How wide each column gets in `room` columns: what it needs when that fits. Else the narrow
    // ones keep what they need, a column of long words, of up to `longest`, keeps those whole, and
    // the rest share. Empty: some column would have no readable width, or cut a word that is no
    // longer than `kColumnWord` in the middle.
    [[nodiscard]] std::vector<std::size_t> column_widths(std::size_t cols,
                                                         std::size_t longest) const {
        std::vector<std::size_t> need;
        std::vector<std::size_t> least;
        std::vector<std::size_t> parts;
        for (const auto& row : table_) {
            need.resize(std::max(need.size(), row.size()), 1);
            least.resize(need.size(), 1);
            parts.resize(need.size(), 1);
            for (std::size_t c = 0; c < row.size(); ++c) {
                need[c] = std::max(need[c], row[c].cols);
                least[c] = std::max(least[c], std::min(row[c].word, longest));
                parts[c] = std::max(parts[c], std::min(row[c].part, kColumnWord));
            }
        }
        std::vector<std::size_t> widths(need.size());
        const auto rules = need.empty() ? 0 : 3 * (need.size() - 1); // ` │ `
        auto left = cols - std::min(cols, rules);
        auto open = need.size(); // columns without a width yet
        const auto settle = [&](const std::vector<std::size_t>& want, auto fits) {
            for (std::size_t c = 0; c < need.size(); ++c) {
                if (widths[c] == 0 && want[c] <= left && fits(want[c], left / open)) {
                    widths[c] = want[c];
                    left -= want[c];
                    --open;
                    return true;
                }
            }
            return false;
        };
        while (open > 0 && (settle(need, std::less_equal{}) || settle(least, std::greater{}))) {
        }
        for (std::size_t c = 0; c < need.size(); ++c) {
            if (widths[c] == 0) {
                widths[c] = left / open;
                left -= widths[c];
                --open;
            }
            if (widths[c] < std::max(std::min(need[c], kColumnMin), parts[c])) {
                return {};
            }
        }
        return widths;
    }

    void render_table() {
        auto widths = column_widths(room(), std::max(room() * 2 / 3, kColumnWord));
        if (widths.empty()) {
            widths = column_widths(room(), kColumnWord);
        }
        const auto sep = style_.paint(Tone::dim, " │ ");
        if (widths.empty()) {
            render_records();
            table_.clear();
            return;
        }
        for (std::size_t r = 0; r < table_.size(); ++r) {
            const auto& row = table_[r];
            std::vector<std::vector<Line>> cells;
            std::size_t height = 1;
            for (std::size_t c = 0; c < row.size(); ++c) {
                cells.push_back(wrapped(row[c].pieces, widths[c], true));
                height = std::max(height, cells.back().size());
            }
            for (std::size_t h = 0; h < height; ++h) {
                std::string line;
                bool filled = false; // the last cell, whose trailing blanks can be code
                for (std::size_t c = 0; c < widths.size(); ++c) {
                    const auto part =
                        c < cells.size() && h < cells[c].size() ? cells[c][h] : Line{};
                    const auto align = c < row.size() ? row[c].align : MD_ALIGN_DEFAULT;
                    const auto pad = widths[c] - std::min(widths[c], part.cols);
                    const auto before = align == MD_ALIGN_RIGHT    ? pad
                                        : align == MD_ALIGN_CENTER ? pad / 2
                                                                   : 0;
                    const auto after = c + 1 < widths.size() ? pad - before : 0;
                    line += (c > 0 ? sep : "") + std::string(before, ' ') + part.text +
                            std::string(after, ' ');
                    filled = part.cols > 0;
                }
                emit(filled ? line : text::without_end_blanks(line));
            }
            if (r + 1 == header_rows_) {
                std::string rule;
                for (const auto w : widths) {
                    rule += (rule.empty() ? "" : "─┼─") + text::repeat("─", w);
                }
                emit(style_.paint(Tone::dim, rule));
            }
        }
        table_.clear();
    }

    // The table where no columns fit: a record per row, its first cell as the title, then each
    // other cell with its column's name, on one line when they fit, else a line each.
    void render_records() {
        const auto label = [&](std::size_t c) {
            std::vector<Piece> out;
            if (header_rows_ > 0 && c < table_.front().size()) {
                for (const auto& p : table_.front()[c].pieces) {
                    out.push_back({p.text, std::string{style_.on(Tone::dim)}, p.code});
                }
                out.push_back({": ", std::string{style_.on(Tone::dim)}});
            }
            return out;
        };
        constexpr std::size_t kIndent = 2;
        const auto field_rows = [&](const std::vector<Piece>& pieces) {
            return wrapped(pieces, text_room(kIndent), false);
        };
        for (auto r = table_.size() > header_rows_ ? header_rows_ : 0; r < table_.size(); ++r) {
            const auto& row = table_[r];
            std::vector<std::vector<Piece>> fields;
            std::vector<Piece> all;
            for (std::size_t c = 1; c < row.size(); ++c) {
                if (row[c].pieces.empty()) {
                    continue;
                }
                auto field = label(c);
                std::ranges::copy(row[c].pieces, std::back_inserter(field));
                if (!all.empty()) {
                    all.push_back({" · ", std::string{style_.on(Tone::dim)}});
                }
                std::ranges::copy(field, std::back_inserter(all));
                fields.push_back(std::move(field));
            }
            auto title = row.empty() ? std::vector<Piece>{} : row.front().pieces;
            for (auto& p : title) {
                p.sgr.insert(0, style_.on(Tone::bold));
            }
            emit_all(wrapped(title, text_room(), false));
            if (const auto one = field_rows(all); one.size() <= 1) {
                emit_all(one, kIndent);
            } else {
                for (const auto& field : fields) {
                    emit_all(field_rows(field), kIndent);
                }
            }
        }
    }

    std::size_t width_;
    Style style_;
    std::vector<std::string> out_;
    std::vector<Container> containers_;
    std::vector<ListState> lists_;
    std::vector<Tone> tones_;
    std::vector<Piece> pieces_;
    std::vector<std::pair<std::string, std::string>> links_; // href, label so far
    std::vector<std::vector<Cell>> table_;
    std::size_t header_rows_ = 0;
    bool in_head_ = false;
    MD_ALIGN cell_align_ = MD_ALIGN_DEFAULT;
    std::string raw_;
    std::string info_; // the open code block's info string
    Leaf leaf_ = Leaf::none;
    bool blank_pending_ = false;
    bool above_;          // something stands over the text
    bool goes_on_;        // the text's first block is the rest of it
    unsigned number_ = 1; // of its first item
    unsigned next_number_ = 1;
};

Renderer& self(void* userdata) {
    return *static_cast<Renderer*>(userdata);
}

// Leading spaces (≤ 3) then a run of ``` or ~~~: the fence char and its length.
std::optional<std::pair<char, std::size_t>> fence(std::string_view line) noexcept {
    std::size_t i = 0;
    while (i < line.size() && i < 3 && line[i] == ' ') {
        ++i;
    }
    if (i >= line.size() || (line[i] != '`' && line[i] != '~')) {
        return std::nullopt;
    }
    const char c = line[i];
    std::size_t n = 0;
    while (i + n < line.size() && line[i + n] == c) {
        ++n;
    }
    if (n < 3 || (c == '`' && line.find('`', i + n) != std::string_view::npos)) {
        return std::nullopt; // ```x``` on one line is a span in a paragraph
    }
    return std::pair{c, n};
}

bool blank(std::string_view line) noexcept {
    return line.find_first_not_of(" \t\r") == std::string_view::npos;
}

// Whether `line` ends the block that `open` opened.
bool closes(std::string_view line, const std::pair<char, std::size_t>& open) noexcept {
    const auto f = fence(line);
    return f && f->first == open.first && f->second >= open.second &&
           blank(line.substr(line.find(f->first) + f->second));
}

bool atx_heading(std::string_view line) noexcept {
    std::size_t i = 0;
    while (i < line.size() && i < 3 && line[i] == ' ') {
        ++i;
    }
    std::size_t n = 0;
    while (i + n < line.size() && line[i + n] == '#') {
        ++n;
    }
    return n >= 1 && n <= 6 && (i + n == line.size() || line[i + n] == ' ');
}

// The columns of blanks `line` begins with, a tab up to the next fourth.
std::size_t indent_of(std::string_view line) noexcept {
    std::size_t cols = 0;
    for (const char c : line) {
        if (c != ' ' && c != '\t') {
            break;
        }
        cols += c == ' ' ? 1 : 4 - (cols % 4);
    }
    return cols;
}

// `line` without up to `cols` columns of the blanks it begins with.
std::string_view inside(std::string_view line, std::size_t cols) noexcept {
    std::size_t at = 0;
    while (at < line.size() && at < cols && line[at] == ' ') {
        ++at;
    }
    return line.substr(at);
}

// `---`, `* * *`: no list item, though it may begin like one.
bool rule(std::string_view line) noexcept {
    const auto at = line.find_first_not_of(' ');
    return at != std::string_view::npos && (line[at] == '-' || line[at] == '*') &&
           line.find_first_not_of(std::string{line[at], ' ', '\t', '\r'}) ==
               std::string_view::npos &&
           std::ranges::count(line, line[at]) >= 3;
}

// What opens a list item: `-`, `*`, `+` or `1.` / `1)`, then a blank or nothing. Up to three spaces
// may come before it (four make an indented code block).
struct ListMark {
    char kind = 0;           // the bullet, or what follows the number: items of one list share it
    std::size_t text = 0;    // the columns before the item's text: what is indented so far is in it
    std::size_t size = 0;    // the bytes before it
    bool interrupts = false; // may stand right under a paragraph
};

std::optional<ListMark> list_mark(std::string_view line) noexcept {
    const auto indent = indent_of(line);
    if (indent > 3 || indent >= line.size()) {
        return std::nullopt;
    }
    auto at = indent;
    if (line[at] != '-' && line[at] != '*' && line[at] != '+') {
        while (at < line.size() && at < indent + 9 && line[at] >= '0' && line[at] <= '9') {
            ++at;
        }
        if (at == indent || at == line.size() || (line[at] != '.' && line[at] != ')')) {
            return std::nullopt;
        }
    }
    const char kind = line[at];
    const bool first = at == indent || line.substr(indent, at - indent) == "1";
    ++at;
    const auto rest = line.substr(at);
    if (blank(rest)) {
        return ListMark{.kind = kind, .text = at + 1, .size = line.size(), .interrupts = false};
    }
    const auto gap = rest.find_first_not_of(" \t");
    if (gap == 0) {
        return std::nullopt;
    }
    // Five blanks and more: the item begins with indented code.
    const auto cols = rest.front() == '\t' ? 4 - (at % 4) : gap;
    const bool code = cols > 4;
    return ListMark{.kind = kind,
                    .text = at + (code ? 1 : cols),
                    .size = at + (code ? 1 : gap),
                    .interrupts = first};
}

// After a blank line inside a list: an indented line or another item keeps the list going.
bool continues_list(std::string_view line) noexcept {
    return line.front() == ' ' || line.front() == '\t' || list_mark(line);
}

// The open block `text` of a stream as it would read if it ended here, for what shows of it
// meanwhile: emphasis, code and a link that are still open are closed, and marks that nothing
// follows yet are left out, as is a table before its columns are known. So nothing that shows
// turns into something else a moment later.
std::string as_if_ended(std::string_view text) {
    const auto start = text.rfind('\n') + 1; // 0 without one
    auto line = text.substr(start);
    const std::string_view marks = line.starts_with('|') ? " \r|:-" : " \t\r-=*+#>:`~_.)0123456789";
    if (line.find_first_not_of(marks) == std::string_view::npos) {
        line = {};
    }
    if (text.starts_with('|') && std::ranges::count(text, '\n') < 2) {
        return {};
    }
    const auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    std::vector<std::string_view> open; // the marks not closed yet
    for (std::size_t i = 0; i < line.size();) {
        const char c = line[i];
        if (c != '`' && c != '*' && c != '~') {
            i += c == '\\' ? 2 : 1;
            continue;
        }
        const auto after = std::min(line.find_first_not_of(c, i), line.size());
        const auto mark = line.substr(i, after - i);
        const bool closes = !open.empty() && open.back() == mark;
        if (after == line.size() && !closes) {
            line = line.substr(0, i); // it opens something, or is half of what closes it
            break;
        }
        const auto next = line[std::min(after, line.size() - 1)];
        if (c == '`') {
            auto end = line.find(mark, after); // code: nothing in it is a mark
            while (end != std::string_view::npos && end + mark.size() < line.size() &&
                   line[end + mark.size()] == '`') {
                end = line.find(mark, line.find_first_not_of('`', end));
            }
            if (end == std::string_view::npos) {
                line = line.substr(0, line.find_last_not_of('`') + 1);
                open.push_back(mark);
                break;
            }
            i = end + mark.size();
            continue;
        }
        if (closes) {
            open.pop_back();
        } else if ((i == 0 || !word(line[i - 1])) &&
                   (word(next) || next == '`' || next == '[' || next == '*' ||
                    static_cast<unsigned char>(next) >= 0x80)) {
            open.push_back(mark); // not in `2*3`, `*.cpp` or `3 * 4`
        }
        i = after;
    }
    std::string out{text.substr(0, start)};
    out += line;
    const auto link = line.rfind("](");
    if (link != std::string_view::npos &&
        line.find_first_of(") ", link) == std::string_view::npos) {
        out += ')';
    }
    if (!open.empty()) { // a mark behind a blank closes nothing
        out.resize(out.find_last_not_of(' ') + 1);
    }
    for (; !open.empty(); open.pop_back()) {
        out += open.back();
    }
    return out;
}

// `markdown` in which no line defines a link (`[1]: https://…`). In a stream what refers to one is
// out before it comes, and md4c shows nothing of it: the address would be lost. An escape sequence
// keeps label and colon apart; text::sanitize takes it out of all that md4c returns.
std::string without_definitions(std::string_view markdown) {
    std::string out;
    while (!markdown.empty()) {
        const auto line =
            markdown.substr(0, std::min(markdown.find('\n'), markdown.size() - 1) + 1);
        const auto label = line.find_first_not_of(" \t>*+-.)0123456789"); // behind marks
        const auto end = line.find(']', std::min(label, line.size()));
        const bool defines = end != std::string_view::npos && line[label] == '[' &&
                             line.substr(end + 1).starts_with(':');
        const auto cut = defines ? end + 1 : line.size();
        out += line.substr(0, cut);
        out += defines ? "\x1b=" : "";
        out += line.substr(cut);
        markdown.remove_prefix(line.size());
    }
    return out;
}

// Whether markdown takes a part of `word`, which holds no blank, for a mark.
bool is_marked(std::string_view word) {
    const auto letter = [word](std::size_t at) { // or a digit, or a byte of one past ASCII
        const auto c = static_cast<unsigned char>(at < word.size() ? word[at] : ' ');
        return c >= 0x80 || std::isalnum(c) != 0;
    };
    for (std::size_t i = 0; i < word.size(); ++i) {
        switch (word[i]) {
        case '*':
        case '<':
        case '`':
        case '\\':
            return true;
        case '~': // `~/app` is a home
            if (i > 0) {
                return true;
            }
            break;
        case '&':
            if (word.find(';', i) != std::string_view::npos) {
                return true;
            }
            break;
        case ']':
            if (i + 1 < word.size() && (word[i + 1] == '(' || word[i + 1] == ':')) {
                return true;
            }
            break;
        case '_': {
            const auto end = std::min(word.find_first_not_of('_', i), word.size());
            if (i == 0 || !letter(i - 1) || !letter(end)) { // `snake_case` is a word
                return true;
            }
            i = end - 1;
            break;
        }
        default:
            break;
        }
    }
    return false;
}

// `text` in a code span that no backtick of its own ends.
std::string code_span(std::string_view text) {
    std::size_t longest = 0;
    for (std::size_t i = 0; i < text.size();) {
        const auto end = std::min(text.find_first_not_of('`', i), text.size());
        longest = std::max(longest, end - i);
        i = end + 1;
    }
    const std::string ticks(longest + 1, '`');
    const std::string_view pad = text.starts_with('`') || text.ends_with('`') ? " " : "";
    return std::format("{0}{1}{2}{1}{0}", ticks, pad, text, pad);
}

struct Blocks {
    std::vector<std::string> lines;
    ListEnd list_end;
};

// render_markdown(), of a text that has another above it, and may go on with a list of that.
Blocks render_blocks(std::string_view markdown,
                     std::size_t width,
                     const Style& style,
                     bool above,
                     const std::optional<ListEnd>& list) {
    Renderer r{width, style, above, list};
    MD_PARSER parser{};
    parser.abi_version = 0;
    // A terminal shows no HTML: a tag is text, and what is under it is markdown as anywhere else.
    // So a fence opens a block whatever is above it, for this parser and for BlockScanner.
    parser.flags = MD_DIALECT_GITHUB | MD_FLAG_NOHTML;
    parser.enter_block = [](MD_BLOCKTYPE t, void* d, void* u) { return self(u).enter_block(t, d); };
    parser.leave_block = [](MD_BLOCKTYPE t, void* /*detail*/, void* u) {
        return self(u).leave_block(t);
    };
    parser.enter_span = [](MD_SPANTYPE t, void* d, void* u) { return self(u).enter_span(t, d); };
    parser.leave_span = [](MD_SPANTYPE t, void* d, void* u) { return self(u).leave_span(t, d); };
    parser.text = [](MD_TEXTTYPE t, const MD_CHAR* s, MD_SIZE n, void* u) {
        return self(u).text(t, std::string_view{s, n});
    };
    if (md_parse(markdown.data(), static_cast<MD_SIZE>(markdown.size()), &parser, &r) != 0) {
        // md4c fails only when it cannot allocate: show the text as written rather than lose it.
        std::vector<std::string> raw;
        const auto clean = text::sanitize(markdown);
        for (const auto line : text::lines(clean)) {
            raw.emplace_back(line);
        }
        return {.lines = std::move(raw), .list_end = {}};
    }
    return {.lines = r.take(), .list_end = r.list_end()};
}

// Where the next run of exactly `length` backticks starts, in `text` from `at` on: only that closes
// a code span, a longer one does not.
std::size_t find_ticks(std::string_view text, std::size_t at, std::size_t length) {
    while ((at = text.find('`', at)) != std::string_view::npos) {
        const auto end = std::min(text.find_first_not_of('`', at), text.size());
        if (end - at == length) {
            break;
        }
        at = end;
    }
    return at;
}

} // namespace

std::string literal(std::string_view text) {
    std::string out;
    const auto add = [&out](std::string_view word) {
        constexpr std::string_view kBehind = ".,:;)"; // the sentence's, not the name's
        const auto from = word.starts_with('(') ? 1UZ : 0UZ;
        const auto end = std::max(word.find_last_not_of(kBehind) + 1, from);
        const auto name = word.substr(from, end - from);
        out += word.substr(0, from);
        out += is_marked(name) ? code_span(name) : name;
        out += word.substr(end);
    };
    while (!text.empty()) {
        const auto end = std::min(text.find_first_of(" \n"), text.size());
        if (const auto open = text.find('`'); open < end) { // up to as many again, on its line
            const auto inside = std::min(text.find_first_not_of('`', open), text.size());
            const auto ticks = inside - open;
            const auto close = find_ticks(text.substr(0, text.find('\n')), inside, ticks);
            if (close != std::string_view::npos) {
                add(text.substr(0, open));
                out += text.substr(open, close + ticks - open);
                text.remove_prefix(close + ticks);
                continue;
            }
        }
        add(text.substr(0, end));
        const auto next = std::min(text.find_first_not_of(" \n", end), text.size());
        out += text.substr(end, next - end);
        text.remove_prefix(next);
    }
    return out;
}

std::vector<std::string>
render_markdown(std::string_view markdown, std::size_t width, const Style& style) {
    return render_blocks(markdown, width, style, /*above=*/false, std::nullopt).lines;
}

void BlockScanner::scan(std::string_view markdown) noexcept {
    while (pos_ < markdown.size()) {
        // An unfinished line is searched once per byte, not once per feed.
        const auto nl = markdown.find('\n', std::max(pos_, searched_));
        if (nl == std::string_view::npos) {
            searched_ = markdown.size();
            return; // an unfinished line decides nothing
        }
        const auto start = std::exchange(pos_, nl + 1);
        read_line(markdown.substr(start, nl - start), start);
    }
}

void BlockScanner::ends(std::size_t at, bool between_items) noexcept {
    done_ = at;
    between_items_ = between_items;
}

void BlockScanner::read_line(std::string_view line, std::size_t start) noexcept {
    const bool empty = blank(line);
    const auto indent = indent_of(line);
    if (fence_ && !empty && indent < fence_indent_) {
        fence_.reset(); // the item it was in is over
    }
    if (fence_) {
        if (closes(inside(line, fence_indent_), *fence_)) {
            if (fence_top_) {
                ends(pos_);
            }
            fence_.reset();
        }
        return;
    }
    if (empty) {
        if (list_) {
            blank_end_ = pos_; // a loose list may go on: the next line decides
        } else {
            ends(pos_); // nothing after a blank line continues a paragraph
        }
        return;
    }
    if (blank_end_) {
        if (!continues_list(line)) {
            ends(*blank_end_);
        }
        blank_end_.reset();
    }
    const bool opens = done_ == start; // this line starts a block
    if (opens) {
        list_ = false;
        item_.reset();
    }
    const auto mark = rule(line) ? std::nullopt : list_mark(line);
    if (item_ && indent >= item_->text) {
        // More of the item, whatever it is.
    } else if (mark && item_ && item_->kind == mark->kind) {
        ends(start, /*between_items=*/true);
        item_ = {.kind = mark->kind, .text = mark->text};
    } else if (mark && (opens || item_ || (!list_ && mark->interrupts))) {
        item_ = {.kind = mark->kind, .text = mark->text};
    } else {
        item_.reset(); // the list is over, or so it may seem: it then ends at a blank line
    }
    list_ = list_ || mark;

    // A fence can stand behind the marks of items: `- ```sh`.
    fence_indent_ = item_ && indent >= item_->text ? item_->text : 0;
    auto rest = inside(line, fence_indent_);
    while (const auto m = rule(rest) ? std::nullopt : list_mark(rest)) {
        fence_indent_ += m->text;
        rest.remove_prefix(m->size);
    }
    if (const auto f = fence(rest)) {
        fence_ = f;
        fence_top_ = fence_indent_ == 0 && line.front() == f->first;
        if (fence_top_) {
            ends(start); // nothing above goes on past it
        }
    } else if (line.starts_with('#') && atx_heading(line)) {
        ends(pos_);
    }
}

void BlockScanner::drop(std::size_t n) noexcept {
    pos_ -= n;
    searched_ = searched_ > n ? searched_ - n : 0;
    done_ -= n;
    if (blank_end_) {
        *blank_end_ -= n;
    }
}

std::size_t complete_prefix(std::string_view markdown) noexcept {
    BlockScanner scanner;
    scanner.scan(markdown);
    return scanner.done();
}

MarkdownStream::MarkdownStream(std::size_t width, Style style) noexcept
    : width_(width), style_(style) {
}

std::vector<std::string> MarkdownStream::render(std::string_view markdown, bool list_goes_on) {
    auto [lines, end] =
        render_blocks(without_definitions(markdown), width_, style_, emitted_, list_);
    emitted_ = emitted_ || !lines.empty();
    list_ = list_goes_on ? std::optional{end} : std::nullopt;
    return lines;
}

std::vector<std::string> MarkdownStream::preview() const {
    // Rendered whole at every look, so not without an end: a block this long is no text to read.
    constexpr std::size_t kMost = 8192;
    std::string_view open = buffer_;
    if (code_) {
        if (open.find_first_not_of(code_->first.first) == std::string_view::npos) {
            return {}; // empty, or what may close it
        }
        auto colours = code_->second;
        std::vector<std::string> lines(emitted_ && !code_shown_ ? 1 : 0);
        lines.push_back(colours.line(text::sanitize(open.substr(0, kMost))));
        return lines;
    }
    if (open.size() > kMost) { // what shows of it is its end
        open.remove_prefix(simd::utf8_floor(open, open.size() - kMost));
    }
    return render_blocks(without_definitions(as_if_ended(open)), width_, style_, emitted_, list_)
        .lines;
}

std::vector<std::string> MarkdownStream::feed(std::string_view delta) {
    buffer_ += delta;
    std::vector<std::string> out;
    if (code_) {
        feed_code(out);
        if (code_) {
            return out;
        }
    }
    scanner_.scan(buffer_);
    if (const auto n = scanner_.done(); n > 0) {
        std::ranges::move(render(std::string_view{buffer_}.substr(0, n), scanner_.between_items()),
                          std::back_inserter(out));
        buffer_.erase(0, n);
        scanner_.drop(n);
    }
    if (scanner_.in_code()) { // its fence opens the buffer
        const auto end = buffer_.find('\n');
        const auto line = std::string_view{buffer_}.substr(0, end);
        const auto open = fence(line).value_or(std::pair{'`', std::size_t{3}});
        code_.emplace(open, Highlighter{text::sanitize(line.substr(open.second)), style_});
        buffer_.erase(0, end + 1);
        searched_ = 0;
        scanner_ = BlockScanner{};
        feed_code(out);
    }
    return out;
}

void MarkdownStream::feed_code(std::vector<std::string>& out) {
    std::size_t at = 0;
    while (code_) {
        const auto nl = buffer_.find('\n', std::max(at, searched_));
        if (nl == std::string::npos) {
            break;
        }
        auto line = std::string_view{buffer_}.substr(at, nl - at);
        at = nl + 1;
        if (closes(line, code_->first)) {
            code_.reset();
            break;
        }
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        if (emitted_ && !code_shown_) {
            out.emplace_back();
        }
        code_shown_ = emitted_ = true;
        out.push_back(code_->second.line(text::sanitize(line)));
    }
    buffer_.erase(0, at);
    searched_ = buffer_.size();
    if (!code_) {
        searched_ = 0;
        code_shown_ = false;
    }
}

std::vector<std::string> MarkdownStream::finish() {
    std::vector<std::string> lines;
    if (code_) { // often the reply's last fence, without a newline after it
        if (!buffer_.empty()) {
            buffer_ += '\n';
            feed_code(lines);
        }
        code_.reset();
        code_shown_ = false;
    } else {
        lines = render(buffer_, /*list_goes_on=*/false);
    }
    buffer_.clear();
    searched_ = 0;
    scanner_ = BlockScanner{};
    emitted_ = false;
    return lines;
}

} // namespace lol::ui
