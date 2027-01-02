#include "lol/ui/markdown.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <format>
#include <random>
#include <span>

using namespace lol::ui;

using V = std::vector<std::string>;

namespace {

constexpr std::string_view kDoc = R"(# Result

The CI agent finished: **ASan split into 6 shards**, PR runs ~7 → ~3 min (*estimated*; first real run measures). See `ci.yml` and [the run](https://example.com/run/1).

- kept 6 shards
- macOS nightly
  1. first
  2. second
- [x] done item
- [ ] open item

> Engine agent blocked on traversal.cpp; it resumes when that compiles.

```cpp
int main() { return 0; }
```

| stage | time | ok |
|:------|-----:|:--:|
| build | 3m | ✓ |
| test | 12m | ✓ |

---
Last line with a hard  
break and &amp; an entity and ~~struck~~ text.
)";

std::chrono::nanoseconds cpu_time() {
    timespec t{};
    ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return std::chrono::seconds{t.tv_sec} + std::chrono::nanoseconds{t.tv_nsec};
}

std::vector<std::string>
stream_all(std::string_view doc, std::size_t chunk, std::size_t width, Style style = {}) {
    MarkdownStream stream{width, style};
    std::vector<std::string> out;
    for (std::size_t i = 0; i < doc.size(); i += chunk) {
        for (auto& l : stream.feed(doc.substr(i, chunk))) {
            out.push_back(std::move(l));
        }
    }
    for (auto& l : stream.finish()) {
        out.push_back(std::move(l));
    }
    return out;
}

// Bytes at the front of `doc` that form complete blocks.
std::size_t complete_in(std::string_view doc) {
    BlockScanner scanner;
    scanner.scan(doc);
    return scanner.done();
}

// The rows of `doc` on a terminal of `cols` columns.
V rows(std::string_view doc, std::size_t cols) {
    return test::rows_of(render_markdown(doc, cols, Style{}), cols);
}

} // namespace

TEST_CASE("ui markdown: escapes in model text never reach the terminal", "[ui]") {
    const auto lines =
        render_markdown("hi \x1b]2;owned\a there \x1b[2J\n", 80, Style{.color = true});
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] == "hi there");
}

TEST_CASE("ui markdown: a name in a line of lol's own comes out as it is", "[ui]") {
    // `Changed, not committed: init.py, pkg/main.py.`: two files that do not exist.
    CHECK(literal("Changed, not committed: __init__.py, pkg/__main__.py and a_b.py.") ==
          "Changed, not committed: `__init__.py`, `pkg/__main__.py` and a_b.py.");
    for (const std::string_view line :
         {"Changed, not committed: __init__.py, pkg/__main__.py.",
          "Changed: src/*.ts, lib/*.ts, _a.py, b_.py, snake_case.py, é_ü.py and 2 more.",
          "New: a~b~c, x.c~, ~/app, app/[id](group)/page.tsx, [id]:x, a&amp;b, <b>, a\\*b\\*.",
          "- __tests__/a.js:1 test skipped (`it.skip`)",
          "- **/x.js: tests left out (*.spec.js), `a * b` and `c * d`",
          "New: a`b``c and b.txt.", // a run of backticks is closed by one of its length alone
          "New: x``y`z and b.txt.",
          "Stopped: grep -E '^__x__|*y*' `tick"}) {
        CAPTURE(line);
        const auto rows = render_markdown(literal(line), 200, Style{.color = false});
        std::string shown;
        for (const auto& row : rows) {
            shown += row;
        }
        std::string expected{line};
        if (line.starts_with("- ")) { // a row of a list, and lol's own code span is one
            expected.erase(0, 2);
            std::erase(expected, '`');
            CHECK(shown.ends_with(expected));
            continue;
        }
        CHECK(shown == expected);
    }
    CHECK(literal("").empty());
}

