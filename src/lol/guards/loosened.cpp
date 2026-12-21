#include "lol/guards/diff.hpp"
#include "lol/guards/guards.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <optional>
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

// The first coverage floor `text` sets, and its number: `fail_under = 80`, `"lines": 92.5`.
std::optional<std::pair<std::string, double>> coverage_floor(std::string_view text) {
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
    constexpr std::size_t kBetween = 12; // `": `, ` >= ` and the like, between key and number
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (!word_char(text[i]) || (i > 0 && word_char(text[i - 1]))) {
            continue;
        }
        const auto rest = text.substr(i);
        for (const auto key : kKeys) {
            if (!rest.starts_with(key) ||
                (rest.size() > key.size() && word_char(rest[key.size()]))) {
                continue;
            }
            const auto digits = rest.find_first_of("0123456789", key.size());
            if (digits == std::string_view::npos || digits > key.size() + kBetween) {
                continue;
            }
            double value = 0;
            (void)std::from_chars(
                rest.data() + digits, rest.data() + rest.size(), value, std::chars_format::fixed);
            return std::pair{std::string(key), value};
        }
    }
    return std::nullopt;
}

// A test file, by its path: `tests/test_rates.py`, `src/a.spec.ts`, `parser_test.go`.
bool test_file(std::string_view path) {
    for (const std::string_view mark : {"test", "spec"}) {
        for (auto at = path.find(mark); at != std::string_view::npos;
             at = path.find(mark, at + 1)) {
            if (at == 0 || !word_char(path[at - 1]) || path[at - 1] == '_') { // not "latest"
                return true;
            }
        }
    }
    return false;
}

// A line that checks something, in the common test libraries.
bool asserts(std::string_view line) {
    static constexpr std::array<std::string_view, 9> kMarks{"assert",
                                                            "Assert",
                                                            "expect(",
                                                            "EXPECT_",
                                                            "ASSERT_",
                                                            "CHECK(",
                                                            "REQUIRE(",
                                                            ".should",
                                                            "t.Error"};
    return std::ranges::any_of(kMarks,
                               [line](std::string_view m) { return contains_marker(line, m); });
}

