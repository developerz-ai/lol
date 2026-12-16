#pragma once

// Test doubles for src/lol/ui: a small VT emulator that interprets what the Screen writes, a
// recording sink, scripted keys, a fake clock, and golden-file comparison.

#include "lol/ui/keys.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/text.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace lol::ui::test {

// The subset of a VT100/xterm the UI emits: printable UTF-8 with autowrap, CR, LF (scrolling into
// a history), BEL, DECSC/DECRC, CUP, CUU/CUD/CUF/CUB, CHA, ED 0, EL 0/2, SGR (ignored), private
// modes (counted), OSC 2 (title). Unknown sequences fail the test: the UI should not emit them.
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
    [[nodiscard]] std::string row(std::size_t r) const {
        std::string out;
        for (const auto& cell : grid_.at(r)) {
            out += cell;
        }
        while (!out.empty() && out.back() == ' ') {
            out.pop_back();
        }
        return out;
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
        auto out = history_;
        for (auto& r : screen()) {
            out.push_back(std::move(r));
        }
        while (!out.empty() && out.back().empty()) {
            out.pop_back();
        }
        return out;
    }

    [[nodiscard]] const std::vector<std::string>& history() const { return history_; }

    [[nodiscard]] std::size_t cursor_row() const { return row_; } // 0-based

    [[nodiscard]] std::size_t cursor_col() const { return col_; }

    [[nodiscard]] const std::string& title() const { return title_; }

    [[nodiscard]] int bells() const { return bells_; }

    [[nodiscard]] int sync_begins() const { return sync_begins_; }

    void move_to(std::size_t row, std::size_t col) {
        row_ = std::min(row, rows_ - 1);
        col_ = std::min(col, cols_ - 1);
        wrap_pending_ = false;
    }

private:
    [[nodiscard]] std::vector<std::string> blank_row() const {
        return std::vector<std::string>(cols_, " ");
    }

    void line_feed() {
        if (row_ + 1 < rows_) {
            ++row_;
            return;
        }
        std::string top;
        for (const auto& c : grid_.front()) {
            top += c;
        }
        while (!top.empty() && top.back() == ' ') {
            top.pop_back();
        }
        history_.push_back(std::move(top));
        grid_.pop_front();
        grid_.push_back(blank_row());
    }

    void put(std::string_view glyph, std::size_t width) {
        if (wrap_pending_) {
            col_ = 0;
            line_feed();
            wrap_pending_ = false;
        }
        if (width == 0) {
            const auto c = col_ > 0 ? col_ - 1 : 0;
            grid_[row_][c] += glyph;
            return;
        }
        if (col_ + width > cols_) {
            col_ = 0;
            line_feed();
        }
        grid_[row_][col_] = std::string{glyph};
        if (width == 2 && col_ + 1 < cols_) {
            grid_[row_][col_ + 1] = "";
        }
        col_ += width;
        if (col_ >= cols_) {
            col_ = cols_ - 1;
            wrap_pending_ = true;
        }
    }

    void erase_line_from(std::size_t r, std::size_t c) {
        for (auto k = c; k < cols_; ++k) {
            grid_[r][k] = " ";
        }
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
        case 'G':
            move_to(row_, n - 1);
            break;
        case 'J':
            REQUIRE(ps.at(0) == 0);
            erase_line_from(row_, col_);
            for (auto r = row_ + 1; r < rows_; ++r) {
                erase_line_from(r, 0);
            }
            break;
        case 'K':
            erase_line_from(row_, ps.at(0) == 2 ? 0 : col_);
            break;
        case 'm':
        case 'r':
        case 'n':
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
                const auto bel = s.find('\a');
                if (bel == std::string_view::npos) {
                    return 0;
                }
                const auto body = s.substr(2, bel - 2);
                if (body.starts_with("2;") || body.starts_with("0;")) {
                    title_ = std::string{body.substr(2)};
                }
                return bel + 1;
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
    std::deque<std::vector<std::string>> grid_;
    std::vector<std::string> history_;
    std::size_t row_ = 0;
    std::size_t col_ = 0;
    bool wrap_pending_ = false;
    std::pair<std::size_t, std::size_t> saved_{0, 0};
    std::string title_;
    std::vector<std::string> kept_titles_;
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

    [[nodiscard]] const std::string& bytes() const { return bytes_; }

    [[nodiscard]] const Vt& vt() const { return vt_; }

    [[nodiscard]] Vt& vt() { return vt_; } // to play what a shell printed before the screen

    [[nodiscard]] int writes() const { return writes_; }

    void fail_writes() { fail_ = true; }

private:
    Vt vt_;
    bool fail_ = false;
    int writes_ = 0;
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
