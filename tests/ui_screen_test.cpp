#include "lol/ui/markdown.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <format>
#include <future>
#include <mutex>
#include <random>
#include <thread>

using namespace lol::ui;
using namespace std::chrono_literals;

namespace {

Screen::Options opts(std::size_t rows, std::size_t cols) {
    return {.size = {.rows = rows, .cols = cols}, .style = Style{}, .sync = false, .rest = 0ms};
}

std::string rule(std::size_t cols) {
    return lol::ui::text::repeat("─", cols);
}

using V = std::vector<std::string>;

// What the line editor tells the screen around drawing `input`, which takes `rows` rows.
void edited(Screen& screen, std::string_view input, Cell cursor, std::size_t rows = 1) {
    REQUIRE(screen.editor_draws(input, rows));
    REQUIRE(screen.editor_drew(rows, cursor));
}

// A terminal that is slow to take what is written: it has it once the screen waited for that, which
// does not end while the terminal is stalled.
class SlowSink final : public Sink {
public:
    SlowSink(std::size_t rows, std::size_t cols) : to_(rows, cols) {}

    std::expected<void, Error> write(std::string_view bytes) override {
        const std::scoped_lock lock{mutex_};
        behind_ += bytes;
        return {};
    }

    std::expected<bool, Error> caught_up() override {
        const std::scoped_lock lock{mutex_};
        return behind_.empty();
    }

    std::expected<void, Error> catch_up() override {
        std::unique_lock lock{mutex_};
        waited_for_ = true;
        moved_.notify_all();
        moved_.wait(lock, [this] { return !stalled_; });
        return to_.write(std::exchange(behind_, {}));
    }

    [[nodiscard]] std::optional<Size> size() const override { return to_.size(); }

    void stall(bool stalled) {
        const std::scoped_lock lock{mutex_};
        stalled_ = stalled;
        waited_for_ = false;
        moved_.notify_all();
    }

    void until_waited_for() {
        std::unique_lock lock{mutex_};
        moved_.wait(lock, [this] { return waited_for_; });
    }

    [[nodiscard]] const test::Vt& vt() const { return to_.vt(); }

private:
    test::VtSink to_;
    std::mutex mutex_;
    std::condition_variable moved_;
    std::string behind_;
    bool stalled_ = false;
    bool waited_for_ = false;
};

// lol at work with its prompt open: text above, and under it a frame that has news every 100 ms.
// The window rests as long as for the real one before anything is drawn.
class AtWork {
public:
    AtWork(std::size_t rows, std::size_t cols, int lines)
        : sink{rows, cols}, screen{sink, {.size = {.rows = rows, .cols = cols}, .sync = false}} {
        REQUIRE(screen.open());
        for (int i = 1; i <= lines; ++i) { // some take two rows once the window is narrower
            say(std::format(
                "text {} {}", i, std::string(static_cast<std::size_t>(1 + (i * 7 % 22)), 'x')));
        }
        REQUIRE(screen.begin_input());
        sink.vt().feed("❯ hi");
        edited(screen, "hi", {.row = 0, .col = 4});
        tick();
    }

    void say(const std::string& line) {
        text.push_back(line);
        REQUIRE(screen.print(V{line}));
    }

    void tick(int times = 1) {
        while (times-- > 0) {
            clock.advance(100ms);
            ++news_;
            screen.set_frame(frame());
            REQUIRE(screen.tick(clock.now));
        }
    }

    // As if nothing had been there before.
    [[nodiscard]] V clean() const {
        V out;
        for (const auto& row : test::rows_of(text, sink.vt().size().cols)) {
            out.push_back(row);
        }
        const auto line = rule(sink.vt().size().cols);
        out.insert(out.end(), {line, "❯ hi", line});
        std::ranges::copy(frame(), std::back_inserter(out));
        return out;
    }

    // What is there: a row that goes on in the next one ends in ` ↩`, as rows_of() has it.
    [[nodiscard]] V shown() const {
        return test::rows_of(sink.vt().copied(), sink.vt().size().cols);
    }

    // The lines of text that are no more what was printed.
    [[nodiscard]] V damaged() const {
        const auto all = sink.vt().copied();
        V out;
        std::ranges::copy_if(text, std::back_inserter(out), [&all](const auto& line) {
            return std::ranges::count(all, line) != 1;
        });
        return out;
    }

    test::VtSink sink;
    Screen screen;
    test::FakeClock clock{std::chrono::steady_clock::now()};
    V text;

private:
    [[nodiscard]] V frame() const {
        const auto last = std::to_string(news_ * 7);
        return {std::format("⠋ goal · {}s", news_),
                "agent" + std::string(screen.size().cols - 5 - last.size(), ' ') + last};
    }

    int news_ = 0;
};

constexpr std::array kOtherWindows{Size{10, 40},
                                   Size{18, 40},
                                   Size{14, 25},
                                   Size{14, 60},
                                   Size{9, 25},
                                   Size{20, 60},
                                   Size{9, 60},
                                   Size{20, 25}};

} // namespace

TEST_CASE("ui screen: a frame for a window that is gone by then leaves the text alone", "[ui]") {
    // tmux has the new window at once and tells its size up to 250 ms later.
    for (const int lines : {4, 30}) { // high on the screen, and with a history
        for (const auto& other : kOtherWindows) {
            INFO(lines << " lines, " << other.rows << " × " << other.cols);
            AtWork lol{14, 40, lines};
            lol.sink.resize_untold(other.rows, other.cols);
            lol.tick(3);
            CHECK(lol.damaged() == V{});
            lol.sink.tell();
            lol.tick(5);
            CHECK(lol.shown() == lol.clean());
            CHECK(lol.sink.vt().row(lol.sink.vt().cursor_row()) == "❯ hi");
            CHECK(lol.sink.vt().cursor_col() == 4);
        }
    }
}

TEST_CASE("ui screen: a window that changed and changed back between two looks is drawn anew",
          "[ui]") {
    for (const int lines : {4, 30}) {
        for (const auto& other : kOtherWindows) {
            INFO(lines << " lines, " << other.rows << " × " << other.cols);
            AtWork lol{14, 40, lines};
            lol.sink.resize_untold(other.rows, other.cols);
            lol.tick();
            lol.sink.resize_untold(14, 40);
            lol.sink.tell(); // the size is what it was
            lol.tick(5);
            CHECK(lol.shown() == lol.clean());
        }
    }
}

TEST_CASE("ui screen: nothing is drawn before the window has kept its size for a while", "[ui]") {
    AtWork lol{14, 60, 30};
    lol.sink.resize_untold(14, 57);
    lol.sink.tell();
    lol.sink.resize_untold(14, 30); // 57 is told, and gone
    const auto before = lol.sink.bytes().size();
    lol.tick(2);
    lol.say("said meanwhile");
    lol.sink.tell();
    lol.tick(3);
    CHECK(lol.sink.bytes().size() == before);
    CHECK(lol.screen.owes_frame());
    lol.tick(1);
    CHECK(lol.shown() == lol.clean());
    CHECK(std::ranges::count(lol.shown(), "said meanwhile") == 1);
}

TEST_CASE("ui screen: without a SIGWINCH the size alone tells of a change", "[ui]") {
    for (const auto& other : kOtherWindows) {
        INFO(other.rows << " × " << other.cols);
        AtWork lol{14, 40, 30};
        lol.sink.no_signals();
        lol.sink.vt().resize(other.rows, other.cols);
        lol.tick(5);
        CHECK(lol.shown() == lol.clean());
    }
}

TEST_CASE("ui screen: a window that never rests is drawn every two seconds, and takes no text",
          "[ui]") {
    AtWork lol{14, 40, 30};
    for (int i = 1; i <= 60; ++i) {
        // Told each time, but never what is there by the time lol draws.
        lol.sink.resize_untold(14, i % 2 == 0 ? 40 : 25);
        lol.sink.tell();
        lol.sink.resize_untold(14, i % 2 == 0 ? 25 : 40);
        const auto before = lol.sink.writes();
        lol.tick();
        INFO(i);
        CHECK((lol.sink.writes() > before) == (i % 21 == 0));
        CHECK(lol.damaged() == V{});
    }
    lol.sink.tell();
    lol.tick(5);
    CHECK(std::ranges::count(lol.shown(), "❯ hi") == 1);
}

TEST_CASE("ui screen: a preview row that got shorter counts as one row in a narrower window",
          "[ui]") {
    AtWork lol{14, 60, 30};
    lol.screen.set_preview(V{std::string(55, 'p')});
    lol.tick();
    lol.screen.set_preview(V{"short"});
    lol.tick();
    lol.sink.vt().resize(14, 30);
    lol.screen.set_preview({});
    lol.tick(5);
    CHECK(lol.shown() == lol.clean());
}

TEST_CASE("ui screen: a key pressed while the window changes shows once it rests", "[ui]") {
    test::VtSink sink{16, 40};
    auto o = opts(16, 40);
    o.rest = 30ms;
    Screen screen{sink, o};
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    const V text{"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12"};
    REQUIRE(screen.print(text));
    REQUIRE(screen.begin_input());
    const std::string typed(60, 'a');
    REQUIRE(screen.editor_draws(typed, 2));
    sink.vt().feed("\r❯ " + std::string(36, 'a') + "←\r\n  " + std::string(24, 'a'));
    REQUIRE(screen.editor_drew(2, {.row = 1, .col = 26}));

    // At the key the editor lays the input out for 30 columns, where its cursor is two rows down,
    // and before it writes that the window is at 20.
    sink.vt().resize(16, 30);
    sink.tell();
    sink.meanwhile([&sink] {
        sink.vt().resize(16, 20);
        sink.tell();
    });
    REQUIRE(screen.editor_draws(typed + "b", 3));
    sink.vt().feed("\r\x1b[2A❯ " + std::string(26, 'a') + "←\x1b[K\r\n  " + std::string(26, 'a') +
                   "←\x1b[K\r\n  " + std::string(8, 'a') + "b\x1b[K");
    REQUIRE(screen.editor_drew(3, {.row = 2, .col = 11}));
    REQUIRE_FALSE(sink.vt().take_asked().empty()); // the answer has it do so again, for 20
    V want = text;
    want.insert(want.end(),
                {rule(20),
                 "❯ " + std::string(18, 'a'),
                 std::string(8, 'a') + "←",
                 "  " + std::string(18, 'a'),
                 std::string(8, 'a') + "←",
                 "  " + std::string(8, 'a') + "b",
                 rule(20),
                 "status"});
    CHECK(sink.vt().transcript() == want);

    REQUIRE(screen.editor_draws(typed + "b", 5));
    sink.vt().feed("\r\x1b[4A❯ " + std::string(16, 'a') + "←\x1b[K\r\n  " + std::string(16, 'a') +
                   "←\x1b[K\r\n  " + std::string(16, 'a') + "←\x1b[K\r\n  " + std::string(12, 'a') +
                   "b\x1b[K\r\n\x1b[K\x1b[1A");
    REQUIRE(screen.editor_drew(4, {.row = 3, .col = 15}));
    want = text;
    want.insert(want.end(),
                {rule(20),
                 "❯ " + std::string(16, 'a') + "←",
                 "  " + std::string(16, 'a') + "←",
                 "  " + std::string(16, 'a') + "←",
                 "  " + std::string(12, 'a') + "b",
                 rule(20),
                 "status"});
    CHECK(sink.vt().transcript() == want);
}

