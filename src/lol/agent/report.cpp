#include "lol/agent/report.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <utility>

namespace lol::agent {

namespace {

constexpr std::array<std::string_view, 3> kRequired{"Changed", "Verified", "Deferred"};

// "Changed: …" anywhere, "1. **Changed**: …", or the word alone on its line ("## Changed").
// Generous: a report that is missed makes `-p` wait for a server it left running. Not
// `Last-Changed:`.
bool has_section(std::string_view report, std::string_view name) {
    constexpr std::string_view kMarks = " \t\r*_";
    for (auto at = report.find(name); at != report.npos; at = report.find(name, at + 1)) {
        const char before = at == 0 ? '\n' : report[at - 1];
        if (before == '-' || std::isalpha(static_cast<unsigned char>(before)) != 0) {
            continue;
        }
        const auto next = report.find_first_not_of(kMarks, at + name.size());
        if (next != report.npos && report[next] == ':') {
            return true;
        }
        const auto line = report.rfind('\n', at) + 1; // npos + 1 = 0: the first line
        const bool first =
            report.substr(line, at - line).find_first_not_of(" \t#*_-") == report.npos;
        if (first && (next == report.npos || report[next] == '\n')) {
            return true;
        }
    }
    return false;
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
    if (blank(said)) {
        return;
    }
    const bool report = is_final_report(said);
    if (kept()) {
        // What was said before the last word may be what this takes back.
        const auto since = text_.rfind(kSince);
        const auto last = std::string_view(text_).substr(since == text_.npos ? 0 : since);
        if (in_sentences(last).contains(in_sentences(said))) {
            return;
        }
    }
    const auto told = words_of(text_);
    const auto tells = words_of(said);
    // An answer is given again only with every number in it; in a report they move on.
    const bool as_much = report || (!whole_ && std::ranges::all_of(told, [&](const auto& word) {
                             return std::ranges::none_of(word, digit) || tells.contains(word);
                         }));
    const bool again = !report && said_in(told, tells) >= 60;
    if (!kept() ||
        (as_much && (again || (said.size() >= text_.size() && left_out(said, text_).empty())))) {
        text_ = std::move(said);
        whole_ = report;
        return;
    }
    text_ += kSince;
    text_ += said;
    whole_ = whole_ || report;
}

void Report::rewrite(std::string said, std::span<const std::string> gaps) {
    if (!is_final_report(said)) {
        return;
    }
    const auto in_a_gap = [&](std::string_view name) {
        return std::ranges::any_of(gaps, [&](const std::string& gap) {
            return std::ranges::contains(left_out(said, gap), name);
        });
    };
    std::string names; // PRs and variables: the user acts on those
    for (const auto name : left_out(said, text_)) {
        // The `#25` of a gap is a call of the run, which nobody can look up.
        if ((name.starts_with('#') && !in_a_gap(name)) ||
            (name.contains('_') && !name.contains('.'))) {
            names += std::format("{}{}", names.empty() ? "" : ", ", name);
        }
    }
    if (!names.empty()) {
        said += std::format("\nAlso named earlier in the run: {}", names);
    }
    text_ = std::move(said);
    whole_ = true;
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
