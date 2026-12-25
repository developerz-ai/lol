#include "lol/ui/screen.hpp"

#include "lol/ui/terminal.hpp"
#include "lol/ui/text.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <iterator>
#include <optional>
#include <utility>

namespace lol::ui {

namespace {

constexpr std::string_view kSyncOn = "\x1b[?2026h";
constexpr std::string_view kSyncOff = "\x1b[?2026l";
constexpr std::string_view kSave = "\x1b"
                                   "7";
constexpr std::string_view kRestore = "\x1b"
                                      "8";
constexpr std::string_view kEraseBelow = "\x1b[J";
constexpr std::string_view kEraseLine = "\x1b[2K";
constexpr std::string_view kEraseRight = "\x1b[K";
constexpr std::string_view kUnder = "\r\n";
constexpr std::string_view kAskCursor = "\x1b[6n";
constexpr std::string_view kMarkPastes = "\x1b[?2004h";

std::string cup(std::size_t row, std::size_t col) {
    return std::format("\x1b[{};{}H", row, col);
}

// Moves the cursor down `n` rows, up when negative.
std::string move_rows(std::ptrdiff_t n) {
    return n > 0 ? std::format("\x1b[{}B", n) : n < 0 ? std::format("\x1b[{}A", -n) : "";
}

// Clears from the start of `row` to the screen's end. Not in one go from the first row: tmux takes
// that for a cleared screen and keeps what was on it, a dead live area, in its history.
std::string erase_from(std::size_t row) {
    if (row > 1) {
        return cup(row, 1) + std::string{kEraseBelow};
    }
    return cup(1, 1) + std::string{kEraseLine} + cup(2, 1) + std::string{kEraseBelow} + cup(1, 1);
}

// The same from the row `up` over the cursor's on, wherever that is; nothing is under the cursor's
// row when `up` is 0.
std::string erase_up(std::size_t up) {
    auto out = move_rows(-static_cast<std::ptrdiff_t>(up)) + "\r" + std::string{kEraseLine};
    if (up > 0) {
        out += move_rows(1) + std::string{kEraseBelow} + move_rows(-1);
    }
    return out;
}

// The attributes a character has. Only what Style paints with is told apart.
struct Look {
    std::size_t color = 0; // its SGR code, 0 without
    std::size_t flags = 0; // a bit per code: bold 1, dim 2, italic 3, underline 4, strike 9

    friend bool operator==(const Look&, const Look&) = default;

    // Applies `ESC [ … m`; false when it is not one of Style's.
    bool apply(std::string_view sgr) noexcept {
        std::size_t code = 0; // `ESC [ m` is `ESC [ 0 m`
        const auto digits = sgr.substr(2, sgr.size() - 3);
        const auto* const first = digits.data();
        const auto* const end = first + digits.size();
        if (!digits.empty() && std::from_chars(first, end, code).ptr != end) {
            return false; // several at once
        }
        const auto bit = [](std::size_t n) { return std::size_t{1} << n; };
        if (code == 0) {
            *this = {};
        } else if ((code >= 1 && code <= 4) || code == 9) {
            flags |= bit(code);
        } else if (code == 22) {
            flags &= ~(bit(1) | bit(2));
        } else if (code == 23 || code == 24 || code == 29) {
            flags &= ~bit(code - 20);
        } else if (code >= 30 && code <= 37) {
            color = code;
        } else if (code == 39) {
            color = 0;
        } else {
            return false;
        }
        return true;
    }

    // The sequence that sets these attributes and no other.
    [[nodiscard]] std::string sgr() const {
        std::string out = "\x1b[0";
        for (std::size_t code = 1; code <= 9; ++code) {
            out += (flags >> code & 1U) != 0 ? std::format(";{}", code) : "";
        }
        return out + (color != 0 ? std::format(";{}m", color) : "m");
    }
};

// A column of a row: its character, none in the second one of a wide character.
struct Column {
    std::string_view glyph;
    Look look;