TEST_CASE("ui screen: what is printed while the window changes is there when lol ends at once",
          "[ui]") {
    test::VtSink sink{12, 40};
    auto o = opts(12, 40);
    o.rest = 30ms;
    Screen screen{sink, o};
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    REQUIRE(screen.print(V{"one"}));
    sink.vt().resize(12, 30);
    REQUIRE(screen.print(V{"the report"})); // and no tick comes any more
    REQUIRE(screen.close());
    CHECK(sink.vt().transcript() == V{"one", "the report"});
}

TEST_CASE("ui screen: a key pressed in a window that never rests is not held up for ever", "[ui]") {
    test::VtSink sink{12, 40};
    auto o = opts(12, 40);
    o.rest = 1h;
    o.at_most = 50ms;
    Screen screen{sink, o};
    REQUIRE(screen.open());
    REQUIRE(screen.begin_input());
    sink.vt().resize(12, 30);
    edited(screen, "a", {.row = 0, .col = 3}); // comes back at all
    CHECK(sink.vt().row(0) == rule(30));
}

TEST_CASE("ui screen: a dead terminal is an error, not a crash", "[ui]") {
    test::VtSink sink{8, 20};
    sink.fail_writes();
    Screen screen{sink, opts(8, 20)};
    const auto r = screen.open();
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == Code::io);
    const V line{"x"};
    CHECK_FALSE(screen.print(line).has_value());
    CHECK_FALSE(screen.bell().has_value());
}

TEST_CASE("ui screen: nothing is written before open; what was printed comes with it", "[ui]") {
    test::VtSink sink{8, 20};
    Screen screen{sink, opts(8, 20)};
    const V line{"x"};
    REQUIRE(screen.print(line));
    screen.set_frame({"status"});
    CHECK(screen.tick(std::chrono::steady_clock::now()) == false);
    CHECK(sink.writes() == 0);
    REQUIRE(screen.open());
    CHECK(sink.vt().screen().front() == "x");
    REQUIRE(screen.close());
    const auto writes = sink.writes();
    REQUIRE(screen.print(line));
    CHECK(sink.writes() == writes);
}

TEST_CASE("ui screen: the live area sits under the scrollback and stays at the bottom", "[ui]") {
    test::VtSink sink{6, 20};
    Screen screen{sink, opts(6, 20)};
    sink.vt().feed("$ lol\r\n"); // the shell's last line, cursor now on row 2
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    REQUIRE(screen.paint_now());
    CHECK(sink.vt().screen() == V{"$ lol", rule(20), "status", "", "", ""});

    const V first{"one", "two"};
    REQUIRE(screen.print(first));
    CHECK(sink.vt().screen() == V{"$ lol", "one", "two", rule(20), "status", ""});

    const V more{"three", "four", "a line that is longer than twenty columns"};
    REQUIRE(screen.print(more));
    CHECK(sink.vt().screen() ==
          V{"four", "a line that is longe", "r than twenty column", "s", rule(20), "status"});
    CHECK(sink.vt().transcript() == V{"$ lol",
                                      "one",
                                      "two",
                                      "three",
                                      "four",
                                      "a line that is longe",
                                      "r than twenty column",
                                      "s",
                                      rule(20),
                                      "status"});
}

TEST_CASE("ui screen: the prompt keeps its cursor while scrollback and frames change", "[ui]") {
    test::VtSink sink{10, 20};
    Screen screen{sink, opts(10, 20)};
    REQUIRE(screen.open());
    screen.set_frame({"status", "agent a"});
    REQUIRE(screen.paint_now());
    REQUIRE(screen.begin_input());
    CHECK(sink.vt().screen() ==
          V{rule(20), "❯", rule(20), "status", "agent a", "", "", "", "", ""});
    CHECK(sink.vt().cursor_row() == 1);
    CHECK(sink.vt().cursor_col() == 0);

    // The line editor draws the prompt and the typed text itself.
    sink.vt().feed("❯ hi");
    edited(screen, "hi", {.row = 0, .col = 4});
    const V line{"agent says"};
    REQUIRE(screen.print(line));
    CHECK(sink.vt().screen()[0] == "agent says");
    CHECK(sink.vt().screen()[2] == "❯ hi");
    CHECK(sink.vt().cursor_row() == 2);
    CHECK(sink.vt().cursor_col() == 4);

    // A frame change repaints only frame rows; the cursor is put back.
    screen.set_frame({"status 2", "agent b"});
    REQUIRE(screen.paint_now());
    CHECK(sink.vt().screen()[4] == "status 2");
    CHECK(sink.vt().cursor_row() == 2);
    CHECK(sink.vt().cursor_col() == 4);

    // A third frame row grows the live area; the prompt row moves with it.
    screen.set_frame({"status 3", "agent b", "agent c"});
    REQUIRE(screen.paint_now());
    CHECK(
        sink.vt().screen() ==
        V{"agent says", rule(20), "❯ hi", rule(20), "status 3", "agent b", "agent c", "", "", ""});
    CHECK(sink.vt().cursor_row() == 2);
    CHECK(sink.vt().cursor_col() == 4);

    // The editor returns: the prompt block goes, the frame closes up.
    sink.vt().feed("\r\n");
    REQUIRE(screen.end_input());
    CHECK(sink.vt().screen() ==
          V{"agent says", rule(20), "status 3", "agent b", "agent c", "", "", "", "", ""});
}

TEST_CASE("ui screen: input wider than a row makes room before the editor draws it", "[ui]") {
    test::VtSink sink{6, 10};
    Screen screen{sink, opts(6, 10)};
    sink.vt().move_to(3, 0);
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    REQUIRE(screen.begin_input());
    // rows: 3 rule, 4 prompt, 5 rule, 6 status (1-based); no blank rows left below.
    CHECK(sink.vt().screen() == V{"", "", rule(10), "❯", rule(10), "status"});
    sink.vt().feed("❯ abcdef");
    edited(screen, "abcdef", {.row = 0, .col = 8}); // the most the editor puts on a row of ten
    CHECK(sink.vt().screen() == V{"", "", rule(10), "❯ abcdef", rule(10), "status"});
    REQUIRE(screen.editor_draws("abcdefg", 2));
    // The screen scrolled one row and the cursor moved up with the prompt.
    CHECK(sink.vt().cursor_row() == 2);
    CHECK(sink.vt().cursor_col() == 8);
    CHECK(sink.vt().screen() == V{"", rule(10), "❯ abcdef←", "  g", rule(10), "status"});
}

TEST_CASE("ui screen: a prompt on a short terminal hides frame rows, never loses them", "[ui]") {
    test::VtSink sink{6, 20};
    Screen screen{sink, opts(6, 20)};
    REQUIRE(screen.open());
    screen.set_frame({"a", "b", "c"});
    REQUIRE(screen.paint_now());
    CHECK(screen.frame_room() == 4);
    REQUIRE(screen.begin_input());
    CHECK(screen.frame_room() == 2);
    CHECK(sink.vt().screen() == V{rule(20), "❯", rule(20), "a", "b", ""});
    sink.vt().feed("\r\n");
    REQUIRE(screen.end_input());
    CHECK(sink.vt().screen() == V{rule(20), "a", "b", "c", "", ""});
}

TEST_CASE("ui screen: a paste taller than the terminal keeps the live area inside it", "[ui]") {
    test::VtSink sink{6, 10};
    Screen screen{sink, opts(6, 10)};
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    REQUIRE(screen.begin_input());
    const std::string paste(70, 'x');
    CHECK(screen.editor_draws(paste, 12) == 3); // the editor keeps to these
    REQUIRE(screen.editor_drew(12, Cell{.row = 11, .col = 6}));
    REQUIRE(screen.relayout());
    const auto shown = sink.vt().screen();
    CHECK(shown == V{rule(10), "  xxxxxx←", "  xxxxxx←", "  xxxx", rule(10), ""});
    // ↑ the end of the paste; the frame gave its row up
    CHECK(sink.vt().cursor_row() < 6);
    sink.vt().feed("\r\n");
    REQUIRE(screen.end_input());
    CHECK(sink.vt().screen() == V{rule(10), "status", "", "", "", ""});
}

TEST_CASE("ui screen: the preview shows the open block and gives way to committed text", "[ui]") {
    test::VtSink sink{8, 20};
    Screen screen{sink, opts(8, 20)};
    REQUIRE(screen.open());
    const V preview{"Some **bold"};
    screen.set_preview(preview);
    REQUIRE(screen.paint_now());
    CHECK(sink.vt().screen()[0] == "Some **bold");
    CHECK(sink.vt().screen()[1] == rule(20));
    screen.set_preview({});
    const V done{"Some bold text"};
    REQUIRE(screen.print(done));
    CHECK(sink.vt().screen() == V{"Some bold text", rule(20), "", "", "", "", "", ""});

    const V many{"1", "2", "3", "4", "5", "6", "7", "8", "9"};
    screen.set_preview(many);
    REQUIRE(screen.paint_now());
    CHECK(sink.vt().screen() == V{"Some bold text", "4", "5", "6", "7", "8", "9", rule(20)});
}

TEST_CASE("ui screen: what comes after a block that needed no byte goes below it", "[ui]") {
    test::VtSink sink{8, 20};
    Screen screen{sink, opts(8, 20)};
    REQUIRE(screen.open());
    const V block{"One.", "Two."};
    screen.set_preview(block);
    REQUIRE(screen.paint_now());
    const auto before = sink.bytes().size();
    screen.set_preview({});
    REQUIRE(screen.print(block));
    CHECK(sink.bytes().size() == before); // it stands there as it is
    REQUIRE(screen.print(V{"done"}));
    CHECK(sink.vt().screen() == V{"One.", "Two.", "done", rule(20), "", "", "", ""});
}

