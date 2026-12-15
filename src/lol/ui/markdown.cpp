#include "lol/ui/markdown.hpp"

#include "lol/ui/text.hpp"

#include <md4c.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <format>
#include <optional>
#include <utility>

namespace lol::ui {

namespace {

// A run of text with the SGR that was active for it.
struct Piece {
    std::string text;
    std::string sgr; // concatenated "on" codes; empty = plain
};

// A container's line prefix: the first line it contributes uses `first`, later lines `cont`.
struct Container {
    std::string first;
    std::string cont;
    bool first_pending = true;
};

struct ListState {
    bool ordered = false;
    unsigned next = 1;
};

struct Cell {
    std::string rendered;
    std::size_t cols = 0;
    MD_ALIGN align = MD_ALIGN_DEFAULT;
};

enum class Leaf : std::uint8_t {
    none,
    paragraph,
    heading,
    code,
    html,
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
        unsigned cp = 0;
        const auto [ptr, ec] =
            std::from_chars(digits.data(), digits.data() + digits.size(), cp, hex ? 16 : 10);
        if (ec == std::errc{} && ptr == digits.data() + digits.size() && cp > 0 && cp < 0x110000) {
            std::string out;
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
            return out;
        }
    }
    return std::string{e};
}

std::string_view attr(const MD_ATTRIBUTE& a) {
    return a.text == nullptr ? std::string_view{} : std::string_view{a.text, a.size};
}

class Renderer {
public:
    Renderer(std::size_t width, const Style& style) : width_(width), style_(style) {}

    std::vector<std::string> take() { return std::move(out_); }

