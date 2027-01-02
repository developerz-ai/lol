#include "lol/tools/edit_match.hpp"

#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <format>
#include <optional>
#include <random>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::tools::edit;
using lol::test::must;

namespace {

std::string slice(std::string_view text, Span s) {
    return std::string(text.substr(s.begin, s.end - s.begin));
}

} // namespace

TEST_CASE("find: nothing on any rung is nullopt", "[tools][edit_match]") {
    CHECK_FALSE(find("alpha\nbeta\n", "gamma").has_value());
    CHECK_FALSE(find("alpha\n", "").has_value());
}

TEST_CASE("find: a blank-only old never matches loosely", "[tools][edit_match]") {
    CHECK_FALSE(find("a\n\n\nb\n", "   \n \n").has_value());
}

TEST_CASE("find: exact, every non-overlapping occurrence", "[tools][edit_match]") {
    const std::string text = "x = 1\ny = 1\nx = 1\n";
    const auto m = must(find(text, "x = 1"));
    CHECK(m.rung == Rung::exact);
    REQUIRE(m.spans.size() == 2);
    CHECK(m.spans[0].begin == 0);
    CHECK(slice(text, m.spans[1]) == "x = 1");
    CHECK(must(find("aaaa", "aa")).spans.size() == 2);
}

TEST_CASE("find: typographic fold maps back to the literal bytes", "[tools][edit_match]") {
    const std::string text = "say(\xE2\x80\x9Chi\xE2\x80\x9D) \xE2\x80\x94 ok\n";
    const auto m = must(find(text, "say(\"hi\") - ok"));
    CHECK(m.rung == Rung::typographic);
    REQUIRE(m.spans.size() == 1);
    CHECK(slice(text, m.spans[0]) == "say(\xE2\x80\x9Chi\xE2\x80\x9D) \xE2\x80\x94 ok");
    // and the other direction: the model sent curly quotes, the file has straight ones
    CHECK(must(find("it's\n", "it\xE2\x80\x99s")).rung == Rung::typographic);
}

TEST_CASE("find: trailing whitespace ignored on whole lines", "[tools][edit_match]") {
    const std::string text = "int a = 1;   \nint b = 2;\t\nend\n";
    const auto m = must(find(text, "int a = 1;\nint b = 2;\n"));
    CHECK(m.rung == Rung::trailing_ws);
    CHECK(slice(text, m.spans[0]) == "int a = 1;   \nint b = 2;\t\n");
}

TEST_CASE("find: indentation and inner whitespace ignored", "[tools][edit_match]") {
    const std::string text = "if (x) {\n        return   y;\n}\n";
    const auto m = must(find(text, "if (x) {\n  return y;\n}"));
    CHECK(m.rung == Rung::whitespace);
    CHECK(slice(text, m.spans[0]) == "if (x) {\n        return   y;\n}");
}

TEST_CASE("find: characters nobody sees do not hide a match", "[tools][edit_match]") {
    // A zero-width space, a soft hyphen: the hint showed a line that looks just like `old`.
    const std::string text = "a = foo\xE2\x80\x8B"
                             "bar();\nco\xC2\xAD"
                             "operate();\n";
    const auto m = must(find(text, "foobar();"));
    CHECK(m.rung == Rung::typographic);
    CHECK(text.substr(m.spans.at(0).begin, m.spans.at(0).end - m.spans.at(0).begin) ==
          "foo\xE2\x80\x8B"
          "bar();");
    CHECK(must(find(text, "cooperate();")).spans.size() == 1);
    CHECK(must(find("foobar();\n",
                    "foo\xE2\x80\x8B"
                    "bar();"))
              .spans.size() == 1);
    CHECK_FALSE(find(text, "\xE2\x80\x8B\xE2\x80\x8B"));
}

TEST_CASE("find: matches side by side share no character nobody sees", "[tools][edit_match]") {
    const std::string text = "\u200B\u2019a\u200B\u2019a\u200B";
    const auto m = must(find(text, "\u200B'a\u200B"));
    REQUIRE(m.spans.size() == 2);
    CHECK(slice(text, m.spans[0]) == "\u200B\u2019a\u200B");
    CHECK(slice(text, m.spans[1]) == "\u2019a\u200B");
    CHECK(slice(text, must(find(text, "'a")).spans[0]) == "\u2019a");
}