TEST_CASE("ui screen: a row is written again when it is done, unless it is sure to stand right",
          "[ui]") {
    // Terminals differ in how wide these are. Counted otherwise, columns of the preview were off.
    for (const std::string row :
         {"see \u324f\u324f below", "the \u2630 button", "शब्द और", "• one"}) {
        INFO(row);
        test::VtSink sink{8, 30};
        Screen screen{sink, opts(8, 30)};
        REQUIRE(screen.open());
        const V block{"plain", row};
        screen.set_preview(block);
        REQUIRE(screen.paint_now());
        const auto before = sink.bytes().size();
        screen.set_preview({});
        REQUIRE(screen.print(block));
        CHECK(sink.bytes().substr(before).contains(row));
        CHECK_FALSE(sink.bytes().substr(before).contains("plain"));
        CHECK(sink.vt().screen().at(1) == row);
    }
}

TEST_CASE("ui screen: a row with a character of unsure width changes whole", "[ui]") {
    test::VtSink sink{8, 30};
    Screen screen{sink, opts(8, 30)};
    REQUIRE(screen.open());
    for (const std::string sign : {"\u2630", "\u324f", "\u4dc0", "का", "⌚"}) {
        INFO(sign);
        screen.set_frame({"press the " + sign + " key"});
        REQUIRE(screen.paint_now());
        const auto before = sink.bytes().size();
        screen.set_frame({"press the " + sign + " button"});
        REQUIRE(screen.paint_now());
        CHECK(sink.bytes().substr(before).contains("press the " + sign + " button"));
    }
    // Of one that every terminal counts alike only what changed.
    screen.set_frame({"● 日本語 über 1s"});
    REQUIRE(screen.paint_now());
    const auto before = sink.bytes().size();
    screen.set_frame({"● 日本語 über 2s"});
    REQUIRE(screen.paint_now());
    CHECK_FALSE(sink.bytes().substr(before).contains("日"));
}

TEST_CASE("ui screen: the line editor gets the terminal once it took all of lol's update", "[ui]") {
    SlowSink sink{24, 40};
    Screen screen{sink, opts(24, 40)};
    REQUIRE(screen.open());
    REQUIRE(screen.begin_input());
    CHECK(sink.caught_up() == true);
    REQUIRE(screen.print(V{"a line"}));
    CHECK(sink.caught_up() == false);
    REQUIRE(screen.editor_draws("one\ntwo", 2)); // makes room for a row more
    CHECK(sink.caught_up() == true);
}

TEST_CASE("ui screen: while the line editor writes, what others print waits", "[ui]") {
    test::VtSink sink{8, 20};
    Screen screen{sink, opts(8, 20)};
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    REQUIRE(screen.begin_input());
    REQUIRE(screen.editor_draws("x", 1));
    const auto writes = sink.writes();
    REQUIRE(screen.print(V{"one"}));
    screen.set_frame({"status 2"});
    CHECK(screen.tick(std::chrono::steady_clock::now()) == false);
    REQUIRE(screen.paint_now());
    REQUIRE(screen.relayout());
    REQUIRE(screen.bell());
    REQUIRE(screen.print(V{"two"}));
    CHECK(sink.writes() == writes);
    REQUIRE(screen.editor_drew(1, {.row = 0, .col = 3}));
    REQUIRE(screen.paint_now());
    CHECK(sink.vt().screen() == V{"one", "two", rule(20), "❯ x", rule(20), "status 2", "", ""});
    CHECK(sink.bytes().contains('\a'));
}

TEST_CASE("ui screen: a lent terminal comes back with the end of the input, or after a moment",
          "[ui]") {
    test::VtSink sink{8, 20};
    Screen screen{sink, opts(8, 20)};
    REQUIRE(screen.open());
    REQUIRE(screen.begin_input());
    REQUIRE(screen.lend()); // the editor writes its prompt, and says nothing
    REQUIRE(screen.print(V{"one"}));
    test::FakeClock clock;
    CHECK(screen.tick(clock.now) == false);
    CHECK_FALSE(sink.bytes().contains("one"));
    clock.advance(100ms);
    CHECK(screen.tick(clock.now) == true);
    CHECK(sink.bytes().contains("one"));
    REQUIRE(screen.lend()); // it ends its row
    REQUIRE(screen.print(V{"two"}));
    CHECK_FALSE(sink.bytes().contains("two"));
    REQUIRE(screen.end_input());
    CHECK(sink.bytes().contains("two"));
}

TEST_CASE("ui screen: what a tick held back is owed until one finds nothing to paint", "[ui]") {
    test::VtSink sink{8, 20};
    Screen screen{sink, opts(8, 20)};
    REQUIRE(screen.open());
    test::FakeClock clock;
    screen.set_frame({"busy"});
    CHECK(screen.tick(clock.now) == true);
    screen.set_frame({"idle"}); // the run ended right after a frame
    clock.advance(10ms);
    CHECK(screen.tick(clock.now) == false);
    CHECK(screen.owes_frame());
    clock.advance(100ms);
    CHECK(screen.tick(clock.now) == true);
    CHECK(sink.vt().screen().at(1) == "idle");
    CHECK(screen.tick(clock.now) == false);
    CHECK_FALSE(screen.owes_frame());

    REQUIRE(screen.begin_input());
    REQUIRE(screen.lend());
    CHECK(screen.tick(clock.now) == false);
    CHECK(screen.owes_frame()); // else a line printed now waits for the next idle look
    clock.advance(100ms);
    REQUIRE(screen.tick(clock.now));
    CHECK(screen.tick(clock.now) == false);
    CHECK_FALSE(screen.owes_frame());
}

TEST_CASE("ui screen: the title and the bell come after what they are about", "[ui]") {
    test::VtSink sink{8, 40};
    Screen screen{sink, opts(8, 40)};
    REQUIRE(screen.open());
    REQUIRE(screen.begin_input());
    REQUIRE(screen.lend());
    REQUIRE(screen.print(V{"the reply"})); // it waits, as the editor writes
    screen.set_frame({"status"});
    screen.set_title("done");
    REQUIRE(screen.bell());
    test::FakeClock clock;
    CHECK(screen.tick(clock.now) == false);
    clock.advance(100ms);
    CHECK(screen.tick(clock.now) == true);
    const auto at = [&](std::string_view what) { return sink.bytes().find(what); };
    REQUIRE(sink.bytes().contains("\x1b]2;done\a"));
    CHECK(at("the reply") < at("\x1b]2;done"));
    CHECK(at("status") < at("\x1b]2;done"));
    CHECK(sink.bytes().ends_with('\a'));
}

TEST_CASE("ui screen: a key at a terminal that takes nothing holds no run up",
          "[ui][concurrency]") {
    for (const bool entered : {false, true}) {
        INFO("a line was entered: " << entered);
        SlowSink sink{24, 40};
        Screen screen{sink, opts(24, 40)};
        REQUIRE(screen.open());
        REQUIRE(screen.begin_input());
        if (entered) {
            REQUIRE(screen.end_input());
        }
        REQUIRE(screen.print(V{"one"}));
        sink.stall(true);
        auto editor = std::async(std::launch::async, [&] {
            return entered ? screen.begin_input().has_value()
                           : screen.editor_draws("x", 1).has_value();
        });
        sink.until_waited_for();
        auto run = std::async(std::launch::async, [&] {
            return screen.print(V{"two"}).has_value() &&
                   screen.tick(std::chrono::steady_clock::now()).has_value();
        });
        CHECK(run.wait_for(10s) == std::future_status::ready); // it used to wait, too
        sink.stall(false);
        CHECK(run.get());
        CHECK(editor.get());
        if (!entered) {
            REQUIRE(screen.editor_drew(1, {.row = 0, .col = 3}));
        }
        REQUIRE(sink.catch_up());
        const auto rows = sink.vt().transcript();
        CHECK(std::ranges::count(rows, "one") == 1);
        CHECK(std::ranges::count(rows, "two") == 1);
        CHECK(std::ranges::find(rows, "one") < std::ranges::find(rows, "two"));
    }
}

TEST_CASE("ui screen: a block that is done stands where its preview stood", "[ui]") {
    const Style color{.color = true};
    test::VtSink sink{16, 20};
    auto o = opts(16, 20);
    o.style = color;
    Screen screen{sink, o};
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    REQUIRE(screen.print(V{"❯ and?"}, Voice::asked));
    const V block{color.paint(Tone::bold, "A title"), "", "- and a row that is longer"};
    screen.set_preview(block, Voice::prose);
    REQUIRE(screen.paint_now());
    const auto shown = sink.vt().screen();
    CHECK(shown == V{"❯ and?",
                     "",
                     "A title",
                     "",
                     "- and a row that is",
                     "longer",
                     rule(20),
                     "status",
                     "",
                     "",
                     "",
                     "",
                     "",
                     "",
                     "",
                     ""});
    const auto before = sink.bytes().size();
    screen.set_preview({});
    REQUIRE(screen.print(block, Voice::prose));
    CHECK(sink.vt().screen() == shown);
    const auto wrote = sink.bytes().substr(before);
    CHECK_FALSE(wrote.contains("title")); // it is there: not written twice
    CHECK(wrote.contains("longer"));      // but for a line of two rows, which has to be one
    CHECK(sink.vt().wraps(4));
    // Of one that takes more than half of the window the last rows show.
    V many;
    for (int i = 0; i < 30; ++i) {
        many.push_back(std::format("row {}", i));
    }
    screen.set_preview(many, Voice::more);
    REQUIRE(screen.paint_now());
    const auto rows = sink.vt().screen();
    CHECK(std::ranges::count_if(rows, [](const auto& r) { return r.starts_with("row"); }) == 8);
    CHECK(rows[13] == "row 29");
}