    friend bool operator==(const Column&, const Column&) = default;
};

// `row` (escapes: only SGR) by column. nullopt when a column may not be where it is counted, as
// terminals do not agree how wide an emoji is or a character with a mark on it, and for an SGR lol
// does not paint with.
std::optional<std::vector<Column>> columns_of(std::string_view row) {
    std::vector<Column> out;
    Look look;
    while (!row.empty()) {
        if (row.front() == '\x1b') {
            const auto sgr = row.substr(0, row.find('m') + 1);
            if (sgr.size() < 3 || !look.apply(sgr)) {
                return std::nullopt;
            }
            row.remove_prefix(sgr.size());
            continue;
        }
        const auto glyph = text::first_row(row.substr(0, row.find('\x1b')), 1); // its marks too
        const auto cols = text::width(glyph);
        const auto characters = std::ranges::count_if(
            glyph, [](char c) { return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U; });
        if (cols == 0 || characters != 1 || static_cast<unsigned char>(glyph.front()) >= 0xF0U) {
            return std::nullopt;
        }
        out.push_back({.glyph = glyph, .look = look});
        if (cols == 2) {
            out.push_back({.glyph = {}, .look = look});
        }
        row.remove_prefix(glyph.size());
    }
    return out;
}

// Makes `was`, which stands on row `at`, into `now`: writes the columns that differ and no other.
std::string changed(std::string_view was, std::string_view now, std::size_t at) {
    if (was == now) {
        return {};
    }
    const auto old = columns_of(was);
    const auto next = columns_of(now);
    if (!old || !next) {
        return cup(at, 1) + std::string{kEraseLine} + std::string{now};
    }
    std::string out;
    const auto same = [&](std::size_t c) { return c < old->size() && (*old)[c] == (*next)[c]; };
    for (std::size_t c = 0; c < next->size(); ++c) {
        if (same(c)) {
            continue;
        }
        out += cup(at, c + 1);
        Look look;
        for (; c < next->size() && (!same(c) || (*next)[c].glyph.empty()); ++c) {
            const auto& column = (*next)[c];
            if (column.look != look) {
                look = column.look;
                out += look.sgr();
            }
            out += column.glyph;
        }
        out += look == Look{} ? "" : Look{}.sgr();
    }
    if (next->size() < old->size()) {
        out += cup(at, next->size() + 1) + std::string{kEraseRight};
    }
    return out;
}

// `row` without the blanks it ends in, those under a colour too: a copy would have them.
std::string without_end_blanks(std::string_view row) {
    std::string escapes;
    while (!row.empty()) {
        const auto escape = std::min(row.rfind('\x1b'), row.size());
        if (row.ends_with(' ')) {
            row.remove_suffix(1);
        } else if (escape < row.size() && text::width(row.substr(escape)) == 0) {
            escapes.insert(0, row.substr(escape));
            row = row.substr(0, escape);
        } else {
            break;
        }
    }
    return std::string{row} + escapes;
}

// Lines for the scrollback and how many rows they take. The terminal wraps the long ones itself:
// it knows them for one line then, so a copied URL or command is whole, and a resize wraps anew.
struct Lines {
    std::vector<std::pair<std::string_view, std::size_t>> all; // a line, its rows
    std::size_t rows = 0;
};

Lines lines_of(std::span<const std::string> committed, std::size_t cols) {
    Lines out;
    for (const auto& line : committed) {
        auto parts = text::lines(line);
        if (parts.empty()) {
            parts.emplace_back();
        }
        for (const auto part : parts) {
            out.all.emplace_back(part, text::split_cols(part, cols).size());
            out.rows += out.all.back().second;
        }
    }
    return out;
}

// Screen rows of one logical line: split at newlines, then where the terminal would wrap.
void append_rows(std::vector<std::string>& rows, std::string_view line, std::size_t cols) {
    auto parts = text::lines(line);
    if (parts.empty()) {
        parts.emplace_back();
    }
    for (const auto part : parts) {
        std::ranges::move(text::styled_rows(part, cols), std::back_inserter(rows));
    }
}

} // namespace

Screen::Screen(Sink& sink, Options options) : sink_(sink), options_(std::move(options)) {
}

Screen::~Screen() {
    if (open_) {
        // Best effort by design: a destructor has no caller to tell, and the terminal it would
        // report to is the one that failed. close() before destruction surfaces the error.
        [[maybe_unused]] const auto closed = close();
    }
}

std::expected<void, Error> Screen::emit(const std::string& bytes) {
    return sink_.write(bytes);
}

std::string Screen::fit_row(std::string_view row) const {
    if (text::width(row) <= options_.size.cols) {
        return without_end_blanks(row);
    }
    return text::truncate(text::strip_ansi(row), options_.size.cols);
}

// As the line editor lays it out in `laid` columns, each row then wrapped by a terminal that is
// narrower now, and counted as the editor counts them: its wrap mark takes two columns, and the
// cursor behind the input one.
Screen::Input Screen::input_rows(std::string_view input, std::size_t laid) const {
    std::vector<std::string> rows;
    const auto cols = options_.size.cols;
    Cell cursor = editor_;
    std::size_t row_laid = 0;
    const auto marker_cols = text::width(options_.prompt_marker);
    const auto marker = options_.style.paint(Tone::green, options_.prompt_marker);
    const auto cont = std::string(marker_cols, ' ');
    const auto wraps = options_.style.paint(Tone::dim, "←") + " ";
    const auto room = laid - std::min(laid, marker_cols + 2);
    const auto safe = text::sanitize(input);
    auto segments = text::lines(safe);
    if (segments.empty() || safe.ends_with('\n')) {
        segments.emplace_back();
    }
    for (auto rest : segments) {
        do {
            const auto part = text::first_row(rest, room);
            rest.remove_prefix(part.size());
            auto row = text::split_cols((rows.empty() ? marker : cont) + std::string{part} +
                                            (rest.empty() ? " " : wraps),
                                        cols);
            if (laid != cols && row_laid++ == editor_.row) {
                cursor = {.row = rows.size() + std::min(editor_.col / cols, row.size() - 1),
                          .col = editor_.col % cols};
            }
            row.back().pop_back(); // the blank only counts
            std::ranges::move(row, std::back_inserter(rows));
        } while (!rest.empty());
    }
    return {.rows = std::move(rows), .cursor = cursor};
}

std::size_t Screen::max_block_rows() const {
    // The live area never takes the whole screen: one row of scrollback and the two rules stay.
    const auto rows = options_.size.rows;
    return rows > 4 ? rows - 3 : 1;
}

Screen::Fit Screen::fit() const {
    const auto max_live = options_.size.rows > 1 ? options_.size.rows - 1 : 1;
    Fit f;
    f.block = input_active_ ? std::min(block_rows_, max_block_rows()) : 0;
    const auto fixed = (input_active_ ? 1 + f.block : 0) + 1; // prompt block, frame rule
    f.room = max_live > fixed ? max_live - fixed : 0;
    f.frame = shown_frame(f.room);
    f.preview = std::min({preview_.size(), preview_most(), f.room - f.frame.size()});
    return f;
}

std::size_t Screen::preview_most() const {
    constexpr std::size_t kAlways = 6;
    return std::max(kAlways, options_.size.rows / 2);
}

std::size_t Screen::frame_room() const {
    const std::scoped_lock lock{mutex_};
    return fit().room;
}

std::vector<std::string> Screen::shown_frame(std::size_t room) const {
    const auto own = std::min(list_.empty() ? frame_.size() : held_, room);
    std::vector<std::string> rows{frame_.begin(),
                                  frame_.begin() + static_cast<std::ptrdiff_t>(own)};
    std::ranges::move(list_.render(options_.size.cols, room - own, options_.style),
                      std::back_inserter(rows));
    return rows;
}

std::vector<std::string> Screen::shown_preview(const Fit& fit) const {
    return {preview_.end() - static_cast<std::ptrdiff_t>(fit.preview), preview_.end()};
}

std::vector<std::string> Screen::live_rows(std::span<const std::string> preview,
                                           std::size_t block,
                                           std::span<const std::string> frame) const {
    const auto& st = options_.style;
    const auto rule = st.paint(Tone::dim, text::repeat("─", options_.size.cols));
    std::vector<std::string> in;
    if (input_active_) {
        auto input = input_rows(input_, input_cols_);
        in = std::move(input.rows);
        if (input.cursor.row >= block) { // of a long one the rows down to the cursor, as the editor
            const auto above = std::min(input.cursor.row + 1 - block, in.size());
            in.erase(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(above));
        }
        in.resize(block); // a menu has the rows after the input
    }
    std::vector<std::string> rows;
    rows.reserve(preview.size() + 1 + in.size() + 1 + frame.size());
    for (const auto& row : preview) {
        rows.push_back(fit_row(row));
    }
    if (input_active_) {
        rows.push_back(rule);
        std::ranges::move(in, std::back_inserter(rows));
    }
    rows.push_back(rule);
    for (const auto& row : frame) {
        rows.push_back(fit_row(row));
    }
    return rows;
}

std::expected<void, Error> Screen::redraw(std::span<const std::string> committed, Cursor cursor) {
    auto shown = fit();
    const auto rows = options_.size.rows;
    const auto top = rows + 1 - std::min(rows, blank_below_ + drawn_height_); // when placed
    const auto down = std::exchange(cursor_down_, std::nullopt).value_or(cursor_down());
    const auto input_was = top + drawn_block_top_;

    std::string out;
    if (options_.sync) {
        out += kSyncOn;
    }
    if (placed_ && cursor == Cursor::keep) {
        out += kSave;
    }
    if (std::exchange(over_other_, false)) {
        out += "\r" + std::string{kSave} + std::string{kEraseLine} + move_rows(1) +
               std::string{kEraseBelow} + std::string{kRestore};
        out += options_.asks ? kMarkPastes : ""; // a shell turns them off
    } else {
        out += placed_ ? erase_from(top) : erase_up(down);
    }
    const auto lines = lines_of(committed, options_.size.cols);
    for (const auto& [line, _] : lines.all) {
        out += options_.links.linked(line);
        out += kUnder;
    }
    auto preview = shown_preview(shown);
    const auto live = live_rows(preview, shown.block, shown.frame);
    for (std::size_t i = 0; i < live.size(); ++i) {
        out += live[i];
        if (i + 1 < live.size()) {
            out += kUnder;
        }
    }
    const auto last = top + lines.rows + live.size() - 1;
    blank_below_ = last <= rows ? rows - last : 0;
    const auto used = blank_below_ + live.size();
    const auto input = (used <= rows ? rows + 1 - used : 1) + shown.preview;
    drawn_height_ = live.size();
    drawn_block_top_ = shown.preview;
    drawn_block_ = shown.block;
    drawn_frame_ = std::move(shown.frame);
    drawn_preview_ = std::move(preview);
    layout_dirty_ = false;

    const auto at = cursor == Cursor::keep ? input_cursor() : Cell{};
    const auto to = shown.preview + 1 + at.row; // where the cursor goes in the live area
    if (cursor != Cursor::end && !placed_) {
        out += "\r" + move_rows(static_cast<std::ptrdiff_t>(to) -
                                static_cast<std::ptrdiff_t>(live.size() - 1));
        out += at.col > 0 ? std::format("\x1b[{}C", at.col) : "";
    } else if (cursor == Cursor::keep) {
        out += kRestore;
        out +=
            move_rows(static_cast<std::ptrdiff_t>(input) - static_cast<std::ptrdiff_t>(input_was));
    } else if (cursor == Cursor::input_home) {
        out += cup(input + 1, 1);
    }
    if (options_.sync) {
        out += kSyncOff;
    }
    // An open menu is the editor's: the answer has it drawn again.
    const bool menu = !drawing_ && shown.block > input_rows(input_, input_cols_).rows.size();
    if (options_.asks && cursor != Cursor::end && (!placed_ || menu)) {
        ++asked_;
        asked_down_ = to;
        out += kAskCursor;
    }
    return emit(out);
}

std::expected<void, Error> Screen::update(std::span<const std::string> committed) {
    auto shown = fit();
    const auto rows = options_.size.rows;
    const auto lines = lines_of(committed, options_.size.cols);
    // Rows above the rule: what is committed now, then the preview. What is under them moves.
    const auto was = drawn_preview_.size();
    const auto above = lines.rows + shown.preview;
    const auto frame_was = drawn_frame_.size();
    const auto to_frame = drawn_height_ - was - frame_was; // the prompt block and the rules
    const auto height = above + to_frame + shown.frame.size();
    if (!placed_ || layout_dirty_ || shown.block != drawn_block_ || height > rows) {
        return redraw(committed, input_active_ ? Cursor::keep : Cursor::end);
    }
    const auto grows = above > was ? above - was : 0;
    const auto shrinks = was > above ? was - above : 0;
    const auto had = drawn_height_ + blank_below_;
    const auto scrolls = height > had ? height - had : 0;
    const auto top = rows + 1 - had - scrolls;

    std::string out;
    if (scrolls > 0) {
        out += cup(rows, 1) + std::string(scrolls, '\n');
    }
    if (grows > 0) {
        out += cup(top + was, 1) + std::format("\x1b[{}L", grows);
    } else if (shrinks > 0) {
        out += cup(top + above, 1) + std::format("\x1b[{}M", shrinks);
    }
    // The rows [top, top + was) still hold the old preview, those after them are blank.
    const auto erase = [&](std::size_t at) {
        return at < was ? cup(top + at, 1) + std::string{kEraseLine} : std::string{};
    };
    std::size_t at = 0;
    for (const auto& [line, takes] : lines.all) {
        const auto linked = options_.links.linked(line);
        // A row that stands there already, as the preview, is not written twice. One of a line of
        // several is: only so the terminal knows that they are one line.
        if (takes != 1 || at >= was || linked != line ||
            fit_row(line) != fit_row(drawn_preview_[at])) {
            for (std::size_t i = 0; i < takes; ++i) {
                out += erase(at + i);
            }
            out += cup(top + at, 1);
            out += linked;
        }
        at += takes;
    }
    auto preview = shown_preview(shown);
    for (const auto& row : preview) {
        out += at < was ? changed(fit_row(drawn_preview_[at]), fit_row(row), top + at)
                        : cup(top + at, 1) + fit_row(row);
        ++at;
    }
    const auto frame_top = top + above + to_frame;
    for (std::size_t i = 0; i < shown.frame.size(); ++i) { // a row more is blank so far
        out += changed(
            i < frame_was ? fit_row(drawn_frame_[i]) : "", fit_row(shown.frame[i]), frame_top + i);
    }
    if (const auto end = top + height; shown.frame.size() < frame_was && end <= rows) {
        out += erase_from(end);
    }
    // The cursor goes with its row: the editor's in the input, else the last one.
    auto moved = static_cast<std::ptrdiff_t>(grows) - static_cast<std::ptrdiff_t>(scrolls) -
                 static_cast<std::ptrdiff_t>(shrinks);
    if (!input_active_) {
        moved += std::ssize(shown.frame) - static_cast<std::ptrdiff_t>(frame_was);
    }
    const bool nothing = out.empty() && moved == 0;
    out = std::string{kSave} + out + std::string{kRestore} + move_rows(moved);
    if (options_.sync) {
        out = std::string{kSyncOn} + out + std::string{kSyncOff};
    }
    // Also when nothing is written: a preview that is committed as it stands is no preview now.
    blank_below_ = had + scrolls - height;
    drawn_height_ = height - lines.rows;
    drawn_block_top_ = preview.size();
    drawn_frame_ = std::move(shown.frame);
    drawn_preview_ = std::move(preview);
    return nothing ? std::expected<void, Error>{} : emit(out);
}

std::expected<void, Error> Screen::open(std::optional<std::size_t> cursor_row) {
    const std::scoped_lock lock{mutex_};
    if (!options_.live) {
        open_ = true;
        closed_ = false;
        TerminalGuard::no_escapes();
        return append(std::exchange(early_, {}));
    }
    resized();
    const auto rows = options_.size.rows;
    placed_ = cursor_row.has_value();
    asked_ = placed_ ? 0 : 1;
    blank_below_ = rows - std::clamp<std::size_t>(cursor_row.value_or(rows), 1, rows) + 1;
    drawn_height_ = 0;
    drawn_block_top_ = 0;
    open_ = true;
    closed_ = false;
    return redraw(std::exchange(early_, {}), Cursor::end);
}

std::expected<void, Error> Screen::close() {
    const std::scoped_lock lock{mutex_};
    if (!open_) {
        return {};
    }
    resized();
    open_ = false;
    closed_ = true;
    if (!options_.live) {
        return {};
    }
    const auto rows = options_.size.rows;
    const auto top = rows + 1 - std::min(rows, blank_below_ + drawn_height_);
    const auto erase = placed_ ? erase_from(top) : erase_up(cursor_down_.value_or(cursor_down()));
    blank_below_ += drawn_height_;
    drawn_height_ = 0;
    // The title from before lol, or none where the terminal keeps no stack of them.
    const std::string title = drawn_title_.empty() ? "" : "\x1b]2;\x07\x1b[23;2t";
    drawn_title_.clear();
    TerminalGuard::title_pushed(false);
    return emit(title + erase + "\x1b[?25h");
}

bool Screen::parted(Voice voice, std::string_view first) const {
    if (blank_last_ || first.empty()) {
        return false;
    }
    switch (voice) {
    case Voice::plain:
    case Voice::asked:
        break;
    case Voice::event:
        return last_ == Voice::block || last_ == Voice::prose;
    case Voice::block:
        return last_ != Voice::plain && last_ != Voice::asked;
    case Voice::prose:
        return last_ != Voice::plain;
    case Voice::more:
        return last_ != Voice::plain && last_ != Voice::prose;
    }
    return false;
}

std::expected<void, Error> Screen::print(std::span<const std::string> lines, Voice voice) {
    const std::scoped_lock lock{mutex_};
    if (lines.empty() || closed_) {
        return {};
    }
    std::vector<std::string> safe(parted(voice, lines.front()) ? 1 : 0);
    safe.reserve(safe.size() + lines.size());
    std::ranges::transform(lines, std::back_inserter(safe), text::printable);
    last_ = voice == Voice::more ? Voice::prose : voice;
    blank_last_ = safe.back().empty();
    if (!open_) {
        std::ranges::move(safe, std::back_inserter(early_));
        return {};
    }
    if (!options_.live) { // which has echoed what was asked
        return voice == Voice::asked ? std::expected<void, Error>{} : append(safe);
    }
    resized();
    return update(safe);
}

std::expected<void, Error> Screen::append(std::span<const std::string> lines) {
    std::string out = std::exchange(prompted_, false) ? "\n" : ""; // its row stays as it is
    last_paint_.reset();
    for (const auto& line : lines) {
        out += line + "\n";
    }
    return emit(out);
}

std::expected<void, Error> Screen::append_prompt(std::chrono::steady_clock::time_point now) {
    constexpr std::chrono::milliseconds kQuiet{500};
    last_paint_ = last_paint_.value_or(now); // the first look since something was printed
    if (!input_active_ || prompted_ || now - *last_paint_ < kQuiet) {
        return {};
    }
    prompted_ = true;
    return emit(options_.prompt_marker);
}

std::expected<bool, Error> Screen::append_frame(std::size_t rows) {
    const auto shown = std::span{frame_}.first(rows);
    std::string says;
    for (const auto& row : shown) {
        std::ranges::copy_if(
            row, std::back_inserter(says), [](char c) { return c < '0' || c > '9'; });
    }
    if (rows == 0 || says == std::exchange(appended_, says)) {
        return false;
    }
    return append(shown).transform([] { return true; });
}

void Screen::learn_link(std::string name, std::string url) {
    const std::scoped_lock lock{mutex_};
    options_.links.learn(std::move(name), std::move(url));
}

void Screen::set_preview(std::span<const std::string> lines, Voice voice) {
    const std::scoped_lock lock{mutex_};
    const auto cols = window().cols;
    std::vector<std::string> rows(!lines.empty() && parted(voice, lines.front()) ? 1 : 0);
    for (const auto& line : lines) {
        const auto safe = text::printable(line);
        append_rows(rows, safe, cols);
    }
    if (const auto most = preview_most(); rows.size() > most) {
        rows.erase(rows.begin(), rows.end() - static_cast<std::ptrdiff_t>(most));
    }
    preview_ = std::move(rows);
}

void Screen::set_frame(std::vector<std::string> lines, std::size_t held) {
    std::ranges::transform(lines, lines.begin(), text::printable);
    const std::scoped_lock lock{mutex_};
    frame_ = std::move(lines);
    held_ = std::min(held, frame_.size());
}

std::expected<void, Error> Screen::set_list(const CommandList& list) {
    const std::scoped_lock lock{mutex_};
    if (list == list_) {
        return {};
    }
    list_ = list;
    resized();
    return open_ && options_.live ? update({}) : std::expected<void, Error>{};
}

bool Screen::shows_list() const {
    const std::scoped_lock lock{mutex_};
    return !list_.empty() && fit().frame.size() > held_;
}

void Screen::set_title(std::string_view title) {
    const std::scoped_lock lock{mutex_};
    auto next = text::sanitize(title);
    title_moved_ = title_moved_ || next != title_;
    title_ = std::move(next);
}

std::expected<void, Error> Screen::paint_locked() {
    if (title_ != drawn_title_ || title_moved_) {
        const std::string keep = drawn_title_.empty() ? "\x1b[22;2t" : "";
        if (!keep.empty()) {
            TerminalGuard::title_pushed(true);
        }
        auto osc = keep + "\x1b]2;" + title_ + "\x07";
        if (auto r = emit(osc); !r) {
            return r;
        }
        drawn_title_ = title_;
        title_moved_ = false;
    }
    ++frames_;
    resized();
    return update({});
}

std::expected<bool, Error> Screen::tick(std::chrono::steady_clock::time_point now) {
    const std::scoped_lock lock{mutex_};
    if (!open_) {
        return false;
    }
    if (!options_.live) {
        auto drawn = append_frame(held_);
        return drawn ? append_prompt(now).transform([&] { return *drawn; }) : drawn;
    }
    // A frame is worth nothing to a terminal that still has older ones to take.
    if (const auto ready = sink_.caught_up(); !ready || !*ready) {
        return ready;
    }
    const bool moved = resized();
    const auto shown = fit();
    const bool pending = layout_dirty_ || shown.frame != drawn_frame_ ||
                         shown_preview(shown) != drawn_preview_ || title_ != drawn_title_ ||
                         title_moved_;
    // A new size is drawn at once: the next one is told from what is on the screen by then.
    if (!moved && (!pending || (last_paint_ && now - *last_paint_ < options_.min_frame))) {
        return false;
    }
    last_paint_ = now;
    if (auto r = paint_locked(); !r) {
        return std::unexpected(std::move(r.error()));
    }
    return true;
}

std::expected<void, Error> Screen::paint_now() {
    const std::scoped_lock lock{mutex_};
    if (!open_) {
        return {};
    }
    if (!options_.live) {
        return append_frame(frame_.size()).transform([](bool) {});
    }
    return paint_locked();
}

std::expected<void, Error> Screen::bell() {
    const std::scoped_lock lock{mutex_};
    return emit("\a");
}

std::expected<void, Error> Screen::begin_input() {
    const std::scoped_lock lock{mutex_};
    if (!options_.live) {
        input_active_ = true;
        return {};
    }
    if (auto r = sink_.catch_up(); !r) {
        return r;
    }
    resized();
    cursor_down_ = cursor_down_.value_or(cursor_down());
    input_active_ = true;
    input_.clear();
    input_cols_ = options_.size.cols;
    editor_ = {.row = 0, .col = text::width(options_.prompt_marker)}; // once it drew that
    block_rows_ = 1;
    if (!open_) {
        return {};
    }
    return redraw({}, Cursor::input_home);
}

std::expected<std::size_t, Error> Screen::editor_draws(std::string_view input, std::size_t rows) {
    const std::scoped_lock lock{mutex_};
    if (auto r = sink_.catch_up(); !r) {
        return std::unexpected(std::move(r.error()));
    }
    resized();
    if (input_cols_ != options_.size.cols) { // it lays it out anew, from where its cursor went
        editor_ = input_rows(input_, input_cols_).cursor;
        input_cols_ = options_.size.cols;
    }
    input_ = input;
    drawing_ = true;
    if (auto r = give_rows(rows); !r) {
        return std::unexpected(std::move(r.error()));
    }
    return max_block_rows();
}

std::expected<void, Error> Screen::editor_drew(std::size_t rows, Cell cursor) {
    const std::scoped_lock lock{mutex_};
    editor_ = cursor;
    drawing_ = false;
    resized();
    return give_rows(rows);
}

std::expected<void, Error> Screen::give_rows(std::size_t rows) {
    block_rows_ = std::max(rows, 1UZ);
    const bool same = !layout_dirty_ && fit().block == drawn_block_;
    return !open_ || !input_active_ || same ? std::expected<void, Error>{}
                                            : redraw({}, Cursor::keep);
}

std::expected<void, Error> Screen::end_input() {
    const std::scoped_lock lock{mutex_};
    if (!options_.live) {
        input_active_ = prompted_ = false; // Enter ended its row
        return {};
    }
    resized();
    cursor_down_ = cursor_down_.value_or(cursor_down()) + 1; // the editor ended its last row
    input_active_ = false;
    input_.clear();
    list_ = {};
    block_rows_ = 0;
    if (!open_) {
        return {};
    }
    return redraw({}, Cursor::end);
}

bool Screen::fits_input(std::string_view input) const {
    const std::scoped_lock lock{mutex_};
    return input_rows(input, options_.size.cols).rows.size() <= max_block_rows();
}

void Screen::cursor_at(std::size_t row) {
    const std::scoped_lock lock{mutex_};
    if (asked_ == 0) {
        return;
    }
    --asked_;
    if (asked_ > 0 || placed_ || !open_) {
        return; // only the last answer is about what is on the screen now
    }
    if (row > asked_down_ && row - asked_down_ + drawn_height_ <= options_.size.rows + 1) {
        blank_below_ = options_.size.rows + 1 - (row - asked_down_) - drawn_height_;
        placed_ = true;
    }
}

// lol was stopped, and a shell wrote where its cursor is now: what lol drew stays above that, and
// the live area is drawn anew from there, as on a terminal lol just came to.
bool Screen::taken() {
    const auto times = sink_.taken();
    if (times == std::exchange(taken_, times) || !open_) {
        return false;
    }
    drawn_height_ = 0;
    drawn_block_top_ = 0;
    drawn_frame_.clear();
    drawn_preview_.clear();
    cursor_down_ = 0;
    asked_ = 0; // an answer still owed went to the shell
    placed_ = false;
    over_other_ = true;
    layout_dirty_ = true;
    title_moved_ = true; // the shell has its own
    return true;
}

bool Screen::resized() {
    const bool anew = taken();
    const auto size = window();
    if (size == options_.size) {
        return anew;
    }
    if (open_ && !anew) {
        cursor_down_ = cursor_down_at(size.cols);
        placed_ = false;
        layout_dirty_ = true;
    }
    options_.size = size;
    if (input_active_) { // a narrower row holds less of it
        block_rows_ = std::max(block_rows_, input_rows(input_, input_cols_).rows.size());
    }
    return open_;
}

std::expected<void, Error> Screen::relayout() {
    const std::scoped_lock lock{mutex_};
    resized();
    return open_ && options_.live ? redraw({}, input_active_ ? Cursor::keep : Cursor::end)
                                  : std::expected<void, Error>{};
}

// The editor's cursor in the input's rows on screen, as the terminal wrapped them.
Cell Screen::input_cursor() const {
    auto at = input_rows(input_, input_cols_).cursor;
    at.row = std::min(at.row, std::max(drawn_block_, 1UZ) - 1);
    return at;
}

std::size_t Screen::cursor_down() const {
    return input_active_ ? drawn_block_top_ + 1 + input_cursor().row
                         : std::max(drawn_height_, 1UZ) - 1;
}

// cursor_down() once the window is `cols` wide: a terminal wraps the rows that are too long for it
// and keeps the cursor on its character. One that cuts them keeps it on its row.
std::size_t Screen::cursor_down_at(std::size_t cols) const {
    if (!options_.wraps_anew) {
        return cursor_down();
    }
    const auto drawn = live_rows(drawn_preview_, drawn_block_, drawn_frame_);
    const auto at = std::min(cursor_down(), drawn.size() - 1);
    std::size_t down = 0;
    for (std::size_t i = 0; i < at; ++i) {
        down += text::split_cols(drawn[i], cols).size();
    }
    const auto own = text::split_cols(drawn[at], cols).size() - 1;
    return down + (input_active_ ? std::min(input_cursor().col / cols, own) : own);
}

Size Screen::size() const {
    const std::scoped_lock lock{mutex_};
    return window();
}

Size Screen::window() const {
    return sink_.size().value_or(options_.size);
}

std::size_t Screen::frames() const {
    const std::scoped_lock lock{mutex_};
    return frames_;
}

} // namespace lol::ui
