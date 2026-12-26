#include "lol/agent/report.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <functional>
#include <iterator>
#include <optional>
#include <ranges>
#include <utility>

namespace lol::agent {

namespace {

constexpr std::array<std::string_view, 3> kRequired{"Changed", "Verified", "Deferred"};

// What stands behind `name` as a section of the report: "Changed: …" anywhere, "1. **Changed**: …",
// or the word alone on its line ("## Changed"). Generous: a report that is missed makes `-p` wait
// for a server it left running. Not `Last-Changed:`.
std::optional<std::string_view> section(std::string_view report, std::string_view name) {
    constexpr std::string_view kMarks = " \t\r*_";
    for (auto at = report.find(name); at != report.npos; at = report.find(name, at + 1)) {
        const char before = at == 0 ? '\n' : report[at - 1];
        if (before == '-' || std::isalpha(static_cast<unsigned char>(before)) != 0) {
            continue;
        }
        const auto next = report.find_first_not_of(kMarks, at + name.size());
        if (next != report.npos && report[next] == ':') {
            return report.substr(next + 1);
        }
        const auto line = report.rfind('\n', at) + 1; // npos + 1 = 0: the first line
        const bool first =
            report.substr(line, at - line).find_first_not_of(" \t#*_-") == report.npos;
        if (first && (next == report.npos || report[next] == '\n')) {
            return report.substr(std::min(next, report.size()));
        }
    }
    return std::nullopt;
}

bool has_section(std::string_view report, std::string_view name) {
    return section(report, name).has_value();
}

bool letter(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) != 0;
}

bool digit(char c) {
    return std::isdigit(static_cast<unsigned char>(c)) != 0;
}

// A path (its last part is what counts), a URL, a `#12` or a NOTES_TOKEN; empty for any other word.
std::string_view thing_named(std::string_view word) {
    constexpr std::string_view kAround = ".,:;!?*_";
    while (!word.empty() && kAround.contains(word.back())) {
        word.remove_suffix(1);
    }
    if (word.size() > 1 && word.front() == '#' && digit(word[1])) {
        return word;
    }
    if (word.contains('_') && std::ranges::all_of(word, [](char c) {
            return c == '_' || digit(c) ||
                   (letter(c) && std::isupper(static_cast<unsigned char>(c)));
        })) {
        return word;
    }
    while (!word.empty() && word.back() == '/') {
        word.remove_suffix(1);
    }
    const auto name = word.substr(word.rfind('/') + 1); // npos + 1 = 0: all of it
    const auto dot = name.rfind('.');
    const bool file = dot != name.npos && dot > 0 && dot + 1 < name.size() && letter(name[dot + 1]);
    return file || (name.size() != word.size() && letter(name.empty() ? '\0' : name.front()))
               ? name
               : std::string_view{};
}

// Does `text` name it, and not only something longer: `#12`, not `#123`?
bool names(std::string_view text, std::string_view thing) {
    const auto goes_on = [&text](std::size_t at) {
        return at < text.size() && (letter(text[at]) || digit(text[at]) || text[at] == '_');
    };
    for (auto at = text.find(thing); at != text.npos; at = text.find(thing, at + 1)) {
        if ((at == 0 || !goes_on(at - 1)) && !goes_on(at + thing.size())) {
            return true;
        }
    }
    return false;
}

// The things `earlier` names and `later` does not, each once.
std::vector<std::string_view> left_out(std::string_view later, std::string_view earlier) {
    std::vector<std::string_view> out;
    constexpr std::string_view kBetween = " \t\r\n`'\"()[]{}<>,;|";
    while (!earlier.empty()) {
        const auto from = earlier.find_first_not_of(kBetween);
        if (from == earlier.npos) {
            break;
        }
        earlier.remove_prefix(from);
        const auto word = earlier.substr(0, earlier.find_first_of(kBetween));
        earlier.remove_prefix(word.size());
        if (const auto name = thing_named(word);
            !name.empty() && !names(later, name) && !std::ranges::contains(out, name)) {
            out.push_back(name);
        }
    }
    return out;
}

// `. Changed: a.cpp. All tests pass. `: one text holds another only from the start of a sentence or
// line to the end of one, so "All pass" is not in "Not all pass".
std::string in_sentences(std::string_view text) {
    std::string out = ". ";
    const auto end = [&out] {
        out.erase(out.find_last_not_of(" .") + 1);
        out += ". ";
    };
    for (const char c : text) {
        if (c == '\n') {
            end();
        } else if (std::isspace(static_cast<unsigned char>(c)) == 0) {
            out += c;
        } else if (out.back() != ' ') {
            out += ' ';
        }
    }
    end();
    return out;
}

bool blank(std::string_view text) {
    return text.find_first_not_of(" \t\r\n") == text.npos;
}

// `Changed: nothing this round`, `Changed: none since the last report`: it is about that round.
bool changed_nothing(std::string_view report) {
    constexpr std::array<std::string_view, 5> kNothing{
        "nothing", "none", "no change", "no code", "no file"};
    auto body = section(report, "Changed").value_or("");
    body.remove_prefix(std::min(body.find_first_not_of(" \t\r\n*_#-"), body.size()));
    const auto opens = folded(body.substr(0, 16));
    return std::ranges::any_of(kNothing,
                               [&](std::string_view no) { return opens.starts_with(no); });
}

bool variable(std::string_view name) { // `FEE_MODE`, not `test_fee.py`
    return name.contains('_') && !name.contains('.');
}

std::string_view past(std::string_view text, std::string_view marks) {
    return text.substr(std::min(text.find_first_not_of(marks), text.size()));
}

// `- **Deferred**: x` → `Deferred**: x`, `1. the docs` → `the docs`.
std::string_view past_bullet(std::string_view line) {
    constexpr std::string_view kMarks = " \t\r#*_->";
    line = past(line, kMarks);
    if (line.starts_with("•")) {
        line = past(line.substr(std::string_view{"•"}.size()), kMarks);
    }
    const auto number = std::min(line.find_first_not_of("0123456789"), line.size());
    const auto then = line.substr(number);
    return number > 0 && (then.starts_with(". ") || then.starts_with(") "))
               ? past(then.substr(1), kMarks)
               : line;
}

// `the docs; the key is old. Set it` → its three.
std::vector<std::string_view> sentences(std::string_view line) {
    std::vector<std::string_view> out;
    std::size_t from = 0;
    for (std::size_t at = 0; at + 2 < line.size(); ++at) {
        const bool ends =
            line[at] == ';' ||
            (line[at] == '.' && std::isupper(static_cast<unsigned char>(line[at + 2])));
        if (ends && line[at + 1] == ' ') {
            out.push_back(line.substr(from, at - from));
            from = at + 2;
        }
    }
    out.push_back(line.substr(from));
    return out;
}

// What stands behind `name` when the sentence opens with it as a section does.
std::optional<std::string_view> behind(std::string_view sentence, std::string_view name) {
    if (!sentence.starts_with(name)) {
        return std::nullopt;
    }
    const auto rest = past(sentence.substr(name.size()), " \t\r*_");
    if (rest.empty()) {
        return rest;
    }
    return rest.front() == ':' ? std::optional{past_bullet(rest.substr(1))} : std::nullopt;
}

// `none`, `Nothing.`, `none (all of it is in)`; not `none of the sessions`, `none, but the docs`.
bool nothing_said(std::string_view sentence) {
    const auto text = folded(sentence);
    if (std::ranges::none_of(
            text, [](char c) { return letter(c) || static_cast<unsigned char>(c) >= 0x80; })) {
        return true;
    }
    for (const std::string_view no : {"none", "nothing", "not stated"}) {
        const auto rest = text.substr(std::min(no.size(), text.size()));
        if (text.starts_with(no) && (rest.empty() || !letter(rest.front()))) {
            return std::ranges::none_of(
                       std::to_array<std::string_view>(
                           {" of ", " is ", " are ", " was ", " has ", " in ", " on "}),
                       [&](std::string_view goes_on) { return rest.starts_with(goes_on); }) &&
                   !rest.contains(" but ") && !rest.contains(" except ");
        }
    }
    return false;
}

// `macOS**: no runner`, as past_bullet() took the mark before it, without the other half.
std::string whole_marks(std::string_view sentence) {
    std::string out(sentence);
    const auto first = out.find("**");
    bool odd = false;
    for (auto at = first; at != out.npos; at = out.find("**", at + 2)) {
        odd = !odd;
    }
    if (odd && (first == 0 || out[first - 1] != '/')) { // not `src/**`
        out.erase(first, 2);
    }
    return out;
}

constexpr std::string_view kOwed = "Deferred or warned of earlier, and not named since";
constexpr std::string_view kVariables = "Also named earlier in the run";

// What the user must not miss: each thing deferred, and each warning, a sentence each.
std::vector<std::string> owed_in(std::string_view text) {
    constexpr std::array<std::string_view, 9> kOthers{"Try it",
                                                      "Root cause",
                                                      "Changed",
                                                      "Verified",
                                                      "PRs",
                                                      "Assumed",
                                                      "Next",
                                                      "Since then",
                                                      kVariables};
    constexpr std::array<std::string_view, 16> kWarns{"warning",
                                                      "⚠",
                                                      "caution",
                                                      "careful",
                                                      "important",
                                                      "attention",
                                                      "note:",
                                                      "note that",
                                                      "needs you",
                                                      "you have to",
                                                      "you need to",
                                                      "you must",
                                                      "before you",
                                                      "do not",
                                                      "don't",
                                                      "make sure"};
    const auto other = [&](std::string_view sentence) {
        std::optional<std::string_view> says;
        for (const auto name : kOthers) {
            says = says ? says : behind(sentence, name);
        }
        return says;
    };
    std::vector<std::string> out;
    bool inside = false;
    bool goes_on = false; // the line before ended in one of them
    for (const auto part : std::views::split(text, '\n')) {
        const std::string_view line(part);
        const auto bare = past_bullet(line);
        const bool wraps = !bare.empty() && line.find_first_not_of(" \t") == line.find(bare) &&
                           !line.starts_with(bare);
        if (goes_on && wraps && !other(bare) && !behind(bare, "Deferred")) {
            out.back() += std::format(" {}", bare);
            continue;
        }
        goes_on = false;
        for (const auto sentence : sentences(bare)) {
            auto says = past_bullet(sentence);
            const auto owes = behind(says, "Deferred").or_else([&] { return behind(says, kOwed); });
            if (owes) {
                inside = true;
                says = *owes;
            } else if (const auto rest = other(says)) {
                inside = false; // but for a warning in it
                says = *rest;
            }
            const auto opens = folded(says.substr(0, 16));
            const bool warns = std::ranges::any_of(
                kWarns, [&](std::string_view word) { return opens.starts_with(word); });
            says = says.substr(0, says.find_last_not_of(" \t\r.*_") + 1);
            if (warns && says.ends_with(':')) { // what it warns of is below
                inside = true;
            } else if ((inside || warns) && !nothing_said(says)) {
                out.push_back(whole_marks(says));
                goes_on = true;
            }
        }
    }
    return out;
}

// Whether one sentence of `text` says it, in whatever words: three of five that carry meaning.
bool told_in(std::string_view text, std::string_view owed) {
    constexpr std::array<std::string_view, 20> kSmall{
        "the",  "and",  "are", "not", "was",  "were", "has",   "have", "for",  "with",
        "that", "this", "its", "but", "from", "all",  "still", "now",  "will", "you"};
    auto words = words_of(owed);
    std::erase_if(words,
                  [&](const std::string& word) { return std::ranges::contains(kSmall, word); });
    return std::ranges::any_of(sentences(text), [&](std::string_view sentence) {
        return said_in(words, words_of(sentence)) >= 60;
    });
}

// What the user would miss of `earlier` with only `later` to read, a line for each kind: what was
// deferred or warned of, and the variables of a report, as one may be to set. PRs have a row of
// lol's own.
std::string still_owed(std::string_view later, std::string_view earlier) {
    std::string owed;
    for (const auto& one : owed_in(earlier)) {
        if (std::ranges::none_of(std::views::split(later, '\n'), [&](const auto line) {
                return told_in(std::string_view(line), one);
            })) {
            owed += std::format("{}{}", owed.empty() ? "" : "; ", one);
        }
    }
    auto out = owed.empty() ? std::string{} : std::format("\n{}: {}", kOwed, owed);
    std::string names;
    if (is_final_report(later)) {
        for (const auto name :
             left_out(std::format("{}{}", later, out), earlier) | std::views::filter(variable)) {
            names += std::format("{}{}", names.empty() ? "" : ", ", name);
        }
    }
    return names.empty() ? out : std::format("{}\n{}: {}", out, kVariables, names);
}

// Whether `later` tells all of what `earlier` told, as things stand now. A report does when it
// still names two of three things the other named, and is no stub beside it; where that one named
// too few to tell by, its words have to be there, too. An answer does when it has every number of
// the other, and its words or everything it named.
bool replaces(std::string_view later, std::string_view earlier) {
    const auto gone = left_out(later, earlier);
    if (is_final_report(earlier)) {
        const auto count = [](const auto& names) { // still_owed() tells those
            return std::ranges::count_if(names, std::not_fn(variable));
        };
        const auto named = count(left_out({}, earlier));
        return is_final_report(later) && !changed_nothing(later) && count(gone) * 3 <= named &&
               later.size() * 2 >= earlier.size() &&
               (named >= 3 || said_in(words_of(earlier), words_of(later)) >= 60);
    }
    const bool as_much = later.size() >= earlier.size() && gone.empty();
    if (is_final_report(later)) {
        return as_much;
    }
    const auto told = words_of(earlier);
    const auto tells = words_of(later);
    return (as_much || said_in(told, tells) >= 60) &&
           std::ranges::all_of(told, [&](const auto& word) {
               return std::ranges::none_of(word, digit) || tells.contains(word);
           });
}

} // namespace

