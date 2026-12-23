#include "lol/guards/diff.hpp"
#include "lol/guards/guards.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::guards {

namespace {

// A marker that starts like an identifier must not continue one (`xit(` is not `exit(`).
bool contains_marker(std::string_view text, std::string_view needle) {
    const bool ident = std::isalpha(static_cast<unsigned char>(needle.front())) != 0;
    for (auto pos = text.find(needle); pos != std::string_view::npos;
         pos = text.find(needle, pos + 1)) {
        if (!ident || pos == 0 || std::isalnum(static_cast<unsigned char>(text[pos - 1])) == 0) {
            return true;
        }
    }
    return false;
}

bool word_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

// The coverage floors `text` of `file` sets, with their numbers: `fail_under = 80`,
// `"lines": 92.5`, and Jest's `lines: -10`, at most ten uncovered.
std::vector<std::pair<std::string, double>> coverage_floors(std::string_view file,
                                                            std::string_view text) {
    std::vector<std::pair<std::string, double>> out;
    static constexpr std::array<std::string_view, 10> kKeys{"fail_under",
                                                            "fail-under",
                                                            "cov-fail-under",
                                                            "coverageThreshold",
                                                            "branches",
                                                            "lines",
                                                            "functions",
                                                            "statements",
                                                            "min_coverage",
                                                            "minimum_coverage"};
    // Of these keys, the plain words mean a floor only in a coverage config.
    static constexpr std::array<std::string_view, 8> kConfigs{
        "jest", "vitest", "vite.config", "nyc", "c8rc", "karma", "coverage", "package.json"};
    const bool config =
        std::ranges::any_of(kConfigs, [file](std::string_view c) { return file.contains(c); });
    constexpr std::size_t kBetween = 12; // `": `, ` >= ` and the like, between key and number
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (!word_char(text[i]) || (i > 0 && word_char(text[i - 1]))) {
            continue;
        }
        const auto rest = text.substr(i);
        for (const auto key : kKeys) {
            const bool plain =
                key == "branches" || key == "lines" || key == "functions" || key == "statements";
            if ((plain && !config) || !rest.starts_with(key) ||
                (rest.size() > key.size() && word_char(rest[key.size()]))) {
                continue;
            }
            const auto digits = rest.find_first_of("0123456789", key.size());
            if (digits == std::string_view::npos || digits > key.size() + kBetween) {
                continue;
            }
            double value = 0;
            const auto number = digits - (rest[digits - 1] == '-' ? 1 : 0);
            (void)std::from_chars(
                rest.data() + number, rest.data() + rest.size(), value, std::chars_format::fixed);
            out.emplace_back(key, value);
            break;
        }
    }
    return out;
}

} // namespace

bool test_file(std::string_view path) {
    static constexpr std::array<std::string_view, 3> kNames{".bats", ".cy.", "conftest.py"};
    static constexpr std::array<std::string_view, 5> kMore{"ing", "data", "util", "suite", "case"};
    if (std::ranges::any_of(kNames, [path](std::string_view n) { return path.contains(n); })) {
        return true;
    }
    const auto lower = [](char c) { return c >= 'a' && c <= 'z'; };
    for (const std::string_view mark : {"test", "Test", "spec", "Spec"}) {
        for (auto at = path.find(mark); at != std::string_view::npos;
             at = path.find(mark, at + 1)) {
            if (lower(mark.front()) && at > 0 && word_char(path[at - 1]) && path[at - 1] != '_') {
                continue;
            }
            auto rest = path.substr(at + mark.size());
            rest.remove_prefix(rest.starts_with('s') ? 1 : 0);
            if (rest.empty() || !lower(rest.front()) ||
                std::ranges::any_of(kMore,
                                    [rest](std::string_view m) { return rest.starts_with(m); })) {
                return true;
            }
        }
    }
    return false;
}