TEST_CASE("ui screen: groups have a blank row between them, and none has two", "[ui]") {
    test::VtSink sink{40, 20};
    Screen screen{sink, opts(40, 20)};
    REQUIRE(screen.print(V{"banner"}, Voice::event)); // nothing above it
    REQUIRE(screen.open());
    const auto say = [&](std::string_view line, Voice voice) {
        REQUIRE(screen.print(V{std::string{line}}, voice));
    };
    say("hint", Voice::event);
    say("", Voice::asked); // it brings its own
    say("❯ go", Voice::asked);
    say("plan", Voice::block);
    say("text", Voice::prose);
    say("more of it", Voice::more);
    say("✓ a", Voice::event);
    say("✓ b", Voice::event);
    say("", Voice::more); // the next block of a message
    say("goes on", Voice::more);
    say("another message", Voice::prose);
    say("report", Voice::block);
    say("list", Voice::block);
    say("", Voice::asked);
    say("❯ /effort high", Voice::asked);
    say("effort: high", Voice::event);
    CHECK(sink.vt().transcript() ==
          V{"banner",          "hint",  "",       "❯ go", "plan", "",        "text",
            "more of it",      "",      "✓ a",    "✓ b",  "",     "goes on", "",
            "another message", "",      "report", "",     "list", "",        "❯ /effort high",
            "effort: high",    rule(20)});
}

TEST_CASE("ui screen: a terminal that knows no escape codes gets lines and none of them", "[ui]") {
    test::VtSink sink{20, 40};
    auto o = opts(20, 40);
    o.live = false;
    o.sync = true;
    {
        Screen screen{sink, o};
        REQUIRE(screen.print(V{"banner"}, Voice::event));
        REQUIRE(screen.open());
        screen.set_title("lol");
        screen.set_frame({" status 1s"});
        screen.set_preview(V{"an open line"});
        test::FakeClock clock;
        // The prompt comes once nothing was printed for a moment, not after each paragraph.
        const auto quiet = [&] {
            CHECK(screen.tick(clock.now) == false);
            clock.advance(300ms);
            CHECK(screen.tick(clock.now) == false);
            CHECK_FALSE(sink.bytes().ends_with("❯ "));
            clock.advance(300ms);
            CHECK(screen.tick(clock.now) == false);
            CHECK(screen.tick(clock.now) == false);
        };
        REQUIRE(screen.begin_input());
        quiet();
        CHECK(sink.bytes() == "banner\n❯ ");
        REQUIRE(screen.end_input());
        REQUIRE(screen.print(V{"", "❯ go"}, Voice::asked)); // the terminal's echo has it already
        REQUIRE(screen.begin_input());
        REQUIRE(screen.print(V{"the answer"}, Voice::prose));
        REQUIRE(screen.print(V{"more of it"}, Voice::more));
        quiet();
        CHECK(sink.bytes() == "banner\n❯ \nthe answer\nmore of it\n❯ ");
        // A question shows once, not at each second it still waits.
        const auto before = sink.bytes().size();
        for (const int left : {60, 59, 58}) {
            screen.set_frame({std::format(" ? 1 pick (defaults in {} s)", left), " ▸ yes  no"}, 2);
            clock.advance(1s);
            CHECK(screen.tick(clock.now) == (left == 60));
        }
        CHECK(sink.bytes().substr(before) == "\n ? 1 pick (defaults in 60 s)\n ▸ yes  no\n❯ ");
        REQUIRE(screen.end_input());
        // Nor does a picker at each look at the keyboard.
        const auto picker = sink.bytes().size();
        for (const auto* const marked : {"▸ a\n  b", "▸ a\n  b", "  a\n▸ b"}) {
            screen.set_frame({marked});
            REQUIRE(screen.paint_now());
        }
        REQUIRE(screen.bell()); // Emacs' shell shows it as `^G`
        CHECK(sink.bytes().substr(picker) == "▸ a\n  b\n  a\n▸ b\n");
        REQUIRE(screen.relayout());
    }
    CHECK_FALSE(sink.bytes().contains('\x1b'));
}

TEST_CASE("ui screen: a preview that changes in place repaints its rows, not the live area",
          "[ui]") {
    test::VtSink sink{8, 20};
    Screen screen{sink, opts(8, 20)};
    REQUIRE(screen.open());
    screen.set_preview(V{"line one", "line tw"});
    REQUIRE(screen.paint_now());
    const auto before = sink.bytes().size();
    screen.set_preview(V{"line one", "line two"});
    REQUIRE(screen.paint_now());
    const auto painted = sink.bytes().substr(before);
    CHECK_FALSE(painted.contains("\x1b[J"));
    CHECK_FALSE(painted.contains("line one")); // unchanged: not written again
    CHECK(sink.vt().screen()[1] == "line two");
    screen.set_preview(V{"line one", "line two", "three"}); // one more row: laid out again
    REQUIRE(screen.paint_now());
    CHECK(sink.vt().screen()[2] == "three");
}

TEST_CASE("ui screen: frames repaint at most 10 times a second", "[ui]") {
    test::VtSink sink{10, 40};
    Screen screen{sink, opts(10, 40)};
    REQUIRE(screen.open());
    test::FakeClock clock;
    int painted = 0;
    for (int ms = 0; ms < 1000; ++ms) {
        screen.set_frame({std::format("tick {}", ms)});
        const auto r = screen.tick(clock.now);
        REQUIRE(r.has_value());
        painted += *r ? 1 : 0;
        clock.advance(1ms);
    }
    CHECK(painted == 10);
    CHECK(screen.frames() == 10);
    CHECK(sink.vt().screen()[1] == "tick 900");
    CHECK(screen.tick(clock.now) == true); // the last change still lands
    CHECK(sink.vt().screen()[1] == "tick 999");
    CHECK(screen.tick(clock.now + 1s) == false); // nothing pending, nothing painted
}

TEST_CASE("ui screen: title, bell, synchronized output, close", "[ui]") {
    test::VtSink sink{6, 20};
    auto o = opts(6, 20);
    o.sync = true;
    sink.vt().feed("\x1b]2;my shell\x07");
    Screen screen{sink, o};
    REQUIRE(screen.open());
    screen.set_title("lol · sales · \x1b[2Jbuild 60%");
    screen.set_frame({"status"});
    REQUIRE(screen.paint_now());
    CHECK(sink.vt().title() == "lol · sales · build 60%");
    CHECK(sink.vt().sync_begins() >= 2);
    REQUIRE(screen.bell());
    CHECK(sink.vt().bells() == 1);
    const V line{"ke\x1b]2;hijacked\apt"}; // nothing printed or in the frame retitles the window
    REQUIRE(screen.print(line));
    screen.set_frame({"st\x1b]2;hijacked\aatus"});
    REQUIRE(screen.paint_now());
    CHECK(sink.vt().title() == "lol · sales · build 60%");
    REQUIRE(screen.close());
    CHECK(sink.vt().title() == "my shell"); // as before lol
    CHECK(sink.vt().screen() == V{"kept", "", "", "", "", ""});
    CHECK(sink.vt().cursor_row() == 1);
    const auto writes = sink.writes();
    REQUIRE(screen.close()); // idempotent
    CHECK(sink.writes() == writes);
}

TEST_CASE("ui screen: a title that changed and changed back between two paints is sent again",
          "[ui]") {
    test::VtSink sink{6, 20};
    Screen screen{sink, opts(6, 20)};
    REQUIRE(screen.open());
    const auto sent = [&] {
        std::size_t n = 0;
        for (auto at = sink.bytes().find("\x1b]2;✓ lol"); at != std::string::npos;
             at = sink.bytes().find("\x1b]2;✓ lol", at + 1)) {
            ++n;
        }
        return n;
    };
    screen.set_title("✓ lol");
    REQUIRE(screen.paint_now());
    CHECK(sent() == 1);
    // A run quicker than a paint: whoever watches the title still sees that one ended.
    screen.set_title("lol · working");
    screen.set_title("✓ lol");
    REQUIRE(screen.paint_now());
    CHECK(sent() == 2);
    screen.set_title("✓ lol"); // set again with no change: nothing new to tell
    REQUIRE(screen.paint_now());
    CHECK(sent() == 2);
}

TEST_CASE("ui screen: resize re-lays out at the new width", "[ui]") {
    test::VtSink sink{6, 20};
    Screen screen{sink, opts(6, 20)};
    REQUIRE(screen.open());
    screen.set_frame({"a status line that is long"});
    REQUIRE(screen.paint_now());
    CHECK(sink.vt().screen()[1] == "a status line that…");
    sink.vt().resize(6, 10);
    CHECK(screen.size().cols == 10);
    REQUIRE(screen.relayout()); // Ctrl-L
    CHECK(sink.vt().screen()[1].starts_with("a status…"));
}

TEST_CASE("ui screen: a printed line moves the live area, it does not redraw it", "[ui]") {
    test::VtSink sink{8, 20};
    Screen screen{sink, opts(8, 20)};
    REQUIRE(screen.open());
    screen.set_frame({"status", "agent a"});
    REQUIRE(screen.begin_input());
    sink.vt().feed("❯ hi");
    edited(screen, "hi", {.row = 0, .col = 4});
    for (int i = 1; i <= 6; ++i) { // from an empty screen until it scrolls
        const auto before = sink.bytes().size();
        REQUIRE(screen.print(V{std::format("line {}", i)}));
        const auto wrote = sink.bytes().substr(before);
        CHECK_FALSE(wrote.contains("status"));
        CHECK_FALSE(wrote.contains("─"));
        CHECK(wrote.size() < 40);
    }
    CHECK(sink.vt().transcript() == V{"line 1",
                                      "line 2",
                                      "line 3",
                                      "line 4",
                                      "line 5",
                                      "line 6",
                                      rule(20),
                                      "❯ hi",
                                      rule(20),
                                      "status",
                                      "agent a"});
    CHECK(sink.vt().cursor_row() == 4);
    CHECK(sink.vt().cursor_col() == 4);
    // More than the screen holds goes through the redraw: nothing of it is lost.
    REQUIRE(screen.print(V{"a", "b", "c", "d", "e", "f"}));
    CHECK(sink.vt().transcript().size() == 17);
    CHECK(sink.vt().row(5) == rule(20));
}

TEST_CASE("ui screen: a finished line takes its preview's row, and nothing moves", "[ui]") {
    test::VtSink sink{8, 20};
    Screen screen{sink, opts(8, 20)};
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    screen.set_preview(V{"  int x"});
    REQUIRE(screen.paint_now());
    CHECK(sink.vt().screen() == V{"  int x", rule(20), "status", "", "", "", "", ""});
    const auto before = sink.bytes().size();
    screen.set_preview({});
    REQUIRE(screen.print(V{"  int x;"}));
    CHECK(sink.vt().screen() == V{"  int x;", rule(20), "status", "", "", "", "", ""});
    CHECK(sink.bytes().size() - before < 40);
    // Two preview rows for one line: what is under them moves up.
    screen.set_preview(V{"a", "b"});
    REQUIRE(screen.paint_now());
    screen.set_preview({});
    REQUIRE(screen.print(V{"ab"}));
    CHECK(sink.vt().screen() == V{"  int x;", "ab", rule(20), "status", "", "", "", ""});
}