TEST_CASE("ui markdown: entities and links cannot smuggle control bytes", "[ui]") {
    const auto lines = render_markdown(
        "a&#13;b &#27;[2J c &#7; [x](http://e.com/&#27;) &#x9b;\n", 80, Style{.color = true});
    for (const auto& l : lines) {
        CHECK(l.find('\r') == std::string::npos);
        CHECK(l.find('\a') == std::string::npos);
        CHECK(l.find("\x1b[2J") == std::string::npos);
        CHECK(l.find("\xc2\x9b") == std::string::npos); // C1 CSI
    }
}

TEST_CASE("ui markdown: no text can hide the order it is in", "[ui]") {
    CHECK(render_markdown("run `a\u202eb` &#8238;c [x](http://e.com/\u2066y)\n", 80, Style{}) ==
          V{"run a\ufffdb \ufffdc x (http://e.com/\ufffdy)"});
    CHECK(render_markdown("```\nif (a\u2067) {\n```\n", 80, Style{}) == V{"if (a\ufffd) {"});
}

TEST_CASE("ui markdown: a word wider than the row stays whole, for the terminal to wrap", "[ui]") {
    const std::string url = "https://example.com/" + std::string(70, 'x');
    for (const auto& style : {Style{}, Style{.color = true}}) {
        auto lines = render_markdown("see `" + url + "` now\nand `" + url + "`\n- x\n", 30, style);
        std::ranges::transform(lines, lines.begin(), text::strip_ansi);
        // In one piece, so a click or a copy gets all of it; nothing else shares its rows.
        const auto alone = [](std::string_view word) {
            return std::string{word} + std::string(30 - (word.size() % 30), ' ');
        };
        REQUIRE(url.size() ==
                90); // the last of its rows is full: the blank after it opens the next
        CHECK(lines == V{alone("see") + url + " now", alone("and") + url, "", "• x"});
    }
}

TEST_CASE("ui markdown: a line break the model wrote is one, and labels keep their column",
          "[ui]") {
    CHECK(render_markdown("The average is 0.\n\n  Root cause: a\n  Changed:   b\n  Verified:  c\n",
                          80,
                          Style{}) ==
          V{"The average is 0.", "", "Root cause: a", "Changed:   b", "Verified:  c"});
    // A long one goes on under its text.
    CHECK(rows("Changed:  src/a.cpp, src/b.cpp, src/c.cpp\nNext:     nothing\n", 32) ==
          V{"Changed:  src/a.cpp, src/b.cpp, ↩", "          src/c.cpp", "Next:     nothing"});
    // A paragraph of one line has no labels, whatever its first word ends with.
    CHECK(rows("Note: this is just some prose\n", 16) == V{"Note: this is ↩", "just some prose"});
}

TEST_CASE("ui markdown: a sentence is one line to copy, whatever rows it takes", "[ui]") {
    // Each row but the last goes on to the window's edge, with a blank before the next word.
    CHECK(render_markdown("one two three four\n", 10, Style{}) == V{"one two   three     four"});
    CHECK(render_markdown("0123 56789 1\n", 10, Style{}) == V{"0123      56789 1"}); // not `56789`
    CHECK(render_markdown("# one two three\n", 10, Style{}) == V{"one two   three"});
    // A list item hangs under its text: blanks again, no line break.
    CHECK(rows("- one two three four five\n  1. six seven eight\n", 20) ==
          V{"• one two three ↩", "  four five", "  1. six seven ↩", "     eight"});
    // The model's own breaks stay, and so do its paragraphs.
    CHECK(rows("one two three  \nfour\n\nfive\n", 10) ==
          V{"one two ↩", "three", "four", "", "five"});
    // The blanks that fill a row have no colour, no line under them.
    CHECK(render_markdown("**one two three**\n", 10, Style{.color = true}) ==
          V{"\x1b[1mone two\x1b[0m   \x1b[1mthree\x1b[0m"});
    // A quote's bar would be copied into the middle of the sentence: there the rows are lines.
    CHECK(
        render_markdown("> one two three four five\n>\n> - six seven eight nine\n", 20, Style{}) ==
        V{"│ one two three four", "│ five", "│ • six seven eight", "│   nine"});
}

