#pragma once

// Test doubles for src/lol/ui: a small VT emulator that interprets what the Screen writes, a
// recording sink, scripted keys, a fake clock, and golden-file comparison.

#include "lol/ui/keys.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/text.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::ui::test {

// The subset of a VT100/xterm the UI emits: printable UTF-8 with autowrap, CR, LF (scrolling into
// a history), BEL, DECSC/DECRC, CUP, CUU/CUD/CUF/CUB, CHA, VPA, ED 0, EL 0/2, IL, DL, SGR (kept
// with each cell), private modes (counted), OSC 2 (title), OSC 8 (links). Unknown sequences fail
// the test: the UI should not emit them. Where terminals differ it is tmux: what a clear from the
// first cell removes goes to the history, and resize() drops, scrolls and wraps rows as tmux does.
class Vt {
public:
    Vt(std::size_t rows, std::size_t cols) : rows_(rows), cols_(cols), grid_(rows, blank_row()) {}

    void feed(std::string_view bytes) {
        pending_ += bytes;
        std::size_t i = 0;
        while (i < pending_.size()) {
            const auto used = step(std::string_view{pending_}.substr(i));
            if (used == 0) {
                break; // an incomplete sequence: wait for more bytes
            }
            i += used;
        }
        pending_.erase(0, i);
    }

    // Row `r` (0-based) as text, trailing spaces trimmed.
    [[nodiscard]] std::string row(std::size_t r) const { return trimmed(grid_.at(r)); }

    // The same with its colours: `<32>✓<> done <2>6s<>`, the SGR codes on from there.
    [[nodiscard]] std::string painted(std::size_t r) const {
        std::string out;
        std::string look;
        for (const auto& cell : grid_.at(r).cells) {
            if (cell.look != look) {
                out += "<" + (look = cell.look) + ">";
            }
            out += cell.text;
        }
        return out;
    }

    // Row `r` goes on in the next one: the terminal wrapped a line, so a copy joins them.
    [[nodiscard]] bool wraps(std::size_t r) const { return grid_.at(r).wraps; }

    // A terminal that cuts its rows when it becomes narrower and wraps none anew, as xterm does.
    void cuts_rows() { cuts_ = true; }

    // The window's new size, with the cursor kept on its character.
    void resize(std::size_t rows, std::size_t cols) {
        while (rows_ > rows) {
            if (row_ + 1 < rows_) { // first what is under the cursor
                grid_.pop_back();
            } else {
                scroll_off();
                --row_;
            }
            --rows_;
        }
        if (cols != cols_ && cuts_) {
            for (auto& r : grid_) {
                r.cells.resize(cols);
            }
            col_ = std::min(col_, cols - 1);
            cols_ = cols;
        } else if (cols != cols_) {
            wrap_at(cols);
        }
        for (rows_ = grid_.size(); rows_ < rows; ++rows_) {
            if (history_.empty()) {
                grid_.push_back(blank_row());
            } else {
                grid_.push_front(row_of(trimmed(history_.back())));
                history_.pop_back();
                ++row_;
            }
        }
        while (rows_ > rows) {
            scroll_off();
            --rows_;
            if (row_ > 0) {
                --row_;
            } else {
                col_ = 0; // its own row went: the first cell
            }
        }
        wrap_pending_ = false;
    }

    [[nodiscard]] std::vector<std::string> screen() const {
        std::vector<std::string> out;
        out.reserve(rows_);
        for (std::size_t r = 0; r < rows_; ++r) {
            out.push_back(row(r));
        }
        return out;
    }

    // Everything scrolled off the top, then the screen: what a user could scroll back through.
    [[nodiscard]] std::vector<std::string> transcript() const {
        auto out = history();
        for (auto& r : screen()) {
            out.push_back(std::move(r));
        }
        while (!out.empty() && out.back().empty()) {
            out.pop_back();
        }
        return out;
    }

    [[nodiscard]] std::vector<std::string> history() const {
        std::vector<std::string> out;
        for (const auto& r : history_) {
            out.push_back(trimmed(r));
        }
        return out;
    }

    // What a copy of all that has: a row the terminal wrapped goes on in the same line, with the
    // blanks it ends in; the blanks at a line's end are not in it.
    [[nodiscard]] std::vector<std::string> copied() const {
        std::vector<std::string> out;
        std::string line;
        const auto add = [&](const Row& r) {
            line += r.wraps ? text_of(r) : trimmed(r);
            if (!r.wraps) {
                out.push_back(std::exchange(line, {}));
            }
        };
        std::ranges::for_each(history_, add);
        std::ranges::for_each(grid_, add);
        while (!out.empty() && out.back().empty()) {
            out.pop_back();
        }
        return out;
    }