TEST_CASE("ui screen: a line wider than the window stays one line for the terminal", "[ui]") {
    test::VtSink sink{8, 20};
    Screen screen{sink, opts(8, 20)};
    REQUIRE(screen.open());
    const V url{"https://example.com/a/long/path"};
    REQUIRE(screen.print(url));
    CHECK(sink.vt().screen()[0] == "https://example.com/");
    CHECK(sink.vt().screen()[1] == "a/long/path");
    CHECK(sink.vt().wraps(0)); // a copy joins the two
    CHECK_FALSE(sink.vt().wraps(1));
    const V full{std::string(20, 'x'), "next"}; // exactly a row: no empty one after it
    REQUIRE(screen.print(full));
    CHECK(sink.vt().screen()[3] == "next");
}

TEST_CASE("ui screen: a sentence of several rows is one line, wherever it is printed", "[ui]") {
    const std::string text =
        "Look at the file `src/a.cpp`, then see https://example.com/a/long/path "
        "日本 日本 日本 and say what you found.";
    test::VtSink sink{9, 20};
    Screen screen{sink, opts(9, 20)};
    REQUIRE(screen.open());
    screen.set_frame({"status", "agent"});
    screen.set_preview(V{"an open line"});
    REQUIRE(screen.begin_input());
    sink.vt().feed("❯ hi");
    edited(screen, "hi", {.row = 0, .col = 4});
    const auto line = render_markdown(text, 20, Style{});
    REQUIRE(line.size() == 1);
    const auto words = [](std::string_view s) { // a run of blanks is one
        std::string out;
        for (const char c : s) {
            if (c != ' ' || !out.ends_with(' ')) {
                out += c;
            }
        }
        return out;
    };
    // On rows still free, then where it scrolls, then more than the screen holds, and one made for
    // another width than the window has by now: the prompt stays where it is, and a copy is whole.
    const auto prompt_stands = [&] {
        CHECK(sink.vt().row(sink.vt().cursor_row()) == "❯ hi");
        CHECK(sink.vt().cursor_col() == 4);
        const auto all = sink.vt().transcript();
        CHECK(std::ranges::count(all, rule(sink.vt().size().cols)) == 2);
        CHECK(all.back() == "agent");
    };
    for (const std::size_t cols : {20UZ, 23UZ, 17UZ}) {
        INFO("a window of " << cols);
        if (cols != sink.vt().size().cols) {
            sink.vt().resize(9, cols);
            REQUIRE(screen.relayout());
        }
        for (const auto& lines : {V{"short"}, line, V{line[0], line[0]}, V{"after"}}) {
            const auto had = sink.vt().copied().size();
            REQUIRE(screen.print(lines));
            const auto copied = sink.vt().copied();
            REQUIRE(copied.size() == had + lines.size());
            for (std::size_t i = 0; i < lines.size(); ++i) {
                const auto got = copied[copied.size() - 6 - lines.size() + i];
                CHECK(words(got) == words(lines[i]));
            }
            prompt_stands();
        }
    }
}

TEST_CASE("ui screen: a link covers its text, not the blanks that fill its row", "[ui]") {
    test::VtSink sink{12, 40};
    auto o = opts(12, 40);
    o.links = Links{{.urls = true}, {}};
    Screen screen{sink, o};
    screen.learn_link("#12", "https://example.com/pull/12");
    REQUIRE(screen.open());
    const std::string url = "https://example.com/" + std::string(40, 'x');
    REQUIRE(screen.print(
        render_markdown("one two three four five six seven #12 eight nine " + url + " ten\n",
                        40,
                        Style{.color = true})));
    using Link = std::pair<std::string, std::string>;
    CHECK(sink.vt().links() ==
          std::vector<Link>{{"#12", "https://example.com/pull/12"}, {url, url}});
    CHECK(sink.vt().copied().size() == 2); // one line, and the rule
}

TEST_CASE("ui screen: a step of the live area writes the columns that changed, no others", "[ui]") {
    const Style color{.color = true};
    test::VtSink sink{10, 100};
    auto o = opts(10, 100);
    o.style = color;
    Screen screen{sink, o};
    REQUIRE(screen.open());
    const auto frame = [&](std::string_view spinner, int seconds, std::string_view action) {
        const auto row = [&](std::string_view name) {
            return " " + color.paint(Tone::green, spinner) + " " +
                   color.paint(Tone::magenta, name) + "   " + color.paint(Tone::dim, "router/") +
                   text::fit(action, 50) +
                   color.paint(Tone::dim, std::format("{:>4}s   239k", seconds));
        };
        return V{color.paint(Tone::dim, "status"), row("worker:a"), row("worker:b")};
    };
    screen.set_frame(frame("⠋", 8, "edit src/graph/pages.cpp"));
    REQUIRE(screen.paint_now());
    const auto step = [&](const V& next) {
        const auto before = sink.bytes().size();
        screen.set_frame(next);
        REQUIRE(screen.paint_now());
        // The same as on a terminal that got the rows whole, colours too.
        test::Vt whole{10, 100};
        for (const auto& row : next) {
            whole.feed(row + "\r\n");
        }
        for (std::size_t r = 0; r < next.size(); ++r) {
            CHECK(sink.vt().painted(r + 1) == whole.painted(r));
        }
        return sink.bytes().substr(before);
    };
    const auto spun = step(frame("⠙", 8, "edit src/graph/pages.cpp"));
    CHECK(spun.size() < 60);
    CHECK_FALSE(spun.contains("worker"));
    CHECK_FALSE(spun.contains("\x1b[2K"));
    const auto second = step(frame("⠙", 9, "edit src/graph/pages.cpp"));
    CHECK(second.size() < 60);
    CHECK_FALSE(second.contains("239k"));
    CHECK(step(frame("⠹", 10, "edit src/graph/pages.cpp")).size() < 100);
    CHECK_FALSE(step(frame("⠹", 10, "bash 日本 ctest")).contains("239k"));
    CHECK(step(frame("⠹", 10, "bash 本日 ctest")).contains("本日"));
    CHECK(step(frame("⠹", 10, "bash a日b ctest")).contains("a日b"));
    CHECK(step(frame("⠹", 10, "bash a日b ctest")).empty()); // nothing changed
    // Shorter: what the old row had more goes, without blanks written over it.
    CHECK_FALSE(step(V{color.paint(Tone::dim, "stat"), "x", ""}).contains("  "));
    // Characters terminals do not agree on (an emoji, a mark on another character): the whole row,
    // as the columns after them may be others than counted.
    CHECK(step(V{"go \u26a0\ufe0f on 1s", "🚀 up 1s", ""}).contains("🚀 up 1s"));
    const auto emoji = step(V{"go \u26a0\ufe0f on 2s", "🚀 up 2s", ""});
    CHECK(emoji.contains("go \u26a0\ufe0f on 2s"));
    CHECK(emoji.contains("🚀 up 2s"));
    // A style that is not one of lol's: whole too.
    CHECK(step(V{"\x1b[38;5;9mred\x1b[0m 1s", "", ""}).contains("red 1s") == false);
    CHECK(step(V{"\x1b[38;5;9mred\x1b[0m 2s", "", ""}).contains("red"));
}

TEST_CASE("ui screen: rows of the live area drawn a step at a time end as if drawn whole", "[ui]") {
    const Style color{.color = true};
    const std::vector<std::string> parts{
        "a", "b", " ", "  ", "日", "本", "─", "●", "12", "é", "e\u0301", "🚀"};
    const std::array tones{Tone::dim, Tone::bold, Tone::green, Tone::red, Tone::underline};
    std::mt19937 rng(20261224);
    const auto row = [&] {
        std::string out;
        for (auto n = rng() % 12; n > 0; --n) {
            const auto& part = parts[rng() % (rng() % 4 == 0 ? parts.size() : parts.size() - 2)];
            out += rng() % 2 == 0 ? part : color.paint(tones.at(rng() % tones.size()), part);
        }
        return out;
    };
    test::VtSink sink{6, 30};
    auto o = opts(6, 30);
    o.style = color;
    Screen screen{sink, o};
    REQUIRE(screen.open());
    V now{"", ""};
    screen.set_frame(now);
    screen.set_preview(V{"p"});
    REQUIRE(screen.paint_now());
    for (int i = 0; i < 3000; ++i) {
        now[rng() % 2] = row();
        auto preview = text::strip_ansi("p" + row());
        screen.set_frame(now);
        screen.set_preview(V{preview});
        REQUIRE(screen.paint_now());
        test::Vt whole{6, 30};
        whole.feed(preview + "\r\n\r\n" + now[0] + "\r\n" + now[1]);
        INFO(test::visible(now[0]) << " and " << test::visible(now[1]));
        REQUIRE(sink.vt().row(0) == whole.row(0));
        for (const std::size_t r : {2UZ, 3UZ}) {
            REQUIRE(sink.vt().row(r) == whole.row(r));
            REQUIRE(sink.vt().painted(r).starts_with( // but for the blanks it ends in
                whole.painted(r).substr(0,
                                        whole.painted(r).find_last_not_of(" <>;0123456789") + 1)));
        }
    }
}

TEST_CASE("ui screen: no row of the live area ends in blanks a copy would have", "[ui]") {
    const Style color{.color = true};
    test::VtSink sink{8, 20};
    Screen screen{sink, opts(8, 20)};
    REQUIRE(screen.open());
    screen.set_frame({"status   ", color.paint(Tone::dim, "agent   ") + "  ", "   "});
    REQUIRE(screen.paint_now());
    screen.set_frame({"status 1   ", color.paint(Tone::dim, "agents   ") + "  ", " "});
    REQUIRE(screen.paint_now());
    CHECK_FALSE(sink.bytes().contains("status  "));
    CHECK_FALSE(sink.bytes().contains("agent "));
    CHECK_FALSE(sink.bytes().contains("agents "));
    // Nor does one as wide as the window go on in the next.
    screen.set_frame({std::string(20, 'x'), std::string(30, 'y'), "z"});
    REQUIRE(screen.paint_now());
    CHECK(sink.vt().copied() == V{rule(20), std::string(20, 'x'), std::string(19, 'y') + "…", "z"});
}