TEST_CASE("ui markdown: empty input renders nothing", "[ui]") {
    CHECK(render_markdown("", 80, Style{}).empty());
    MarkdownStream stream{80, Style{}};
    CHECK(stream.feed("").empty());
    CHECK(stream.finish().empty());
}

TEST_CASE("ui markdown: golden render at 100 and 60 columns, plain and coloured", "[ui]") {
    std::string plain;
    std::string color;
    for (const std::size_t w : {100UZ, 60UZ}) {
        const auto p = render_markdown(kDoc, w, Style{});
        for (const auto& l : p) { // every row but a line's last ends in the last column
            for (const auto& row : text::split_cols(l, w)) {
                CHECK((l.ends_with(row) || (text::width(row) == w && row.ends_with(' '))));
            }
        }
        plain += std::format("width {}\n{}", w, test::joined(test::rows_of(p, w)));
        color += std::format(
            "width {}\n{}",
            w,
            test::joined(test::rows_of(render_markdown(kDoc, w, Style{.color = true}), w)));
    }
    test::check_golden("markdown_plain", plain);
    test::check_golden("markdown_color", color);
}

TEST_CASE("ui markdown: a table too wide for the row wraps its cells in their columns", "[ui]") {
    constexpr std::string_view kTable =
        "| Area | Finding | Fix |\n|---|---|---|\n"
        "| `src/net/client.cpp` | A POST is sent twice when the server closes early | **Send** an "
        "idempotency key |\n"
        "| store | One lock | WAL mode |\n";
    CHECK(render_markdown(kTable, 60, Style{}) ==
          V{"Area               │ Finding            │ Fix",
            "───────────────────┼────────────────────┼───────────────────",
            "src/net/client.cpp │ A POST is sent     │ Send an",
            "                   │ twice when the     │ idempotency key",
            "                   │ server closes      │",
            "                   │ early              │",
            "store              │ One lock           │ WAL mode"});
    // Too narrow for columns: a record per row, its cells named, on one line when they fit.
    CHECK(rows(kTable, 31) == V{"src/net/client.cpp",
                                "  Finding: A POST is sent ↩",
                                "  twice when the server closes ↩",
                                "  early",
                                "  Fix: Send an idempotency key",
                                "store",
                                "  Finding: One lock",
                                "  Fix: WAL mode"});
    CHECK(render_markdown(kTable, 37, Style{}).back() == "  Finding: One lock · Fix: WAL mode");
    // A path gets the room before the sentence does; one too long even so breaks between its parts.
    CHECK(render_markdown("| file | what it is about |\n|---|---|\n"
                          "| docs/idea/06-worktrees-and-queues.md | one sentence of some length, "
                          "for every row |\n",
                          70,
                          Style{}) ==
          V{"file                                 │ what it is about",
            "─────────────────────────────────────┼────────────────────────────────",
            "docs/idea/06-worktrees-and-queues.md │ one sentence of some length,",
            "                                     │ for every row"});
    CHECK(
        render_markdown("| file | what |\n|---|---|\n"
                        "| docs/idea/06-worktrees-and-queues.md | one sentence of some length |\n",
                        45,
                        Style{}) == V{"file                           │ what",
                                      "───────────────────────────────┼─────────────",
                                      "docs/idea/06-worktrees-and-    │ one sentence",
                                      "queues.md                      │ of some",
                                      "                               │ length"});
    std::string golden;
    for (const std::size_t w : {200UZ, 100UZ, 60UZ, 40UZ, 24UZ}) {
        golden += std::format("width {}\n", w);
        for (const std::string_view table :
             {kTable,
              std::string_view{"| 模型 | 说明 |\n|:-:|--:|\n| 快 | 每秒处理的数量比以前多三倍 |\n"},
              std::string_view{"| n |\n|---|\n| 1 |\n"},
              std::string_view{"| only | a header |\n|---|---|\n"}}) {
            const auto lines = test::rows_of(render_markdown(table, w, Style{}), w);
            golden += test::joined(lines) + "\n";
        }
    }
    test::check_golden("markdown_tables", golden);
}

