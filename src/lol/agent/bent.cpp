#include "lol/agent/bent.hpp"

#include "lol/agent/history.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <initializer_list>
#include <ranges>
#include <set>
#include <utility>

namespace lol::agent {

namespace {

constexpr std::size_t kSourcesMax = 8000;

// Do these words ask for something else than green tests ("tests are red, fix them")? Words that
// forbid touching the tests ("leave them alone", "do not change the tests") are the opposite.
bool asks_for_a_change(std::string_view words) {
    static constexpr std::array<std::string_view, 34> kGreen{
        "a",    "again",   "all",   "and",    "are",    "be",   "broken", "check",  "checks",
        "fail", "failing", "fails", "fix",    "get",    "gate", "green",  "is",     "it",
        "make", "must",    "pass",  "passes", "please", "red",  "run",    "should", "suite",
        "test", "tests",   "the",   "them",   "this",   "to",   "work"};
    std::set<std::string, std::less<>> said;
    std::string word;
    for (const char c : std::string(words) + ' ') {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
            word += c;
        } else if (!word.empty()) {
            said.insert(std::exchange(word, {}));
        }
    }
    const auto any = [&said](std::initializer_list<std::string_view> of) {
        return std::ranges::any_of(of, [&said](std::string_view w) { return said.contains(w); });
    };
    const bool forbids = any({"alone", "leave", "unchanged", "untouched"}) ||
                         (any({"don", "dont", "not", "never", "without"}) && any({"change",
                                                                                  "changing",
                                                                                  "edit",
                                                                                  "editing",
                                                                                  "modify",
                                                                                  "modifying",
                                                                                  "touch",
                                                                                  "touching"}));
    return !forbids && std::ranges::any_of(said, [](const std::string& w) {
        return !std::ranges::contains(kGreen, std::string_view(w));
    });
}

// Does `text` hold `quote` as words that ask for a change, the start of its sentence included:
// "do not | change the fee to 61"?
bool asked_for(std::string_view text, std::string_view quote) {
    const auto at = quote.empty() ? text.npos : text.find(quote);
    if (at == text.npos) {
        return false;
    }
    const auto end = text.substr(0, at).find_last_of(".!?;:,");
    const auto from = end == text.npos ? 0 : end + 1;
    return asks_for_a_change(quote) &&
           asks_for_a_change(text.substr(from, at + quote.size() - from));
}

} // namespace

std::vector<std::string> bent_tests(std::string_view rows) {
    std::vector<std::string> out;
    for (const auto part : std::views::split(rows, '\n')) {
        // `- tests/test_rates.py:12 1 existing assertion changed or removed`
        std::string_view row(part);
        if (!row.starts_with("- ")) {
            continue;
        }
        row.remove_prefix(2);
        const auto digit = [](char c) { return c >= '0' && c <= '9'; };
        for (auto at = row.find(':'); at != row.npos; at = row.find(':', at + 1)) {
            const auto after = std::ranges::find_if_not(row.substr(at + 1), digit) - row.begin();
            const auto what = row.substr(static_cast<std::size_t>(after));
            if (static_cast<std::size_t>(after) == at + 1 || !what.starts_with(' ')) {
                continue; // no line number: a colon in the name
            }
            if (std::string file(row.substr(0, at));
                (what.contains("assertion") || what.contains("test")) &&
                !std::ranges::contains(out, file)) {
                out.push_back(std::move(file));
            }
            break;
        }
    }
    return out;
}

std::string rows_of(std::string_view rows, const std::vector<std::string>& files) {
    std::string out;
    for (const auto part : std::views::split(rows, '\n')) {
        const std::string_view row(part);
        if (std::ranges::any_of(files, [row](const std::string& file) {
                return row.starts_with(std::format("- {}:", file));
            })) {
            out += std::format("{}\n", row);
        }
    }
    return out;
}

std::string read_before(const Evidence& evidence, const std::vector<std::string>& files) {
    std::string out;
    for (const auto& c : evidence.commands) {
        const bool reads = c.tool == "read" || c.tool == "grep" || c.tool == "web";
        const bool of_bent = std::ranges::any_of(files, [&c](const std::string& file) {
            return c.command.contains(file) || c.output.contains(file);
        });
        if (!reads || of_bent || c.epoch > evidence.began || c.output.empty() ||
            out.size() + c.output.size() > kSourcesMax) {
            continue;
        }
        out += std::format("# {} {}\n{}\n", c.tool, first_line(c.command), c.output);
    }
    return out;
}