TEST_CASE("ui screen: a live area on the first row leaves no copy in the history", "[ui]") {
    test::VtSink sink{6, 20};
    Screen screen{sink, opts(6, 20)};
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    REQUIRE(screen.paint_now());
    REQUIRE(screen.begin_input());
    CHECK(sink.vt().history().empty());
}

TEST_CASE("ui screen: a narrower window leaves no old rule behind", "[ui]") {
    for (const std::size_t blank : {0UZ, 6UZ}) { // at the bottom, and high on a fresh screen
        INFO(blank << " blank rows below");
        test::VtSink sink{12, 40};
        Screen screen{sink, opts(12, 40)};
        sink.vt().move_to(6 - blank, 0);
        REQUIRE(screen.open());
        screen.set_frame({"status that is about thirty wide"});
        screen.set_preview(V{"an open line of the reply, 40 wide or so"});
        REQUIRE(screen.print(V{"one", "two"}));
        REQUIRE(screen.begin_input());
        sink.vt().feed("❯ hi");
        edited(screen, "hi", {.row = 0, .col = 4});

        sink.vt().resize(12, 25);
        REQUIRE(screen.relayout());
        const auto all = sink.vt().transcript();
        CHECK(std::ranges::count(all, rule(25)) == 2);
        CHECK(std::ranges::count_if(all, [](const auto& r) { return r.contains("─"); }) == 2);
        CHECK(std::ranges::count(all, "one") == 1);
        CHECK(std::ranges::count(all, "two") == 1);
        CHECK(std::ranges::count(all, "status that is about thi…") == 1);
        CHECK(sink.vt().row(sink.vt().cursor_row()) == "❯ hi");
        CHECK(sink.vt().cursor_col() == 4);
        REQUIRE(screen.print(V{"three"}));
        CHECK(sink.vt().row(sink.vt().cursor_row()) == "❯ hi");
    }
}

TEST_CASE("ui screen: a narrower window makes room for all rows of the input", "[ui]") {
    test::VtSink sink{12, 40};
    Screen screen{sink, opts(12, 40)};
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    REQUIRE(screen.print(V{"1", "2", "3", "4"}));
    REQUIRE(screen.begin_input());
    sink.vt().feed("❯ abcdefghijklmnopqrstuvwxyz");
    edited(screen, "abcdefghijklmnopqrstuvwxyz", {.row = 0, .col = 28});

    sink.vt().resize(12, 20);
    REQUIRE(screen.relayout());
    CHECK(sink.vt().transcript() ==
          V{"1", "2", "3", "4", rule(20), "❯ abcdefghijklmnopqr", "stuvwxyz", rule(20), "status"});
    CHECK(sink.vt().row(sink.vt().cursor_row()) == "stuvwxyz");
    CHECK(sink.vt().cursor_col() == 8);
}

TEST_CASE("ui screen: a terminal that cuts its rows loses no text above the prompt", "[ui]") {
    test::VtSink sink{12, 40};
    sink.vt().cuts_rows();
    auto o = opts(12, 40);
    o.wraps_anew = false;
    Screen screen{sink, o};
    REQUIRE(screen.open());
    screen.set_frame({"status that is about thirty wide", "an agent, and what it does now"});
    REQUIRE(screen.print(V{"1", "2", "3", "4"}));
    REQUIRE(screen.begin_input());
    sink.vt().feed("❯ hi");
    edited(screen, "hi", {.row = 0, .col = 4});
    for (const std::size_t cols : {15UZ, 30UZ, 12UZ, 40UZ}) {
        INFO(cols);
        sink.vt().resize(12, cols);
        REQUIRE(screen.relayout());
        const auto all = sink.vt().transcript();
        REQUIRE(all.size() == 9);
        CHECK(V{all.begin(), all.begin() + 4} == V{"1", "2", "3", "4"});
        CHECK(V{all.begin() + 4, all.begin() + 7} == V{rule(cols), "❯ hi", rule(cols)});
        CHECK(sink.vt().row(sink.vt().cursor_row()) == "❯ hi");
    }
}

TEST_CASE("ui screen: after a resize the line editor's next key finds its rows", "[ui]") {
    // At the next key the editor goes up as many rows as the ones it wrote before take at the new
    // width, by its own count, and writes the input anew from there.
    struct Case {
        std::size_t from;
        std::size_t to;
        std::size_t up;
        V rows;
    };

    for (const auto& c : {Case{20, 40, 1, {"❯ abcdefghijklmnopqrstuvwxyz!"}},
                          Case{40, 20, 1, {"❯ abcdefghijklmnop←", "  qrstuvwxyz!"}},
                          Case{20, 19, 2, {"❯ abcdefghijklmno←", "  pqrstuvwxyz!"}},
                          Case{20, 14, 2, {"❯ abcdefghij←", "  klmnopqrst←", "  uvwxyz!"}}}) {
        INFO(c.from << " to " << c.to << " columns");
        test::VtSink sink{16, c.from};
        Screen screen{sink, opts(16, c.from)};
        REQUIRE(screen.open());
        screen.set_frame({"status"});
        const V text{"1", "2", "3", "4", "5", "6"};
        REQUIRE(screen.print(text));
        REQUIRE(screen.begin_input());
        const bool two = c.from < 30;
        edited(screen,
               "abcdefghijklmnopqrstuvwxyz",
               two ? Cell{.row = 1, .col = 12} : Cell{.row = 0, .col = 28},
               two ? 2 : 1);
        sink.vt().feed(two ? "\r❯ abcdefghijklmnop\r\n  qrstuvwxyz" // over what is there
                           : "\r❯ abcdefghijklmnopqrstuvwxyz");

        sink.vt().resize(16, c.to);
        REQUIRE(screen.relayout());
        REQUIRE(
            screen.editor_draws("abcdefghijklmnopqrstuvwxyz!", std::max(c.rows.size(), c.up + 1)));
        std::string typed = std::format("\r\x1b[{}A", c.up);
        for (const auto& row : c.rows) {
            typed += (&row == c.rows.data() ? "" : "\r\n") + row + "\x1b[K";
        }
        sink.vt().feed(typed);
        for (auto left = c.rows.size(); left <= c.up; ++left) { // the rows it had and needs no more
            sink.vt().feed("\r\n\x1b[K");
        }
        const Cell end{.row = c.rows.size() - 1, .col = text::width(c.rows.back())};
        sink.vt().feed(c.up + 1 > c.rows.size() ? std::format("\x1b[{}A", c.up + 1 - c.rows.size())
                                                : "");
        REQUIRE(screen.editor_drew(c.rows.size(), end));
        auto want = text;
        want.push_back(rule(c.to));
        std::ranges::copy(c.rows, std::back_inserter(want));
        want.push_back(rule(c.to));
        want.emplace_back("status");
        CHECK(sink.vt().transcript() == want);
    }
}

TEST_CASE("ui screen: Ctrl-L takes no text away, wherever the cursor is in the input", "[ui]") {
    test::VtSink sink{10, 20};
    Screen screen{sink, opts(10, 20)};
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    REQUIRE(screen.print(V{"one", "two"}));
    REQUIRE(screen.begin_input());
    edited(screen, "abcdefghijklmnopqrstuvwxyz", {.row = 1, .col = 12}, 2);
    const auto shown = sink.vt().transcript();
    for (const std::size_t row : {3UZ, 4UZ}) { // the input's first and its last
        REQUIRE(screen.editor_draws("abcdefghijklmnopqrstuvwxyz", 2));
        sink.vt().move_to(row, 5);
        REQUIRE(screen.editor_drew(2, {.row = row - 3, .col = 5}));
        REQUIRE(screen.relayout());
        CHECK(sink.vt().transcript() == shown);
        CHECK(sink.vt().cursor_row() == row);
        CHECK(sink.vt().cursor_col() == 5);
    }
}

TEST_CASE("ui screen: the fake terminal keeps what a user saw, of a row written in parts too",
          "[ui]") {
    test::VtSink sink{8, 40};
    auto o = opts(8, 40);
    o.sync = true;
    Screen screen{sink, o};
    REQUIRE(screen.open());
    screen.set_frame({"build · 0/4 done"});
    REQUIRE(screen.paint_now());
    const auto before = sink.vt().seen().size();
    screen.set_frame({"build · 1/4 done"});
    REQUIRE(screen.paint_now());
    CHECK(sink.vt().seen().substr(before) == "build · 1/4 done\n");
    CHECK_FALSE(sink.bytes().contains("1/4 done")); // only its `1` was written
}

TEST_CASE("ui screen: the fake terminal takes a character wider than its window", "[ui]") {
    test::Vt vt{2, 4};
    vt.feed("a界b");
    vt.resize(4, 1);
    CHECK(vt.transcript() == V{"a", "界", "b"});

    test::Vt wide{2, 8}; // the cursor stays on its character, also behind a short row
    wide.feed("ab界c\x1b[1D");
    wide.resize(2, 3);
    CHECK(wide.transcript() == V{"ab", "界c"});
    CHECK(wide.row(wide.cursor_row()) == "界c");
    CHECK(wide.cursor_col() == 2);
}

TEST_CASE("ui screen: a lower window loses no text and keeps the prompt under the cursor", "[ui]") {
    test::VtSink sink{12, 20};
    Screen screen{sink, opts(12, 20)};
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    REQUIRE(screen.print(V{"1", "2", "3", "4", "5", "6"}));
    REQUIRE(screen.begin_input());
    sink.vt().feed("❯ hi");
    edited(screen, "hi", {.row = 0, .col = 4});
    for (const std::size_t rows : {10UZ, 8UZ, 5UZ}) { // blanks go, then what is under the cursor
        INFO(rows << " rows");
        sink.vt().resize(rows, 20);
        REQUIRE(screen.relayout());
        CHECK(sink.vt().transcript() ==
              V{"1", "2", "3", "4", "5", "6", rule(20), "❯ hi", rule(20), "status"});
        CHECK(sink.vt().row(sink.vt().cursor_row()) == "❯ hi");
    }
}

