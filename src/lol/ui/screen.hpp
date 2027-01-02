#pragma once

#include "lol/ui/error.hpp"
#include "lol/ui/links.hpp"
#include "lol/ui/style.hpp"
#include "lol/ui/suggest.hpp"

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
//   preview   the open markdown block, as it will stand there
//   ──────    rule        ┐ the prompt block, while the line editor runs; the editor (isocline)
//   ❯ input               ┘ draws the input itself, the Screen only keeps room for it
//   ──────    rule        ┐ the frame: flight map, status line, agent rows, queued messages
//   status …              ┘
//
// Every update is one write() wrapped in synchronized output, so the editor's own writes never
// interleave with it. The frame repaints at most every `min_frame` (10 Hz), and of a row only the
// columns that changed: a terminal drops the mouse's selection once a cell under it is written.
//
// No row is ever named by its number on the screen: the terminal moves its rows when the window
// changes, and says so later. Every place is counted from the cursor, which stays on its character,
// so what lol writes for a window that is gone still lands in the live area, not in the scrollback.
namespace lol::ui {

struct Size {
    std::size_t rows = 24;
    std::size_t cols = 80;

    friend bool operator==(const Size&, const Size&) = default;
};

struct Cell { // counted from 0
    std::size_t row = 0;
    std::size_t col = 0;

    friend bool operator==(const Cell&, const Cell&) = default;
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

    // In order, and all of it in the end: what a terminal does not take now can wait.
    [[nodiscard]] virtual std::expected<void, Error> write(std::string_view bytes) = 0;

    // Whether the terminal took all that was written; tries again with the rest of it.
    [[nodiscard]] virtual std::expected<bool, Error> caught_up() { return true; }

    // Waits until it did: before another writer has the terminal.
    [[nodiscard]] virtual std::expected<void, Error> catch_up() { return {}; }

    // How large the terminal is right now; nullopt when it does not say.
    [[nodiscard]] virtual std::optional<Size> size() const { return std::nullopt; }

    // How often lol was stopped (`kill -STOP`) while another program, the shell, could write to the
    // terminal, and went on: each time the cursor is where that one left it.
    [[nodiscard]] virtual std::size_t taken() const { return 0; }

    // How often the window was said to change its size: also back to the one it had.
    [[nodiscard]] virtual std::size_t resizes() const { return 0; }
};

// What a print is: lines that do not belong together have a blank row between them.
enum class Voice : std::uint8_t {
    plain, // brings its own
    asked, // what the user entered: an event or a block right under it is the answer
    event, // a row that says what happened: those that follow one another are one group
    block, // rows that belong together: a list, a report
    prose, // the start of a message
    more,  // the rest of it
};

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
        bool wraps_anew = true; // a narrower window wraps its rows, else it cuts them (links.hpp)
        bool asks = true;       // the terminal answers what it is asked (`ESC [ 6 n`)
        // false: a terminal that knows no escape codes (`TERM=dumb`). It gets lines, one under the
        // other: what is printed, a question and a picker, and none of what changes in place.
        bool live = true;
        std::chrono::milliseconds min_frame{100};
        // Nothing is drawn before the window kept its size for `rest`: tmux wraps its rows at once,
        // and tells the size up to 250 ms later. One that never rests is drawn after `at_most`.
        std::chrono::milliseconds rest{300};
        std::chrono::milliseconds at_most{2000};
        Links links{}; // of the lines in the scrollback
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

    // Takes over the bottom of the terminal, from the cursor's row on: everything below it is
    // assumed blank.
    [[nodiscard]] std::expected<void, Error> open();
    [[nodiscard]] std::expected<void, Error> close();

    // Appends lines to the scrollback, above the live area. Immediate (not rate-limited); before
    // open() they wait for it, and while the window changes its size for a tick().
    [[nodiscard]] std::expected<void, Error> print(std::span<const std::string> lines,
                                                   Voice voice = Voice::plain);

    // From now on `name` (`#12`) in a printed line is a link to `url`.
    void learn_link(std::string name, std::string url);

    // Replaces the preview, what will be printed next in `voice` (the open markdown block);
    // painted by the next tick(). Of a long one the last rows show.
    void set_preview(std::span<const std::string> lines, Voice voice = Voice::plain);

    // Replaces the frame rows under the prompt; painted by the next tick(). An open list of
    // commands stands in place of all but the first `held`.
    void set_frame(std::vector<std::string> lines, std::size_t held = 0);

