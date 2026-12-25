#include "lol/agent/claims.hpp"

#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <iterator>
#include <utility>

namespace lol::agent {

namespace {

// The `Ran:` entries of a report: `<command> → <result>`, one per line or `;`-separated.
std::vector<std::pair<std::string, std::string>> ran_claims(std::string_view report) {
    std::vector<std::pair<std::string, std::string>> out;
    bool in_ran = false;
    for (auto rest = report; !rest.empty();) {
        auto line = trim_chars(next_piece(rest, '\n'), " \t\r");
        if (line.starts_with("Ran:")) {
            in_ran = true;
            line.remove_prefix(4);
        } else if (in_ran) {
            // The report's next field: `Assumed:`, `Not done:`, `Collisions:`.
            const auto colon = line.find(':');
            const bool field = colon != std::string_view::npos && colon > 0 && colon < 12 &&
                               std::isupper(static_cast<unsigned char>(line.front())) != 0;
            if (line.empty() || line.starts_with("```") || field) {
                in_ran = false;
                continue;
            }
        } else {
            continue;
        }
        for (auto items = line; !items.empty();) {
            auto item = next_piece(items, ';');
            auto arrow = item.find("→");
            auto width = std::string_view{"→"}.size();
            if (arrow == std::string_view::npos) {
                arrow = item.find("->");
                width = 2;
            }
            if (arrow == std::string_view::npos) {
                continue;
            }
            auto cmd = trim_chars(item.substr(0, arrow), " \t`-*");
            std::string result;
            for (const char c : item.substr(arrow + width)) {
                result += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            if (!cmd.empty()) {
                out.emplace_back(std::string(cmd), std::move(result));
            }
        }
    }
    return out;
}

// Does a `Ran:` result say the command passed? Failures that are counted as none say so (`0
// failed`, `0 tests failed out of 42`, `Errors: 0`); any other mention of a failure or an error
// does not.
bool claims_pass(std::string_view result) {
    bool zero_failures = false;
    for (auto rest = result; !rest.empty();) {
        const auto clause = rest.substr(0, rest.find_first_of(",;.()"));
        rest.remove_prefix(std::min(clause.size() + 1, rest.size()));
        std::vector<std::string> words;
        bool inside = false;
        for (const char c : clause) {
            const bool letter = std::isalnum(static_cast<unsigned char>(c)) != 0;
            if (letter && !inside) {
                words.emplace_back();
            }
            if (letter) {
                words.back() += c;
            }
            inside = letter;
        }
        for (std::size_t i = 0; i < words.size(); ++i) {
            if (!words[i].contains("fail") && !words[i].contains("error")) {
                continue;
            }
            auto count = i;
            while (count > 0 && (count == i || words[count].starts_with("test") ||
                                 words[count].starts_with("case"))) {
                --count;
            }
            if (words[count] != "0" && words[count] != "no" &&
                (i + 1 == words.size() || words[i + 1] != "0")) {
                return false;
            }
            zero_failures = true;
        }
    }
    return zero_failures || std::ranges::any_of(
                                std::array<std::string_view, 6>{
                                    "pass", "ok", "exit 0", "exit=0", "green", "succeed"},
                                [&](std::string_view w) { return result.contains(w); });
}

// The words of a plain command (no quotes, see ran_exactly), without the wrappers that do not
// change what it runs (`heavy`, `time`, `nice`, `env`). An assignment stays: it can
// (`PYTEST_ADDOPTS=--collect-only pytest` runs no test).
std::vector<std::string_view> command_words(std::string_view command) {
    std::vector<std::string_view> words;
    for (auto rest = command; !rest.empty();) {
        if (auto word = next_piece(rest, ' '); !word.empty()) {
            words.push_back(word);
        }
    }
    for (auto at = words.begin(); at != words.end();) {
        if (*at == "heavy" || *at == "time" || *at == "nice" || *at == "env" || *at == "command" ||
            *at == "exec") {
            at = words.erase(at);
        } else if (at->contains('=') && !at->starts_with('-')) {
            ++at;
        } else {
            break;
        }
    }
    return words;
}

// Is a bash call's recorded line, and so its exit, the claimed command's own? The shell is not
// parsed: only a plain line counts, the claimed command word for word, optionally after `cd <dir>
// &&` steps and wrappers (heavy, env), optionally ending in `2>&1`. A quote, `#`, `;`, `|`, `<`,
// `>`, a lone `&`, `$` or a backtick anywhere makes it no evidence: the worker can run the
// command plainly.
bool ran_exactly(std::string_view recorded, std::string_view claimed) {
    const auto want = command_words(claimed);
    auto line = trim_chars(recorded, " \t");
    if (constexpr std::string_view kMerged = " 2>&1"; line.ends_with(kMerged)) {
        line = trim_chars(line.substr(0, line.size() - kMerged.size()), " \t");
    }
    if (want.empty() || line.find_first_of("'\"`#;|<>$\\\n\r") != std::string_view::npos) {
        return false;
    }
    std::vector<std::string_view> steps;
    for (auto rest = line;;) {
        const auto at = rest.find('&');
        if (at == std::string_view::npos) {
            steps.push_back(rest);
            break;
        }
        if (rest.substr(at, 2) != "&&") {
            return false; // a background `&`: its exit is not waited for
        }
        steps.push_back(rest.substr(0, at));
        rest.remove_prefix(at + 2);
    }
    for (std::size_t i = 0; i + 1 < steps.size(); ++i) {
        const auto words = command_words(steps[i]);
        if (words.size() != 2 || words[0] != "cd") {
            return false; // only `cd <dir>` may come first
        }
    }
    return std::ranges::equal(command_words(steps.back()), want);
}

bool digit(char c) {
    return c >= '0' && c <= '9';
}

bool alnum(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0;
}

// `half`, `seven`: what a report writes for a figure, with its value (half has none of its own).
constexpr auto kNumberWords = std::to_array<std::string_view>({"half",
                                                               "one",
                                                               "two",
                                                               "three",
                                                               "four",
                                                               "five",
                                                               "six",
                                                               "seven",
                                                               "eight",
                                                               "nine",
                                                               "ten",
                                                               "eleven",
                                                               "twelve"});

// Words of a claim, folded: the figures and file names, which a correction may change, and the
// rest, which it may not. `7 of 12 runs` says no more than `half`: such joints do not count.
struct Claim {
    std::vector<std::string> figures{};
    std::vector<std::string> files{};
    std::vector<std::string> words{};
};

// `14`, `41%`, `$0.05`, `5/12`, `12ms`, `#31`, or a commit.
bool is_figure(std::string_view word) {
    const auto hex = [](char c) { return digit(c) || (c >= 'a' && c <= 'f'); };
    if (std::ranges::contains(kNumberWords, word) ||
        (word.size() >= 7 && word.size() <= 40 && std::ranges::all_of(word, hex) &&
         std::ranges::any_of(word, digit))) {
        return true;
    }
    const auto unit = std::ranges::find_if(
        word, [](char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; });
    return digit(word.front()) && word.end() - unit <= 3 && std::all_of(unit, word.end(), alnum);
}

Claim claim_of(std::string_view text) {
    constexpr auto kJoints = std::to_array<std::string_view>(
        {"a", "about", "an", "in", "of", "out", "runs", "the", "times"});
    Claim out;
    const auto all = folded(text);
    for (std::string_view rest = all; !rest.empty();) {
        auto word = next_piece(rest, ' ');
        while (!word.empty() && !alnum(word.front()) && word.front() != '/' &&
               word.front() != '.') {
            word.remove_prefix(1);
        }
        while (!word.empty() && !alnum(word.back()) && word.back() != '%') {
            word.remove_suffix(1);
        }
        if (word.empty() || std::ranges::contains(kJoints, word)) {
            continue;
        }
        auto& kind = is_figure(word)                                                  ? out.figures
                     : word.find_first_of("./") != word.npos && !word.contains("://") ? out.files
                                                                                      : out.words;
        kind.emplace_back(word);
    }
    return out;
}

std::optional<double> value_of(std::string_view figure) {
    if (const auto at = std::ranges::find(kNumberWords, figure); at != kNumberWords.end()) {
        return at == kNumberWords.begin() ? std::nullopt
                                          : std::optional<double>(at - kNumberWords.begin());
    }
    std::string digits(figure);
    std::erase(digits, ','); // `1,250`
    double value = 0;
    const auto read = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    return read.ec == std::errc{} ? std::optional(value) : std::nullopt;
}

// Where `words` stand in `text` as they are, from `from` on, and in no longer word or number.
std::size_t stands_at(std::string_view text, std::string_view words, std::size_t from = 0) {
    for (auto at = text.find(words, from); at != text.npos; at = text.find(words, at + 1)) {
        const auto end = at + words.size();
        const auto goes_on = [](char edge, char next, char past) {
            return (alnum(edge) && alnum(next)) ||
                   (digit(edge) && (next == '.' || next == ',') && digit(past));
        };
        const auto char_at = [text](std::size_t i) { return i < text.size() ? text[i] : ' '; };
        const bool before =
            at > 0 && goes_on(words.front(), text[at - 1], at > 1 ? text[at - 2] : ' ');
        if (!before && !goes_on(words.back(), char_at(end), char_at(end + 1))) {
            return at;
        }
    }
    return text.npos;
}

// Does `text` hold the figure, `5/12` also as a 5 and a 12, `seven` also as a 7?
bool shows(std::string_view text, std::string_view figure) {
    if (stands_at(text, figure) != text.npos) {
        return true;
    }
    if (!digit(figure.front())) {
        const auto value = value_of(figure);
        return value && stands_at(text, std::format("{:.0f}", *value)) != text.npos;
    }
    if (!figure.contains('/')) {
        return false;
    }
    while (!figure.empty()) {
        if (const auto part = next_piece(figure, '/');
            part.empty() || stands_at(text, part) == text.npos) {
            return false;
        }
    }
    return true;
}

// In the order they stand: those of `of` that `in` lacks.
std::vector<std::string_view> without(const std::vector<std::string>& of,
                                      const std::vector<std::string>& in) {
    std::vector<std::string_view> out;
    std::ranges::copy_if(of, std::back_inserter(out), [&](const auto& one) {
        return !std::ranges::contains(in, one);
    });
    return out;
}

// The words of both are the same; `half failed` is also `7 failed and 5 passed`.
bool same_words(const Claim& wrong, const Claim& right) {
    auto words = right.words;
    if (std::ranges::any_of(wrong.words,
                            [](const auto& word) { return word.starts_with("fail"); }) &&
        !std::ranges::contains(wrong.words, "passed")) {
        std::erase_if(words, [](const auto& word) { return word == "and" || word == "passed"; });
    }
    return words == wrong.words;
}

// Fewer that pass, or none where there were some and the other way round: that is another result.
bool takes_back(const Claim& wrong, const Claim& right) {
    const auto none = [](std::string_view figure) { return value_of(figure) == 0.0; };
    if (std::ranges::any_of(without(wrong.figures, right.figures), none) ||
        std::ranges::any_of(without(right.figures, wrong.figures), none)) {
        return true;
    }
    if (std::ranges::none_of(wrong.words, [](std::string_view word) {
            return word.starts_with("pass") || word == "ok" || word == "green" ||
                   word.starts_with("succe");
        })) {
        return false;
    }
    return !std::ranges::equal(
        wrong.figures, right.figures, [](std::string_view was, std::string_view is) {
            return is == was || (value_of(is) && value_of(was) && *value_of(is) > *value_of(was));
        });
}

// lol's own words on the change: its size, its files, the tests it adds. Not the code it quotes.
std::string rows_on_the_change(const Evidence& evidence) {
    std::string out = std::format("{}\n{}\n", evidence.size, evidence.diff_stat);
    for (std::string_view rest = evidence.change; !rest.empty();) {
        if (const auto line = next_piece(rest, '\n'); !line.starts_with("  | ")) {
            out.append(line) += '\n';
        }
    }
    return folded(out);
}

const CommandRecord* call_of(const Evidence& evidence, std::uint64_t seq) {
    if (const auto at = std::ranges::find(evidence.commands, seq, &CommandRecord::seq);
        seq != 0 && at != evidence.commands.end()) {
        return &*at;
    }
    const auto at = std::ranges::find(
        evidence.proofs, seq, [](const ProofRecord& proof) { return proof.call.seq; });
    return seq != 0 && at != evidence.proofs.end() ? &at->call : nullptr;
}

bool vouched(const Correction& correction, const Evidence& evidence, std::string_view rows) {
    const auto wrong = claim_of(correction.wrong);
    const auto right = claim_of(correction.right);
    const auto* call = call_of(evidence, correction.call);
    const auto at = stands_at(evidence.final_text, correction.wrong);
    if (at == std::string::npos || !same_words(wrong, right) || takes_back(wrong, right) ||
        (call != nullptr && call->exit_code != 0)) {
        return false;
    }
    // A bare `12` may stand there twice, for two things.
    if (wrong.words.empty() &&
        stands_at(evidence.final_text, correction.wrong, at + 1) != std::string::npos) {
        return false;
    }
    const auto printed =
        call == nullptr ? std::string{} : folded(call->command + "\n" + call->output);
    const auto files = without(right.files, wrong.files);
    const auto was = without(wrong.files, right.files);
    return std::ranges::all_of(
               without(right.figures, wrong.figures),
               [&](auto figure) { return shows(printed, figure) || shows(rows, figure); }) &&
           files.size() == was.size() &&
           std::ranges::all_of(files,
                               [&](auto file) { return stands_at(rows, file) != rows.npos; }) &&
           std::ranges::none_of(was, [&](auto file) { return stands_at(rows, file) != rows.npos; });
}

} // namespace

std::string_view status_line(std::string_view report) {
    while (!report.empty()) {
        if (auto line = trim_chars(next_piece(report, '\n'), " \t\r");
            line.starts_with("Status:")) {
            return line;
        }
    }
    return {};
}

std::string_view outcome(std::string_view report) {
    auto line = status_line(report);
    line.remove_prefix(std::min(line.size(), std::string_view{"Status:"}.size()));
    line = trim_chars(line, " \t*`");
    return line.substr(0, line.find_first_not_of("abcdefghijklmnopqrstuvwxyz"));
}

std::vector<std::string> unbacked_claims(std::string_view report,
                                         std::string_view agent,
                                         std::span<const CommandRecord> records) {
    std::vector<std::string> unbacked;
    for (const auto& [cmd, result] : ran_claims(report)) {
        if (!claims_pass(result)) {
            continue;
        }
        // Its last run decides: a pass before a failure backs nothing.
        const auto last = std::ranges::find_last_if(records, [&](const CommandRecord& r) {
            return r.agent == agent && r.tool == "bash" && ran_exactly(r.command, cmd);
        });
        if (last.empty() || last.front().exit_code != 0) {
            unbacked.push_back(std::format("`{}`", cmd));
        }
    }
    return unbacked;
}

Verdict checked_corrections(Verdict verdict, const Evidence& evidence) {
    if (verdict.corrections.empty()) {
        return verdict;
    }
    const auto rows = rows_on_the_change(evidence);
    std::erase_if(verdict.corrections, [&](const Correction& one) {
        if (one.call == 0 && folded(one.right).contains(folded(one.wrong))) {
            return true; // a changed file it leaves out: nothing it says is wrong
        }
        if (evidence.changed() && vouched(one, evidence, rows)) {
            return false;
        }
        verdict.gaps.push_back(std::format(
            "the report: it says \"{}\", and {}{}. Put right what it tells of, or the report",
            one.wrong,
            one.call != 0 ? std::format("#{} shows ", one.call) : "the evidence shows ",
            one.right.empty() ? "nothing of it" : std::format("\"{}\"", one.right)));
        verdict.met = false;
        return true;
    });
    return verdict;
}

std::string corrected(std::string text, std::span<const Correction> corrections) {
    for (const auto& [wrong, right, call] : corrections) {
        for (auto at = stands_at(text, wrong); at != std::string::npos;
             at = stands_at(text, wrong, at + right.size())) {
            text.replace(at, wrong.size(), right);
        }
    }
    return text;
}

std::optional<ReportMail> report_mail(std::string_view text) {
    const bool finished = text.starts_with("finished (");
    const auto head = next_piece(text, '\n');
    if ((!finished && !head.starts_with("stopped early (")) || !text.starts_with("agent ")) {
        return std::nullopt;
    }
    constexpr std::string_view kDot = " · ";
    const auto line = next_piece(text, '\n'); // `agent <name> · <n> tok · <time>`
    const auto dot = line.find(kDot);
    ReportMail out{.finished = finished,
                   .cost = dot == std::string_view::npos ? std::string_view{}
                                                         : line.substr(dot + kDot.size()),
                   .gist = {}};
    while (out.gist.empty() && !text.empty()) {
        const auto said = trim_chars(next_piece(text, '\n'), " \t\r");
        if (!(outcome(said) == "done" && said.ends_with("done")) && !said.starts_with("```")) {
            out.gist = said;
        }
    }
    return out;
}

} // namespace lol::agent