TEST_CASE("ui screen: a higher window shows one live area, whatever tmux pulls back", "[ui]") {
    // What a run went through (dogfood R4): narrower and lower twice, then large at once.
    test::VtSink sink{42, 130};
    Screen screen{sink, opts(42, 130)};
    REQUIRE(screen.open());
    V text;
    for (int i = 1; i <= 20; ++i) {
        text.push_back(std::format("text {}", i));
    }
    REQUIRE(screen.print(text));
    screen.set_frame({"status", "worker a", "worker b", "worker c"});
    REQUIRE(screen.begin_input());
    sink.vt().feed("❯ hi");
    edited(screen, "hi", {.row = 0, .col = 4});
    for (const Size size : {Size{24, 80}, Size{14, 45}, Size{42, 130}, Size{50, 130}}) {
        INFO(size.rows << " × " << size.cols);
        sink.vt().resize(size.rows, size.cols);
        REQUIRE(screen.relayout());
        const auto all = sink.vt().transcript();
        CHECK(std::ranges::count(all, rule(size.cols)) == 2);
        CHECK(std::ranges::count_if(all, [](const auto& r) { return r.contains("─"); }) == 2);
        CHECK(std::ranges::count(all, "status") == 1);
        CHECK(std::ranges::count(all, "❯ hi") == 1);
        CHECK(std::ranges::count_if(all, [](const auto& r) { return r.starts_with("text"); }) ==
              20);
        CHECK(sink.vt().row(sink.vt().cursor_row()) == "❯ hi");
        CHECK(sink.vt().cursor_col() == 4);
    }
    REQUIRE(screen.print(V{"after"}));
    CHECK(std::ranges::count(sink.vt().transcript(), "after") == 1);
    CHECK(sink.vt().row(sink.vt().cursor_row()) == "❯ hi");
}

TEST_CASE("ui screen: a higher window early in a session leaves no blank rows over the prompt",
          "[ui]") {
    test::VtSink sink{10, 20};
    Screen screen{sink, opts(10, 20)};
    sink.vt().feed("$ 1\r\n$ 2\r\n$ 3\r\n$ lol\r\n");
    REQUIRE(screen.open());
    REQUIRE(screen.print(V{"a", "b"}));
    screen.set_frame({"status"});
    REQUIRE(screen.begin_input());
    sink.vt().feed("❯ hi");
    edited(screen, "hi", {.row = 0, .col = 4});
    V want{"$ 1", "$ 2", "$ 3", "$ lol", "a", "b", rule(20), "❯ hi", rule(20), "status"};
    REQUIRE(sink.vt().screen() == want); // on the last row, with nothing scrolled off

    for (const std::size_t rows : {20UZ, 9UZ, 14UZ}) {
        INFO(rows << " rows");
        sink.vt().resize(rows, 20);
        REQUIRE(screen.relayout());
        CHECK(sink.vt().transcript() == want);
        CHECK(sink.vt().row(sink.vt().cursor_row()) == "❯ hi");
        CHECK(sink.vt().cursor_col() == 4);
        // A line costs little more than its text again.
        const auto before = sink.bytes().size();
        REQUIRE(screen.print(V{std::format("at {}", rows)}));
        want.insert(want.end() - 4, std::format("at {}", rows));
        CHECK(sink.vt().transcript() == want);
        CHECK(sink.bytes().size() - before < 40);
        CHECK(sink.vt().row(sink.vt().cursor_row()) == "❯ hi");
    }
}

TEST_CASE("ui screen: a line printed right after a resize finds the new size out itself", "[ui]") {
    // Text streams from another thread: it does not wait for the tick that notices the window.
    for (const std::size_t cols : {14UZ, 30UZ}) {
        INFO(cols << " columns");
        test::VtSink sink{12, 20};
        Screen screen{sink, opts(12, 20)};
        REQUIRE(screen.open());
        screen.set_frame({"status"});
        REQUIRE(screen.print(V{"1", "2", "3", "4", "5", "6"}));
        screen.set_preview(V{"a raw line, 18 wid"});
        REQUIRE(screen.begin_input());
        sink.vt().feed("❯ hi");
        edited(screen, "hi", {.row = 0, .col = 4});
        sink.vt().resize(12, cols);
        screen.set_preview({});
        REQUIRE(screen.print(V{"a line"}));
        CHECK(sink.vt().transcript() ==
              V{"1", "2", "3", "4", "5", "6", "a line", rule(cols), "❯ hi", rule(cols), "status"});
        CHECK(sink.vt().row(sink.vt().cursor_row()) == "❯ hi");
        CHECK(sink.vt().cursor_col() == 4);
        // The same for the editor's next key and for the line it sends.
        sink.vt().resize(16, 20);
        REQUIRE(screen.editor_draws("hi!", 1));
        sink.vt().feed("!");
        REQUIRE(screen.editor_drew(1, {.row = 0, .col = 5}));
        CHECK(sink.vt().row(sink.vt().cursor_row()) == "❯ hi!");
        sink.vt().resize(11, cols);
        sink.vt().feed("\r\n");
        REQUIRE(screen.end_input());
        CHECK(sink.vt().transcript() ==
              V{"1", "2", "3", "4", "5", "6", "a line", rule(cols), "status"});
    }
}

TEST_CASE("ui screen: a resize with the cursor high in a long input takes no text away", "[ui]") {
    test::VtSink sink{16, 20};
    Screen screen{sink, opts(16, 20)};
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    REQUIRE(screen.print(V{"1", "2", "3", "4", "5", "6", "7", "8", "9", "10"}));
    REQUIRE(screen.begin_input());
    const std::string input = "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz";
    REQUIRE(screen.editor_draws(input, 4));
    sink.vt().feed("\x1b[5C"); // drawn by the screen already; the user went back to the first row
    REQUIRE(screen.editor_drew(4, Cell{.row = 0, .col = 5}));
    for (const std::size_t cols : {14UZ, 40UZ, 20UZ}) { // the editor sees no key in between
        INFO(cols << " columns");
        sink.vt().resize(16, cols);
        REQUIRE(screen.relayout());
        auto all = sink.vt().transcript();
        CHECK(V{all.begin(), all.begin() + 10} ==
              V{"1", "2", "3", "4", "5", "6", "7", "8", "9", "10"});
        CHECK(all.at(10) == rule(cols));
        CHECK(std::ranges::count_if(all, [](const auto& r) { return r.contains("─"); }) == 2);
        CHECK(all.back() == "status");
        CHECK(sink.vt().row(sink.vt().cursor_row()).starts_with("❯ abc"));
        CHECK(sink.vt().cursor_col() == 5);
    }
}

TEST_CASE("ui screen: it begins at the cursor, whatever stands on the screen by then", "[ui]") {
    test::VtSink sink{10, 20};
    Screen screen{sink, opts(10, 20)};
    sink.vt().feed("$ lol\r\n");
    screen.set_frame({"status"});
    REQUIRE(screen.open());
    REQUIRE(screen.print(V{"lol · model"}));
    REQUIRE(screen.begin_input());
    sink.vt().feed("❯ ");
    const auto before = sink.bytes().size();
    REQUIRE(screen.print(V{"warning"}));
    CHECK(sink.bytes().size() - before < 40);
    const V want{"$ lol", "lol · model", "warning", rule(20), "❯", rule(20), "status", "", "", ""};
    CHECK(sink.vt().screen() == want);
    CHECK(sink.vt().cursor_row() == 4);
    CHECK(sink.vt().cursor_col() == 2);
    CHECK(sink.vt().take_asked().empty()); // it need not know where that is
}

TEST_CASE("ui screen: a terminal that cannot answer is not asked", "[ui]") {
    test::VtSink sink{10, 20};
    auto o = opts(10, 20);
    o.asks = false;
    Screen screen{sink, o};
    REQUIRE(screen.open());
    REQUIRE(screen.begin_input());
    sink.vt().resize(12, 20);
    REQUIRE(screen.relayout());
    REQUIRE(screen.print(V{"text"}));
    CHECK(sink.vt().take_asked().empty());
}

TEST_CASE("ui screen: a menu under the input has its rows, and they go with it", "[ui]") {
    test::VtSink sink{10, 20};
    Screen screen{sink, opts(10, 20)};
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    REQUIRE(screen.begin_input());
    sink.vt().feed("❯ /");
    edited(screen, "/", {.row = 0, .col = 3});
    CHECK(screen.editor_draws("/", 4) == 7);
    CHECK(sink.vt().screen() == V{rule(20), "❯ /", "", "", "", rule(20), "status", "", "", ""});
    sink.vt().feed("\r\n/a\r\n/b\r\n/c\r\x1b[3A\x1b[3C");
    REQUIRE(screen.editor_drew(4, Cell{.row = 0, .col = 3}));
    CHECK(sink.vt().take_asked().empty());
    REQUIRE(screen.print(V{"text"})); // moves it along
    CHECK(sink.vt().screen() ==
          V{"text", rule(20), "❯ /", "/a", "/b", "/c", rule(20), "status", "", ""});
    screen.set_frame({"status", "agent"}); // nor does a row more in the frame touch it
    REQUIRE(screen.paint_now());
    CHECK(sink.vt().screen() ==
          V{"text", rule(20), "❯ /", "/a", "/b", "/c", rule(20), "status", "agent", ""});
    // What lays the live area out anew cannot draw the menu: the answer has the editor do it.
    CHECK(sink.vt().take_asked().empty());
    REQUIRE(screen.relayout());
    CHECK(sink.vt().screen()[7] == "status");
    CHECK(sink.vt().take_asked().size() == 1);
    // Closed: the editor cleared its rows first.
    REQUIRE(screen.editor_drew(1, Cell{.row = 0, .col = 3}));
    CHECK(sink.vt().screen() ==
          V{"text", rule(20), "❯ /", rule(20), "status", "agent", "", "", "", ""});
    CHECK(sink.vt().cursor_row() == 2);
    CHECK(sink.vt().cursor_col() == 3);
}

namespace {

CommandList list_of(int commands, std::string_view typed = "/") {
    std::vector<Command> all;
    for (int i = 0; i < commands; ++i) {
        all.push_back({.name = std::format("c{:02}", i), .does = "does it"});
    }
    return {typed, all};
}

} // namespace