    // Every row as each update left it that wrote on it, oldest first: what a user saw, where the
    // bytes of an update are only the part of a row that changed.
    [[nodiscard]] const std::string& seen() const { return seen_; }

    [[nodiscard]] Size size() const { return {.rows = rows_, .cols = cols_}; }

    [[nodiscard]] std::size_t cursor_row() const { return row_; } // 0-based

    [[nodiscard]] std::size_t cursor_col() const { return col_; }

    // The rows (1-based) it was asked for since the last call (`ESC [ 6 n`), to answer with.
    [[nodiscard]] std::vector<std::size_t> take_asked() { return std::exchange(asked_, {}); }

    [[nodiscard]] const std::string& title() const { return title_; }

    // What it was given to click on, in the order written: the text and where it leads.
    [[nodiscard]] const std::vector<std::pair<std::string, std::string>>& links() const {
        return links_;
    }

    [[nodiscard]] int bells() const { return bells_; }

    [[nodiscard]] int sync_begins() const { return sync_begins_; }

    void move_to(std::size_t row, std::size_t col) {
        row_ = std::min(row, rows_ - 1);
        col_ = std::min(col, cols_ - 1);
        wrap_pending_ = false;
    }

private:
    struct Glyph {
        std::string text = " "; // empty in the second cell of a wide one
        std::string look;       // the SGR codes on for it: `1;35`
    };

    struct Row {
        std::vector<Glyph> cells;
        bool wraps = false;
        bool written = false; // since the last update ended
    };

    static std::string text_of(const Row& r) {
        std::string out;
        for (const auto& cell : r.cells) {
            out += cell.text;
        }
        return out;
    }

    static std::string trimmed(const Row& r) {
        auto out = text_of(r);
        out.resize(out.find_last_not_of(' ') + 1);
        return out;
    }

    [[nodiscard]] Row blank_row() const { return {.cells = std::vector<Glyph>(cols_)}; }

    [[nodiscard]] Row row_of(std::string_view shown) const {
        auto out = blank_row();
        std::size_t col = 0;
        while (!shown.empty() && col < cols_) {
            std::size_t len = 1;
            while (len < shown.size() &&
                   (static_cast<unsigned char>(shown[len]) & 0xC0U) == 0x80U) {
                ++len;
            }
            out.cells[col].text = shown.substr(0, len);
            const auto width = text::width(shown.substr(0, len));
            if (width == 2 && col + 1 < cols_) {
                out.cells[col + 1].text = "";
            }
            col += width;
            shown.remove_prefix(len);
        }
        return out;
    }

    void see(Row& r) {
        if (std::exchange(r.written, false)) {
            seen_ += trimmed(r) + "\n";
        }
    }

    void scroll_off() {
        see(grid_.front());
        history_.push_back(std::move(grid_.front()));
        grid_.pop_front();
    }

    // Lines the terminal wrapped are joined, and every line is cut at `cols`.
    void wrap_at(std::size_t cols) {
        std::deque<Row> out;
        std::size_t cursor = 0;
        for (std::size_t r = 0; r < grid_.size(); ++r) {
            std::vector<Glyph> line;
            std::optional<std::size_t> at; // the cursor in this line
            for (;; ++r) {
                if (r == row_) {
                    at = line.size() + col_;
                }
                line.insert(line.end(), grid_[r].cells.begin(), grid_[r].cells.end());
                if (!grid_[r].wraps || r + 1 == grid_.size()) {
                    break;
                }
            }
            while (!line.empty() && line.back().text == " ") {
                line.pop_back();
            }
            std::size_t from = 0;
            do {
                auto to = std::min(from + cols, line.size());
                if (to < line.size() && line[to].text.empty()) { // no wide character is cut in two
                    to = to > from + 1 ? to - 1 : to + 1; // wider than the row, it has it alone
                }
                Row next{.cells = {line.begin() + static_cast<std::ptrdiff_t>(from),
                                   line.begin() + static_cast<std::ptrdiff_t>(to)},
                         .wraps = to < line.size()};
                next.cells.resize(cols);
                out.push_back(std::move(next));
                if (at && *at >= from) { // the last row that begins before the cursor has it
                    cursor = out.size() - 1;
                    col_ = std::min(*at - from, cols - 1);
                }
                from = to;
            } while (from < line.size());
        }
        grid_ = std::move(out);
        cols_ = cols;
        row_ = cursor;
    }

