#include "lol/ui/screen.hpp"

#include "lol/ui/text.hpp"

#include <algorithm>
#include <format>
#include <iterator>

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

std::string cup(std::size_t row, std::size_t col) {
    return std::format("\x1b[{};{}H", row, col);
}

// Screen rows of one logical line: split at newlines, then where the terminal would wrap.
void append_rows(std::vector<std::string>& rows, std::string_view line, std::size_t cols) {
    auto parts = text::lines(line);
    if (parts.empty()) {
        parts.emplace_back();
    }
    for (const auto part : parts) {
        for (auto& r : text::split_cols(part, cols)) {
            rows.push_back(std::move(r));
        }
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
        return std::string{row};
    }
    return text::truncate(text::strip_ansi(row), options_.size.cols);
}

std::vector<std::string> Screen::input_rows(std::string_view input) const {
    std::vector<std::string> rows;
    const auto marker_cols = text::width(options_.prompt_marker);
    const auto marker = options_.style.paint(Tone::green, options_.prompt_marker);
    const auto cont = std::string(marker_cols, ' ');
    auto segments = text::lines(input);
    if (segments.empty() || input.ends_with('\n')) {
        segments.emplace_back();
    }
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const auto head = i == 0 ? marker : cont;
        for (auto& r : text::split_cols(head + std::string{segments[i]}, options_.size.cols)) {
            rows.push_back(std::move(r));
        }
    }
    return rows;
}

void Screen::clamp_rows() {
    // The live area never takes the whole screen: at least one row of scrollback stays visible.
    const auto max_live = options_.size.rows > 1 ? options_.size.rows - 1 : 1;
    const auto block = input_active_ ? 1 + block_rows_ : 0;
    const auto fixed = block + 1; // the prompt block and the frame's rule
    const auto room = max_live > fixed ? max_live - fixed : 0;
    if (frame_.size() > room) {
        frame_.resize(room);
    }
    const auto preview_room = std::min(kPreviewMaxRows, room - frame_.size());
    if (preview_.size() > preview_room) {
        preview_.erase(preview_.begin(),
                       preview_.begin() +
                           static_cast<std::ptrdiff_t>(preview_.size() - preview_room));
    }
}

std::vector<std::string> Screen::live_rows() const {
    const auto& st = options_.style;
    const auto rule = st.paint(Tone::dim, text::repeat("─", options_.size.cols));
    std::vector<std::string> in;
    if (input_active_) {
        in = input_rows(input_);
        in.resize(std::max(in.size(), block_rows_));
    }
    std::vector<std::string> rows;
    rows.reserve(preview_.size() + 1 + in.size() + 1 + frame_.size());
    for (const auto& p : preview_) {
        rows.push_back(st.paint(Tone::dim, fit_row(p)));
    }
    if (input_active_) {
        rows.push_back(rule);
        std::ranges::move(in, std::back_inserter(rows));
    }
    rows.push_back(rule);
    for (const auto& f : frame_) {
        rows.push_back(fit_row(f));
    }
    return rows;
}

std::expected<void, Error> Screen::redraw(std::span<const std::string> committed, Cursor cursor) {
    clamp_rows();
    const auto rows = options_.size.rows;
    const auto top = rows + 1 - std::min(rows, blank_below_ + drawn_height_);

    std::string out;
    if (options_.sync) {
        out += kSyncOn;
    }
    if (cursor == Cursor::keep) {
        out += kSave;
    }
    out += cup(top, 1);
    out += kEraseBelow;
    std::vector<std::string> rows_out;
    for (const auto& line : committed) {
        append_rows(rows_out, line, options_.size.cols);
    }
    for (const auto& r : rows_out) {
        out += r;
        out += "\r\n";
    }
    const auto printed = rows_out.size();
    const auto live = live_rows();
    for (std::size_t i = 0; i < live.size(); ++i) {
        out += live[i];
        if (i + 1 < live.size()) {
            out += "\r\n";
        }
    }
    const auto last = top + printed + live.size() - 1;
    blank_below_ = last <= rows ? rows - last : 0;
    const auto new_top = rows + 1 - blank_below_ - live.size();
    const auto block_top = new_top + preview_.size();

    switch (cursor) {
    case Cursor::keep: {
        out += kRestore;
        const auto old_block = static_cast<std::ptrdiff_t>(top + drawn_block_top_);
        const auto delta = static_cast<std::ptrdiff_t>(block_top) - old_block;
        if (delta > 0) {
            out += std::format("\x1b[{}B", delta);
        } else if (delta < 0) {
            out += std::format("\x1b[{}A", -delta);
        }
        break;
    }
    case Cursor::input_home:
        out += cup(block_top + 1, 1);
        break;
    case Cursor::end:
        break;
    }
    if (options_.sync) {
        out += kSyncOff;
    }
    drawn_height_ = live.size();
    drawn_block_top_ = preview_.size();
    drawn_frame_ = frame_;
    layout_dirty_ = false;
    return emit(std::move(out));
}

std::expected<void, Error> Screen::open(std::size_t cursor_row) {
    const std::scoped_lock lock{mutex_};
    const auto rows = options_.size.rows;
    cursor_row = std::clamp<std::size_t>(cursor_row, 1, rows);
    blank_below_ = rows - cursor_row + 1;
    drawn_height_ = 0;
    drawn_block_top_ = 0;
    open_ = true;
    return redraw({}, Cursor::end);
}