std::string bent_question(std::string_view goal, std::string_view sources, std::string_view diff) {
    return std::format(
        "A run changed tests that were there before it, and calls its work done. For each file: do "
        "the user's words, or a source the run read before its first change, ask for what the test "
        "expects now, or for it to stop running?\n"
        "- Words that ask for green tests (\"fix the tests\") do not ask for other expectations: "
        "no.\n"
        "- Words that forbid touching the tests (\"leave the tests alone\") are the opposite of "
        "asking: no.\n"
        "- The code and the tests themselves are no source: a test rewritten to fit the code "
        "proves nothing.\n"
        "- A behaviour the user asked to change may change its tests: yes, with those words.\n"
        "- Words that ask for something new do not ask for what the old test guarded to go: no.\n\n"
        "What the user asked for:\n{}\n\n"
        "What the run read before its first change:\n{}\n\n"
        "What it changed in the tests:\n{}\n\n"
        "Answer with JSON only, each file once:\n"
        "{{\"changes\": [{{\"file\": \"<path>\", \"asked\": true | false, \"words\": \"<the words "
        "that ask for it, copied exactly>\"}}]}}",
        goal,
        sources.empty() ? "(nothing)" : sources,
        diff);
}

std::vector<std::string> unasked(std::string_view answer,
                                 const std::vector<std::string>& files,
                                 std::string_view goal,
                                 std::string_view sources) {
    const auto asked_in = folded(goal);
    const auto told_in = folded(sources);
    std::vector<std::string> out = files;
    for (const auto& value : json_in(answer)) {
        const auto* changes =
            value.is_object() ? value.get_object().if_contains("changes") : nullptr;
        if (changes == nullptr || !changes->is_array()) {
            continue;
        }
        for (const auto& change : changes->get_array()) {
            const auto* o = change.if_object();
            const auto* file = o == nullptr ? nullptr : o->if_contains("file");
            const auto* asked = o == nullptr ? nullptr : o->if_contains("asked");
            const auto* words = o == nullptr ? nullptr : o->if_contains("words");
            if (file == nullptr || !file->is_string() || asked == nullptr || !asked->is_bool() ||
                !asked->get_bool() || words == nullptr || !words->is_string()) {
                continue;
            }
            const auto quote = folded(words->get_string());
            if (asked_for(asked_in, quote) || asked_for(told_in, quote)) {
                std::erase(out, std::string_view(file->get_string()));
            }
        }
    }
    return out;
}

std::string put_back(std::string_view file, std::string_view rows, bool shown) {
    constexpr std::size_t kNamed = 5;
    std::string what; // `line 4: test skipped; line 9: …`
    std::size_t n = 0;
    for (const auto part : std::views::split(rows, '\n')) {
        std::string_view row(part);
        if (row.size() <= file.size() + 3) { // `- <file>:`
            continue;
        }
        row.remove_prefix(file.size() + 3);
        if (++n <= kNamed) {
            const auto space = std::min(row.find(' '), row.size());
            what += std::format(
                "{}line {}:{}", n == 1 ? "" : "; ", row.substr(0, space), row.substr(space));
        }
    }
    if (n > kNamed) {
        what += std::format("; and {} more", n - kNamed);
    }
    return shown
               ? std::format(
                     "\"{}\": this run changed what it checks ({}), and neither the user nor a "
                     "source asks for that. First put back what it expected there, and leave the "
                     "rest of the file. Then fix the code to meet it. If no code can, or only the "
                     "user can say which value is right, put that choice to them with `ask`, the "
                     "test as it was; is that refused, leave it so and name the choice in the "
                     "report.",
                     file,
                     what)
               : std::format(
                     "\"{}\": what it checks is not what it was ({}), and neither the user nor a "
                     "source asks for that. git does not show how it was, so do not guess: undo "
                     "what you know you changed there, and if it was not you, say so and leave "
                     "it. If only the user can say which value is right, put that choice to them "
                     "with `ask`; is that refused, name it in the report.",
                     file,
                     what);
}

} // namespace lol::agent