    void line_feed() {
        if (row_ + 1 < rows_) {
            ++row_;
            return;
        }
        scroll_off();
        grid_.push_back(blank_row());
    }

    void put(std::string_view glyph, std::size_t width) {
        if (in_link_) {
            links_.back().first += glyph;
        }
        if (wrap_pending_) {
            col_ = 0;
            grid_[row_].wraps = true;
            line_feed();
            wrap_pending_ = false;
        }
        if (width == 0) {
            const auto c = col_ > 0 ? col_ - 1 : 0;
            grid_[row_].cells[c].text += glyph;
            return;
        }
        if (col_ + width > cols_) {
            col_ = 0;
            grid_[row_].wraps = true;
            line_feed();
        }
        grid_[row_].written = true;
        grid_[row_].cells[col_] = {.text = std::string{glyph}, .look = look_};
        if (width == 2 && col_ + 1 < cols_) {
            grid_[row_].cells[col_ + 1] = {.text = "", .look = look_};
        }
        col_ += width;
        if (col_ >= cols_) {
            col_ = cols_ - 1;
            wrap_pending_ = true;
        }
    }

    void erase_line_from(std::size_t r, std::size_t c) {
        for (auto k = c; k < cols_; ++k) {
            grid_[r].cells[k] = {};
        }
        grid_[r].wraps = false;
    }

    static std::vector<std::size_t> params(std::string_view p) {
        std::vector<std::size_t> out;
        std::size_t v = 0;
        bool any = false;
        for (const char ch : p) {
            if (ch >= '0' && ch <= '9') {
                v = v * 10 + static_cast<std::size_t>(ch - '0');
                any = true;
            } else if (ch == ';') {
                out.push_back(any ? v : 0);
                v = 0;
                any = false;
            }
        }
        out.push_back(any ? v : 0);
        return out;
    }

    void csi(std::string_view p, char final) {
        const bool priv = p.starts_with('?');
        const auto ps = params(priv ? p.substr(1) : p);
        const auto n = std::max<std::size_t>(ps.at(0), 1);
        if (priv) {
            if (final == 'h' && ps.at(0) == 2026) {
                ++sync_begins_;
            } else if (final == 'l' && ps.at(0) == 2026) {
                std::ranges::for_each(grid_, [this](Row& r) { see(r); });
            }
            return; // modes: synchronized output, cursor visibility
        }
        switch (final) {
        case 'H':
        case 'f':
            move_to((ps.at(0) > 0 ? ps.at(0) : 1) - 1,
                    (ps.size() > 1 && ps[1] > 0 ? ps[1] : 1) - 1);
            break;
        case 'A':
            move_to(row_ >= n ? row_ - n : 0, col_);
            break;
        case 'B':
            move_to(row_ + n, col_);
            break;
        case 'C':
            move_to(row_, col_ + n);
            break;
        case 'D':
            move_to(row_, col_ >= n ? col_ - n : 0);
            break;
        case 'd':
            move_to(n - 1, col_);
            break;
        case 'G':
            move_to(row_, n - 1);
            break;
        case 'J':
            REQUIRE(ps.at(0) == 0);
            if (row_ == 0 && col_ == 0) { // a cleared screen: into the history, up to its last text
                auto last = grid_.size();
                while (last > 0 && row(last - 1).empty()) {
                    --last;
                }
                history_.insert(history_.end(),
                                grid_.begin(),
                                grid_.begin() + static_cast<std::ptrdiff_t>(last));
            }
            erase_line_from(row_, col_);
            for (auto r = row_ + 1; r < rows_; ++r) {
                erase_line_from(r, 0);
            }
            break;
        case 'K':
            erase_line_from(row_, ps.at(0) == 2 ? 0 : col_);
            break;
        case 'L': // the rows from the cursor's on move down, the last ones out
        case 'M': // and up, over the cursor's
            for (std::size_t i = 0; i < std::min(n, rows_ - row_); ++i) {
                const auto here = static_cast<std::ptrdiff_t>(row_);
                if (final == 'L') {
                    grid_.pop_back();
                    grid_.insert(grid_.begin() + here, blank_row());
                } else {
                    grid_.erase(grid_.begin() + here);
                    grid_.push_back(blank_row());
                }
            }
            col_ = 0;
            break;
        case 'n':
            REQUIRE(ps.at(0) == 6);
            asked_.push_back(row_ + 1);
            break;
        case 'm':
            for (const auto code : ps) {
                paint(code);
            }
            break;
        case 'r':
            break;
        case 't': // the stack of window titles
            REQUIRE(ps.size() == 2);
            REQUIRE(ps.at(1) == 2);
            if (ps.at(0) == 22) {
                kept_titles_.push_back(title_);
            } else {
                REQUIRE(ps.at(0) == 23);
                REQUIRE_FALSE(kept_titles_.empty());
                title_ = kept_titles_.back();
                kept_titles_.pop_back();
            }
            break;
        default:
            FAIL("unexpected CSI final byte: " << final);
        }
    }