TEST_CASE("find: a byte that is no character matches none inside one", "[tools][edit_match]") {
    // Failure first: in `\xED\x8B\x8B` the span began behind its own end. In a file of Latin-1, or
    // a broken one, such a byte stands alone.
    const std::string unseen = "\xE2\x80\x8B";
    CHECK_FALSE(find("$\xED\x8B\x8B\n", unseen + "\x8B"));
    CHECK_FALSE(find("$\xED\x8B\x8B\n", unseen + "$\xED"));
    const std::string text = "$\xED\x8B\x8B\n\x8B;\n";
    const auto m = must(find(text, unseen + "\x8B"));
    REQUIRE(m.spans.size() == 1);
    CHECK(slice(text, m.spans[0]) == "\x8B");
    CHECK(m.spans[0].begin == 5);
}

TEST_CASE("find: lines that start like `old` over and over", "[tools][edit_match]") {
    // The match starts inside a run that looked like its start.
    const auto m = must(find("  a\n  a\n  a\n  b\n  a\n", "a \na\nb\n"));
    REQUIRE(m.spans.size() == 1);
    CHECK(m.spans[0].begin == 4);
    CHECK(m.spans[0].end == 16);
    CHECK(must(find(" x\n y\n x\n y\n", "x\ny\n")).spans.size() == 2);
    // Lines of `old` times lines of the file, 3 billion comparisons, would not end in a test's
    // time.
    std::string text;
    std::string old;
    for (int i = 0; i < 120'000; ++i) {
        text += " x\n";
        old += i < 25'000 ? "x\n" : "";
    }
    CHECK_FALSE(find(text, old + "y\n"));
    CHECK(must(find(text + " y\n", old + "y\n")).spans.size() == 1);
}

TEST_CASE("reindent: one rule for every line, or none", "[tools][edit_match]") {
    // Tabs in the file, spaces in `old`, and back.
    CHECK(reindent("\tif x:\n\t\ty()\n",
                   "    if x:\n        y()\n",
                   "    if x:\n\n        z()\n") == "\tif x:\n\n\t\tz()\n");
    CHECK(reindent("  a {\n    b\n", "\ta {\n\t\tb\n", "\ta {\n\t\t\tc\n") == "  a {\n      c\n");
    CHECK_FALSE(reindent("\tx\n", "    x\n", "      y\n")); // no whole tab
    // Four spaces for two tabs do not say what a deeper line is; eight do, and so does a second
    // line.
    CHECK(reindent("\t\tr()\n", "    r()\n", "    s()\n") == "\t\ts()\n");
    CHECK_FALSE(reindent("\t\tr()\n", "    r()\n", "    if x:\n        r()\n"));
    CHECK(reindent("\t\tr()\n", "        r()\n", "        if x:\n            r()\n") ==
          "\t\tif x:\n\t\t\tr()\n");
    CHECK(reindent("\t\ta\n\tb\n", "    a\n  b\n", "      c\n") == "\t\t\tc\n");
    // Quoted from its first word on, every later line as it is.
    CHECK(reindent("    def f():\n        return 1\n",
                   "def f():\n        return 1 \n",
                   "def f():\n        x = 2\n        return x\n") ==
          "    def f():\n        x = 2\n        return x\n");
    // Lines moved by different amounts say nothing about a new one.
    CHECK_FALSE(reindent("a:\n    b\n      c\n", "a:\n  b\n  c\n", "a:\n  d\n"));
    CHECK_FALSE(reindent("def f():\n    b\n", "def f():\n  b\n", "def f():\n    c\n"));
    CHECK(reindent("    a\n  b\n", "  a\nb\n", "  a\n    b\n") == "    a\n      b\n");
}

TEST_CASE("find: exact wins over looser rungs", "[tools][edit_match]") {
    CHECK(must(find("a  b\na b\n", "a b")).rung == Rung::exact);
}

TEST_CASE("xml_unescape", "[tools][edit_match]") {
    CHECK_FALSE(xml_unescape("plain").has_value());
    CHECK(xml_unescape("a &lt; b &amp;&amp; c&#10;d") == "a < b && c\nd");
    CHECK(xml_unescape("&quot;x&quot; &#39;y&apos;") == "\"x\" 'y'");
}

TEST_CASE("miss_hint: already applied", "[tools][edit_match]") {
    const auto hint = miss_hint("one\nTWO\nthree\n", "two", "TWO");
    CHECK(hint.find("already applied") != std::string::npos);
    CHECK(hint.find("line 2") != std::string::npos);
}

