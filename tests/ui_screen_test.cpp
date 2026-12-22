#include "lol/ui/screen.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <thread>

using namespace lol::ui;
using namespace std::chrono_literals;

namespace {

Screen::Options opts(std::size_t rows, std::size_t cols) {
    return {.size = {.rows = rows, .cols = cols}, .style = Style{}, .sync = false};
}

std::string rule(std::size_t cols) {
    return lol::ui::text::repeat("─", cols);
}

using V = std::vector<std::string>;

} // namespace

TEST_CASE("ui screen: a dead terminal is an error, not a crash", "[ui]") {
    test::VtSink sink{8, 20};
    sink.fail_writes();
    Screen screen{sink, opts(8, 20)};
    const auto r = screen.open(1);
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
    REQUIRE(screen.open(1));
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
    REQUIRE(screen.open(2));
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
    REQUIRE(screen.open(1));
    screen.set_frame({"status", "agent a"});
    REQUIRE(screen.paint_now());
    REQUIRE(screen.begin_input());
    CHECK(sink.vt().screen() ==
          V{rule(20), "❯", rule(20), "status", "agent a", "", "", "", "", ""});
    CHECK(sink.vt().cursor_row() == 1);
    CHECK(sink.vt().cursor_col() == 0);

    // The line editor draws the prompt and the typed text itself.
    sink.vt().feed("❯ hi");
    REQUIRE(screen.input_changed("hi"));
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
    REQUIRE(screen.open(4));
    screen.set_frame({"status"});
    REQUIRE(screen.begin_input());
    // rows: 3 rule, 4 prompt, 5 rule, 6 status (1-based); no blank rows left below.
    CHECK(sink.vt().screen() == V{"", "", rule(10), "❯", rule(10), "status"});
    sink.vt().feed("❯ abcdef");
    REQUIRE(screen.input_changed("abcdef")); // the most the editor puts on a row of ten
    CHECK(sink.vt().screen() == V{"", "", rule(10), "❯ abcdef", rule(10), "status"});
    REQUIRE(screen.input_changed("abcdefg"));
    // The screen scrolled one row and the cursor moved up with the prompt.
    CHECK(sink.vt().cursor_row() == 2);
    CHECK(sink.vt().cursor_col() == 8);
    CHECK(sink.vt().screen() == V{"", rule(10), "❯ abcdef←", "  g", rule(10), "status"});
}

TEST_CASE("ui screen: a prompt on a short terminal hides frame rows, never loses them", "[ui]") {
    test::VtSink sink{6, 20};
    Screen screen{sink, opts(6, 20)};
    REQUIRE(screen.open(1));
    screen.set_frame({"a", "b", "c"});
    REQUIRE(screen.paint_now());
    CHECK(screen.frame_room() == 4);
    REQUIRE(screen.begin_input());
    CHECK(screen.frame_room() == 2);
    CHECK(sink.vt().screen() == V{rule(20), "❯", rule(20), "a", "b", ""});
    REQUIRE(screen.end_input());
    CHECK(sink.vt().screen() == V{rule(20), "a", "b", "c", "", ""});
}

TEST_CASE("ui screen: a paste taller than the terminal keeps the live area inside it", "[ui]") {
    test::VtSink sink{6, 10};
    Screen screen{sink, opts(6, 10)};
    REQUIRE(screen.open(1));
    screen.set_frame({"status"});
    REQUIRE(screen.begin_input());
    const std::string paste(70, 'x');
    REQUIRE(screen.input_changed(paste));
    const auto shown = sink.vt().screen();
    CHECK(shown == V{rule(10), "  xxxxxx←", "  xxxxxx←", "  xxxx", rule(10), ""});
    // ↑ the end of the paste; the frame gave its row up
    CHECK(sink.vt().cursor_row() < 6);
    REQUIRE(screen.end_input());
    CHECK(sink.vt().screen() == V{rule(10), "status", "", "", "", ""});
}

