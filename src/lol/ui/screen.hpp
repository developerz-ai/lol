#pragma once

#include "lol/ui/error.hpp"
#include "lol/ui/style.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The one terminal writer (16 § Terminal). Plain ANSI, no full-screen framework: scrollback is
// the terminal's own (so copy-paste and tmux history work), and one live area at the bottom is
// redrawn in place:
//
//   … scrollback (printed once, never touched again)
//   preview   the open markdown block, raw (≤ 6 rows)
//   ──────    rule        ┐ the prompt block, while the line editor runs; the editor (isocline)
//   ❯ input               ┘ draws the input itself, the Screen only keeps room for it
//   ──────    rule        ┐ the frame: flight map, status line, agent rows, queued messages
//   status …              ┘
//
// Every update is one write() wrapped in synchronized output, so the editor's own writes never
// interleave with it. The frame repaints at most every `min_frame` (10 Hz), diffed per row.
namespace lol::ui {

struct Size {
    std::size_t rows = 24;
    std::size_t cols = 80;
};

// Where the bytes go: the tty in the app, a buffer in tests.
class Sink {
public:
    Sink() = default;
    Sink(const Sink&) = delete;
    Sink& operator=(const Sink&) = delete;
    Sink(Sink&&) = delete;
    Sink& operator=(Sink&&) = delete;
    virtual ~Sink() = default;

    [[nodiscard]] virtual std::expected<void, Error> write(std::string_view bytes) = 0;
};

inline constexpr std::size_t kPreviewMaxRows = 6;

class Screen {
public:
    // `{}` keeps GCC's -Wmissing-field-initializers quiet for designated initializers that
    // leave fields out; clang-tidy calls it redundant.
    // NOLINTBEGIN(readability-redundant-member-init)
    struct Options {
        Size size{};
        Style style{};
        std::string prompt_marker = "❯ "; // what the line editor draws before the input
        bool sync = true;                 // wrap updates in ESC[?2026h … ESC[?2026l
        std::chrono::milliseconds min_frame{100};
    };

    // NOLINTEND(readability-redundant-member-init)

    Screen(Sink& sink, Options options);
    Screen(const Screen&) = delete;
    Screen& operator=(const Screen&) = delete;
    Screen(Screen&&) = delete;
    Screen& operator=(Screen&&) = delete;
    // Erases the live area so the shell continues right under the scrollback. A terminal that is
    // already gone cannot be told anything; close() first to see that error.
    ~Screen();

    // Takes over the bottom of the terminal; `cursor_row` (1-based) is where the cursor is now,
    // everything below it is assumed blank.
    [[nodiscard]] std::expected<void, Error> open(std::size_t cursor_row);
    [[nodiscard]] std::expected<void, Error> close();

    // Appends lines to the scrollback, above the live area. Immediate (not rate-limited); before
    // open() they wait for it.
    [[nodiscard]] std::expected<void, Error> print(std::span<const std::string> lines);

    // Replaces the preview rows (the open markdown block); painted by the next tick().
    void set_preview(std::span<const std::string> lines);

    // Replaces the frame rows under the prompt; painted by the next tick().
    void set_frame(std::vector<std::string> lines);

    // Sets the terminal title (OSC 2); sent with the next paint when it changed since the last one,
    // also when it changed back.
    void set_title(std::string_view title);

    // Paints pending preview/frame/title changes when `min_frame` has passed since the last
    // paint. Returns whether it painted.
    [[nodiscard]] std::expected<bool, Error> tick(std::chrono::steady_clock::time_point now);

    // Paints pending changes now (pickers, the final frame).
    [[nodiscard]] std::expected<void, Error> paint_now();

    [[nodiscard]] std::expected<void, Error> bell();

    // Around each line-editor call: make room for the prompt and leave the cursor on its row; the
    // editor's input height (rows) as it changes; give the room back once it returned.
    [[nodiscard]] std::expected<void, Error> begin_input();
    [[nodiscard]] std::expected<void, Error> input_changed(std::string_view input);
    [[nodiscard]] std::expected<void, Error> end_input();
    // Whether the whole of `input` has room on the prompt.
    [[nodiscard]] bool fits_input(std::string_view input) const;