TEST_CASE("miss_hint: a failed deletion is never called already applied", "[tools][edit_match]") {
    // FT5: deleting `b();` with a wrong quote of it: `new` ("a();\n") is part of `old`, so its
    // presence in the file proves nothing.
    const std::string text = "a();\nb();\nc();\n";
    auto hint = miss_hint(text, "a();\nB();\n", "a();\n");
    CHECK(hint.find("already applied") == std::string::npos);
    CHECK(hint.find("1: a();") != std::string::npos);
    // `new` twice in the file: no proof either.
    hint = miss_hint("x = 1\nx = 1\n", "x = 0", "x = 1");
    CHECK(hint.find("already applied") == std::string::npos);
}

TEST_CASE("miss_hint: nearest numbered lines by line vote", "[tools][edit_match]") {
    std::string text;
    for (int i = 1; i <= 40; ++i) {
        text += "line " + std::to_string(i) + "\n";
    }
    // two lines of old occur at 20 and 21; the third is wrong
    const auto hint = miss_hint(text, "line 20\nline 21\nline 21b", "x");
    CHECK(hint.find("closest region") != std::string::npos);
    CHECK(hint.find("20: line 20") != std::string::npos);
    CHECK(hint.find("21: line 21") != std::string::npos);
    CHECK(hint.find("1: line 1\n") == std::string::npos);
}

TEST_CASE("find: a blank last line in old must be there", "[tools][edit_match]") {
    CHECK_FALSE(find("a\nb\n", "a \n\n").has_value());
    const auto m = must(find("a\n\nb\n", "a \n\n"));
    CHECK(m.spans.size() == 1);
    CHECK(m.spans.front().begin == 0);
    CHECK(m.spans.front().end == 3);
}

TEST_CASE("miss_hint: lines that occur everywhere do not vote", "[tools][edit_match]") {
    std::string text;
    for (int i = 0; i < 100000; ++i) {
        text += "x\n";
    }
    std::string old = "y\n";
    for (int i = 0; i < 10000; ++i) {
        old += "x\n";
    }
    CHECK(miss_hint(text, old, "z").find("too common") != std::string::npos);
}

TEST_CASE("miss_hint: a line with one typo is shown, not `read the file again`",
          "[tools][edit_match]") {
    // No line of `old` was in the file byte for byte, so the model read all of it again.
    std::string text;
    for (int i = 1; i <= 400; ++i) {
        text += "  row_" + std::to_string(i) + " = load(table, " + std::to_string(i) + ");\n";
    }
    text += "  const auto total = compute_total(rows, currency);\n  return total;\n";
    auto hint = miss_hint(text, "const auto total = compute_total(rows, curency);", "x");
    CHECK(hint.find("401:   const auto total = compute_total(rows, currency);") !=
          std::string::npos);
    CHECK(hint.size() < 400);
    // Only a part of the line quoted.
    hint = miss_hint(text, "compute_totals(rows, currency)", "x");
    CHECK(hint.find("401: ") != std::string::npos);
}

TEST_CASE("miss_hint: shows what differs, not the middle of a long old", "[tools][edit_match]") {
    // 12 lines around the middle of `old` were shown, all of them right: the wrong one was not.
    std::string text;
    std::string old;
    for (int i = 1; i <= 60; ++i) {
        const auto line = "step_" + std::to_string(i) + "();\n";
        text += line;
        if (i >= 11 && i <= 50) {
            old += i == 48 ? "step_48(now);\n" : line;
        }
    }
    const auto hint = miss_hint(text, old, "x");
    INFO(hint);
    CHECK(hint.find("lines 11-50, different from line 48 on") != std::string::npos);
    CHECK(hint.find("48: step_48();") != std::string::npos);
    CHECK(hint.find("30: ") == std::string::npos);
}

TEST_CASE("miss_hint: a brace says nothing about where old goes", "[tools][edit_match]") {
    const std::string text =
        "void a() {\n}\nvoid b() {\n}\nvoid c() {\n    run(first, second);\n}\n";
    const auto hint = miss_hint(text, "    run(first, third);\n}\n", "x");
    INFO(hint);
    CHECK(hint.find("6:     run(first, second);") != std::string::npos);
}