    // The list of commands under the prompt, until the next one or the end of the input; an empty
    // one gives the frame its rows back. Painted now.
    [[nodiscard]] std::expected<void, Error> set_list(const CommandList& list);
    // Whether a row of it is there: a low window can have none to spare.
    [[nodiscard]] bool shows_list() const;

    // Sets the terminal title (OSC 2); sent with the next paint when it changed since the last one,
    // also when it changed back.
    void set_title(std::string_view title);

    // Paints pending preview/frame/title changes when `min_frame` has passed since the last
    // paint. Returns whether it painted.
    [[nodiscard]] std::expected<bool, Error> tick(std::chrono::steady_clock::time_point now);
    // Whether the last tick() left something to paint, or did not look: it came too soon, the
    // editor had the terminal, or that was behind. The next one is due after `min_frame`.
    [[nodiscard]] bool owes_frame() const;

    // Paints pending changes now (pickers, the final frame). This and all that follows wait while
    // the window changes its size (Options::rest).
    [[nodiscard]] std::expected<void, Error> paint_now();

    // Not on a terminal that is not live: it may show the character.
    [[nodiscard]] std::expected<void, Error> bell();

    // Around each line-editor call: make room for the prompt and leave the cursor on its row; give
    // the room back once it returned.
    [[nodiscard]] std::expected<void, Error> begin_input();
    [[nodiscard]] std::expected<void, Error> end_input();
    // Between the two the editor writes to the terminal, and only one may at a time: lines that
    // others print meanwhile wait, and so do frames. Before it does, the terminal has taken all
    // that lol wrote; the wait for one that takes nothing holds up nobody but the editor. It is
    // about to write without saying when it is done: its prompt, the end of its last row. The ticks
    // take the terminal back.
    [[nodiscard]] std::expected<void, Error> lend();
    // The editor is about to draw `input`, and to write or clear up to `rows` rows with it and a
    // menu under it: makes room for them, and returns how many it may use.
    [[nodiscard]] std::expected<std::size_t, Error> editor_draws(std::string_view input,
                                                                 std::size_t rows);
    // It did: there are `rows` now, which get exactly that room, and its cursor is there in them.
    [[nodiscard]] std::expected<void, Error> editor_drew(std::size_t rows, Cell cursor);
    // Whether the whole of `input` has room on the prompt.
    [[nodiscard]] bool fits_input(std::string_view input) const;

    // Lays the live area out again in place (Ctrl-L). A window that changed size needs no call:
    // whatever is drawn next, by any thread, finds out first, and tick() counts it as a change.
    [[nodiscard]] std::expected<void, Error> relayout();

    // The terminal's size now.
    [[nodiscard]] Size size() const;
    [[nodiscard]] std::size_t frames() const; // paints so far (tests count them)

    // Frame rows that fit under the live area's other parts right now (a picker sizes its list
    // to this so the selected row is never clipped).
    [[nodiscard]] std::size_t frame_room() const;
    // The same for the rows of a question: all it has where lines come one under the other.
    [[nodiscard]] std::size_t held_room() const;

private:
    // How much of the requested preview, prompt block and frame fits the terminal; the requested
    // rows are kept whole, so a taller terminal shows them all again.
    struct Fit {
        std::size_t preview = 0;          // the preview's last rows
        std::size_t block = 0;            // input rows in the prompt block (0 when no input)
        std::size_t room = 0;             // rows left for the frame and the preview
        std::vector<std::string> frame{}; // the frame's first rows, the list's in their place
    };

    // The input as the terminal shows it, and where in it the editor's cursor is.
    struct Input {
        std::vector<std::string> rows;
        Cell cursor;
    };

    [[nodiscard]] Fit fit() const;
    [[nodiscard]] std::size_t max_block_rows() const;
    [[nodiscard]] Input
    input_rows(std::string_view input, std::size_t laid, std::size_t cols) const;
    [[nodiscard]] std::vector<std::string> live_rows(std::span<const std::string> preview,
                                                     std::size_t block,
                                                     std::span<const std::string> frame) const;
    [[nodiscard]] std::vector<std::string> shown_frame(std::size_t room) const;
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
    // move, by scrolling and insert-line. redraw() when the input takes more rows or fewer, and
    // after a resize.
    [[nodiscard]] std::expected<void, Error> update(std::span<const std::string> committed);
    [[nodiscard]] std::expected<void, Error> paint_locked();
    [[nodiscard]] Size window() const;

    // What the terminal says of the window: its size, and how often that changed.
    struct Told {
        Size size;
        std::size_t changes = 0;

        friend bool operator==(const Told&, const Told&) = default;
    };

