#include "lol/ui/markdown.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>

using namespace lol::ui;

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

std::vector<std::string> stream_all(std::string_view doc, std::size_t chunk, std::size_t width) {
    MarkdownStream stream{width, Style{}};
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

} // namespace

TEST_CASE("ui markdown: escapes in model text never reach the terminal", "[ui]") {
    const auto lines =
        render_markdown("hi \x1b]2;owned\a there \x1b[2J\n", 80, Style{.color = true});
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] == "hi there");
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

TEST_CASE("ui markdown: a word wider than the row is cut, never overflows", "[ui]") {
    const std::string url = "https://example.com/" + std::string(70, 'x');
    for (const auto& style : {Style{}, Style{.color = true}}) {
        const auto lines = render_markdown("see `" + url + "` now\n", 30, style);
        REQUIRE(lines.size() >= 3);
        CHECK(text::strip_ansi(lines.front()) == "see");
        std::string joined;
        for (const auto& l : lines) {
            CHECK(text::width(l) <= 30);
            joined += text::strip_ansi(l);
        }
        CHECK(joined == "see" + url + "now");
    }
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
        for (const auto& l : p) {
            if (!l.starts_with("  int main")) {
                CHECK(text::width(l) <= w);
            }
        }
        plain += std::format("width {}\n{}", w, test::joined(p));
        color += std::format(
            "width {}\n{}", w, test::joined(render_markdown(kDoc, w, Style{.color = true})));
    }
    test::check_golden("markdown_plain", plain);
    test::check_golden("markdown_color", color);
}

TEST_CASE("ui markdown: a table too wide for the row degrades to one line per row", "[ui]") {
    const auto lines = render_markdown(
        "| a | b |\n|---|---|\n| one long cell | another long cell |\n", 20, Style{});
    using V = std::vector<std::string>;
    CHECK(lines == V{"a · b", "one long cell ·", "another long cell"});
}

TEST_CASE("ui markdown: complete_prefix finds where finished blocks end", "[ui]") {
    CHECK(complete_prefix("") == 0);
    CHECK(complete_prefix("partial paragraph") == 0);
    CHECK(complete_prefix("para\nstill para\n") == 0);
    CHECK(complete_prefix("para\n\n") == 6); // a blank line ends a paragraph at once
    CHECK(complete_prefix("para\n\nnext\n") == 6);
    CHECK(complete_prefix("- a\n\n") == 0);        // a list waits for the next line
    CHECK(complete_prefix("- a\n\n- b\n") == 0);   // a loose list goes on
    CHECK(complete_prefix("1. a\n\n1. b\n") == 0); // so does a `1.` `1.` list
    CHECK(complete_prefix("- a\n\n  more of a\n\nafter\n") == 18);
    CHECK(complete_prefix("# Title\nbody") == 8);
    CHECK(complete_prefix("```\ncode\n\nmore\n") == 0); // a blank line inside a fence is not an end
    CHECK(complete_prefix("```\ncode\n```\nafter") == 13);
    CHECK(complete_prefix("~~~~\n```\n~~~~\n") ==
          14); // a shorter or different fence does not close
    CHECK(complete_prefix("```\na\n``\n") == 0);
}

TEST_CASE("ui markdown: streaming in any chunk size renders like the whole text", "[ui]") {
    const auto whole = render_markdown(kDoc, 80, Style{});
    for (const std::size_t chunk : {1UZ, 3UZ, 17UZ, 4096UZ}) {
        INFO("chunk " << chunk);
        CHECK(stream_all(kDoc, chunk, 80) == whole);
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

TEST_CASE("ui markdown: the open block stays raw until it completes", "[ui]") {
    MarkdownStream stream{80, Style{}};
    CHECK(stream.feed("Some **bold").empty());
    CHECK(stream.pending() == "Some **bold");
    CHECK(stream.feed("** text\n").empty());
    const auto done = stream.feed("\nNext");
    using V = std::vector<std::string>;
    CHECK(done == V{"Some bold text"});
    CHECK(stream.pending() == "Next");
    CHECK(stream.finish() == V{"", "Next"});
    CHECK(stream.pending().empty());
}
