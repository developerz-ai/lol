#include "lol/agent/report.hpp"

#include "lol/agent/claims.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <functional>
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

// The variables that `earlier` named and `later` does not: the user may have to set one. PRs have a
// row of lol's own.
std::string variables_left(std::string_view later, std::string_view earlier) {
    std::string out;
    for (const auto name : left_out(later, earlier) | std::views::filter(variable)) {
        out += std::format("{}{}", out.empty() ? "\nAlso named earlier in the run: " : ", ", name);
    }
    return out;
}

// Whether `later` tells all of what `earlier` told, as things stand now. A report does when it
// still names two of three things the other named, and is no stub beside it; an answer when it has
// every number of the other, and its words or everything it named.
bool replaces(std::string_view later, std::string_view earlier) {
    const auto gone = left_out(later, earlier);
    if (is_final_report(earlier)) {
        const auto count = [](const auto& names) { // variables_left() tells those
            return std::ranges::count_if(names, std::not_fn(variable));
        };
        return is_final_report(later) && !changed_nothing(later) &&
               count(gone) * 3 <= count(left_out({}, earlier)) &&
               later.size() * 2 >= earlier.size();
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
    if (!kept() || replaces(said, standing_)) {
        const auto left = whole_ && report ? variables_left(said, text_) : std::string{};
        text_ = std::move(said);
        text_ += left;
        standing_ = text_;
        whole_ = report;
        return;
    }
    if (report && !changed_nothing(said)) {
        standing_ = said;
        text_ = std::format("{}{}{}", said, kBefore, text_);
        whole_ = true;
        return;
    }
    // Under what it is about, and over the older ones.
    const auto older = text_.find(kBefore, standing_.size());
    text_.insert(older == text_.npos ? text_.size() : older, std::format("{}{}", kSince, said));
}

void Report::correct(std::span<const Correction> corrections) {
    for (auto* text : {&text_, &standing_, &last_}) {
        *text = corrected(std::move(*text), corrections);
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