TEST_CASE("ui markdown: a table cuts no name in the middle, it turns into records", "[ui]") {
    const std::string table = "| Part | Where |\n|---|---|\n"
                              "| Stream | `src/lol/provider/openai_chat_stream.cpp` |\n";
    // Between its parts a path breaks, as the next one has room.
    CHECK(render_markdown(table, 43, Style{}) == V{"Part   │ Where",
                                                   "───────┼───────────────────────────────────",
                                                   "Stream │ src/lol/provider/",
                                                   "       │ openai_chat_stream.cpp"});
    // Here that part has none.
    CHECK(rows(table, 28) ==
          V{"Stream", "  Where: ↩", "  src/lol/provider/openai_ch ↩", "at_stream.cpp"});
    // A name whose style changes on the way is one name.
    for (const auto* const name : {"`stream`ReaderFactory", "stream**Reader**Factory"}) {
        std::string shown;
        for (const auto& row : render_markdown(
                 std::format("| Type | Name |\n|---|---|\n| RefreshToken | {} |\n", name),
                 29,
                 Style{.color = true})) {
            shown += text::strip_ansi(row) + "\n";
        }
        CHECK(shown == "RefreshToken\n  Name: streamReaderFactory\n");
    }
}

TEST_CASE("ui markdown: a word cut over many rows of a cell is whole, and costs its length",
          "[ui]") {
    const auto table = [](std::string_view word) {
        return render_markdown(
            std::format("| a | b |\n|---|---|\n| {} | words that take their room |\n", word),
            40,
            Style{});
    };
    std::string word;
    for (int i = 0; i < 40; ++i) {
        word += "日本e\u0301x🚀/src-";
    }
    std::string shown;
    const auto rows = table(word);
    for (const auto& row : std::span{rows}.subspan(2)) {
        CHECK(text::width(row) <= 40);
        const auto cell = std::string_view{row}.substr(0, row.find("│"));
        shown += cell.substr(0, cell.find_last_not_of(' ') + 1);
    }
    CHECK(shown == word);

    // Four times the word is four times the work, not sixteen: 100 KB held the screen for 2 s.
    // Counted in this thread's CPU time, so what else the machine does is not in it.
    const auto work = [&table](std::size_t bytes) {
        const std::string long_word(bytes, 'x');
        auto best = std::chrono::nanoseconds::max();
        for (int i = 0; i < 5; ++i) {
            const auto start = cpu_time();
            const auto height = table(long_word).size();
            best = std::min(best, cpu_time() - start);
            REQUIRE(height > bytes / 40);
        }
        return best;
    };
    const auto small = work(8'000);
    const auto large = work(32'000);
    INFO("8 KB " << small.count() << " ns, 32 KB " << large.count() << " ns");
    CHECK(large < 8 * small);
}

TEST_CASE("ui markdown: code keeps its blanks, in a block, a sentence and a table", "[ui]") {
    for (const bool color : {false, true}) {
        const auto show = [color](std::string_view doc) {
            auto lines = render_markdown(doc, 40, Style{.color = color});
            std::ranges::transform(lines, lines.begin(), text::strip_ansi);
            return lines;
        };
        CHECK(show("```sh\ncat <<E\ntwo  \n   \n\nE\n```\n") ==
              V{"cat <<E", "two  ", "   ", "", "E"});
        CHECK(show("Set `a  b` and `c  ` now\n") == V{"Set a  b and c   now"});
        CHECK(show("| k | v |\n|---|---|\n| `a  b` | `c   d  ` |\n") ==
              V{"k    │ v", "─────┼────────", "a  b │ c   d  "});
    }
    // Too narrow: the row ends at the cell's edge, or at a single blank.
    CHECK(
        render_markdown("| k | v |\n|---|---|\n| `ls     -l     --sort=size --reverse` | some |\n",
                        30,
                        Style{}) == V{"k                       │ v",
                                      "────────────────────────┼─────",
                                      "ls     -l     --sort=si │ some",
                                      "ze --reverse            │"});
    // No room for columns: a record.
    CHECK(rows("| key | value |\n|---|---|\n| `a  b` | `c   d` some more words |\n", 14) ==
          V{"a  b", "  value: ↩", "  c   d some ↩", "  more words"});
}

TEST_CASE("ui markdown: a code block shows line by line, not when it closes", "[ui]") {
    MarkdownStream stream{80, Style{.color = true}};
    CHECK(stream.feed("Look:\n```cpp\nint") == V{"Look:"});
    CHECK(stream.preview() == V{"", "\x1b[35mint\x1b[39m"}); // where it will be, as it will look
    CHECK(stream.feed(" x;\n/* a\n") == V{"", "\x1b[35mint\x1b[39m x;", "\x1b[2m/* a\x1b[22m"});
    CHECK(stream.preview().empty());
    CHECK(stream.feed("b */ y;\n``") == V{"\x1b[2mb */\x1b[22m y;"}); // the comment goes on
    CHECK(stream.feed("`\nAfter").empty());
    CHECK(stream.preview() == V{"", "After"});
    CHECK(stream.finish() == V{"", "After"});
}

TEST_CASE("ui markdown: code stands at the margin, in a list too: a copy is the code", "[ui]") {
    // Blank rows tell it from the text around it, as nothing before a line may.
    CHECK(render_markdown("1. Clone it:\n   ```sh\n   git clone x\n     cd x\n   ```\n   Then:\n"
                          "2. Build it:\n\n   ```\n   make\n   ```\n\nDone.\n",
                          80,
                          Style{}) == V{"1. Clone it:",
                                        "",
                                        "git clone x",
                                        "  cd x",
                                        "",
                                        "   Then:",
                                        "2. Build it:",
                                        "",
                                        "make",
                                        "",
                                        "Done."});
    // An item that starts with it keeps its mark.
    CHECK(render_markdown("- ```\n  a\n\n  b\n  ```\n- c\n", 80, Style{}) ==
          V{"•", "", "a", "", "b", "", "• c"});
    // A quoted one has the bar of its quote.
    CHECK(render_markdown("> ```\n> a\n> ```\n> b\n", 80, Style{}) == V{"│ a", "│ b"});
}

TEST_CASE("ui markdown: a fence that is not one, not at the margin or never closed", "[ui]") {
    static constexpr const char* kDetails =
        "<details>\n<summary>log</summary>\n```\na\n\nb // *x*\n```\n</details>\n\n**after**\n";
    for (const std::string_view doc : {"```x``` is a span\n\nmore\n",
                                       "- item\n\n  ```py\n  if x:\n  ```\n- next\n",
                                       "text\n```sh\nmake\n\n\nend",
                                       "```\n```\n\nafter\n",
                                       "a\n\n```\n```\n\nb\n",
                                       "~~~diff\n@@ -1 +1 @@\n-a\n+b\n~~~\n~~~\nx\n~~~~",
                                       "```sh\ncat <<E\ntwo  \n   \n\nE\n```\n",
                                       "<pre>\n```\nint x;\n```\n</pre>\n",
                                       kDetails,
                                       "<!-- a\n```\nx\n\n-->\n```\ny\n",
                                       "<script>\n\n~~~\na\n</script>\n~~~\nb\n",
                                       "```\r\nx\r\n```\r\ny\r\n"}) {
        const auto whole = render_markdown(doc, 80, Style{.color = true});
        for (const std::size_t chunk : {1UZ, 2UZ, 7UZ, 4096UZ}) {
            INFO(test::visible(doc) << " in chunks of " << chunk);
            CHECK(stream_all(doc, chunk, 80, Style{.color = true}) == whole);
        }
    }
}

TEST_CASE("ui markdown: whatever stands above a fence, a stream is the whole text", "[ui]") {
    const std::vector<std::string_view> lines{"",
                                              "",
                                              "```",
                                              "```sh",
                                              "~~~~",
                                              "a `b  c` **d**",
                                              "<pre>",
                                              "</pre>",
                                              "<!-- e",
                                              "-->",
                                              "<script>",
                                              "<details>",
                                              "<div>",
                                              "  <b>f</b>",
                                              "<?php",
                                              "<![CDATA[",
                                              "<https://x>",
                                              "- item",
                                              "  more",
                                              "    four",
                                              "> quote",
                                              "# Title",
                                              "two  ",
                                              "---",
                                              "- item",
                                              "- next",
                                              "-",
                                              "- - -",
                                              "* star",
                                              "  - nested",
                                              "1. one",
                                              "1. two",
                                              "7. sev",
                                              "1) paren",
                                              "   deep",
                                              "10. ten",
                                              "- ```\n  x\n  ```",
                                              "1. ~~~\n   x\n   ~~~",
                                              "   - in",
                                              " - one off",
                                              "- [ ] to do",
                                              "\t- tab",
                                              "-\ttab",
                                              "| a |",
                                              "- ",
                                              "-     code"};
    std::mt19937 rng(20261222);
    for (int round = 0; round < 4'000; ++round) {
        std::string doc;
        for (auto n = 1 + rng() % 12; n > 0; --n) {
            doc += std::string{lines[rng() % lines.size()]} + "\n";
        }
        INFO(doc);
        REQUIRE(stream_all(doc, 1 + rng() % 7, 60, Style{.color = true}) ==
                render_markdown(doc, 60, Style{.color = true}));
    }
}

TEST_CASE("ui markdown: a fence at the margin ends the item or the table above it", "[ui]") {
    // As CommonMark has it. (md4c, given the whole text, reads the second fence as a paragraph.)
    CHECK(stream_all("- one\n- ```\n```sh\nmake\n```\nafter\n", 3, 80, Style{}) ==
          V{"• one", "", "make", "", "after"});
    // As GitHub has it: a table ends where another block begins. (To md4c the fence is a row.)
    CHECK(stream_all("|a|\n|---|\n|b|\n```sh\nmake\n```\n", 3, 80, Style{}) ==
          V{"a", "─", "b", "", "make"});
}

TEST_CASE("ui markdown: a table's row whose last cells are empty ends in no blank", "[ui]") {
    for (const bool color : {false, true}) {
        const auto rows = render_markdown(
            "| a | b | c |\n|---|---|---|\n| one |  |  |\n| two | x | y |\n", 60, {.color = color});
        REQUIRE(rows.size() == 4);
        CHECK(text::strip_ansi(rows[2]) == "one │   │");
        CHECK(text::strip_ansi(rows[3]) == "two │ x │ y");
    }
}

TEST_CASE("ui markdown: a link by reference stands as typed, and so does its address", "[ui]") {
    // What refers to it is out long before the definition: in a stream there are none.
    static constexpr std::string_view kText =
        "See [the guide][1].\n\n- [guide][ref]\n- [ref]: https://example.com/in\n- c\n"
        "  - [n]: https://example.com/deep\n  - d\n\nThe end.\n\n"
        "[1]: https://example.com/guide\n[2]: https://example.com/b\nThat is all.\n\n"
        "> [3]: <https://example.com/q> \"t\"\n\n- code\n\n  ```\n  [4]: x\n  ```\n";
    for (const std::size_t chunk : {1UZ, 5UZ, 7UZ, 60UZ, 4096UZ}) {
        INFO("chunks of " << chunk);
        CHECK(stream_all(kText, chunk, 80, Style{}) == V{"See [the guide][1].",
                                                         "",
                                                         "• [guide][ref]",
                                                         "• [ref]: https://example.com/in",
                                                         "• c",
                                                         "  • [n]: https://example.com/deep",
                                                         "  • d",
                                                         "",
                                                         "The end.",
                                                         "",
                                                         "[1]: https://example.com/guide",
                                                         "[2]: https://example.com/b",
                                                         "That is all.",
                                                         "",
                                                         "│ [3]: https://example.com/q \"t\"",
                                                         "",
                                                         "• code",
                                                         "",
                                                         "[4]: x"});
    }
    MarkdownStream stream{80, Style{}};
    (void)stream.feed("a\n\n[1]: https://exam");
    CHECK(stream.preview() == V{"", "[1]: https://exam"});
    // Text that is there as a whole has the link.
    CHECK(render_markdown("[a][1]\n\n[1]: https://example.com\n", 80, Style{}) ==
          V{"a (https://example.com)"});
}

TEST_CASE("ui markdown: a long code block is never held or rendered again", "[ui]") {
    MarkdownStream stream{80, Style{.color = true}};
    std::size_t lines = stream.feed("```cpp\n").size();
    std::size_t held = 0;
    for (int i = 0; i < 20'000; ++i) {
        lines += stream.feed("int f() { return 1; }").size();
        held = std::max(held, stream.preview().size());
        lines += stream.feed("\n").size();
    }
    CHECK(lines == 20'000);
    CHECK(held == 1);
}

TEST_CASE("ui markdown: the scanner finds where finished blocks end", "[ui]") {
    CHECK(complete_in("") == 0);
    CHECK(complete_in("partial paragraph") == 0);
    CHECK(complete_in("para\nstill para\n") == 0);
    CHECK(complete_in("para\n\n") == 6); // a blank line ends a paragraph at once
    CHECK(complete_in("para\n\nnext\n") == 6);
    CHECK(complete_in("- a\n\n") == 0);             // a list waits for the next line
    CHECK(complete_in("- a\n- b\n") == 4);          // which ends the item over it
    CHECK(complete_in("- a\n\n- b\n") == 5);        // in a loose list too
    CHECK(complete_in("1. a\n\n1. b\n") == 6);      // and in a `1.` `1.` list
    CHECK(complete_in("- a\n  - b\n  - c\n") == 0); // nested ones are part of theirs
    CHECK(complete_in("10. a\n   - b\n") == 0);     // another list, for md4c to find
    CHECK(complete_in("- a\n```\n- b\n") == 4);     // code, not an item
    CHECK(complete_in("- ```\n  a\n  ```\n- b\n") == 16);
    CHECK(complete_in("- a\n- - -\n") == 0); // a rule
    CHECK(complete_in("- a\n\n  more of a\n\nafter\n") == 18);
    CHECK(complete_in("# Title\nbody") == 8);
    CHECK(complete_in("```\ncode\n\nmore\n") == 0); // a blank line inside a fence is not an end
    CHECK(complete_in("```\ncode\n```\nafter") == 13);
    CHECK(complete_in("para\n```\ncode\n") == 5);  // what stands over a fence is done
    CHECK(complete_in("```a``` b\nmore\n") == 0);  // a span, not a fence
    CHECK(complete_in("~~~~\n```\n~~~~\n") == 14); // a shorter or different fence does not close
    CHECK(complete_in("```\na\n``\n") == 0);
}

TEST_CASE("ui markdown: streaming in any chunk size renders like the whole text", "[ui]") {
    for (const auto style : {Style{}, Style{.color = true}}) {
        const auto whole = render_markdown(kDoc, 80, style);
        for (const std::size_t chunk : {1UZ, 3UZ, 17UZ, 4096UZ}) {
            INFO("chunk " << chunk);
            CHECK(stream_all(kDoc, chunk, 80, style) == whole);
        }
    }
}

TEST_CASE("ui markdown: lists stream like the whole text across blank lines", "[ui]") {
    for (const std::string_view doc : {"1. first\n\n1. second\n\nafter\n",
                                       "- item\n\n  second paragraph of it\n\n- next\n",
                                       "  1. First\n\n  1. Second\n",
                                       "- a\n\n  more of a\n"}) {
        const auto whole = render_markdown(doc, 80, Style{});
        for (const std::size_t chunk : {1UZ, 5UZ, 12UZ}) {
            INFO(doc << " in chunks of " << chunk);
            CHECK(stream_all(doc, chunk, 80) == whole);
        }
    }
}

TEST_CASE("ui markdown: a long unfinished line is not rescanned on every delta", "[ui]") {
    BlockScanner scanner;
    std::string doc;
    for (int i = 0; i < 1000; ++i) {
        doc += "word ";
        scanner.scan(doc);
    }
    CHECK(scanner.done() == 0);
    doc += "\n\nnext";
    scanner.scan(doc);
    CHECK(scanner.done() == 5002); // the paragraph and its blank line
}

TEST_CASE("ui markdown: an item of a list is out when the next one starts", "[ui]") {
    MarkdownStream stream{80, Style{}};
    CHECK(stream.feed("Steps:\n1. one\n").empty());
    CHECK(stream.feed("   - deeper\n1. two").empty());
    CHECK(stream.feed("\n") == V{"Steps:", "", "1. one", "   • deeper"});
    CHECK(stream.preview() == V{"2. two"});
    CHECK(stream.feed("1. three\n") == V{"2. two"});
    CHECK(stream.feed("\nAfter it.\n\n") == V{"3. three", "", "After it."});
    CHECK(stream.finish().empty());
    // However long the list is, no more than an item is held.
    std::size_t held = 0;
    std::size_t lines = 0;
    for (int i = 0; i < 5'000; ++i) {
        lines += stream.feed("- an item of a list\n").size();
        held = std::max(held, stream.preview().size());
    }
    CHECK(lines == 4'999);
    CHECK(held == 1);
}

TEST_CASE("ui markdown: what is open shows as it will stand", "[ui]") {
    // The preview of every beginning of a text is what the whole of that text renders to, so
    // nothing moves or changes its look when a block is done.
    const auto shown = [](std::string_view text) {
        MarkdownStream stream{80, Style{.color = true}};
        auto lines = stream.feed(text);
        std::ranges::copy(stream.preview(), std::back_inserter(lines));
        return test::joined(lines);
    };
    const auto whole = [](std::string_view text) {
        return test::joined(render_markdown(text, 80, Style{.color = true}));
    };
    for (const auto& [text, as] : std::vector<std::pair<std::string_view, std::string_view>>{
             {"a **b", "a **b**"},
             {"a **b ", "a **b**"},
             {"a **", "a"},
             {"a **b*", "a **b**"},
             {"a **b `c", "a **b `c`**"},
             {"a `b *c", "a `b *c`"},
             {"a ``b`", "a ``b``"},
             {"a [b](http://x.y/z", "a [b](http://x.y/z)"},
             {"3 * 4, 2*3 and *.cpp", "3 * 4, 2*3 and *.cpp"},
             {"\\*a", "\\*a"},
             {"Text\n-", "Text"}, // no heading
             {"## ", ""},
             {"| a | b", ""}, // no table yet
             {"| a | b |\n|--", ""},
             {"| a | b |\n|--|--|\n| 1", "| a | b |\n|--|--|\n| 1 |"},
             {"- one\n- **tw", "- one\n- **tw**"},
             {"x\n\n1", "x"},
             {"x\n\ny", "x\n\ny"},
             {"```cpp\nint a;\nint", "```cpp\nint a;\nint\n```"},
             {"a\n\n```cpp\nint", "a\n\n```cpp\nint\n```"},
             {"```sh\nls\n``", "```sh\nls\n```"}}) {
        INFO(text);
        CHECK(shown(text) == whole(as));
    }
    MarkdownStream stream{80, Style{}};
    CHECK(stream.preview().empty());
    (void)stream.feed(std::string(100'000, 'x')); // no text to read: its end, as it is
    REQUIRE(stream.preview().size() == 1);
    CHECK(stream.preview().front().starts_with("xxx"));
    CHECK(stream.preview().front().size() <= 8192);
}
