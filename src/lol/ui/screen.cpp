#include "lol/ui/screen.hpp"

#include "lol/ui/terminal.hpp"
#include "lol/ui/text.hpp"

#include <algorithm>
#include <format>
#include <iterator>
#include <limits>
#include <optional>
#include <thread>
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
constexpr std::string_view kDown = "\x1b" // one row, in the same column; the last one scrolls
                                   "D";
constexpr std::string_view kCut = "\x1b[?7l"; // what is longer than a row
constexpr std::string_view kWrap = "\x1b[?7h";
constexpr std::string_view kAskCursor = "\x1b[6n";
constexpr std::string_view kMarkPastes = "\x1b[?2004h";

// Moves the cursor down `n` rows, up when negative.
std::string move_rows(std::ptrdiff_t n) {
    return n > 0 ? std::format("\x1b[{}B", n) : n < 0 ? std::format("\x1b[{}A", -n) : "";
}

// Clears from the start of the row `up` over the cursor's to the screen's end; nothing is under the
// cursor's row when `up` is 0. Not in one go: tmux takes that for a cleared screen when it begins
// in the first row, and keeps what was on it, a dead live area, in its history.
std::string erase_up(std::size_t up) {
    auto out = move_rows(-static_cast<std::ptrdiff_t>(up)) + "\r" + std::string{kEraseLine};
    if (up > 0) {
        out += move_rows(1) + std::string{kEraseBelow} + move_rows(-1);
    }
    return out;
}

// Writes into rows counted from the live area's first one, beginning at the cursor's.
class Pen {
public:
    explicit Pen(std::size_t row) : row_(row) {}

    void to(std::size_t row, std::size_t col = 0) {
        out_ += move_rows(static_cast<std::ptrdiff_t>(row) - static_cast<std::ptrdiff_t>(row_));
        out_ += col == 0 ? "\r" : std::format("\x1b[{}G", col + 1);
        row_ = row;
    }

    void write(std::string_view bytes) { out_ += bytes; }

    // `line`, which the terminal wraps so that it takes `rows`.
    void write_line(std::string_view line, std::size_t rows) {
        out_ += line;
        row_ += rows - 1;
    }

    // What `changes` writes is cut at the window's edge. Should that be narrower by now, a row that
    // wrapped there would move the others.
    template <class Changes>
    void cut(Changes changes) {
        const auto before = std::exchange(out_, {});
        changes();
        out_ = out_.empty() ? before : before + std::string{kCut} + out_ + std::string{kWrap};
    }

    // Back to where the cursor was saved, in `row`.
    void restore(std::size_t row) {
        out_ += kRestore;
        row_ = row;
    }

    [[nodiscard]] const std::string& out() const { return out_; }

private:
    std::string out_;
    std::size_t row_;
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
        if (!text::same_everywhere(glyph)) {
            return std::nullopt;
        }
        out.push_back({.glyph = glyph, .look = look});
        if (text::width(glyph) == 2) {
            out.push_back({.glyph = {}, .look = look});
        }
        row.remove_prefix(glyph.size());
    }
    return out;
}

// Makes `was`, which stands in `row`, into `now`: writes the columns that differ and no other. A
// row `over` the cursor that gets shorter is written whole: in tmux the part that is cleared still
// counts when a narrower window wraps the row, and the live area's first row is counted by that.
void change(Pen& pen, std::string_view was, std::string_view now, std::size_t row, bool over) {
    if (was == now) {
        return;
    }
    const auto old = columns_of(was);
    const auto next = columns_of(now);
    if (!old || !next || (over && next->size() < old->size())) {
        pen.to(row);
        pen.write(kEraseLine);
        pen.write(now);
        return;
    }
    const auto same = [&](std::size_t c) { return c < old->size() && (*old)[c] == (*next)[c]; };
    for (std::size_t c = 0; c < next->size(); ++c) {
        if (same(c)) {
            continue;
        }
        pen.to(row, c);
        Look look;
        for (; c < next->size() && (!same(c) || (*next)[c].glyph.empty()); ++c) {
            const auto& column = (*next)[c];
            if (column.look != look) {
                look = column.look;
                pen.write(look.sgr());
            }
            pen.write(column.glyph);
        }
        pen.write(look == Look{} ? "" : Look{}.sgr());
    }
    if (next->size() < old->size()) {
        pen.to(row, next->size());
        pen.write(kEraseRight);
    }
}