TEST_CASE("ui screen: the list of commands stands in the frame's place, and gives it back",
          "[ui]") {
    test::VtSink sink{10, 40};
    Screen screen{sink, opts(10, 40)};
    sink.vt().move_to(9, 0); // at the bottom: what comes needs rows
    REQUIRE(screen.open());
    screen.set_frame({"question", "status", "agent"}, 1);
    REQUIRE(screen.begin_input());
    REQUIRE(screen.print(V{"one", "two"}));
    sink.vt().feed("❯ /");
    edited(screen, "/", {.row = 0, .col = 3});
    const V shut{"", "", "one", "two", rule(40), "❯ /", rule(40), "question", "status", "agent"};
    REQUIRE(sink.vt().screen() == shut);
    const auto at = [&] { return std::pair{sink.vt().cursor_row(), sink.vt().cursor_col()}; };
    REQUIRE(at() == std::pair{5UZ, 3UZ});
    REQUIRE(screen.set_list(list_of(4)));
    const V open{"one",
                 "two",
                 rule(40),
                 "❯ /",
                 rule(40),
                 "question",
                 " ▸ /c00               does it",
                 "   /c01               does it",
                 "   /c02               does it",
                 "   /c03               does it"};
    CHECK(sink.vt().screen() == open);
    CHECK(at() == std::pair{3UZ, 3UZ});

    // What changes behind it writes nothing, a step of the mark only its own columns.
    auto before = sink.bytes().size();
    screen.set_frame({"question", "status 2", "agent", "agent 2"}, 1);
    REQUIRE(screen.paint_now());
    CHECK(sink.bytes().size() == before);
    auto list = list_of(4);
    list.down();
    REQUIRE(screen.set_list(list));
    CHECK(sink.vt().row(7).starts_with(" ▸ /c01"));
    CHECK_FALSE(sink.bytes().substr(before).contains("c0"));
    // Text above it leaves it where it is, and it is not drawn again.
    before = sink.bytes().size();
    REQUIRE(screen.print(V{"three"}));
    CHECK_FALSE(sink.bytes().substr(before).contains("c0"));
    CHECK(sink.vt().row(1) == "three");
    CHECK(sink.vt().row(7).starts_with(" ▸ /c01"));

    // Fewer rows, then none: the input stays where it is, and nothing of it is written again.
    before = sink.bytes().size();
    REQUIRE(screen.set_list(list_of(4, "/c02")));
    CHECK(sink.vt().screen()[6] == " ▸ /c02               does it");
    CHECK(sink.vt().screen()[7].empty());
    REQUIRE(screen.set_list({}));
    CHECK(sink.vt().screen() == V{"two",
                                  "three",
                                  rule(40),
                                  "❯ /",
                                  rule(40),
                                  "question",
                                  "status 2",
                                  "agent",
                                  "agent 2",
                                  ""});
    CHECK(at() == std::pair{3UZ, 3UZ});
    CHECK_FALSE(sink.bytes().substr(before).contains("❯"));
    CHECK(sink.vt().transcript().front() == "");
    CHECK(std::ranges::count(sink.vt().transcript(), "one") == 1);
}

TEST_CASE("ui screen: the list of commands follows the window, and goes with the input", "[ui]") {
    test::VtSink sink{16, 60};
    Screen screen{sink, opts(16, 60)};
    REQUIRE(screen.open());
    screen.set_frame({"status"});
    REQUIRE(screen.begin_input());
    sink.vt().feed("❯ /");
    edited(screen, "/", {.row = 0, .col = 3});
    REQUIRE(screen.set_list(list_of(20)));
    CHECK(sink.vt().screen()[10] == "   /c07               does it");
    CHECK(sink.vt().screen()[11] == "   ↓ 12 more");
    sink.vt().resize(8, 24); // low and narrow
    REQUIRE(screen.tick(std::chrono::steady_clock::now()));
    CHECK(sink.vt().screen() ==
          V{rule(24), "❯ /", rule(24), " ▸ /c00", "   /c01", "   /c02", "   ↓ 17 more", ""});
    sink.vt().feed("\r\n");
    REQUIRE(screen.end_input());
    CHECK(sink.vt().screen() == V{rule(24), "status", "", "", "", "", "", ""});
}

TEST_CASE("ui screen: rows that come and go under the prompt end as if drawn whole", "[ui]") {
    std::mt19937 rng(20261225);
    test::VtSink sink{12, 20};
    Screen screen{sink, opts(12, 20)};
    sink.vt().move_to(2, 0);
    REQUIRE(screen.open());
    bool input = false;
    int printed = 0;
    V all;
    for (int i = 0; i < 400; ++i) {
        V frame;
        for (auto n = rng() % 6; n > 0; --n) {
            frame.push_back(std::format("f{}", rng() % 4));
        }
        V preview;
        for (auto n = rng() % 3; n > 0; --n) {
            preview.push_back(std::format("p{}", rng() % 4));
        }
        screen.set_frame(frame);
        screen.set_preview(preview);
        V lines;
        for (auto n = rng() % 3; n > 0; --n) {
            lines.push_back(std::format("line {}", ++printed));
        }
        all.insert(all.end(), lines.begin(), lines.end());
        if (rng() % 10 == 0) {
            input = !input;
            sink.vt().feed(input ? "" : "\r\n");
            REQUIRE((input ? screen.begin_input() : screen.end_input()));
            sink.vt().feed(input ? "❯ " : "");
            if (input) {
                edited(screen, "", {.row = 0, .col = 2});
            }
        }
        REQUIRE(screen.print(lines));
        REQUIRE(screen.paint_now());
        V want = all;
        want.insert(want.end(), preview.begin(), preview.end());
        if (input) {
            want.push_back(rule(20));
            want.emplace_back("❯");
        }
        const auto prompt = want.size();
        want.push_back(rule(20));
        want.insert(want.end(), frame.begin(), frame.end());
        const auto got = sink.vt().transcript();
        INFO("step " << i << "\n" << test::joined(got));
        // From the third row on, where it began; of the lines the last few do.
        REQUIRE(got.size() == want.size() + 2);
        const auto tail = static_cast<std::ptrdiff_t>(std::min(want.size(), 20UZ));
        REQUIRE(V(got.end() - tail, got.end()) == V(want.end() - tail, want.end()));
        const auto history = sink.vt().history().size();
        REQUIRE(sink.vt().cursor_row() + history == (input ? prompt - 1 : want.size() - 1) + 2);
    }
}

TEST_CASE("ui screen: the app thread and the line editor's thread write through one lock",
          "[ui][concurrency]") {
    test::VtSink sink{12, 40};
    Screen screen{sink, opts(12, 40)};
    REQUIRE(screen.open());
    REQUIRE(screen.begin_input());
    constexpr int kLines = 200;
    int editor_failures = 0;  // Catch2 assertions are not thread-safe: count, check after join
    std::jthread editor{[&] { // isocline's highlighter callback, as the user types
        std::string typed;
        for (int i = 0; i < kLines; ++i) {
            typed += static_cast<char>('a' + (i % 26));
            if (!screen.editor_draws(typed, (typed.size() / 36) + 1)) {
                ++editor_failures;
            }
        }
    }};
    for (int i = 0; i < kLines; ++i) { // agent events, on the app thread
        const V line{std::format("line {}", i)};
        REQUIRE(screen.print(line));
        screen.set_frame({std::format("status {}", i)});
        REQUIRE(screen.paint_now());
    }
    editor.join();
    CHECK(editor_failures == 0);
    sink.vt().feed("\r\n");
    REQUIRE(screen.end_input());
    const auto transcript = sink.vt().transcript();
    for (int i = 0; i < kLines; ++i) {
        CHECK(std::ranges::count(transcript, std::format("line {}", i)) == 1);
    }
}

TEST_CASE("ui screen: after a stop it draws under what the shell wrote", "[ui]") {
    test::VtSink sink{14, 30};
    Screen screen{sink, opts(14, 30)};
    screen.set_title("lol · shop");
    screen.set_frame({"status", "agent"});
    REQUIRE(screen.open());
    const V said{"one"};
    REQUIRE(screen.print(said));
    REQUIRE(screen.begin_input());
    edited(screen, "typed", {.row = 0, .col = 7});
    sink.vt().feed("\r❯ typed"); // the editor writes that itself
    REQUIRE(screen.paint_now());
    REQUIRE(
        sink.vt().screen() ==
        V{"one", rule(30), "❯ typed", rule(30), "status", "agent", "", "", "", "", "", "", "", ""});
    // The shell knows nothing of the rows under the prompt, and names the window itself.
    sink.stop("\r\n[1]+  Stopped  lol\r\n$ fg\r\nlol\r\n\x1b]2;~/shop\x07");
    const auto before = sink.bytes().size();
    // The first to write after it is the agent, not the clock.
    const V next{"two"};
    REQUIRE(screen.print(next));
    REQUIRE(screen.paint_now());
    const V shell{"one", rule(30), "❯ typed", "[1]+  Stopped  lol" + rule(12), "$ fgus", "lolnt"};
    auto want = shell;
    want.insert(want.end(), {"two", rule(30), "❯ typed", rule(30), "status", "agent"});
    CHECK(sink.vt().transcript() == want);
    CHECK(sink.vt().cursor_row() == 8);
    CHECK(sink.vt().cursor_col() == 7);
    CHECK(sink.vt().title() == "lol · shop");
    CHECK(sink.bytes().substr(before).contains("\x1b[?2004h")); // the shell turned them off
    // From there on all is as ever: a line more goes over the prompt, a key into it.
    const V last{"three"};
    REQUIRE(screen.print(last));
    want = shell;
    want.insert(want.end(), {"two", "three", rule(30), "❯ typed", rule(30), "status", "agent"});
    CHECK(sink.vt().transcript() == want);
    CHECK_FALSE(*screen.tick(std::chrono::steady_clock::now() + 1h)); // nothing is left to draw
}

TEST_CASE("ui screen: a window that changed size while lol was stopped", "[ui]") {
    test::VtSink sink{12, 30};
    Screen screen{sink, opts(12, 30)};
    screen.set_frame({"status"});
    REQUIRE(screen.open());
    REQUIRE(screen.begin_input());
    edited(screen, "", {.row = 0, .col = 2});
    REQUIRE(screen.paint_now());
    sink.vt().resize(12, 20);
    sink.stop("\x1b[1;1H\x1b[J$ fg\r\nlol\r\n"); // after a `clear`
    const auto from = sink.vt().history().size();
    REQUIRE(*screen.tick(std::chrono::steady_clock::now()));
    const auto rows = sink.vt().transcript();
    CHECK(V(rows.begin() + static_cast<std::ptrdiff_t>(from), rows.end()) ==
          V{"$ fg", "lol", rule(20), "❯", rule(20), "status"});
}