bool is_final_report(std::string_view text) {
    return has_section(text, "Changed") && has_section(text, "Verified");
}

std::vector<std::string_view> missing_report_sections(std::string_view report) {
    std::vector<std::string_view> missing;
    for (auto s : kRequired) {
        if (!has_section(report, s)) {
            missing.push_back(s);
        }
    }
    return missing;
}

std::string with_all_sections(std::string report) {
    if (blank(report)) {
        return "Done; the model wrote no report.";
    }
    if (!is_final_report(report)) {
        return report;
    }
    for (const auto section : missing_report_sections(report)) {
        report += std::format("\n{}: not stated", section);
    }
    return report;
}

bool ends_with_report(const provider::Message& reply) {
    const auto calls = tool_calls_of(reply);
    return is_final_report(provider::text_of(reply)) && !calls.empty() &&
           std::ranges::all_of(calls, [](const auto* call) { return call->name == "todo"; });
}

void Report::add(std::string said) {
    if (blank(said) || (kept() && in_sentences(last_).contains(in_sentences(said)))) {
        return; // what was said before the last word may be what this takes back: that is news
    }
    const bool report = is_final_report(said);
    last_ = said;
    if (!kept()) {
        parts_.clear();
    }
    std::string old;
    // An answer is one to what was said last; a report may be of the whole run.
    const auto last = report || parts_.empty() ? parts_.end() : std::next(parts_.begin());
    const auto goes = std::remove_if(parts_.begin(), last, [&](const Part& part) {
        const bool replaced = replaces(said, part.said);
        old += replaced ? std::format("{}{}\n", part.said, part.since) : "";
        return replaced;
    });
    parts_.erase(goes, last);
    if (old.empty() && !parts_.empty() && (!report || changed_nothing(said))) {
        parts_.front().since += std::format("{}{}", kSince, said);
    } else {
        said += still_owed(said, old);
        parts_.insert(parts_.begin(), Part{.said = std::move(said)});
        whole_ = whole_ || report;
    }
    text_.clear();
    for (const auto& part : parts_) {
        text_ += std::format("{}{}{}", text_.empty() ? "" : kBefore, part.said, part.since);
    }
}