    // Whether the window changed since the live area was drawn, so that nothing may be yet. When
    // another program had the terminal the live area begins anew, and may.
    bool moving();
    void taken();
    // Whether the live area may be drawn at `now`. After a change redraw() has to be next: this
    // takes note of the new size and of where the cursor went with it.
    bool rested(std::chrono::steady_clock::time_point now);
    // Waits for that, with the lock released.
    void await_rest(std::unique_lock<std::mutex>& lock);
    [[nodiscard]] std::expected<void, Error> give_rows(std::size_t rows);
    // Nobody but this thread writes until lent_ is false again; waits, with the lock released, for
    // the terminal to take what is written so far.
    [[nodiscard]] std::expected<void, Error> hand_over(std::unique_lock<std::mutex>& lock);
    [[nodiscard]] Cell input_cursor() const;
    [[nodiscard]] std::size_t cursor_down() const;
    [[nodiscard]] std::size_t cursor_down_at(std::size_t cols) const;
    [[nodiscard]] std::expected<void, Error> emit(const std::string& bytes);
    // Whether a blank row comes before `first`, printed next in `voice`.
    [[nodiscard]] bool parted(Voice voice, std::string_view first) const;
    // The rows the preview may take: the text above it stays in sight.
    [[nodiscard]] std::size_t preview_most() const;
    // For a terminal that is not live: lines under what is there.
    [[nodiscard]] std::expected<void, Error> append(std::span<const std::string> lines);
    // The same with the frame's first `rows`, when they say something new: a count alone does not.
    [[nodiscard]] std::expected<bool, Error> append_frame(std::size_t rows);
    // The prompt, once nothing was printed for a moment: not after each paragraph.
    [[nodiscard]] std::expected<void, Error>
    append_prompt(std::chrono::steady_clock::time_point now);

    mutable std::mutex mutex_;
    Sink& sink_;
    Options options_;
    bool open_ = false;
    bool closed_ = false;
    bool moving_ = false; // the window changed since the live area was drawn, for options_.size
    // Another program wrote to the terminal: the next redraw() starts at the cursor, on what may
    // still stand there and below.
    bool over_other_ = false;
    Told told_;                                                        // at the last look
    std::optional<std::chrono::steady_clock::time_point> still_since_; // the last change
    std::optional<std::chrono::steady_clock::time_point> moving_since_;
    std::size_t taken_ = 0;            // Sink::taken() at the last look
    std::vector<std::string> waiting_; // printed before open(), or while the terminal is lent_
    Voice last_ = Voice::plain;        // of the last print
    bool blank_last_ = true;           // it ended in a blank row, or nothing is printed yet
    bool prompted_ = false;            // the last row is the prompt's (append_prompt)
    std::string appended_;             // what append_frame() said last

    // Geometry of what is on screen now.
    std::size_t drawn_height_ = 0;
    std::size_t drawn_block_top_ = 0; // offset of the prompt block inside the live area
    std::size_t drawn_block_ = 0;     // its input rows
    // How far the cursor is below the live area's first row, when it is not where cursor_down()
    // says: after a resize, and around the editor's time. The next redraw() takes it.
    std::optional<std::size_t> cursor_down_;
    std::vector<std::string> drawn_frame_;
    std::vector<std::string> drawn_preview_;

    // What the live area should show.
    std::vector<std::string> preview_;
    std::vector<std::string> frame_;
    std::size_t held_ = 0; // of its rows, those the list leaves
    CommandList list_;
    bool input_active_ = false;
    bool cuts_ = false;   // a row of the input that is longer than the window is cut, not wrapped
    bool lent_ = false;   // the editor writes, or is about to
    bool unsaid_ = false; // it will not say when it is done
    bool rings_ = false;  // the bell, meanwhile
    std::optional<std::chrono::steady_clock::time_point> lent_since_; // of an unsaid_ one
    std::string input_;
    // The width the editor laid it out at: after a resize the old one, until its next key.
    std::size_t input_cols_ = 0;
    Cell editor_;                // the editor's cursor, in the input as laid out at that width
    std::size_t block_rows_ = 0; // the rows of the editor's input and menu

    std::string title_;
    std::string drawn_title_;
    // Set to another title since the last paint, even if it is back: a run quicker than a frame
    // still shows that it ended to whoever watches the title.
    bool title_moved_ = false;
    bool owes_ = false; // what owes_frame() says
    bool layout_dirty_ = false;
    std::optional<std::chrono::steady_clock::time_point> last_paint_;
    std::size_t frames_ = 0;
};

} // namespace lol::ui