TEST_CASE("ui screen: the preview shows the open block and gives way to committed text", "[ui]") {
    test::VtSink sink{8, 20};
    Screen screen{sink, opts(8, 20)};
    REQUIRE(screen.open(1));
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

TEST_CASE("ui screen: a preview that changes in place repaints its rows, not the live area",
          "[ui]") {
    test::VtSink sink{8, 20};
    Screen screen{sink, opts(8, 20)};
    REQUIRE(screen.open(1));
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
    REQUIRE(screen.open(1));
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
    REQUIRE(screen.open(1));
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
    REQUIRE(screen.open(1));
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
    REQUIRE(screen.open(1));
    screen.set_frame({"a status line that is long"});
    REQUIRE(screen.paint_now());
    CHECK(sink.vt().screen()[1] == "a status line that…");
    REQUIRE(screen.resize({6, 10}));
    CHECK(screen.size().cols == 10);
    CHECK(sink.vt().screen()[1].starts_with("a status…"));

    // Ctrl-L lays it out again at the size it has then, read under the same lock: a resize that
    // lands between a read and a write of the size cannot be undone by it.
    REQUIRE(screen.relayout());
    CHECK(screen.size().cols == 10);
    CHECK(sink.vt().screen()[1].starts_with("a status…"));
}

TEST_CASE("ui screen: a printed line moves the live area, it does not redraw it", "[ui]") {
    test::VtSink sink{8, 20};
    Screen screen{sink, opts(8, 20)};
    REQUIRE(screen.open(1));
    screen.set_frame({"status", "agent a"});
    REQUIRE(screen.begin_input());
    sink.vt().feed("❯ hi");
    REQUIRE(screen.input_changed("hi"));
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
    REQUIRE(screen.open(1));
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
    REQUIRE(screen.open(1));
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

TEST_CASE("ui screen: a live area on the first row leaves no copy in the history", "[ui]") {
    test::VtSink sink{6, 20};
    Screen screen{sink, opts(6, 20)};
    REQUIRE(screen.open(1));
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
        REQUIRE(screen.open(7 - blank));
        screen.set_frame({"status that is about thirty wide"});
        screen.set_preview(V{"an open line of the reply, 40 wide or so"});
        REQUIRE(screen.print(V{"one", "two"}));
        REQUIRE(screen.begin_input());
        sink.vt().feed("❯ hi");
        REQUIRE(screen.input_changed("hi"));

        sink.vt().resize(12, 25);
        REQUIRE(screen.resize({12, 25}));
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
    REQUIRE(screen.open(1));
    screen.set_frame({"status"});
    REQUIRE(screen.print(V{"1", "2", "3", "4"}));
    REQUIRE(screen.begin_input());
    sink.vt().feed("❯ abcdefghijklmnopqrstuvwxyz");
    REQUIRE(screen.input_changed("abcdefghijklmnopqrstuvwxyz"));

    sink.vt().resize(12, 20);
    REQUIRE(screen.resize({12, 20}));
    CHECK(sink.vt().transcript() ==
          V{"1", "2", "3", "4", rule(20), "❯ abcdefghijklmnopqr", "stuvwxyz", rule(20), "status"});
    CHECK(sink.vt().row(sink.vt().cursor_row()) == "stuvwxyz");
    CHECK(sink.vt().cursor_col() == 8);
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
        REQUIRE(screen.open(1));
        screen.set_frame({"status"});
        const V text{"1", "2", "3", "4", "5", "6"};
        REQUIRE(screen.print(text));
        REQUIRE(screen.begin_input());
        REQUIRE(screen.input_changed("abcdefghijklmnopqrstuvwxyz"));
        sink.vt().feed(c.from < 30 ? "❯ abcdefghijklmnop\r\n  qrstuvwxyz" // over what is there
                                   : "❯ abcdefghijklmnopqrstuvwxyz");

        sink.vt().resize(16, c.to);
        REQUIRE(screen.resize({16, c.to}));
        REQUIRE(screen.input_changed("abcdefghijklmnopqrstuvwxyz!"));
        std::string typed = std::format("\r\x1b[{}A", c.up);
        for (const auto& row : c.rows) {
            typed += (&row == c.rows.data() ? "" : "\r\n") + row + "\x1b[K";
        }
        sink.vt().feed(typed);
        for (auto left = c.rows.size(); left <= c.up; ++left) { // the rows it had and needs no more
            sink.vt().feed("\r\n\x1b[K");
        }
        auto want = text;
        want.push_back(rule(c.to));
        std::ranges::copy(c.rows, std::back_inserter(want));
        auto shown = sink.vt().transcript();
        std::erase(shown, "");
        want.push_back(rule(c.to));
        want.emplace_back("status");
        CHECK(shown == want);
    }
}

TEST_CASE("ui screen: Ctrl-L takes no text away, wherever the cursor is in the input", "[ui]") {
    test::VtSink sink{10, 20};
    Screen screen{sink, opts(10, 20)};
    REQUIRE(screen.open(1));
    screen.set_frame({"status"});
    REQUIRE(screen.print(V{"one", "two"}));
    REQUIRE(screen.begin_input());
    REQUIRE(screen.input_changed("abcdefghijklmnopqrstuvwxyz"));
    const auto shown = sink.vt().transcript();
    for (const std::size_t row : {3UZ, 4UZ}) { // the input's first and its last
        sink.vt().move_to(row, 5);
        REQUIRE(screen.relayout());
        CHECK(sink.vt().transcript() == shown);
        CHECK(sink.vt().cursor_row() == row);
        CHECK(sink.vt().cursor_col() == 5);
    }
}

TEST_CASE("ui screen: the fake terminal takes a character wider than its window", "[ui]") {
    test::Vt vt{2, 4};
    vt.feed("a界b");
    vt.resize(4, 1);
    CHECK(vt.screen() == V{"a", "界", "b", ""});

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
    REQUIRE(screen.open(1));
    screen.set_frame({"status"});
    REQUIRE(screen.print(V{"1", "2", "3", "4", "5", "6"}));
    REQUIRE(screen.begin_input());
    sink.vt().feed("❯ hi");
    REQUIRE(screen.input_changed("hi"));
    for (const std::size_t rows : {10UZ, 8UZ, 5UZ}) { // blanks go, then what is under the cursor
        INFO(rows << " rows");
        sink.vt().resize(rows, 20);
        REQUIRE(screen.resize({rows, 20}));
        CHECK(sink.vt().transcript() ==
              V{"1", "2", "3", "4", "5", "6", rule(20), "❯ hi", rule(20), "status"});
        CHECK(sink.vt().row(sink.vt().cursor_row()) == "❯ hi");
    }
}

TEST_CASE("ui screen: a higher window shows one live area, whatever tmux pulls back", "[ui]") {
    // What a run went through (dogfood R4): narrower and lower twice, then large at once.
    test::VtSink sink{42, 130};
    Screen screen{sink, opts(42, 130)};
    REQUIRE(screen.open(1));
    V text;
    for (int i = 1; i <= 20; ++i) {
        text.push_back(std::format("text {}", i));
    }
    REQUIRE(screen.print(text));
    screen.set_frame({"status", "worker a", "worker b", "worker c"});
    REQUIRE(screen.begin_input());
    sink.vt().feed("❯ hi");
    REQUIRE(screen.input_changed("hi"));
    for (const Size size : {Size{24, 80}, Size{14, 45}, Size{42, 130}, Size{50, 130}}) {
        INFO(size.rows << " × " << size.cols);
        sink.vt().resize(size.rows, size.cols);
        REQUIRE(screen.resize(size));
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

TEST_CASE("ui screen: the app thread and the line editor's thread write through one lock",
          "[ui][concurrency]") {
    test::VtSink sink{12, 40};
    Screen screen{sink, opts(12, 40)};
    REQUIRE(screen.open(1));
    REQUIRE(screen.begin_input());
    constexpr int kLines = 200;
    int editor_failures = 0;  // Catch2 assertions are not thread-safe: count, check after join
    std::jthread editor{[&] { // isocline's highlighter callback, as the user types
        std::string typed;
        for (int i = 0; i < kLines; ++i) {
            typed += static_cast<char>('a' + (i % 26));
            if (!screen.input_changed(typed)) {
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
    REQUIRE(screen.end_input());
    const auto transcript = sink.vt().transcript();
    for (int i = 0; i < kLines; ++i) {
        CHECK(std::ranges::count(transcript, std::format("line {}", i)) == 1);
    }
}