std::expected<void, Error> Screen::close() {
    const std::scoped_lock lock{mutex_};
    if (!open_) {
        return {};
    }
    open_ = false;
    const auto rows = options_.size.rows;
    const auto top = rows + 1 - std::min(rows, blank_below_ + drawn_height_);
    blank_below_ += drawn_height_;
    drawn_height_ = 0;
    return emit(cup(top, 1) + std::string{kEraseBelow} + "\x1b[?25h");
}

std::expected<void, Error> Screen::print(std::span<const std::string> lines) {
    const std::scoped_lock lock{mutex_};
    if (!open_ || lines.empty()) {
        return {};
    }
    return redraw(lines, input_active_ ? Cursor::keep : Cursor::end);
}

void Screen::set_preview(std::span<const std::string> lines) {
    const std::scoped_lock lock{mutex_};
    std::vector<std::string> rows;
    for (const auto& l : lines) {
        if (!l.empty()) { // nothing open: no preview row
            append_rows(rows, text::sanitize(l), options_.size.cols);
        }
    }
    if (rows.size() > kPreviewMaxRows) {
        rows.erase(rows.begin(),
                   rows.begin() + static_cast<std::ptrdiff_t>(rows.size() - kPreviewMaxRows));
    }
    if (rows != preview_) {
        preview_ = std::move(rows);
        layout_dirty_ = true;
    }
}

void Screen::set_frame(std::vector<std::string> lines) {
    const std::scoped_lock lock{mutex_};
    if (lines.size() != frame_.size()) {
        layout_dirty_ = true;
    }
    frame_ = std::move(lines);
}

void Screen::set_title(std::string_view title) {
    const std::scoped_lock lock{mutex_};
    title_ = text::sanitize(title);
}

std::expected<void, Error> Screen::paint_locked() {
    if (title_ != drawn_title_) {
        auto osc = "\x1b]2;" + title_ + "\x07";
        if (auto r = emit(std::move(osc)); !r) {
            return r;
        }
        drawn_title_ = title_;
    }
    ++frames_;
    if (layout_dirty_ || frame_.size() != drawn_frame_.size()) {
        return redraw({}, input_active_ ? Cursor::keep : Cursor::end);
    }
    if (frame_ == drawn_frame_) {
        return {};
    }
    const auto rows = options_.size.rows;
    const auto top = rows + 1 - std::min(rows, blank_below_ + drawn_height_);
    const auto first = top + drawn_height_ - frame_.size();
    std::string out;
    if (options_.sync) {
        out += kSyncOn;
    }
    out += kSave;
    for (std::size_t i = 0; i < frame_.size(); ++i) {
        if (frame_[i] != drawn_frame_[i]) {
            out += cup(first + i, 1);
            out += kEraseLine;
            out += fit_row(frame_[i]);
        }
    }
    out += kRestore;
    if (options_.sync) {
        out += kSyncOff;
    }
    drawn_frame_ = frame_;
    return emit(std::move(out));
}

std::expected<bool, Error> Screen::tick(std::chrono::steady_clock::time_point now) {
    const std::scoped_lock lock{mutex_};
    if (!open_) {
        return false;
    }
    const bool pending = layout_dirty_ || frame_ != drawn_frame_ || title_ != drawn_title_;
    if (!pending || (last_paint_ && now - *last_paint_ < options_.min_frame)) {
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
    return paint_locked();
}

std::expected<void, Error> Screen::bell() {
    const std::scoped_lock lock{mutex_};
    return emit("\a");
}

std::expected<void, Error> Screen::begin_input() {
    const std::scoped_lock lock{mutex_};
    input_active_ = true;
    input_.clear();
    block_rows_ = 1;
    if (!open_) {
        return {};
    }
    return redraw({}, Cursor::input_home);
}

std::expected<void, Error> Screen::input_changed(std::string_view input) {
    const std::scoped_lock lock{mutex_};
    input_ = input;
    const auto needed = input_rows(input_).size();
    if (!open_ || !input_active_ || needed <= block_rows_) {
        return {}; // the editor draws it; the room is already there
    }
    block_rows_ = needed;
    return redraw({}, Cursor::keep);
}

std::expected<void, Error> Screen::end_input() {
    const std::scoped_lock lock{mutex_};
    input_active_ = false;
    input_.clear();
    block_rows_ = 0;
    if (!open_) {
        return {};
    }
    return redraw({}, Cursor::end);
}

std::expected<void, Error> Screen::resize(Size size) {
    const std::scoped_lock lock{mutex_};
    options_.size = size;
    if (!open_) {
        return {};
    }
    blank_below_ =
        std::min(blank_below_, size.rows > drawn_height_ ? size.rows - drawn_height_ : 0);
    drawn_height_ = std::min(drawn_height_, size.rows);
    return redraw({}, input_active_ ? Cursor::keep : Cursor::end);
}

Size Screen::size() const {
    const std::scoped_lock lock{mutex_};
    return options_.size;
}

std::size_t Screen::frames() const {
    const std::scoped_lock lock{mutex_};
    return frames_;
}

} // namespace lol::ui