TEST_CASE("miss_hint: `new` elsewhere in the file does not make an edit applied",
          "[tools][edit_match]") {
    // The model was told "nothing to do" and moved on; the edit it wanted was never made.
    std::string text = "[web]\ntimeout = 60\nretries = 3\n";
    for (int i = 0; i < 20; ++i) {
        text += "key_" + std::to_string(i) + " = 1\n";
    }
    text += "[database]\npool_size = 5\ntimeout = 45\n";
    const auto hint =
        miss_hint(text, "[database]\npool_size = 5\ntimeout = 30\n", "timeout = 60\n");
    INFO(hint);
    CHECK(hint.find("already applied") == std::string::npos);
    CHECK(hint.find("26: timeout = 45") != std::string::npos);
    CHECK(hint.find("at line 2, another place") != std::string::npos);
    // Where `old` was meant to go, it is.
    CHECK(miss_hint(text, "pool_size = 4\ntimeout = 45\n", "pool_size = 5\ntimeout = 45\n")
              .find("already applied: `new` is in the file at line 25") != std::string::npos);
}

TEST_CASE("miss_hint: a very long line is cut", "[tools][edit_match]") {
    const std::string text = "function start() {}" + std::string(100'000, 'x') + "\nlet a = 1;\n";
    CHECK(miss_hint(text, "let a = 1;\nlet b = 2;\n", "y").size() < 1000);
}

TEST_CASE("find_unnumbered", "[tools][edit_match]") {
    const auto old_of = [](std::string_view text, std::string_view old) {
        const auto found = find_unnumbered(text, old, "new").value();
        return found ? found->old : std::string("<none>");
    };
    CHECK(old_of("a\n  b\n\n\nc\n", "9: a\n10:   b\n11:\n12: ") == "a\n  b\n\n");
    CHECK(old_of("a\n\tb\n", "7:a\n8:\tb\n") == "a\n\tb\n");
    CHECK(old_of("OK\nNot found\n", "200: OK\n404: Not found\n") == "<none>"); // not in order
    CHECK(old_of("a\nb\n", "1: a\nb\n") == "<none>");
    CHECK(old_of("a\n", "a: 1") == "<none>");
    CHECK(old_of("a\n", "") == "<none>");
    CHECK(old_of("a\n", "0: a") == "<none>");  // no line has that number
    CHECK(old_of("ba\n", "1: a") == "<none>"); // a line is shown from its start
    const auto whole_line = find_unnumbered("run()\nrerun()\n", "1: run()", "go()");
    REQUIRE(whole_line);
    CHECK(must(*whole_line).match.spans.size() == 1); // so `all` does not reach into `rerun()`
    // Both ways to read the number fit a line: the one the number names is meant, else neither.
    CHECK(old_of("    run();\n   run();\n", "1:    run();") == "    run();");
    CHECK(old_of("    run();\n   run();\n", "2:    run();") == "   run();");
    CHECK(old_of("    run();\n   run();\n", "9:    run();") == "<none>");
    // A file with numbers of its own: only on the line the number names.
    CHECK(old_of("a\n7: b\n", "7: a") == "<none>");
    CHECK(old_of("a\n7: b\n", "2: 7: b") == "7: b");

    // Lines moved, added and left out: each loses the number it had.
    const auto moved = find_unnumbered("a\nb\nc\n", "1: a\n2: b\n3: c\n", "3: c\nx: 1\n1: a\n");
    REQUIRE(moved);
    CHECK(must(*moved).replacement == "c\nx: 1\na\n");
    CHECK_FALSE(find_unnumbered("a\nb\n", "1: a\n2: b", "1: a\n2: b\n3: c"));
}

TEST_CASE("miss_hint: nothing in common says to re-read", "[tools][edit_match]") {
    CHECK(miss_hint("a\nb\n", "zzz", "y").find("read the file again") != std::string::npos);
}

TEST_CASE("Normalized: CRLF, BOM, raw offsets", "[tools][edit_match]") {
    const std::string raw = "\xEF\xBB\xBF"
                            "a\r\nb\r\nc";
    const Normalized n(raw);
    CHECK(n.text() == "a\nb\nc");
    CHECK(n.conventions().bom);
    CHECK(n.conventions().crlf);
    CHECK(n.raw_offset(0) == 3);
    CHECK(n.raw_offset(1) == 4);  // before the CR of line 1
    CHECK(n.raw_offset(2) == 6);  // 'b'
    CHECK(n.raw_offset(5) == 10); // end
    CHECK_FALSE(Normalized("a\nb\r\nc\n").conventions().crlf);
}

TEST_CASE("with_endings", "[tools][edit_match]") {
    CHECK(with_endings("a\nb\n", true) == "a\r\nb\r\n");
    CHECK(with_endings("a\r\nb", true) == "a\r\nb");
    CHECK(with_endings("a\r\nb", false) == "a\nb");
}

TEST_CASE("count_lines and line_of", "[tools][edit_match]") {
    CHECK(count_lines("") == 0);
    CHECK(count_lines("a") == 1);
    CHECK(count_lines("a\n") == 1);
    CHECK(count_lines("a\nb") == 2);
    CHECK(line_of("a\nb\nc", 4) == 3);
}

TEST_CASE("refuse_path: .git and lockfiles", "[tools][edit_match]") {
    CHECK(refuse_path("/r/.git/hooks/pre-commit").has_value());
    CHECK(must(refuse_path("/r/package-lock.json")).find("npm install") != std::string::npos);
    CHECK(must(refuse_path("/r/go.sum")).find("go mod tidy") != std::string::npos);
    CHECK_FALSE(refuse_path("/r/src/git.cpp").has_value());
    CHECK_FALSE(refuse_path("/r/.gitignore").has_value());
}

TEST_CASE("refuse_path: judged where a symlink lands too", "[tools][edit_match]") {
    const lol::test::TempDir t;
    (void)put(t, ".git/config", "x");
    (void)put(t, "go.sum", "x");
    std::filesystem::create_symlink(t / ".git/config", t / "notes.txt");
    std::filesystem::create_symlink(t / "go.sum", t / "sums.txt");
    CHECK(must(refuse_path(t / "notes.txt")).find("resolves to") != std::string::npos);
    CHECK(must(refuse_path(t / "sums.txt")).find("go mod tidy") != std::string::npos);
    CHECK_FALSE(refuse_path(t / "plain.txt").has_value());
}

TEST_CASE("refuse_path: a dangling link to a missing lockfile is refused like the lockfile",
          "[tools][edit_match]") {
    const lol::test::TempDir t;
    std::filesystem::create_symlink("package-lock.json", t / "deps.json"); // target missing
    CHECK(must(refuse_path(t / "deps.json")).find("npm install") != std::string::npos);
    const auto targets = write_targets(t / "deps.json");
    CHECK(std::ranges::find(targets, t.path() / "package-lock.json") != targets.end());
}

TEST_CASE("omission_placeholder", "[tools][edit_match]") {
    CHECK(omission_placeholder("int a;\n// ... rest of code\n") == 2);
    CHECK(omission_placeholder("# ... existing code ...\n") == 1);
    CHECK(omission_placeholder("/* unchanged */\n") == 1);
    CHECK(omission_placeholder("<!-- ... remaining code … -->\n") == 1);
    CHECK(omission_placeholder("// rest of the file parses headers\nx = ...\n") == 0);
    CHECK(omission_placeholder("def f():\n    ...\n") == 0);
}

TEST_CASE("write's placeholder checks pass real files", "[tools][edit_match]") {
    // FT20: a YAML map of status codes read as pasted read output; a JSDoc with "..." in its
    // prose read as an omission.
    CHECK(pasted_read_prefix("codes:\n  200: OK\n  404: Not found\n  500: Server error\n") == 0);
    CHECK(pasted_read_prefix("x\n7: a\n8: b\n9: c\n") == 2);
    CHECK(omission_placeholder("/**\n * Keeps the rest of the options... and drops the others.\n "
                               "*/\n") == 0);
    CHECK(omission_placeholder("  // rest of the handlers ...\n") == 1);
}

TEST_CASE("keep_blanks: a line the model left alone is the file's, whatever changed around it",
          "[tools][edit_match]") {
    std::mt19937 dice(11);
    const auto one_in = [&dice](unsigned n) { return dice() % n == 0; };
    std::size_t refused = 0;
    for (int round = 0; round < 3'000; ++round) {
        std::string file;
        std::string old;
        std::string now;
        std::vector<std::string> expected; // "": a line that changed, or a new one
        const auto lines = 1 + dice() % 7;
        for (unsigned i = 0; i < lines; ++i) {
            // `old` has one blank where the file has some, and none at the end.
            std::string has = std::format("w{}", i);
            std::string sent = has;
            for (auto words = dice() % 4; words > 0; --words) {
                const auto word = std::string(1, static_cast<char>('a' + dice() % 3));
                has += std::string(1 + dice() % 3, one_in(4) ? '\t' : ' ') + word;
                sent += " " + word;
            }
            has += std::string(one_in(3) ? 2 : 0, ' ');
            file += has + "\n";
            old += sent + "\n";
            if (one_in(5)) {
                now += std::format("new{} a b\n", i);
                expected.emplace_back();
            }
            if (one_in(6)) {
                continue; // deleted
            }
            const bool changed = one_in(4);
            now += changed ? sent + "!\n" : sent + "\n";
            expected.push_back(changed ? "" : has);
        }
        INFO("file:\n" << file << "old:\n" << old << "new:\n" << now);
        const auto kept = keep_blanks(file, old, now, now);
        if (!kept) {
            ++refused;
            CHECK(std::ranges::contains(expected, ""));
            continue;
        }
        std::vector<std::string> got;
        for (const auto line : std::views::split(*kept, '\n')) {
            got.emplace_back(std::string_view(line));
        }
        REQUIRE(got.size() == expected.size() + (now.empty() ? 0 : 1));
        for (std::size_t i = 0; i < expected.size(); ++i) {
            CHECK((expected[i].empty() || got[i] == expected[i]));
        }
    }
    CHECK(refused > 0);
    CHECK(refused < 1'500);
}

TEST_CASE("keep_blanks: what the change takes in", "[tools][edit_match]") {
    const auto keep = [](std::string_view file, std::string_view old, std::string_view now) {
        return keep_blanks(file, old, now, now);
    };
    CHECK(keep("x  = f(a,  b)", "x = f(a, b)", "x = f(a, c)") == "x  = f(a,  c)");
    CHECK(keep("x  = 1", "x = 1", "name = 2") == "name = 2"); // rewritten: nothing is repeated
    CHECK_FALSE(keep("f(a,  b, c)", "f(a, b, c)", "g(a, b, d)"));
    CHECK(keep("f(a,  b, c)", "f(a, b, c)", "g(a,  b, d)") == "g(a,  b, d)"); // as the file has it
    CHECK(keep("f(a,  b)", "f(a, b)", "") == "");
    // A blank last line of `old` that is an empty one in the file, after the match.
    CHECK(keep("a  b\n", "a b\n  ", "a b\n  \nc") == "a  b\n\nc");
}

TEST_CASE("keep_typography: the file's curly quotes stay around the change",
          "[tools][edit_match]") {
    // FT21: the typographic rung wrote `new` with straight quotes over the file's curly ones.
    const std::string file = "const s = \u201chello\u201d + \u2018x\u2019;";
    CHECK(keep_typography(file, "const s = \"hello\" + 'x';", "const s = \"hello world\" + 'x';") ==
          "const s = \u201chello world\u201d + \u2018x\u2019;");
    // A change that touches a quote takes the model's spelling for that part only.
    CHECK(keep_typography(file, "const s = \"hello\" + 'x';", "const s = 'hi' + 'x';") ==
          "const s = 'hi' + \u2018x\u2019;");
}

TEST_CASE("pasted_line_of", "[tools][edit_match]") {
    CHECK(pasted_line_of("x\n2: b\n", "a\r\nb\r\n") == 2);
    CHECK(pasted_line_of("1: b\n2: a\n9: c\n", "a\nb\n") == 0);
    CHECK(pasted_line_of("2:\n", "a\n\n") == 0); // an empty line proves nothing
    // The file's own line, kept: it only looks like line 1.
    CHECK(pasted_line_of("OK\nx\n1: OK\n", "OK\n1: OK\n") == 0);
}

TEST_CASE("pasted_read_prefix", "[tools][edit_match]") {
    CHECK(pasted_read_prefix("a\n1: x\n2: y\n3: \nb\n") == 2);
    CHECK(pasted_read_prefix("1: x\n2: y\nz\n") == 0);
    CHECK(pasted_read_prefix("key: value\nother: v\nthird: v\n") == 0);
}

TEST_CASE("conventions_of agrees with Normalized without copying the text", "[tools][edit]") {
    for (const std::string_view raw : {std::string_view(""),
                                       std::string_view("a\nb\n"),
                                       std::string_view("a\r\nb\r\nc\n"),
                                       std::string_view("\xEF\xBB\xBF"
                                                        "a\r\nb\n"),
                                       std::string_view("\r\na\nb\r\n\r\n"),
                                       std::string_view("no newline")}) {
        const auto fast = lol::tools::edit::conventions_of(raw);
        const auto full = lol::tools::edit::Normalized(raw).conventions();
        CHECK(fast.bom == full.bom);
        CHECK(fast.crlf == full.crlf);
    }
}