namespace {

bool shell_file(std::string_view file) {
    return file.ends_with(".bats") || file.ends_with(".sh") || file.ends_with(".bash");
}

// What a test compares its output with, written by the test library: Jest, Vitest, insta, syrupy,
// golden and approved files.
bool snapshot_file(std::string_view path) {
    static constexpr std::array<std::string_view, 3> kEndings{".snap", ".ambr", ".golden"};
    return path.contains("__snapshots__/") || path.contains(".approved.") ||
           std::ranges::any_of(kEndings, [path](std::string_view e) { return path.ends_with(e); });
}

// A line of a snapshot without the name of its test: that is told of the test itself.
std::string_view snapped(std::string_view line) {
    const auto value = line.starts_with("exports[") ? line.find("] = ") : line.npos;
    return value == line.npos ? line : line.substr(value + 4);
}

// A line of `file` that checks something, in the common test libraries.
bool asserts(std::string_view file, std::string_view line) {
    static constexpr std::array<std::string_view, 58> kMarks{
        // Python, JS, Rust, Java, PHP, Elixir; C#, JUnit, PHPUnit; testify
        "assert",
        "Assert",
        "refute",
        "should_panic",
        "pytest.raises(",
        "verify(",
        ".andExpect(",
        // Jest, Vitest, Playwright, RSpec, Pest, Swift Testing; Chai, Cypress, Kotest
        "expect(",
        "expect {",
        "expect.",
        "expectTypeOf(",
        "expectException",
        "expectThrows(",
        "#require(",
        "is_expected",
        ".should",
        ".Should",
        "shouldBe",
        "shouldThrow",
        "must_",
        "wont_",
        // AVA, tap, node:test
        "t.is(",
        "t.not(",
        "t.equal(",
        "t.notEqual(",
        "t.same(",
        "t.like(",
        "t.deepEqual(",
        "t.true(",
        "t.false(",
        "t.truthy(",
        "t.falsy(",
        "t.throws(",
        "t.ok(",
        "t.notOk(",
        // Catch2, doctest, GoogleTest, Boost.Test
        "CHECK(",
        "CHECK_",
        "REQUIRE(",
        "REQUIRE_",
        "FAIL(",
        "EXPECT_",
        "ASSERT_",
        "BOOST_CHECK",
        "BOOST_REQUIRE",
        "BOOST_TEST",
        // XCTest
        "XCTAssert",
        "XCTFail",
        "XCTUnwrap",
        // Go, with Gomega
        "t.Error",
        "t.Fatal",
        "t.Fail",
        "b.Error",
        "b.Fatal",
        "Require().",
        "Expect(",
        "Eventually(",
        "Consistently(",
        "Ω("};
    if (std::ranges::any_of(kMarks,
                            [line](std::string_view m) { return contains_marker(line, m); })) {
        return true;
    }
    if (file.ends_with(".go")) { // testify's `require.Equal(`; `if got != 19 {`, then t.Error
        return line.starts_with("require.") ||
               (line.starts_with("if ") && line.contains("!=") && !line.contains("!= nil"));
    }
    if (shell_file(file)) {
        if (line.starts_with("! ")) {
            line.remove_prefix(2);
        }
        return line.starts_with("[ ") || line.starts_with("[[ ") || line.starts_with("test ");
    }
    return false;
}

std::string_view first_word(std::string_view text) {
    return text.substr(
        0, static_cast<std::size_t>(std::ranges::find_if_not(text, word_char) - text.begin()));
}

// Says that the function below it is a test: `@Test`, `#[test]`, `[Fact]`.
bool announces_test(std::string_view line) {
    static constexpr std::array<std::string_view, 9> kMarks{"@Test",
                                                            "@ParameterizedTest",
                                                            "@RepeatedTest",
                                                            "#[test",
                                                            "#[tokio::test",
                                                            "#[rstest",
                                                            "[Fact",
                                                            "[Theory",
                                                            "[Test"};
    return std::ranges::any_of(kMarks, [line](std::string_view m) { return line.starts_with(m); });
}

// The test that `line` of a test file starts, by its name: `def test_fee(self):`, `it("adds", …`,
// `func TestFee(t *testing.T) {`, `TEST_CASE("…")`. `announced`: the line above said so. Empty:
// none.
std::string_view test_name(std::string_view file, std::string_view line, bool announced) {
    static constexpr std::array<std::string_view, 7> kQuoted{
        "it", "test", "specify", "scenario", "TEST_CASE", "TEST_CASE_METHOD", "SCENARIO"};
    static constexpr std::array<std::string_view, 4> kListed{
        "TEST", "TEST_F", "TEST_P", "TYPED_TEST"};
    static constexpr std::array<std::string_view, 6> kDefines{
        "def", "func", "function", "fun", "fn", "void"};
    static constexpr std::array<std::string_view, 12> kModifiers{"async",
                                                                 "export",
                                                                 "public",
                                                                 "private",
                                                                 "protected",
                                                                 "internal",
                                                                 "static",
                                                                 "final",
                                                                 "override",
                                                                 "suspend",
                                                                 "open",
                                                                 "pub"};
    const auto skip = [&line](std::size_t n) {
        line.remove_prefix(std::min(n, line.size()));
        line.remove_prefix(std::min(line.find_first_not_of(' '), line.size()));
    };
    const bool bats = line.starts_with("@test ");
    if (bats) {
        line.remove_prefix(1);
    } else if (line.starts_with("@Test")) { // Swift, Kotlin: on one line with the function
        announced = true;
        const auto args = first_word(line.substr(1)).size() + 1;
        skip(line.substr(args).starts_with('(') ? line.find(')', args) + 1 : args);
    }
    auto word = first_word(line);
    if (std::ranges::contains(kQuoted, word) && (bats || !shell_file(file))) {
        // `it(`, `it.concurrent(`, `it.each([['a', 1]])(`, and Ruby's `it "`.
        const auto rest = line.substr(word.size());
        const auto table = rest.starts_with(".each") ? rest.find(")(") : rest.npos;
        const auto from = table == rest.npos ? 0 : table;
        const auto open = rest.find_first_of("\"'`", from);
        auto between = rest.substr(from, open - from);
        while (between.starts_with('.')) {
            between.remove_prefix(1);
            between.remove_prefix(first_word(between).size());
        }
        if (open == rest.npos ||
            (word != "TEST_CASE_METHOD" && between.find_first_not_of(" ()") != between.npos)) {
            return {}; // `it = "a"`, or a sentence
        }
        return rest.substr(open + 1, rest.find(rest[open], open + 1) - open - 1);
    }
    if (std::ranges::contains(kListed, word) && line.substr(word.size()).starts_with('(')) {
        return line.substr(word.size() + 1, line.find(')') - word.size() - 1);
    }
    while (std::ranges::contains(kModifiers, word)) {
        skip(word.size());
        word = first_word(line);
    }
    if (std::ranges::contains(kDefines, word)) {
        skip(word.size());
        if (line.starts_with('(')) { // Go's receiver
            skip(line.find(')') + 1);
        }
        if (line.starts_with('`')) { // Kotlin
            word = line.substr(1, line.find('`', 1) - 1);
        } else {
            word = first_word(line);
        }
        return announced || word.starts_with("test") || word.starts_with("Test")
                   ? word
                   : std::string_view{};
    }
    if (shell_file(file) && word.starts_with("test") &&
        line.substr(word.size()).starts_with("()")) {
        return word;
    }
    if (const auto open = line.find('('); announced && open != line.npos) { // `Task Adds()`
        const auto from = line.substr(0, open).find_last_of(" .");
        return first_word(line.substr(from == line.npos ? 0 : from + 1));
    }
    return {};
}

// What an assertion asks, without how it gets there: its own words, types and constants, literals
// and comparisons. `assertEqual(store.count(), 2)` and `assertEqual(await store.count(), 2)` ask
// the same; `assertEqual(store.count(), 3)` does not.
struct Expectation {
    std::string asks{};
    std::set<std::string, std::less<>> calls{}; // the functions of the project it names
    std::size_t literals = 0;