// What an assertion asks, without how it gets there: its own words, types and constants, literals
// and comparisons. `assertEqual(store.count(), 2)` and `assertEqual(await store.count(), 2)` ask
// the same; `assertEqual(store.count(), 3)` does not.
std::string expectation(std::string_view line) {
    static constexpr std::array<std::string_view, 3> kWords{"assert", "expect", "should"};
    static constexpr std::array<std::string_view, 7> kValues{
        "true", "false", "null", "nil", "undefined", "is", "not"};
    const auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
    const auto matcher = [upper](std::string_view w) { // toBe, to_eq; not `total`
        return w.size() > 2 && w.starts_with("to") && (upper(w[2]) || w[2] == '_');
    };
    std::string out;
    const auto keep = [&out](std::string_view token) { out.append(token).push_back(' '); };
    for (std::size_t i = 0; i < line.size();) {
        const char c = line[i];
        const auto from = i++;
        if (c == '"' || c == '\'' || c == '`') {
            while (i < line.size() && line[i] != c) {
                i += line[i] == '\\' ? 2U : 1U;
            }
            i = std::min(i + 1, line.size());
            keep(line.substr(from, i - from));
        } else if (word_char(c)) {
            const bool number = c >= '0' && c <= '9';
            while (i < line.size() && (word_char(line[i]) || (number && line[i] == '.'))) {
                ++i;
            }
            const auto word = line.substr(from, i - from);
            if (number || upper(c) || matcher(word) || std::ranges::contains(kValues, word) ||
                std::ranges::any_of(kWords,
                                    [word](std::string_view w) { return word.starts_with(w); })) {
                keep(word);
            }
        } else if (i < line.size() && line[i] == '>' && (c == '=' || c == '-')) {
            ++i; // `=>`, `->`: no comparison
        } else if (c == '=' || c == '!' || c == '<' || c == '>') {
            keep(line.substr(from, 1));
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

} // namespace

class LooseningScanner::Impl {
public:
    void feed(std::string_view piece) {
        walk_diff(
            piece,
            [this](const DiffLine& l) { line(l); },
            [this](const FileHeader& f) { added_ = f.path == file_ ? added_ || f.added : added_; });
    }

    std::vector<Loosening> finish() {
        end_file();
        file_.clear();
        return std::exchange(out_, {});
    }

private:
    struct Marker {
        std::string_view needle;
        std::string_view what;
    };

    struct Assertion {
        std::uint64_t line = 0;
        std::string text;
    };

    void line(const DiffLine& dl) {
        if (dl.file != file_) {
            end_file();
            file_ = std::string(dl.file);
        }
        const auto text = trimmed(dl.text);
        const bool checks = test_file(dl.file) && asserts(text);
        if (dl.kind == '-') {
            if (auto c = coverage_floor(dl.text)) {
                floors_[c->first] = c->second;
            }
            if (checks) {
                lost(dl.line, text);
            }
            return;
        }
        if (checks) {
            gained(text);
        }
        added(dl, text);
    }

    // The same check moved, indented anew or reached another way, up or down the file, is not lost.
    void lost(std::uint64_t line, std::string_view text) {
        auto asks = expectation(text);
        if (const auto back = come_.find(asks); back != come_.end()) {
            come_.erase(back);
        } else {
            gone_.emplace(std::move(asks), Assertion{.line = line, .text = std::string(text)});
        }
    }

    void gained(std::string_view text) {
        auto asks = expectation(text);
        if (const auto was = gone_.find(asks); was != gone_.end()) {
            gone_.erase(was);
        } else {
            come_.insert(std::move(asks));
        }
    }

    void added(const DiffLine& dl, std::string_view text) {
        static constexpr std::array<Marker, 24> kMarkers{{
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
            {.needle = "@pytest.mark.skip", .what = "test skipped (pytest skip)"},
            {.needle = ".skip(", .what = "test skipped (.skip)"},
            {.needle = "it.only(", .what = "tests narrowed (.only)"},
            {.needle = "describe.only(", .what = "tests narrowed (.only)"},
            {.needle = "test.only(", .what = "tests narrowed (.only)"},
            {.needle = "xit(", .what = "test skipped (xit)"},
            {.needle = "xdescribe(", .what = "tests skipped (xdescribe)"},
            {.needle = "xfail", .what = "test marked xfail"},
            {.needle = "t.Skip(", .what = "test skipped (t.Skip)"},
            {.needle = "#[ignore]", .what = "test ignored (#[ignore])"},
            {.needle = "SKIP(", .what = "test skipped (SKIP)"},
            {.needle = "@Disabled", .what = "test disabled (@Disabled)"},
            {.needle = "pytest.skip(", .what = "test skipped (pytest.skip)"},
        }};
        for (const auto& mk : kMarkers) {
            if (contains_marker(dl.text, mk.needle)) {
                add(dl.line, std::string(mk.what), text);
                break;
            }
        }
        if (auto c = coverage_floor(dl.text)) {
            if (const auto it = floors_.find(c->first);
                it != floors_.end() && c->second < it->second) {
                add(dl.line,
                    std::format(
                        "coverage floor lowered ({} {} → {})", c->first, it->second, c->second),
                    text);
            }
        }
    }

    void end_file() {
        if (!gone_.empty() && !added_) {
            const auto& first = std::ranges::min_element(gone_, {}, [](const auto& g) {
                                    return g.second.line;
                                })->second;
            add(first.line,
                std::format("{} existing assertion{} changed or removed",
                            gone_.size(),
                            gone_.size() == 1 ? "" : "s"),
                first.text);
        }
        gone_.clear();
        come_.clear();
        floors_.clear();
        added_ = false;
    }

    void add(std::uint64_t line, std::string what, std::string_view text) {
        out_.push_back(Loosening{
            .file = file_, .line = line, .what = std::move(what), .text = std::string(text)});
    }

    std::vector<Loosening> out_;
    std::string file_; // the file being read, and what it had so far
    bool added_ = false;
    std::map<std::string, double> floors_;       // removed: key → old coverage floor
    std::multimap<std::string, Assertion> gone_; // assertions it lost, by what they ask
    std::multiset<std::string> come_;            // what the ones it gained ask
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

std::vector<Loosening> loosened(std::string_view unified_diff) {
    LooseningScanner scanner;
    scanner.feed(unified_diff);
    return scanner.finish();
}

} // namespace lol::guards