    // The terminal changed size: re-lay out the live area in place.
    [[nodiscard]] std::expected<void, Error> resize(Size size);
    // The same at the size it has (Ctrl-L), the size read under the lock the layout takes.
    [[nodiscard]] std::expected<void, Error> relayout();

    [[nodiscard]] Size size() const;
    [[nodiscard]] std::size_t frames() const; // paints so far (tests count them)

    // Frame rows that fit under the live area's other parts right now (a picker sizes its list
    // to this so the selected row is never clipped).
    [[nodiscard]] std::size_t frame_room() const;

private:
    // How much of the requested preview, prompt block and frame fits the terminal; the requested
    // rows are kept whole, so a taller terminal shows them all again.
    struct Fit {
        std::size_t preview = 0; // the preview's last rows
        std::size_t block = 0;   // input rows in the prompt block (0 when no input)
        std::size_t frame = 0;   // the frame's first rows
        std::size_t room = 0;    // rows left for the frame and the preview
    };

    [[nodiscard]] Fit fit() const;
    [[nodiscard]] std::size_t max_block_rows() const;
    [[nodiscard]] std::vector<std::string> input_rows(std::string_view input,
                                                      std::size_t laid) const;
    [[nodiscard]] std::vector<std::string> live_rows(std::span<const std::string> preview,
                                                     std::size_t block,
                                                     std::span<const std::string> frame) const;
    [[nodiscard]] std::vector<std::string> shown_frame(const Fit& fit) const;
    [[nodiscard]] std::vector<std::string> shown_preview(const Fit& fit) const;
    [[nodiscard]] std::string fit_row(std::string_view row) const;

    enum class Cursor : std::uint8_t {
        keep,       // the editor owns it: put it back where it was, relative to the prompt
        input_home, // the start of the input row (a fresh prompt)
        end,        // after the live area (no editor running)
    };
    // Erases the live area, prints `committed` rows into the scrollback, redraws the live area.
    [[nodiscard]] std::expected<void, Error> redraw(std::span<const std::string> committed,
                                                    Cursor cursor);
    // The same with the rows under the preview left alone but for the frame's changed ones: they
    // move, by scrolling and insert-line. redraw() when the live area's shape changed.
    [[nodiscard]] std::expected<void, Error> update(std::span<const std::string> committed);
    [[nodiscard]] std::expected<void, Error> paint_locked();
    [[nodiscard]] std::expected<void, Error> relayout_locked();
    void after_resize(Size old, Size size);
    [[nodiscard]] std::size_t cursor_row() const;
    [[nodiscard]] std::expected<void, Error> emit(const std::string& bytes);

    mutable std::mutex mutex_;
    Sink& sink_;
    Options options_;
    bool open_ = false;
    bool closed_ = false;
    std::vector<std::string> early_; // printed before open()

    // Geometry of what is on screen now.
    std::size_t blank_below_ = 0; // blank rows between the live area and the screen's bottom
    std::size_t drawn_height_ = 0;
    std::size_t drawn_block_top_ = 0; // offset of the prompt block inside the live area
    std::size_t drawn_block_ = 0;     // its input rows
    // Right after a resize: how far the cursor is below the live area's first row.
    std::optional<std::size_t> cursor_down_;
    std::vector<std::string> drawn_frame_;
    std::vector<std::string> drawn_preview_;

    // What the live area should show.
    std::vector<std::string> preview_;
    std::vector<std::string> frame_;
    bool input_active_ = false;
    std::string input_;
    // The width the editor laid it out at: after a resize the old one, until its next key.
    std::size_t input_cols_ = 0;
    std::size_t block_rows_ = 0; // input rows reserved (grows while editing, never shrinks)

    std::string title_;
    std::string drawn_title_;
    // Set to another title since the last paint, even if it is back: a run quicker than a frame
    // still shows that it ended to whoever watches the title.
    bool title_moved_ = false;
    bool layout_dirty_ = false;
    std::optional<std::chrono::steady_clock::time_point> last_paint_;
    std::size_t frames_ = 0;
};

} // namespace lol::ui