    // Of one that calls this, or with "" of one that calls nothing.
    [[nodiscard]] std::string key(std::string_view call) const {
        return std::format("{}\n{}", asks, call);
    }

    [[nodiscard]] std::string key_of_all() const {
        auto all = key("=");
        for (const auto& c : calls) {
            all.append(c).push_back(' ');
        }
        return all;
    }
};

// `"it's"` and `'it\'s'` are the same string.
std::string plain_string(std::string_view quoted) {
    std::string out = "'";
    for (std::size_t i = 1; i + 1 < quoted.size(); ++i) {
        const bool escaped = quoted[i] == '\\' && (quoted[i + 1] == '"' || quoted[i + 1] == '\'');
        i += escaped && i + 2 < quoted.size() ? 1U : 0U;
        out += quoted[i];
    }
    return out + "'";
}

// `isfile`, `is_file` and `isFile` are one name.
std::string call_name(std::string_view word) {
    std::string out;
    for (const char c : word) {
        if (c != '_') {
            out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return out;
}

// `#` starts a comment in `file`, not `//`.
bool hash_comments(std::string_view file) {
    static constexpr std::array<std::string_view, 9> kEndings{
        ".py", ".pyi", ".rb", ".sh", ".bash", ".bats", ".ex", ".exs", ".pl"};
    return std::ranges::any_of(kEndings, [file](std::string_view e) { return file.ends_with(e); });
}

// The string that starts at text[from], quotes included, and whether it ends there: `"` and `'` do
// at the line's end at the latest, backticks and Python's three quotes go over many lines.
struct Quoted {
    std::size_t end = 0;
    bool ends = true;
};

Quoted quoted_at(std::string_view text, std::size_t from) {
    const char quote = text[from];
    const bool three = quote != '`' && text.substr(from + 1, 2) == std::string(2, quote);
    const auto mark = std::string(three ? 3 : 1, quote);
    for (auto i = from + mark.size(); i < text.size(); ++i) {
        if (text[i] == '\\') {
            ++i;
        } else if (text.substr(i).starts_with(mark)) {
            return {.end = i + mark.size()};
        } else if (text[i] == '\n' && !three && quote != '`') {
            return {.end = i};
        }
    }
    return {.end = text.size(), .ends = !three && quote != '`'};
}

// Does a comment start at line[i], outside a string?
bool comment_at(std::string_view line, std::size_t i, bool hash) {
    return hash ? line[i] == '#' && (i == 0 || line[i - 1] == ' ' || line[i - 1] == '\t')
                : line.substr(i, 2) == "//";
}

// Whether every bracket and string that `text` opens is closed in it: an assertion set over several
// lines goes on until then.
bool closed(std::string_view text, bool hash) {
    int depth = 0;
    for (std::size_t i = 0; i < text.size();) {
        const char c = text[i];
        if (c == '"' || c == '\'' || c == '`') {
            const auto string = quoted_at(text, i);
            if (!string.ends) {
                return false;
            }
            i = string.end;
            continue;
        }
        if (comment_at(text, i, hash)) {
            i = std::min(text.find('\n', i), text.size());
            continue;
        }
        depth += std::string_view("([{").contains(c)   ? 1
                 : std::string_view(")]}").contains(c) ? -1
                                                       : 0;
        ++i;
    }
    return depth <= 0;
}

Expectation expectation(std::string_view line, bool hash) {
    // Not what is asked, only its form: `os.path.join(d, 'a')` and `Path(d) / 'a'` ask the same.
    static constexpr std::array<std::string_view, 20> kBuiltin{
        "Path", "PurePath", "fspath", "joinpath", "len", "str",   "int",   "float", "bool", "list",
        "dict", "set",      "sorted", "repr",     "sum", "tuple", "round", "min",   "max",  "abs"};
    static constexpr std::array<std::string_view, 5> kWords{
        "assert", "expect", "should", "not_", "to_not"};
    static constexpr std::array<std::string_view, 36> kValues{
        "and",   "or",       "true",      "false", "null",  "nil",    "undefined", "is",
        "not",   "notEqual", "eq",        "ne",    "lt",    "gt",     "le",        "ge",
        "equal", "eql",      "deepEqual", "same",  "least", "most",   "above",     "below",
        "deep",  "include",  "contain",   "match", "throw", "throws", "raises",    "truthy",
        "falsy", "ok",       "refute",    "notOk"};
    const auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
    const auto matcher = [upper](std::string_view w) { // toBe, to_eq; not `total`
        return w.size() > 2 && w.starts_with("to") && (upper(w[2]) || w[2] == '_');
    };
    Expectation out;
    const auto keep = [&out](std::string_view token) { out.asks.append(token).push_back(' '); };
    for (std::size_t i = 0; i < line.size();) {
        const char c = line[i];
        const auto from = i++;
        if (c == '"' || c == '\'' || c == '`') {
            i = quoted_at(line, from).end;
            keep(plain_string(line.substr(from, i - from)));
            ++out.literals;
        } else if (comment_at(line, from, hash)) {
            i = std::min(line.find('\n', from), line.size());
        } else if (c == '-' && i < line.size() && line[i] >= '0' && line[i] <= '9' &&
                   (from == 0 || (!word_char(line[from - 1]) && line[from - 1] != ')' &&
                                  line[from - 1] != ']'))) {
            keep("-"); // of the number after it, `n-1` is none
        } else if (word_char(c)) {
            const bool number = c >= '0' && c <= '9';
            while (i < line.size() && (word_char(line[i]) || (number && line[i] == '.'))) {
                ++i;
            }
            const auto word = line.substr(from, i - from);
            const bool called = i < line.size() && line[i] == '(';
            if (called && std::ranges::contains(kBuiltin, word)) {
                continue;
            }
            if (number || upper(c) || matcher(word) || std::ranges::contains(kValues, word) ||
                std::ranges::any_of(kWords,
                                    [word](std::string_view w) { return word.starts_with(w); })) {
                keep(word);
                out.literals += number ? 1 : 0;
            } else if (called) {
                out.calls.insert(call_name(word));
            }
        } else if ((c == '&' || c == '|') && i < line.size() && line[i] == c) {
            keep(line.substr(from, 2));
            ++i;
        } else if (i < line.size() && line[i] == '>' && (c == '=' || c == '-')) {
            ++i; // `=>`, `->`: no comparison
        } else if (c == '=' || c == '<' || c == '>' ||
                   (c == '!' &&
                    (from == 0 || !word_char(line[from - 1]) || line.substr(i, 1) == "="))) {
            keep(line.substr(from, 1)); // not TypeScript's `a!.b`, Rust's `assert!`
        }
    }
    return out;
}

std::string_view trimmed(std::string_view line) {
    const auto from = line.find_first_not_of(" \t\r");
    return from == std::string_view::npos
               ? std::string_view{}
               : line.substr(from, line.find_last_not_of(" \t\r") - from + 1);
}

// A directive as written, through its first string: `# noqa: E501`, `.skip('adds`,
// `@pytest.mark.skip(reason='flaky`. The string names the test or says why; a callback after it
// does neither.
std::string directive(std::string_view text) {
    const auto open = text.find_first_of("\"'`");
    if (open == std::string_view::npos) {
        return std::string(trimmed(text));
    }
    std::string out(text.substr(0, text.find(text[open], open + 1)));
    out[open] = '\'';
    return out;
}

} // namespace

class LooseningScanner::Impl {
public:
    void feed(std::string_view piece) {
        if (std::exchange(ended_, false)) {
            moves_.clear();
        }
        walk_diff(
            piece,
            [this](const DiffLine& l) { line(l); },
            [this](const FileHeader& f) { added_ = f.path == file_ ? added_ || f.added : added_; });
    }

    std::vector<Loosening> finish() {
        end_file();
        file_.clear();
        ended_ = true;
        return std::exchange(out_, {});
    }

    [[nodiscard]] const std::vector<FloorMove>& floors() const { return moves_; }

private:
    struct Marker {
        std::string_view needle;
        std::string_view what;
        bool tests = false; // means that only in a test file: `find({}).skip(20)` is a page
    };

    struct Floor {
        double value = 0;
        std::string text;
    };

    using Floors = std::map<std::string, std::multimap<std::uint64_t, Floor>>; // by key and line

    struct Off { // a line that turns a check off
        std::string directive{};
        std::string on{};     // of a decorator: the test below it, or else its place
        std::string within{}; // of any other line: the test that starts above it in the same block
        Loosening row{};
    };

    struct Gone { // a line the file lost
        std::uint64_t line = 0;
        std::string text;
        Expectation expects{}; // of an assertion
        bool back = false;     // that a new one stands for
    };

    struct Check { // an assertion being read; it may stand on several lines
        char kind = ' ';
        std::uint64_t line = 0;
        std::uint64_t more = 0; // lines after the first
        std::string first{};
        std::string text{};
    };

    struct Conflict {
        std::uint64_t line = 0;
        std::vector<Gone> first{}; // the assertions of its first side
        bool in_second = false;
        bool second_checks = false;
    };

    void line(const DiffLine& dl) {
        if (dl.file != file_) {
            end_file();
            file_ = std::string(dl.file);
            in_snapshot_ = snapshot_file(file_);
            in_tests_ = !in_snapshot_ && test_file(file_);
            hash_ = hash_comments(file_);
            has_floors_ =
                !in_tests_ && !in_snapshot_ && !file_.ends_with(".md") && !file_.ends_with(".rst");
        }
        const auto text = trimmed(dl.text);
        if (in_snapshot_) {
            const auto value = snapped(text);
            if (dl.kind == '+') {
                snapped_.emplace(value);
            } else if (!value.empty()) {
                unsnapped_.push_back({.line = dl.line, .text = std::string(value)});
            }
            return;
        }
        const bool checks =
            in_tests_ && !text.empty() && !comment_at(text, 0, hash_) && asserts(dl.file, text);
        if (checks || !goes_on(dl, text)) {
            end_check();
        }
        if (dl.kind == '-' && in_conflict(dl, text, checks)) {
            return;
        }
        const bool gone = dl.kind == '-';
        // Lines that replace each other share the place where their block starts.
        if (gone || last_kind_ != '+' || dl.line != last_line_ + 1) {
            place_ = dl.line;
            within_.clear();
        }
        const auto test = names(dl, text);
        // A test ends where a line stands no deeper than its first one (a suite, the next
        // function), but for the bracket that closes it.
        const auto depth = std::min(dl.text.size(), dl.text.find_first_not_of(" \t"));
        if (!test.empty()) {
            within_ = test;
            within_depth_ = depth;
        } else if (!text.empty() && depth <= within_depth_ &&
                   !std::string_view("{})]").contains(text.front())) {
            within_.clear();
        }
        stands_on(dl.kind, text, test);
        last_kind_ = dl.kind;
        last_line_ = dl.line;
        for (auto& [key, value] : has_floors_ ? coverage_floors(file_, dl.text)
                                              : std::vector<std::pair<std::string, double>>{}) {
            (gone ? floors_ : floors_come_)[key].emplace(
                dl.line, Floor{.value = value, .text = std::string(text)});
        }
        if (auto off = off_by(dl.text)) {
            const bool decorator = decorates(text);
            auto& all = gone ? off_ : off_come_;
            all.push_back({.directive = std::move(off->second),
                           .on = decorator ? std::format("line {}", place_) : std::string{},
                           .within = decorator ? std::string{} : within_,
                           .row = {.file = file_,
                                   .line = dl.line,
                                   .what = std::string(off->first),
                                   .text = std::string(text)}});
            if (decorator) {
                decorators_.push_back(all.size() - 1);
                decorators_place_ = place_;
            }
        }
        if (checks) {
            check_ = {.kind = dl.kind,
                      .line = dl.line,
                      .first = std::string(text),
                      .text = std::string(text)};
        }
    }

    // Is this line part of the assertion that the lines right above it began?
    bool goes_on(const DiffLine& dl, std::string_view text) {
        constexpr std::size_t kLongest = 4096;
        if (check_.kind != dl.kind || check_.text.size() > kLongest ||
            dl.line != check_.line + (dl.kind == '+' ? check_.more + 1 : 0) ||
            closed(check_.text, hash_)) {
            return false;
        }
        ++check_.more;
        check_.text.append("\n").append(text);
        return true;
    }

    void end_check() {
        if (check_.kind == '-') {
            gone_.push_back({.line = check_.line,
                             .text = std::move(check_.first),
                             .expects = expectation(check_.text, hash_)});
        } else if (check_.kind == '+') {
            come_.push_back(expectation(check_.text, hash_));
        }
        check_ = {};
    }

    static bool decorates(std::string_view text) {
        return text.starts_with('@') || text.starts_with("#[");
    }

    // `test` stands below the decorators read last, when it is in the diff right after them. Else
    // it stayed where it was, and they are known by that place.
    void stands_on(char kind, std::string_view text, std::string_view test) {
        const bool below = kind == last_kind_ && place_ == decorators_place_;
        if (below && test.empty() && decorates(text)) {
            return; // more of them
        }
        for (const auto at : decorators_) {
            if (below && !test.empty()) {
                (kind == '-' ? off_ : off_come_).at(at).on = test;
            }
        }
        decorators_.clear();
    }

    // A test by its name, wherever in the file it stands and whatever it checks. Returns it.
    std::string_view names(const DiffLine& dl, std::string_view text) {
        const bool announced = std::exchange(announced_, ' ') == dl.kind;
        if (const auto name =
                in_tests_ || announced ? test_name(dl.file, text, announced) : std::string_view{};
            !name.empty()) {
            if (dl.kind == '+') {
                if (const auto was = tests_gone_.find(name); was != tests_gone_.end()) {
                    tests_gone_.erase(was);
                } else {
                    tests_come_.emplace(name);
                }
            } else if (const auto back = tests_come_.find(name); back != tests_come_.end()) {
                tests_come_.erase(back);
            } else {
                tests_gone_.emplace(name, Gone{.line = dl.line, .text = std::string(text)});
            }
            return name;
        }
        // Rust's tests stand beside the code they test; more attributes may follow the first.
        if ((announced && text.find_first_of("@[#") == 0) ||
            ((in_tests_ || dl.file.ends_with(".rs")) && announces_test(text))) {
            announced_ = dl.kind;
        }
        return {};
    }

    // Between the markers of a conflict both sides stand; which one is kept loosens nothing. When
    // no line between them is, what the first side checked is gone, if the second did, too.
    bool in_conflict(const DiffLine& dl, std::string_view text, bool checks) {
        const bool inside = conflicts_ > 0;
        if (dl.text.starts_with("<<<<<<< ")) {
            if (++conflicts_ == 1) {
                conflict_ = {.line = dl.line};
            }
        } else if (inside && dl.text.starts_with(">>>>>>> ")) {
            if (--conflicts_ == 0 && conflict_.line == dl.line && conflict_.second_checks) {
                std::ranges::move(conflict_.first, std::back_inserter(gone_));
            }
        } else if (conflicts_ == 1 && dl.text == "=======") {
            conflict_.in_second = true;
        } else if (inside && checks) {
            conflict_.second_checks = conflict_.second_checks || conflict_.in_second;
            if (!conflict_.in_second) {
                conflict_.first.push_back(lost(dl, text));
            }
        }
        return inside || conflicts_ > 0;
    }

    [[nodiscard]] Gone lost(const DiffLine& dl, std::string_view text) const {
        return {.line = dl.line, .text = std::string(text), .expects = expectation(text, hash_)};
    }

    // What a marker in `text` does, and the directive it stands in.
    [[nodiscard]] std::optional<std::pair<std::string_view, std::string>>
    off_by(std::string_view text) const {
        static constexpr std::array<Marker, 28> kMarkers{{
            {.needle = "eslint-disable", .what = "lint rule disabled (eslint-disable)"},
            {.needle = "# noqa", .what = "lint rule disabled (# noqa)"},
            {.needle = "NOLINT", .what = "lint rule disabled (NOLINT)"},
            {.needle = "//nolint", .what = "lint rule disabled (//nolint)"},
            {.needle = "rubocop:disable", .what = "lint rule disabled (rubocop:disable)"},
            {.needle = "@ts-ignore", .what = "type check disabled (@ts-ignore)"},
            {.needle = "@ts-nocheck", .what = "type check disabled (@ts-nocheck)"},
            {.needle = "#[allow(", .what = "lint rule disabled (#[allow(…)])"},
            {.needle = "pylint: disable", .what = "lint rule disabled (pylint: disable)"},
            {.needle = "pylint:disable", .what = "lint rule disabled (pylint:disable)"},
            {.needle = "biome-ignore", .what = "lint rule disabled (biome-ignore)"},
            // Rust's tests stand beside the code they test.
            {.needle = "#[ignore]", .what = "test ignored (#[ignore])"},
            {.needle = "@pytest.mark.skip", .what = "test skipped (pytest skip)", .tests = true},
            {.needle = "pytest.skip(", .what = "test skipped (pytest.skip)", .tests = true},
            {.needle = "xfail", .what = "test marked xfail", .tests = true},
            {.needle = "unittest.skip", .what = "test skipped (unittest.skip)", .tests = true},
            {.needle = ".skip(", .what = "test skipped (.skip)", .tests = true},
            {.needle = "it.only(", .what = "tests narrowed (.only)", .tests = true},
            {.needle = "describe.only(", .what = "tests narrowed (.only)", .tests = true},
            {.needle = "test.only(", .what = "tests narrowed (.only)", .tests = true},
            {.needle = "xit(", .what = "test skipped (xit)", .tests = true},
            {.needle = "xdescribe(", .what = "tests skipped (xdescribe)", .tests = true},
            {.needle = "t.Skip(", .what = "test skipped (t.Skip)", .tests = true},
            {.needle = "t.SkipNow(", .what = "test skipped (t.SkipNow)", .tests = true},
            {.needle = "GTEST_SKIP(", .what = "test skipped (GTEST_SKIP)", .tests = true},
            {.needle = "SKIP(", .what = "test skipped (SKIP)", .tests = true},
            {.needle = "@Disabled", .what = "test disabled (@Disabled)", .tests = true},
            {.needle = "@Ignore", .what = "test disabled (@Ignore)", .tests = true},
        }};
        for (const auto& mk : kMarkers) {
            if ((in_tests_ || !mk.tests) && contains_marker(text, mk.needle)) {
                return std::pair{mk.what, directive(text.substr(text.find(mk.needle)))};
            }
        }
        return std::nullopt;
    }

    // In a file that is gone, git counts from 0; a row with no line is no test's
    // (agent::bent_tests).
    static std::uint64_t line_of(std::uint64_t gone) { return std::max<std::uint64_t>(gone, 1); }

    // `existing test test_fee removed or renamed`: which of the two, the diff does not say.
    void tell_gone_tests() {
        constexpr std::size_t kNamed = 3;
        constexpr std::size_t kLongest = 80;
        std::vector<std::pair<std::string_view, const Gone*>> gone;
        for (const auto& [name, test] : tests_gone_) {
            gone.emplace_back(name, &test);
        }
        std::ranges::sort(gone, {}, [](const auto& g) { return g.second->line; });
        std::string named;
        for (const auto& [name, test] : gone | std::views::take(kNamed)) {
            auto end = std::min(name.size(), kLongest);
            while (end < name.size() && end > 0 &&
                   (static_cast<unsigned char>(name[end]) & 0xC0U) == 0x80U) {
                --end; // between characters
            }
            named += std::format("{}{}{}",
                                 named.empty() ? "" : ", ",
                                 name.substr(0, end),
                                 end < name.size() ? "…" : "");
        }
        if (gone.size() > kNamed) {
            named += std::format(" and {} more", gone.size() - kNamed);
        }
        add(line_of(gone.front().second->line),
            gone.size() == 1
                ? std::format("existing test {} removed or renamed", named)
                : std::format("{} existing tests removed or renamed: {}", gone.size(), named),
            gone.front().second->text);
    }

    // The same check moved, indented anew or reached another way is not lost. First comes the one
    // that calls the same, then one that shares a call, the one fewest share first: one literal is
    // a coincidence in a file with many checks. With two or more, a function was renamed.
    void tell_gone_checks() {
        std::map<std::string, std::vector<Gone*>> by; // taken from the back, the first line first
        for (auto& gone : gone_ | std::views::reverse) {
            const auto& was = gone.expects;
            by[was.asks].push_back(&gone);
            by[was.key_of_all()].push_back(&gone);
            for (const auto& call : was.calls) {
                by[was.key(call)].push_back(&gone);
            }
            if (was.calls.empty()) {
                by[was.key("")].push_back(&gone);
            }
        }
        const auto take = [&by](const std::string& key) {
            auto& found = by[key];
            while (!found.empty() && std::exchange(found.back()->back, true)) {
                found.pop_back();
            }
            return !found.empty();
        };
        std::erase_if(come_, [&take](const Expectation& now) { return take(now.key_of_all()); });
        for (const auto& now : come_) {
            std::vector<std::string> keys;
            for (const auto& call : now.calls) {
                keys.push_back(now.key(call));
            }
            std::ranges::sort(keys, {}, [&by](const auto& key) { return by[key].size(); });
            keys.push_back(now.literals > 1 || now.calls.empty() ? now.asks : now.key(""));
            (void)std::ranges::any_of(keys, take);
        }
        for (const auto& gone : gone_) {
            if (!gone.back) {
                add(line_of(gone.line), "existing assertion changed or removed", gone.text);
            }
        }
    }

    // One row for the file: which of its lines matter, only reading it tells.
    void tell_snapshot() {
        const auto lost = std::ranges::find_if(
            unsnapped_, [this](const Gone& was) { return snapped_.extract(was.text).empty(); });
        if (lost != unsnapped_.end()) {
            add(line_of(lost->line), "existing snapshot changed or removed", lost->text);
        }
        snapped_.clear();
        unsnapped_.clear();
    }

    // A file may hold several floors under one key: each is held against the one nearest to where
    // it stood.
    void tell_floors() {
        for (const auto& [key, gone] : floors_) {
            auto& come = floors_come_[key];
            for (const auto& [line, was] : gone) {
                if (come.empty()) {
                    moves_.push_back(
                        {.file = file_, .key = key, .line = line_of(line), .was = was.value});
                    add(line_of(line),
                        std::format("coverage floor removed ({} {})", key, was.value),
                        was.text);
                    continue;
                }
                auto at = come.lower_bound(line); // or the one before, when that is nearer
                if (at == come.end() ||
                    (at != come.begin() && line - std::prev(at)->first < at->first - line)) {
                    --at;
                }
                const auto& now = at->second;
                if (now.value != was.value) {
                    moves_.push_back({.file = file_,
                                      .key = key,
                                      .line = at->first,
                                      .was = was.value,
                                      .now = now.value});
                }
                if (now.value < was.value) {
                    add(at->first,
                        std::format(
                            "coverage floor lowered ({} {} → {})", key, was.value, now.value),
                        now.text);
                }
                come.erase(at);
            }
        }
        for (const auto& [key, come] : floors_come_) { // what no old one stood for
            for (const auto& [line, now] : come) {
                moves_.push_back({.file = file_, .key = key, .line = line, .now = now.value});
            }
        }
    }

    // Off before, wherever in the file, is not turned off again.
    void tell_off() {
        std::multiset<std::pair<std::string, std::string>> before;
        for (auto& off : off_) {
            before.emplace(std::move(off.directive), std::move(off.on));
        }
        for (auto& off : off_come_) {
            if (!before.extract({off.directive, off.on}).empty()) {
                continue;
            }
            // `pytest.skip('no symlinks here')` in a test the file did not have takes nothing away.
            // (`.only` in one takes every other test away. In a file that is new as a whole nothing
            // tells which test is: an untracked one of the user's reads like that, too.)
            if (!added_ && off.row.what.starts_with("test ") &&
                tests_come_.contains(off.within.empty() ? off.on : off.within)) {
                off.row.what += kInNewTest;
            }
            out_.push_back(std::move(off.row));
        }
    }

    // Only now: what the file gained may stand before what it lost, or far behind it.
    void end_file() {
        end_check();
        tell_snapshot();
        tell_off();
        tell_floors();
        if (!tests_gone_.empty() && !added_) {
            tell_gone_tests();
        }
        if (!added_) {
            tell_gone_checks();
        }
        gone_.clear();
        come_.clear();
        tests_gone_.clear();
        tests_come_.clear();
        announced_ = ' ';
        floors_.clear();
        floors_come_.clear();
        off_.clear();
        off_come_.clear();
        decorators_.clear();
        within_.clear();
        last_kind_ = ' ';
        conflicts_ = 0;
        added_ = false;
    }

    void add(std::uint64_t line, std::string what, std::string_view text) {
        out_.push_back(Loosening{
            .file = file_, .line = line, .what = std::move(what), .text = std::string(text)});
    }

    std::vector<Loosening> out_;
    std::vector<FloorMove> moves_;
    bool ended_ = false; // finish() was called: the next piece starts a new diff
    std::string file_;   // the file being read, and what it had so far
    bool added_ = false;
    bool in_tests_ = false;    // it is a test file
    bool in_snapshot_ = false; // it is a snapshot, and these are its lines
    std::multiset<std::string> snapped_{};
    std::vector<Gone> unsnapped_{};
    bool hash_ = false; // its comments start with `#`
    Check check_{};
    Conflict conflict_{};
    int conflicts_ = 0;       // removed `<<<<<<<` not closed yet
    bool has_floors_ = false; // a number there can be a coverage floor
    Floors floors_;           // coverage floors it lost
    Floors floors_come_;
    std::vector<Off> off_; // what turned a check off and is gone
    std::vector<Off> off_come_;
    std::vector<std::size_t> decorators_; // of the last lines, in off_ or off_come_
    std::uint64_t decorators_place_ = 0;
    std::uint64_t place_ = 0; // where the block of changed lines being read starts
    std::uint64_t last_line_ = 0;
    std::string within_;           // the test that block is in, if it holds the test's first line
    std::size_t within_depth_ = 0; // how far that line is indented
    char last_kind_ = ' ';
    std::vector<Gone> gone_;                                   // assertions it lost
    std::vector<Expectation> come_;                            // the ones it gained
    std::multimap<std::string, Gone, std::less<>> tests_gone_; // tests it lost, by name
    std::multiset<std::string, std::less<>> tests_come_;
    char announced_ = ' '; // the kind of the line above, when that says a test follows
};

LooseningScanner::LooseningScanner() : impl_(std::make_unique<Impl>()) {
}

LooseningScanner::~LooseningScanner() = default;
LooseningScanner::LooseningScanner(LooseningScanner&&) noexcept = default;
LooseningScanner& LooseningScanner::operator=(LooseningScanner&&) noexcept = default;

void LooseningScanner::feed(std::string_view piece) {
    impl_->feed(piece);
}

std::vector<Loosening> LooseningScanner::finish() {
    return impl_->finish();
}

std::vector<FloorMove> LooseningScanner::floors() const {
    return impl_->floors();
}

std::vector<std::string> tests_added(std::string_view unified_diff) {
    std::vector<std::string> added;
    std::set<std::string, std::less<>> gone;
    char announced = ' '; // the kind of the line above, when it said that a test follows
    walk_diff(
        unified_diff,
        [&](const DiffLine& dl) {
            if (!test_file(dl.file)) {
                return;
            }
            const auto text = trimmed(dl.text);
            const bool below = std::exchange(announced, ' ') == dl.kind;
            if (const auto name = test_name(dl.file, text, below); !name.empty()) {
                if (dl.kind == '-') {
                    gone.emplace(name);
                } else {
                    added.emplace_back(name);
                }
            } else if (announces_test(text) || (below && text.find_first_of("@[#") == 0)) {
                announced = dl.kind;
            }
        },
        [](const FileHeader&) {});
    std::erase_if(added, [&gone](const std::string& name) { return gone.contains(name); });
    return added;
}

std::vector<Loosening> loosened(std::string_view unified_diff) {
    LooseningScanner scanner;
    scanner.feed(unified_diff);
    return scanner.finish();
}

} // namespace lol::guards