Report report_before_stop(const provider::Messages& history, std::string_view goal) {
    // A last reply that was stopped halfway (Agent::keep_stopped_reply) is no end of a run.
    const bool answered = !history.empty() && history.back().role == provider::Role::assistant &&
                          history.back().stop != provider::StopReason::max_tokens;
    if (goal.empty() || history.empty() || answered ||
        (history.back().role == provider::Role::tool && history.size() > 1 &&
         ends_with_report(history[history.size() - 2]))) {
        return {};
    }
    auto from = history.size();
    while (from > 0 && !(history[from - 1].role == provider::Role::user &&
                         provider::text_of(history[from - 1]).contains(goal))) {
        --from;
    }
    if (from == 0) {
        return {}; // the goal was never asked in it: another run's history
    }
    Report report;
    for (auto i = from; i < history.size(); ++i) {
        const auto& message = history[i];
        if (message.role == provider::Role::assistant &&
            (tool_calls_of(message).empty() ? message.stop == provider::StopReason::end_turn
                                            : is_final_report(provider::text_of(message)))) {
            report.add(provider::text_of(message));
        } else if (provider::text_of(message).starts_with(kGapsHead)) {
            report.stands();
        }
    }
    return report.kept() ? std::move(report) : Report{};
}

} // namespace lol::agent