    // An attribute goes on, off (its own code) or all of them do (0).
    void paint(std::size_t code) {
        if (code == 0) {
            codes_.clear();
        } else if (code == 22) {
            codes_.erase(1);
            codes_.erase(2);
        } else if (code > 22 && code < 30) {
            codes_.erase(code - 20);
        } else if (code >= 30 && code < 40) {
            std::erase_if(codes_, [](std::size_t c) { return c >= 30; });
        }
        if ((code > 0 && code < 20) || (code >= 30 && code < 38)) {
            codes_.insert(code);
        }
        look_.clear();
        for (const auto c : codes_) {
            look_ += (look_.empty() ? "" : ";") + std::to_string(c);
        }
    }

    // Consumes one token from the front of `s`; 0 when it is incomplete.
    std::size_t step(std::string_view s) {
        const auto c = static_cast<unsigned char>(s[0]);
        if (c == 0x1b) {
            if (s.size() < 2) {
                return 0;
            }
            if (s[1] == '7') {
                saved_ = {row_, col_};
                return 2;
            }
            if (s[1] == '8') {
                move_to(saved_.first, saved_.second);
                return 2;
            }
            if (s[1] == '[') {
                std::size_t j = 2;
                while (j < s.size() && (static_cast<unsigned char>(s[j]) < 0x40 ||
                                        static_cast<unsigned char>(s[j]) > 0x7E)) {
                    ++j;
                }
                if (j >= s.size()) {
                    return 0;
                }
                csi(s.substr(2, j - 2), s[j]);
                return j + 1;
            }
            if (s[1] == ']') {
                const auto end = std::min(s.find('\a'), s.find("\x1b\\"));
                if (end == std::string_view::npos) {
                    return 0;
                }
                const auto body = s.substr(2, end - 2);
                if (body.starts_with("2;") || body.starts_with("0;")) {
                    title_ = std::string{body.substr(2)};
                } else if (body.starts_with("8;;")) {
                    in_link_ = body.size() > 3;
                    if (in_link_) {
                        links_.emplace_back("", body.substr(3));
                    }
                }
                return end + (s[end] == '\a' ? 1 : 2);
            }
            FAIL("unexpected escape: ESC " << s[1]);
            return 2;
        }
        if (c == '\r') {
            col_ = 0;
            wrap_pending_ = false;
            return 1;
        }
        if (c == '\n') {
            wrap_pending_ = false;
            line_feed();
            return 1;
        }
        if (c == '\a') {
            ++bells_;
            return 1;
        }
        std::size_t len = 1;
        if ((c & 0xE0U) == 0xC0U) {
            len = 2;
        } else if ((c & 0xF0U) == 0xE0U) {
            len = 3;
        } else if ((c & 0xF8U) == 0xF0U) {
            len = 4;
        }
        if (s.size() < len) {
            return 0;
        }
        const auto glyph = s.substr(0, len);
        put(glyph, text::width(glyph));
        return len;
    }

    std::size_t rows_;
    std::size_t cols_;
    std::deque<Row> grid_;
    std::vector<Row> history_;
    std::set<std::size_t> codes_; // SGR
    std::string look_;            // the same, as a cell keeps it
    std::size_t row_ = 0;
    std::size_t col_ = 0;
    bool wrap_pending_ = false;
    bool cuts_ = false;
    std::pair<std::size_t, std::size_t> saved_{0, 0};
    std::string seen_;
    std::string title_;
    std::vector<std::pair<std::string, std::string>> links_;
    bool in_link_ = false;
    std::vector<std::string> kept_titles_;
    std::vector<std::size_t> asked_;
    std::string pending_;
    int bells_ = 0;
    int sync_begins_ = 0;
};

// A Sink that keeps the bytes and plays them into a Vt; after fail_writes() every write fails.
class VtSink final : public Sink {
public:
    VtSink(std::size_t rows, std::size_t cols) : vt_(rows, cols) {}