bool ascii(std::string_view s) noexcept {
    return std::ranges::all_of(s, [](char c) { return static_cast<unsigned char>(c) < 0x80; });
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

Screen::Screen(Sink& sink, Options options)
    : sink_(sink)
    , options_(std::move(options))
    , told_{.size = options_.size, .changes = sink.resizes()} {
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
        return text::without_end_blanks(row);
    }
    return text::truncate(text::strip_ansi(row), options_.size.cols);
}

// As the line editor lays it out in `laid` columns, each row then wrapped by a terminal of `cols`
// that is narrower now, and counted as the editor counts them: its wrap mark takes two columns, and
// the cursor behind the input one.
Screen::Input Screen::input_rows(std::string_view input, std::size_t laid, std::size_t cols) const {
    std::vector<std::string> rows;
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
            if (cuts_ && row.size() > 1) {
                row.resize(1);
                row.front() += ' '; // as a last one ends
            }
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

std::size_t Screen::held_room() const {
    return options_.live ? frame_room() : std::numeric_limits<std::size_t>::max();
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
        auto input = input_rows(input_, input_cols_, options_.size.cols);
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
    const auto down = std::exchange(cursor_down_, std::nullopt).value_or(cursor_down());
    const bool anew = std::exchange(layout_dirty_, false);

    std::string out;
    if (options_.sync) {
        out += kSyncOn;
    }
    if (std::exchange(over_other_, false)) {
        out += "\r" + std::string{kSave} + std::string{kEraseLine} + move_rows(1) +
               std::string{kEraseBelow} + std::string{kRestore};
        out += options_.asks ? kMarkPastes : ""; // a shell turns them off
    } else {
        out += erase_up(down);
    }
    const auto lines = lines_of(committed, options_.size.cols);
    for (const auto& [line, _] : lines.all) {
        out += options_.links.linked(line);
        out += kUnder;
    }
    auto preview = shown_preview(shown);
    const auto live = live_rows(preview, shown.block, shown.frame);
    drawn_height_ = live.size();
    drawn_block_top_ = shown.preview;
    drawn_block_ = shown.block;
    drawn_frame_ = std::move(shown.frame);
    drawn_preview_ = std::move(preview);

    // Where the cursor goes in the live area. The rows under it are cut, should the window be
    // narrower by now: the way back up from the last one is that many rows then, too.
    const bool stays = cursor == Cursor::end;
    const auto at = cursor == Cursor::keep ? input_cursor() : Cell{};
    const auto to = stays ? live.size() - 1 : shown.preview + 1 + at.row;
    for (std::size_t i = 0; i < live.size(); ++i) {
        out += i == to + 1 ? kCut : "";
        out += live[i];
        out += i + 1 < live.size() ? kUnder : "";
    }
    if (!stays) {
        out += kWrap;
        out += "\r" + move_rows(static_cast<std::ptrdiff_t>(to) - std::ssize(live) + 1);
        out += at.col > 0 ? std::format("\x1b[{}C", at.col) : "";
    }
    if (options_.sync) {
        out += kSyncOff;
    }
    // The answer has the editor lay the input out for the new width, and draw an open menu, which
    // is its own, again.
    const bool menu =
        !lent_ && shown.block > input_rows(input_, input_cols_, options_.size.cols).rows.size();
    if (options_.asks && !stays && (anew || menu)) {
        out += kAskCursor;
    }
    return emit(out);
}

std::expected<void, Error> Screen::update(std::span<const std::string> committed) {
    auto shown = fit();
    const auto lines = lines_of(committed, options_.size.cols);
    // Rows above the rule: what is committed now, then the preview. What is under them moves.
    const auto was = drawn_preview_.size();
    const auto above = lines.rows + shown.preview;
    const auto frame_was = drawn_frame_.size();
    const auto frame = shown.frame.size();
    const auto to_frame = drawn_height_ - was - frame_was; // the prompt block and the rules
    const auto height = above + to_frame + frame;
    if (layout_dirty_ || shown.block != drawn_block_ || height > options_.size.rows) {
        return redraw(committed, input_active_ ? Cursor::keep : Cursor::end);
    }
    const auto grows = above > was ? above - was : 0;
    const auto shrinks = was > above ? was - above : 0;

    const auto from = cursor_down();
    Pen pen{from};
    if (frame < frame_was) { // before what is over them may push the last ones off the screen
        pen.to(was + to_frame + frame);
        pen.write(kEraseBelow);
    }
    if (grows > 0) {
        pen.to(was);
        pen.write(std::format("\x1b[{}L", grows));
    } else if (shrinks > 0) {
        pen.to(above);
        pen.write(std::format("\x1b[{}M", shrinks));
    }
    // The rows up to `was` still hold the old preview, those after them are blank.
    std::size_t at = 0;
    for (const auto& [line, takes] : lines.all) {
        const auto linked = options_.links.linked(line);
        // A row that stands there already, as the preview, is not written twice. One of a line of
        // several is: only so the terminal knows that they are one line. And one that is not plain
        // ASCII: a terminal that counts its columns otherwise has it wrong, and it stays.
        if (takes != 1 || at >= was || linked != line || !ascii(line) ||
            fit_row(line) != fit_row(drawn_preview_[at])) {
            for (auto i = std::min(at + takes, std::max(was, at)); i-- > at;) {
                pen.to(i);
                pen.write(kEraseLine);
            }
            pen.to(at);
            pen.write_line(linked, takes);
        }
        at += takes;
    }
    auto preview = shown_preview(shown);
    for (const auto& row : preview) {
        const auto old = at < was ? fit_row(drawn_preview_[at]) : "";
        change(pen, old, fit_row(row), at++, /*over=*/true);
    }
    if (!pen.out().empty()) {
        pen.restore(from); // whatever a line took in a window that is narrower by now
    }
    const auto frame_top = above + to_frame;
    pen.cut([&] {
        for (std::size_t i = 0; i < frame; ++i) { // a row more is blank so far
            const auto old = i < frame_was ? fit_row(drawn_frame_[i]) : "";
            change(pen, old, fit_row(shown.frame[i]), frame_top + i, /*over=*/!input_active_);
        }
    });
    // The cursor goes with its row: the editor's in the input, else to the end of the last one.
    const auto to = input_active_ ? from + grows - shrinks : height - 1;
    const auto end_of = [this](const std::vector<std::string>& rows) {
        const auto cols = options_.size.cols;
        return rows.empty() ? cols : std::min(text::width(fit_row(rows.back())) + 1, cols);
    };
    const auto end = end_of(shown.frame);
    const bool moves = to != from || (!input_active_ && end != end_of(drawn_frame_));
    std::string out;
    if (const auto more = height > drawn_height_ ? height - drawn_height_ : 0; more > 0) {
        // Room under the live area, wherever on the screen that is: down over its last row, which
        // scrolls when there is none, and up again.
        const auto rows = drawn_height_ - 1 - from + more;
        for (std::size_t i = 0; i < rows; ++i) {
            out += kDown;
        }
        out += move_rows(-static_cast<std::ptrdiff_t>(rows));
    }
    if (!pen.out().empty() || moves) {
        out += std::string{kSave} + pen.out() + std::string{kRestore} +
               move_rows(static_cast<std::ptrdiff_t>(to) - static_cast<std::ptrdiff_t>(from));
        out += moves && !input_active_ ? std::format("\x1b[{}G", end) : "";
    }
    const bool nothing = out.empty();
    if (options_.sync) {
        out = std::string{kSyncOn} + out + std::string{kSyncOff};
    }
    // Also when nothing is written: a preview that is committed as it stands is no preview now.
    drawn_height_ = height - lines.rows;
    drawn_block_top_ = preview.size();
    drawn_frame_ = std::move(shown.frame);
    drawn_preview_ = std::move(preview);
    return nothing ? std::expected<void, Error>{} : emit(out);
}

std::expected<void, Error> Screen::open() {
    const std::scoped_lock lock{mutex_};
    moving(); // takes the size it has now
    open_ = true;
    closed_ = false;
    if (!options_.live) {
        TerminalGuard::no_escapes();
        return append(std::exchange(waiting_, {}));
    }
    drawn_height_ = 0;
    drawn_block_top_ = 0;
    return redraw(std::exchange(waiting_, {}), Cursor::end);
}

std::expected<void, Error> Screen::close() {
    std::unique_lock lock{mutex_};
    if (!open_) {
        return {};
    }
    std::expected<void, Error> said;
    if (options_.live) {
        await_rest(lock);
        if (!waiting_.empty()) { // no tick comes any more
            said = update(std::exchange(waiting_, {}));
        }
    }
    open_ = false;
    closed_ = true;
    if (!options_.live || !said) {
        return said;
    }
    const auto erase = erase_up(std::exchange(cursor_down_, std::nullopt).value_or(cursor_down()));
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
    if (open_ && !options_.live) { // which has echoed what was asked
        return voice == Voice::asked ? std::expected<void, Error>{} : append(safe);
    }
    std::ranges::move(safe, std::back_inserter(waiting_));
    if (!open_ || lent_ || !rested(std::chrono::steady_clock::now())) {
        return {};
    }
    return update(std::exchange(waiting_, {}));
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
    const bool draws = open_ && options_.live && !lent_ && rested(std::chrono::steady_clock::now());
    return draws ? update({}) : std::expected<void, Error>{}; // else a tick() does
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
    ++frames_;
    auto painted = update(std::exchange(waiting_, {}));
    // After the text: whoever waits for the title or the bell looks at the screen then.
    if (painted && (title_ != drawn_title_ || title_moved_)) {
        const std::string keep = drawn_title_.empty() ? "\x1b[22;2t" : "";
        if (!keep.empty()) {
            TerminalGuard::title_pushed(true);
        }
        painted = emit(keep + "\x1b]2;" + title_ + "\x07");
        if (painted) {
            drawn_title_ = title_;
            title_moved_ = false;
        }
    }
    if (painted && std::exchange(rings_, false)) {
        painted = emit("\a");
    }
    return painted;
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
    owes_ = true;
    if (lent_) {
        // Of its prompt and the end of its last row the editor does not say that they are written.
        constexpr std::chrono::milliseconds kWritten{100};
        lent_since_ = unsaid_ ? lent_since_.value_or(now) : now; // the first look since
        if (now - *lent_since_ < kWritten) {
            return false;
        }
        lent_ = false;
    }
    // A frame is worth nothing to a terminal that still has older ones to take.
    if (const auto ready = sink_.caught_up(); !ready || !*ready) {
        return ready;
    }
    if (!rested(now)) {
        return false;
    }
    const bool at_once = layout_dirty_ || !waiting_.empty();
    const auto shown = fit();
    const bool pending = rings_ || layout_dirty_ || shown.frame != drawn_frame_ ||
                         shown_preview(shown) != drawn_preview_ || title_ != drawn_title_ ||
                         title_moved_;
    if (!at_once && !pending) {
        owes_ = false;
        return false;
    }
    if (!at_once && last_paint_ && now - *last_paint_ < options_.min_frame) {
        return false;
    }
    last_paint_ = now;
    if (auto r = paint_locked(); !r) {
        return std::unexpected(std::move(r.error()));
    }
    return true;
}

bool Screen::owes_frame() const {
    const std::scoped_lock lock{mutex_};
    return owes_;
}

std::expected<void, Error> Screen::paint_now() {
    std::unique_lock lock{mutex_};
    if (!open_) {
        return {};
    }
    if (!options_.live) {
        return append_frame(frame_.size()).transform([](bool) {});
    }
    await_rest(lock);
    return lent_ ? std::expected<void, Error>{} : paint_locked(); // else by the next tick()
}

std::expected<void, Error> Screen::bell() {
    const std::scoped_lock lock{mutex_};
    if (!options_.live) {
        return {};
    }
    rings_ = lent_; // then it rings with the next frame
    return lent_ ? std::expected<void, Error>{} : emit("\a");
}

std::expected<void, Error> Screen::hand_over(std::unique_lock<std::mutex>& lock) {
    lent_ = true;
    unsaid_ = false;
    lock.unlock();
    auto took_all = sink_.catch_up();
    lock.lock();
    return took_all;
}

std::expected<void, Error> Screen::lend() {
    std::unique_lock lock{mutex_};
    if (!options_.live) {
        return {};
    }
    auto done = hand_over(lock);
    unsaid_ = true;
    lent_since_.reset();
    return done;
}

std::expected<void, Error> Screen::begin_input() {
    std::unique_lock lock{mutex_};
    if (!options_.live) {
        input_active_ = true;
        return {};
    }
    if (auto r = hand_over(lock); !r) {
        return r;
    }
    await_rest(lock);
    cursor_down_ = cursor_down_.value_or(cursor_down());
    input_active_ = true;
    input_.clear();
    input_cols_ = options_.size.cols;
    editor_ = {.row = 0, .col = text::width(options_.prompt_marker)}; // once it drew that
    block_rows_ = 1;
    auto done = open_ ? redraw(std::exchange(waiting_, {}), Cursor::input_home)
                      : std::expected<void, Error>{};
    if (done) {
        done = hand_over(lock);
    }
    lent_ = false;
    return done;
}

std::expected<std::size_t, Error> Screen::editor_draws(std::string_view input, std::size_t rows) {
    std::unique_lock lock{mutex_};
    const auto laid = window().cols; // it has just looked, too
    if (auto r = hand_over(lock); !r) {
        return std::unexpected(std::move(r.error()));
    }
    await_rest(lock);
    if (input_cols_ != laid) { // it lays it out anew, from where its cursor went
        editor_ = input_rows(input_, input_cols_, laid).cursor;
        input_cols_ = laid;
    }
    input_ = input;
    // The window rested at another width: what the editor writes now is for the one before. A row
    // that is cut is one row, as the editor counts it.
    cuts_ = laid != options_.size.cols;
    layout_dirty_ = layout_dirty_ || cuts_;
    auto r = give_rows(rows);
    if (r && cuts_) {
        r = emit(std::string{kCut});
    }
    if (r) {
        r = hand_over(lock);
    }
    if (!r) {
        return std::unexpected(std::move(r.error()));
    }
    return max_block_rows();
}

std::expected<void, Error> Screen::editor_drew(std::size_t rows, Cell cursor) {
    const std::scoped_lock lock{mutex_};
    editor_ = cursor;
    lent_ = false;
    if (cuts_) { // whole again; the terminal's answer has the editor lay it out for this window
        cursor_down_ = cursor_down();
        cuts_ = false;
        block_rows_ = input_rows(input_, input_cols_, options_.size.cols).rows.size();
        layout_dirty_ = true;
        const auto wrap = emit(std::string{kWrap});
        return wrap && open_ ? redraw(std::exchange(waiting_, {}), Cursor::keep) : wrap;
    }
    return give_rows(rows);
}

std::expected<void, Error> Screen::give_rows(std::size_t rows) {
    block_rows_ = std::max(rows, 1UZ);
    if (!open_ || !input_active_ || !rested(std::chrono::steady_clock::now())) {
        return {};
    }
    const auto lines = std::exchange(waiting_, {});
    if (layout_dirty_ || fit().block != drawn_block_) {
        return redraw(lines, Cursor::keep);
    }
    return lines.empty() ? std::expected<void, Error>{} : update(lines);
}

std::expected<void, Error> Screen::end_input() {
    std::unique_lock lock{mutex_};
    if (!options_.live) {
        input_active_ = prompted_ = false; // Enter ended its row
        return {};
    }
    // The editor ended its last row: until that is counted nobody else draws.
    lent_ = true;
    unsaid_ = false;
    await_rest(lock);
    lent_ = false;
    cursor_down_ = cursor_down_.value_or(cursor_down()) + 1;
    input_active_ = false;
    input_.clear();
    list_ = {};
    block_rows_ = 0;
    if (!open_) {
        return {};
    }
    return redraw(std::exchange(waiting_, {}), Cursor::end);
}

bool Screen::fits_input(std::string_view input) const {
    const std::scoped_lock lock{mutex_};
    return input_rows(input, options_.size.cols, options_.size.cols).rows.size() <=
           max_block_rows();
}

// lol was stopped, and a shell wrote where its cursor is now: what lol drew stays above that, and
// the live area is drawn anew from there, as on a terminal lol just came to.
void Screen::taken() {
    drawn_height_ = 0;
    drawn_block_top_ = 0;
    drawn_frame_.clear();
    drawn_preview_.clear();
    cursor_down_ = 0;
    options_.size = told_.size;
    moving_ = false;
    moving_since_.reset();
    over_other_ = true;
    layout_dirty_ = true;
    title_moved_ = true; // the shell has its own
}

bool Screen::moving() {
    const Told now{.size = window(), .changes = sink_.resizes()};
    if (!open_) { // nothing is drawn yet
        told_ = now;
        options_.size = now.size;
        taken_ = sink_.taken();
        return false;
    }
    if (now != told_) {
        told_ = now;
        moving_ = true;
        still_since_.reset();
    }
    if (const auto times = sink_.taken(); times != std::exchange(taken_, times)) {
        taken();
    }
    return moving_;
}

bool Screen::rested(std::chrono::steady_clock::time_point now) {
    if (!moving()) {
        return true;
    }
    still_since_ = still_since_.value_or(now);
    moving_since_ = moving_since_.value_or(now);
    const bool still = now - *still_since_ >= options_.rest;
    if (!still && now - *moving_since_ < options_.at_most) {
        return false;
    }
    if (!over_other_) {
        // In a window that does not rest the size may be another by now. Of the rows it can have
        // had over the cursor these are the fewest: what is erased is the live area's, no text.
        cursor_down_ = still ? cursor_down_at(told_.size.cols) : cursor_down();
    }
    options_.size = told_.size;
    if (input_active_) { // a narrower row holds less of it
        block_rows_ =
            std::max(block_rows_, input_rows(input_, input_cols_, options_.size.cols).rows.size());
    }
    layout_dirty_ = true;
    moving_ = false;
    still_since_.reset();
    moving_since_.reset();
    return true;
}

void Screen::await_rest(std::unique_lock<std::mutex>& lock) {
    constexpr std::chrono::milliseconds kLook{10};
    while (!rested(std::chrono::steady_clock::now())) {
        lock.unlock();
        std::this_thread::sleep_for(kLook);
        lock.lock();
    }
}

std::expected<void, Error> Screen::relayout() {
    std::unique_lock lock{mutex_};
    if (lent_) {
        layout_dirty_ = true; // whoever draws next does it
        return {};
    }
    await_rest(lock);
    return open_ && options_.live ? redraw({}, input_active_ ? Cursor::keep : Cursor::end)
                                  : std::expected<void, Error>{};
}

// The editor's cursor in the input's rows on screen, as the terminal wrapped them.
Cell Screen::input_cursor() const {
    auto at = input_rows(input_, input_cols_, options_.size.cols).cursor;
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