    int enter_block(MD_BLOCKTYPE type, void* detail) {
        switch (type) {
        case MD_BLOCK_DOC:
            break;
        case MD_BLOCK_QUOTE:
            flush_leaf();
            begin_block();
            containers_.push_back({style_.paint(Tone::dim, "│ "), style_.paint(Tone::dim, "│ ")});
            break;
        case MD_BLOCK_UL:
            flush_leaf();
            begin_block();
            lists_.push_back({});
            break;
        case MD_BLOCK_OL:
            flush_leaf();
            begin_block();
            lists_.push_back(
                {.ordered = true, .next = static_cast<MD_BLOCK_OL_DETAIL*>(detail)->start});
            break;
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
            containers_.push_back({std::move(marker), std::string(cols, ' ')});
            break;
        }
        case MD_BLOCK_HR:
            flush_leaf();
            begin_block();
            emit(style_.paint(Tone::dim, text::repeat("─", std::min<std::size_t>(room(), 40))));
            end_block();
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
            break;
        case MD_BLOCK_HTML:
            flush_leaf();
            begin_block();
            leaf_ = Leaf::html;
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
        // Extensions lol does not turn on (footnotes, admonitions, blank-line reporting).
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
            end_block();
            break;
        case MD_BLOCK_UL:
        case MD_BLOCK_OL:
            flush_leaf();
            lists_.pop_back();
            end_block();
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
            end_block();
            break;
        case MD_BLOCK_CODE:
        case MD_BLOCK_HTML:
        case MD_BLOCK_P:
            flush_leaf();
            end_block();
            break;
        case MD_BLOCK_TABLE:
            render_table();
            end_block();
            break;
        case MD_BLOCK_THEAD:
            in_head_ = false;
            break;
        case MD_BLOCK_TBODY:
        case MD_BLOCK_TR:
            break;
        case MD_BLOCK_TH:
        case MD_BLOCK_TD: {
            std::string rendered;
            std::size_t cols = 0;
            for (const auto& p : pieces_) {
                const auto flat = text::strip_ansi(p.text);
                cols += text::width(flat);
                rendered += paint(p.sgr, flat);
            }
            if (!table_.empty()) {
                table_.back().push_back({std::move(rendered), cols, cell_align_});
            }
            pieces_.clear();
            if (type == MD_BLOCK_TH) {
                pop_tone();
            }
            leaf_ = Leaf::none;
            break;
        }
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
            if (leaf_ == Leaf::code || leaf_ == Leaf::html) {
                raw_ += s;
            } else {
                add_text(s);
            }
            break;
        case MD_TEXT_HTML:
            if (leaf_ == Leaf::html) {
                raw_ += s;
            } else {
                add_text(s);
            }
            break;
        case MD_TEXT_ENTITY:
            add_text(text::sanitize(decode_entity(s))); // `&#27;` must not become an ESC
            break;
        case MD_TEXT_NULLCHAR:
            add_text("�");
            break;
        case MD_TEXT_BR:
            pieces_.push_back({"\n", {}});
            break;
        case MD_TEXT_SOFTBR:
            add_text(" ");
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

    [[nodiscard]] static std::string paint(const std::string& sgr, std::string_view s) {
        if (sgr.empty() || s.empty()) {
            return std::string{s};
        }
        return sgr + std::string{s} + "\x1b[0m";
    }

    void add_text(std::string_view s) {
        if (!links_.empty()) {
            links_.back().second += s;
        }
        auto sgr = current_sgr();
        if (!pieces_.empty() && pieces_.back().sgr == sgr && pieces_.back().text != "\n") {
            pieces_.back().text += s;
        } else {
            pieces_.push_back({std::string{s}, std::move(sgr)});
        }
    }

    // Top-level blocks are separated by one blank line.
    void begin_block() {
        if (containers_.empty() && lists_.empty() && blank_pending_) {
            out_.emplace_back();
            blank_pending_ = false;
        }
    }

    void end_block() {
        if (containers_.empty() && lists_.empty()) {
            blank_pending_ = true;
        }
    }

    void emit(const std::string& line) {
        std::string prefix;
        for (auto& c : containers_) {
            prefix += c.first_pending ? c.first : c.cont;
            c.first_pending = false;
        }
        auto full = prefix + line;
        while (!full.empty() && full.back() == ' ') {
            full.pop_back();
        }
        out_.push_back(std::move(full));
    }

    void flush_leaf() {
        switch (leaf_) {
        case Leaf::none:
        case Leaf::cell:
            return;
        case Leaf::code:
        case Leaf::html: {
            const bool code = leaf_ == Leaf::code;
            for (const auto line : text::lines(raw_)) {
                emit(code ? "  " + style_.paint(Tone::cyan, line) : style_.paint(Tone::dim, line));
            }
            raw_.clear();
            break;
        }
        case Leaf::paragraph:
        case Leaf::heading:
            wrap_pieces();
            break;
        }
        pieces_.clear();
        leaf_ = Leaf::none;
    }

    // Greedy word wrap over styled pieces; `\n` pieces are hard breaks. A word wider than the
    // room (a long URL) is cut at column boundaries, each cut keeping its style.
    void wrap_pieces() {
        const auto cols = std::max<std::size_t>(room(), 1);
        std::string line;
        std::size_t line_cols = 0;
        std::vector<std::pair<std::string, std::string>> word; // sgr, plain text
        std::size_t word_cols = 0;
        bool space_before = false;

        const auto push_line = [&] {
            emit(line);
            line.clear();
            line_cols = 0;
        };
        const auto paint_word = [&] {
            std::string out;
            for (const auto& [sgr, plain] : word) {
                out += paint(sgr, plain);
            }
            return out;
        };
        const auto split_word = [&] { // the word is wider than a whole row
            if (line_cols > 0) {
                push_line();
            }
            for (const auto& [sgr, plain] : word) {
                std::string_view rest = plain;
                while (!rest.empty()) {
                    if (line_cols == cols) {
                        push_line();
                    }
                    const auto first = text::split_cols(rest, cols - line_cols).front();
                    if (line_cols > 0 && text::width(first) > cols - line_cols) {
                        push_line(); // a wide character that does not fit the row's last column
                        continue;
                    }
                    const auto take = first.empty() ? rest.size() : first.size();
                    line += paint(sgr, rest.substr(0, take));
                    line_cols += text::width(rest.substr(0, take));
                    rest.remove_prefix(take);
                }
            }
        };
        const auto push_word = [&] {
            if (word.empty()) {
                return;
            }
            const auto gap = line_cols > 0 && space_before ? 1U : 0U;
            if (word_cols > cols) {
                split_word();
            } else {
                if (line_cols > 0 && line_cols + gap + word_cols > cols) {
                    push_line();
                } else if (gap != 0) {
                    line += ' ';
                    ++line_cols;
                }
                line += paint_word();
                line_cols += word_cols;
            }
            word.clear();
            word_cols = 0;
            space_before = false;
        };

        for (const auto& p : pieces_) {
            if (p.text == "\n") {
                push_word();
                push_line();
                space_before = false;
                continue;
            }
            std::size_t i = 0;
            while (i < p.text.size()) {
                if (p.text[i] == ' ') {
                    push_word();
                    space_before = true;
                    while (i < p.text.size() && p.text[i] == ' ') {
                        ++i;
                    }
                    continue;
                }
                const auto end = std::min(p.text.find(' ', i), p.text.size());
                const auto chunk = std::string_view{p.text}.substr(i, end - i);
                word.emplace_back(p.sgr, std::string{chunk});
                word_cols += text::width(chunk);
                i = end;
            }
        }
        push_word();
        if (!line.empty()) {
            push_line();
        }
    }

    void render_table() {
        std::vector<std::size_t> widths;
        for (const auto& row : table_) {
            if (widths.size() < row.size()) {
                widths.resize(row.size(), 0);
            }
            for (std::size_t c = 0; c < row.size(); ++c) {
                widths[c] = std::max(widths[c], row[c].cols);
            }
        }
        std::size_t total = 0;
        for (const auto w : widths) {
            total += w;
        }
        total += widths.empty() ? 0 : 3 * (widths.size() - 1);
        const auto sep = style_.paint(Tone::dim, " │ ");

        if (total > room()) { // too wide for columns: one row per line, cells joined
            for (const auto& row : table_) {
                std::string flat;
                for (const auto& cell : row) {
                    if (!flat.empty()) {
                        flat += " · ";
                    }
                    flat += text::strip_ansi(cell.rendered);
                }
                for (const auto& l : text::wrap(flat, room())) {
                    emit(l);
                }
            }
            table_.clear();
            return;
        }
        for (std::size_t r = 0; r < table_.size(); ++r) {
            std::string line;
            for (std::size_t c = 0; c < widths.size(); ++c) {
                if (c > 0) {
                    line += sep;
                }
                const Cell empty{};
                const auto& cell = c < table_[r].size() ? table_[r][c] : empty;
                const auto pad = widths[c] - cell.cols;
                if (cell.align == MD_ALIGN_RIGHT) {
                    line += std::string(pad, ' ') + cell.rendered;
                } else if (cell.align == MD_ALIGN_CENTER) {
                    line += std::string(pad / 2, ' ') + cell.rendered +
                            std::string(pad - (pad / 2), ' ');
                } else {
                    line += cell.rendered + std::string(pad, ' ');
                }
            }
            emit(line);
            if (r + 1 == header_rows_) {
                std::string rule;
                for (std::size_t c = 0; c < widths.size(); ++c) {
                    if (c > 0) {
                        rule += "─┼─";
                    }
                    rule += text::repeat("─", widths[c]);
                }
                emit(style_.paint(Tone::dim, rule));
            }
        }
        table_.clear();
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
    Leaf leaf_ = Leaf::none;
    bool blank_pending_ = false;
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
    if (n < 3) {
        return std::nullopt;
    }
    return std::pair{c, n};
}

bool blank(std::string_view line) noexcept {
    return line.find_first_not_of(" \t\r") == std::string_view::npos;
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

// After a blank line: does `line` keep the block above open (indented continuation, or another
// list item, which keeps a loose or `1.`-numbered list one block)?
// A list item's first line: `-`, `*`, `+` or `1.` / `1)` then a space (or nothing).
bool list_marker(std::string_view line) noexcept {
    // Up to three spaces may come before the marker (four make an indented code block).
    std::size_t indent = 0;
    while (indent < 3 && indent < line.size() && line[indent] == ' ') {
        ++indent;
    }
    line.remove_prefix(indent);
    if (line.empty()) {
        return false;
    }
    const auto marker_end = [&](std::size_t at) {
        return at == line.size() || line[at] == ' ' || line[at] == '\t';
    };
    if (line.front() == '-' || line.front() == '*' || line.front() == '+') {
        return marker_end(1);
    }
    std::size_t digits = 0;
    while (digits < line.size() && digits < 9 && line[digits] >= '0' && line[digits] <= '9') {
        ++digits;
    }
    return digits > 0 && digits < line.size() && (line[digits] == '.' || line[digits] == ')') &&
           marker_end(digits + 1);
}

// After a blank line inside a list: an indented line or another item keeps the list going.
bool continues_list(std::string_view line) noexcept {
    return line.front() == ' ' || line.front() == '\t' || list_marker(line);
}

} // namespace

std::vector<std::string>
render_markdown(std::string_view markdown, std::size_t width, const Style& style) {
    Renderer r{width, style};
    MD_PARSER parser{};
    parser.abi_version = 0;
    parser.flags = MD_DIALECT_GITHUB | MD_FLAG_NOHTMLSPANS;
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
        return raw;
    }
    return r.take();
}

void BlockScanner::scan(std::string_view markdown) noexcept {
    while (pos_ < markdown.size()) {
        // An unfinished line is searched once per byte, not once per feed.
        const auto nl = markdown.find('\n', std::max(pos_, searched_));
        if (nl == std::string_view::npos) {
            searched_ = markdown.size();
            return; // an unfinished line decides nothing
        }
        const auto line = markdown.substr(pos_, nl - pos_);
        pos_ = nl + 1;
        const auto f = fence(line);
        if (fence_) {
            if (f && f->first == fence_->first && f->second >= fence_->second &&
                blank(line.substr(line.find(f->first) + f->second))) {
                if (fence_top_) {
                    done_ = pos_;
                }
                fence_.reset();
            }
            continue;
        }
        if (blank(line)) {
            if (list_) {
                blank_end_ = pos_; // a loose list may go on: the next line decides
            } else {
                done_ = pos_; // nothing after a blank line continues a paragraph
            }
            continue;
        }
        if (blank_end_) {
            if (!continues_list(line)) {
                done_ = *blank_end_;
                list_ = false;
            }
            blank_end_.reset();
        }
        if (done_ == pos_ - line.size() - 1) {
            list_ = false; // this line starts a block
        }
        list_ = list_ || list_marker(line);
        if (f) {
            fence_ = f;
            fence_top_ = !line.empty() && line.front() == f->first;
        } else if (line.starts_with('#') && atx_heading(line)) {
            done_ = pos_;
        }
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

std::vector<std::string> MarkdownStream::render(std::string_view markdown) {
    auto lines = render_markdown(markdown, width_, style_);
    if (lines.empty()) {
        return lines;
    }
    if (emitted_) {
        lines.insert(lines.begin(), std::string{});
    }
    emitted_ = true;
    return lines;
}

std::vector<std::string> MarkdownStream::feed(std::string_view delta) {
    buffer_ += delta;
    scanner_.scan(buffer_);
    const auto n = scanner_.done();
    if (n == 0) {
        return {};
    }
    auto lines = render(std::string_view{buffer_}.substr(0, n));
    buffer_.erase(0, n);
    scanner_.drop(n);
    return lines;
}

std::vector<std::string> MarkdownStream::finish() {
    auto lines = render(buffer_);
    buffer_.clear();
    scanner_ = BlockScanner{};
    emitted_ = false;
    return lines;
}

} // namespace lol::ui