    std::expected<void, Error> write(std::string_view bytes) override {
        if (fail_) {
            return std::unexpected(
                Error{.code = Code::io, .message = "terminal write failed: gone", .fix = ""});
        }
        ++writes_;
        bytes_ += bytes;
        vt_.feed(bytes);
        return {};
    }

    [[nodiscard]] std::optional<Size> size() const override { return vt_.size(); }

    [[nodiscard]] std::size_t taken() const override { return taken_; }

    // lol is stopped, a shell writes `shown` to the terminal, and lol goes on.
    void stop(std::string_view shown) {
        vt_.feed(shown);
        ++taken_;
    }

    [[nodiscard]] const std::string& bytes() const { return bytes_; }

    [[nodiscard]] const Vt& vt() const { return vt_; }

    [[nodiscard]] Vt& vt() { return vt_; } // to play what a shell printed before the screen

    [[nodiscard]] int writes() const { return writes_; }

    void fail_writes() { fail_ = true; }

private:
    Vt vt_;
    bool fail_ = false;
    int writes_ = 0;
    std::size_t taken_ = 0;
    std::string bytes_;
};

// Keys handed out one batch per read(); empty batches once the script is used up.
class ScriptedKeys final : public KeySource {
public:
    explicit ScriptedKeys(std::vector<std::vector<Key>> batches) : batches_(std::move(batches)) {}

    std::expected<std::vector<Key>, Error> read(std::chrono::milliseconds /*timeout*/) override {
        ++reads_;
        if (next_ >= batches_.size()) {
            return std::vector<Key>{};
        }
        return batches_[next_++];
    }

    [[nodiscard]] int reads() const { return reads_; }

private:
    int reads_ = 0;
    std::vector<std::vector<Key>> batches_;
    std::size_t next_ = 0;
};

// A steady clock the test moves by hand.
struct FakeClock {
    std::chrono::steady_clock::time_point now{std::chrono::hours{1}};

    void advance(std::chrono::steady_clock::duration d) { now += d; }
};

inline Key text_key(char32_t c) {
    return Key{.kind = KeyKind::text, .ch = c};
}

inline Key key(KeyKind k) {
    return Key{.kind = k, .ch = 0};
}

// ESC as `\e`, so coloured goldens stay readable in a diff.
inline std::string visible(std::string_view s) {
    std::string out;
    for (const char c : s) {
        if (c == '\x1b') {
            out += "\\e";
        } else {
            out += c;
        }
    }
    return out;
}

inline std::string joined(const std::vector<std::string>& lines) {
    std::string out;
    for (const auto& l : lines) {
        out += visible(l);
        out += '\n';
    }
    return out;
}

// `lines` as a terminal of `cols` columns shows them, in rows; one that goes on in the next, so a
// copy has no line break there, ends in ` ↩`.
inline std::vector<std::string> rows_of(const std::vector<std::string>& lines, std::size_t cols) {
    std::vector<std::string> out;
    for (const auto& line : lines) {
        const auto rows = text::split_cols(line, cols);
        for (const auto& row : rows) {
            const bool goes_on = &row != &rows.back();
            out.push_back(goes_on ? row.substr(0, row.find_last_not_of(' ') + 1) + " ↩" : row);
        }
    }
    return out;
}

// Compares `actual` with tests/ui_golden/<name>.txt. LOL_UPDATE_GOLDEN=1 rewrites the file
// instead (review the diff before committing it).
inline void check_golden(const std::string& name, const std::string& actual) {
    const auto path =
        std::filesystem::path{LOL_SOURCE_DIR} / "tests" / "ui_golden" / (name + ".txt");
    const char* update =
        std::getenv("LOL_UPDATE_GOLDEN"); // NOLINT(concurrency-mt-unsafe): read-only use
    if (update != nullptr && std::string_view{update} == "1") {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out{path, std::ios::binary};
        out << actual;
        REQUIRE(out.good());
        return;
    }
    const std::ifstream in{path, std::ios::binary};
    INFO("golden " << path << " (LOL_UPDATE_GOLDEN=1 to create or refresh it)");
    REQUIRE(in.good());
    std::stringstream expected;
    expected << in.rdbuf();
    CHECK(actual == expected.str());
}

// Creates `rel` (and its parent directories) under `dir`, with one byte in it.
inline void touch(const std::filesystem::path& dir, const std::filesystem::path& rel) {
    std::filesystem::create_directories((dir / rel).parent_path());
    std::ofstream{dir / rel} << "x";
}

} // namespace lol::ui::test
