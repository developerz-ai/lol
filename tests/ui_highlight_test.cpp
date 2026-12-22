#include "lol/ui/highlight.hpp"
#include "lol/ui/markdown.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::ui;
using V = std::vector<std::string>;

namespace {

constexpr Style kColor{.color = true};

// `code` in the language `info`, a line at a time, with ESC as `\e`.
V shown(std::string_view info, std::string_view code) {
    Highlighter highlighter{info, kColor};
    V out;
    for (const auto line : text::lines(code)) {
        out.push_back(test::visible(highlighter.line(line)));
    }
    return out;
}

std::string shown_line(std::string_view info, std::string_view code) {
    return shown(info, code).at(0);
}

// One fence per language worth a look: the golden to read when a colour changes.
constexpr std::string_view kCode = R"(```cpp
#include <vector>
/* a block
   comment */
std::vector<int> f(const char* s) { // the rest
    return s[0] == '"' ? g("a \"b\" c", 0x1F) : h(1'000);
}
```

```ts
import { x } from "./x";
const f = async (n: number) => `a ${n}
  b`;
```

```python
@cached
def f(self, x=None):
    """Doc
    string"""
    return x.type or f"it's {x}"  # why
```

```rust
fn f<'a>(s: &'a str) -> Option<char> { s.chars().find(|c| *c == '\n') }
```

```sh
# a script
for f in *.txt; do
  rm -- "$f" # gone
done
```

```json
{"name": "lol", "n": 12.5, "on": true, "x": null}
```

```yaml
on: push # when
name: "ci"
```

```sql
SELECT id, 'x' FROM t WHERE n > 10 -- ten
```

```html
<!-- a
b --><a href="/x">it's</a>
```

```diff
diff --git a/x.cpp b/x.cpp
index 12..34 100644
--- a/x.cpp
+++ b/x.cpp
@@ -1,3 +1,3 @@ int main() {
 int a;
--- b;
+++c;
 return a;
```

```
plain "output", 12 lines
```
)";

} // namespace

TEST_CASE("ui highlight: without colour every line is the line itself", "[ui]") {
    for (const std::string_view info : {"cpp", "diff", "", "nonsense"}) {
        Highlighter highlighter{info, Style{}};
        CHECK(highlighter.line("+ return \"x\"; // why") == "+ return \"x\"; // why");
    }
}

TEST_CASE("ui highlight: taking the colours out gives the line back, whatever it holds", "[ui]") {
    constexpr std::array<std::string_view, 12> kLines{"\"open",
                                                      "'",
                                                      "\\",
                                                      "/*",
                                                      "*/ x \"\"\" '''",
                                                      "'\\",
                                                      "`${`",
                                                      "@",
                                                      "#",
                                                      "@@ -99999999999999999999,1 +2 @@",
                                                      "\xff\xfe \xe4\xb8",
                                                      ""};
    for (const std::string_view info :
         {"cpp",  "ts",   "py",   "go",  "rs",  "java", "cs",  "php",  "rb", "sh",
          "json", "yaml", "toml", "sql", "css", "html", "lua", "diff", "",   "nonsense"}) {
        for (const auto first : kLines) {
            Highlighter highlighter{info, kColor};
            for (const auto line : kLines) {
                INFO(info << ": " << first << " then " << line);
                CHECK(text::strip_ansi(highlighter.line(first)) == first);
                CHECK(text::strip_ansi(highlighter.line(line)) == line);
            }
        }
    }
}

TEST_CASE("ui highlight: an apostrophe that opens no string colours nothing", "[ui]") {
    CHECK(shown_line("rs", "x: &'a T, y: &'b T") == "x: &'a T, y: &'b T");
    CHECK(shown_line("cpp", "x's y's") == "x's y's");
    CHECK(shown_line("yaml", "why: don't, it's ok") == "why: don't, it's ok");
    CHECK(shown_line("sh", "echo it's \"fine\"") == "echo it's \\e[32m\"fine\"\\e[39m");
    CHECK(shown_line("py", "f'a' + rb'b'") == "f\\e[32m'a'\\e[39m + rb\\e[32m'b'\\e[39m");
}

TEST_CASE("ui highlight: a word that only looks like a keyword stays plain", "[ui]") {
    CHECK(shown_line("cpp", "iffy; x.template_; do_it") == "iffy; x.template_; do_it");
    CHECK(shown_line("ts", "a.type; $if") == "a.type; $if");
    CHECK(shown_line("sh", "git diff --in done.txt do-it /if") ==
          "git diff --in done.txt do-it /if");
    CHECK(shown_line("sh", "echo a#b $# ${x#y}") == "echo a#b $# ${x#y}");
    CHECK(shown_line("yaml", "os: ubuntu-24.04") == "os: ubuntu-24.04");
    CHECK(shown_line("docker", "RUN bun run x") == "\\e[35mRUN\\e[39m bun run x");
}

TEST_CASE("ui highlight: what a line leaves open goes on in the next", "[ui]") {
    CHECK(shown("cpp", "a /* b\n\nc */ d") == V{"a \\e[2m/* b\\e[22m", "", "\\e[2mc */\\e[22m d"});
    CHECK(shown("py", "\"\"\"a\nb\"\"\" if") ==
          V{"\\e[32m\"\"\"a\\e[39m", "\\e[32mb\"\"\"\\e[39m \\e[35mif\\e[39m"});
    CHECK(shown("js", "`a \\`\nb` 1") ==
          V{"\\e[32m`a \\`\\e[39m", "\\e[32mb`\\e[39m \\e[36m1\\e[39m"});
    // A quote that no one closes on its line is not a string: the next lines stay readable.
    CHECK(shown("sh", "cat <<X\ndon\"t if\nX") == V{"cat <<X", "don\"t \\e[35mif\\e[39m", "X"});
}

TEST_CASE("ui highlight: a fence's language by any of its names", "[ui]") {
    const std::string want = "\\e[35mreturn\\e[39m x";
    for (const std::string_view info : {"cpp",
                                        "C++",
                                        " ts title=\"x\"",
                                        "TypeScript",
                                        "src/a.py",
                                        "12:20:src/a.go",
                                        "rust,ignore"}) {
        INFO(info);
        CHECK(shown_line(info, "return x") == want);
    }
    CHECK(shown_line("text", "return x") == "return x");
    CHECK(shown_line("", "return x") == "return x");
}

TEST_CASE("ui highlight: a diff is one with or without its label", "[ui]") {
    const V want{"\\e[2m@@ -1 +1 @@\\e[22m", "\\e[31m-a\\e[39m", "\\e[32m+b\\e[39m", " c"};
    CHECK(shown("diff", "@@ -1 +1 @@\n-a\n+b\n c") == want);
    CHECK(shown("patch", "@@ -1 +1 @@\n-a\n+b\n c") == want);
    CHECK(shown("", "@@ -1 +1 @@\n-a\n+b\n c") == want);
    CHECK(shown("", "- a list\n+ not a diff") == V{"- a list", "+ not a diff"});
    // Without a hunk's counts, `---` and `+++` name the files.
    CHECK(shown("diff", "--- a/x\n+++ b/x\n-a") ==
          V{"\\e[2m--- a/x\\e[22m", "\\e[1m+++ b/x\\e[22m", "\\e[31m-a\\e[39m"});
}

TEST_CASE("ui highlight: golden, one fence per language", "[ui]") {
    test::check_golden("highlight", test::joined(render_markdown(kCode, 80, kColor)));
    // 16 colours and attributes only, each with its own off: what a light and a dark theme map.
    const auto lines = render_markdown(kCode, 80, kColor);
    for (const auto& line : lines) {
        for (auto at = line.find("\x1b["); at != std::string::npos;
             at = line.find("\x1b[", at + 1)) {
            const auto code = line.substr(at + 2, line.find('m', at) - at - 2);
            INFO(test::visible(line));
            CHECK((code == "1" || code == "2" || code == "22" || code == "31" || code == "32" ||
                   code == "35" || code == "36" || code == "39"));
        }
    }
    const auto plain = render_markdown(kCode, 80, Style{});
    REQUIRE(plain.size() == lines.size());
    for (std::size_t i = 0; i < plain.size(); ++i) {
        CHECK(text::strip_ansi(lines[i]) == plain[i]);
    }
}
