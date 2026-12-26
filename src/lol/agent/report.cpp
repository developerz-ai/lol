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
#include <set>
#include <span>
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

// `- **Deferred**: x` and the table's `| **Deferred**: x` → `Deferred**: x`, `1. the docs` → `the
// docs`, `## Next` → `Next`; not `#12`.
std::string_view past_bullet(std::string_view line) {
    constexpr std::string_view kMarks = " \t\r*_->|";
    line = past(line, kMarks);
    if (line.starts_with("•")) {
        line = past(line.substr(std::string_view{"•"}.size()), kMarks);
    }
    if (const auto text = past(line, "#"); text.starts_with(' ')) {
        line = past(text, kMarks);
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

struct Sentence {
    std::string_view section{}; // it stands in: `Deferred`; empty before the first
    std::string says{};         // without the section's name, or a mark before it
};

// A line that is indented under another goes on with it.
std::vector<Sentence> read(std::string_view text) {
    constexpr std::array<std::string_view, 9> kSections{"Try it",
                                                        "Root cause",
                                                        "Changed",
                                                        "Verified",
                                                        "PRs",
                                                        "Assumed",
                                                        "Deferred",
                                                        "Next",
                                                        "Since then"};
    std::vector<Sentence> out;
    std::string_view section;
    for (const auto part : std::views::split(text, '\n')) {
        const std::string_view line(part);
        const auto bare = past_bullet(line);
        bool goes_on = !line.starts_with(bare) && past(line, " \t") == bare;
        for (const auto sentence : sentences(bare)) {
            auto says = past_bullet(sentence);
            for (const auto name : kSections) {
                if (const auto rest = behind(says, name)) {
                    section = name;
                    says = *rest;
                    goes_on = false;
                    break;
                }
            }
            says = says.substr(0, says.find_last_not_of(" \t\r.*_|") + 1);
            if (std::exchange(goes_on, false) && !out.empty() && !out.back().says.empty()) {
                out.back().says += std::format(" {}", says);
            } else {
                out.push_back({.section = section, .says = std::string(says)});
            }
        }
    }
    return out;
}

bool starts_with_any(std::string_view text, std::span<const std::string_view> words) {
    return std::ranges::any_of(words, [&](std::string_view w) { return text.starts_with(w); });
}

// What a sentence under `Deferred` puts off: nothing for `none`, `(nothing)`, `none (all of it is
// in)` and `-`; `the docs` for `none, but the docs`; all of `none of the sessions are migrated`.
std::string_view put_off(std::string_view says) {
    constexpr std::array<std::string_view, 7> kGoesOn{
        " of ", " is ", " are ", " was ", " has ", " in ", " on "};
    const auto opens = past(says, " (*_`\"'");
    for (const std::string_view no : {"none", "nothing", "not stated", "n/a"}) {
        const auto rest = opens.substr(std::min(no.size(), opens.size()));
        if (folded(opens.substr(0, no.size())) != no || (!rest.empty() && letter(rest.front()))) {
            continue;
        }
        for (const std::string_view but : {" but ", " except "}) {
            if (const auto at = rest.find(but); at != rest.npos) {
                return rest.substr(at + but.size());
            }
        }
        const bool all_in = rest.contains(" deferred") || rest.contains(" left") ||
                            rest.contains(" open") || rest.contains(" missing");
        return starts_with_any(rest, kGoesOn) && !all_in ? says : std::string_view{};
    }
    const bool words = std::ranges::any_of(says, [](char c) {
        return letter(c) || digit(c) || static_cast<unsigned char>(c) >= 0x80;
    });
    return words && says != "—" && says != "–" ? says : std::string_view{};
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

struct OwedLine {
    Owed::Kind kind;
    std::string_view head;
    std::string_view between;
};

// Only what lol knows: that it was said, and by whom.
constexpr std::array<OwedLine, 3> kOwed{
    {{Owed::Kind::deferred,
      "Deferred in an earlier report of this run; lol cannot tell whether it was done since",
      "; "},
     {Owed::Kind::warned,
      "Warned of in an earlier report of this run; lol cannot tell whether it still holds",
      "; "},
     {Owed::Kind::variable, "Also named earlier in the run", ", "}}};

bool warns(std::string_view sentence) {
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
    return starts_with_any(folded(sentence), kWarns);
}

// A text, and what the user must not miss of it: each thing deferred, and each warning.
struct Told {
    std::vector<Sentence> sentences{};
    std::vector<Owed> owed{};
};

Told told_by(std::string_view text) {
    Told out{.sentences = read(text)};
    std::string_view section;
    bool below = false; // a `Warning:` that has its line to itself
    for (const auto& sentence : out.sentences) {
        below = below && sentence.section == section;
        section = sentence.section;
        const bool warning = warns(sentence.says);
        if (warning && sentence.says.ends_with(':')) {
            below = true;
            continue;
        }
        const bool deferred = section == "Deferred" && !warning;
        const auto what = deferred ? put_off(sentence.says) : std::string_view(sentence.says);
        if (!what.empty() && (deferred || warning || below)) {
            out.owed.push_back(
                {.kind = warning || below ? Owed::Kind::warned : Owed::Kind::deferred,
                 .what = whole_marks(what)});
        }
    }
    return out;
}

// Its words that carry meaning.
std::set<std::string> meaning(std::string_view text) {
    constexpr std::array<std::string_view, 43> kSmall{
        "the",  "and",  "are", "not",  "was", "were", "has",   "have", "for", "with", "that",
        "this", "its",  "but", "from", "all", "any",  "still", "yet",  "now", "will", "you",
        "can",  "none", "is",  "it",   "to",  "of",   "in",    "on",   "at",  "by",   "as",
        "an",   "or",   "no",  "so",   "be",  "do",   "if",    "a",    "i",   "we"};
    std::set<std::string> out;
    std::string word;
    for (const char c : folded(text) + ' ') {
        if (letter(c) || digit(c) || c == '_' || static_cast<unsigned char>(c) >= 0x80) {
            word += c;
        } else if (!word.empty()) {
            if (!std::ranges::contains(kSmall, word)) {
                out.insert(word);
            }
            word.clear();
        }
    }
    return out;
}

// `export` and `exported`, `PR` and `PRs`.
bool same_word(std::string_view one, std::string_view other) {
    if (one.size() > other.size()) {
        std::swap(one, other);
    }
    if (!other.starts_with(one)) {
        return false;
    }
    const auto ending = other.substr(one.size());
    return ending.empty() || ending == "s" ||
           (one.size() > 3 &&
            (ending == "es" || ending == "d" || ending == "ed" || ending == "ing"));
}

// The thing deferred, without the reason: `PDF export · it needs a browser`, `PDF export, no
// browser here`; all of `Linux, macOS and Windows`.
std::set<std::string> thing(std::string_view what) {
    for (const std::string_view then : {" · ", ": ", " because ", " (", " — "}) {
        what = what.substr(0, what.find(then));
    }
    auto first = meaning(what.substr(0, what.find(", ")));
    return first.size() > 1 ? first : meaning(what);
}

// Whether `head` says only that a warning follows: `Warning`, `⚠ Caution`. `Do not deploy` says
// more.
bool warning_label(std::string_view head) {
    constexpr std::array<std::string_view, 6> kLabels{
        "warning", "warnings", "caution", "attention", "important", "note"};
    const auto text = folded(head);
    const auto word = std::ranges::find_if(text, letter);
    return std::ranges::contains(kLabels, std::string_view(word, text.end()));
}

// `Warning: Do not **stop** it!` → `do not stop it`.
std::string bare_words(std::string_view warning) {
    if (const auto head = warning.find(": ");
        head != warning.npos && warning_label(warning.substr(0, head))) {
        warning.remove_prefix(head + 2);
    }
    std::string out;
    for (const char c : folded(warning)) {
        if (letter(c) || digit(c) || c == '_' || static_cast<unsigned char>(c) >= 0x80) {
            out += c;
        } else if (!out.empty() && out.back() != ' ') {
            out += ' ';
        }
    }
    return out.substr(0, out.find_last_not_of(' ') + 1);
}

// Four of five of `words` are in `text`.
bool has(const std::set<std::string>& words, std::string_view text) {
    const auto told = meaning(text);
    const auto shared = std::ranges::count_if(words, [&](const auto& word) {
        return std::ranges::any_of(told, [&](const auto& t) { return same_word(word, t); });
    });
    return !words.empty() && static_cast<std::size_t>(shared) * 5 >= words.size() * 4;
}

// Whether a later text speaks of it: in one sentence. Not in one under `Verified`, where a test of
// something else has the same words; one word alone is no more than a mention, but where the text
// defers it, too. A warning goes only for the same one, word for word: other advice, and its very
// opposite, has its words as well. What is wrongly not found costs a line, which claims nothing;
// what is wrongly found would be lost.
bool speaks_of(const Told& later, const Owed& owed) {
    if (owed.kind == Owed::Kind::variable) {
        return std::ranges::any_of(later.sentences,
                                   [&](const Sentence& s) { return names(s.says, owed.what); });
    }
    if (owed.kind == Owed::Kind::warned) {
        return std::ranges::any_of(later.owed, [&](const Owed& now) {
            return now.kind == owed.kind && bare_words(now.what) == bare_words(owed.what);
        });
    }
    const auto words = thing(owed.what);
    return std::ranges::any_of(later.sentences, [&](const Sentence& sentence) {
        return sentence.section != "Verified" &&
               (words.size() > 1 || sentence.section == "Deferred") &&
               has(words,
                   std::format("{}{}", sentence.section == "PRs" ? "PR " : "", sentence.says));
    });
}

// Whether `later` tells all of what `earlier` told, as things stand now. A report does when it
// still names two of three things the other named, and is no stub beside it; where that one named
// too few to tell by, its words have to be there, too. An answer does when it has every number of
// the other, and its words or everything it named.
bool replaces(std::string_view later, std::string_view earlier) {
    const auto gone = left_out(later, earlier);
    if (is_final_report(earlier)) {
        const auto count = [](const auto& names) { // owed() tells those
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
    if (!kept()) {
        parts_.clear();
        owed_.clear();
    }
    take_owed(said);
    if (blank(said) || (kept() && in_sentences(last_).contains(in_sentences(said)))) {
        return; // what was said before the last word may be what this takes back: that is news
    }
    const bool report = is_final_report(said);
    last_ = said;
    const auto tells = told_by(said);
    bool replaced = false;
    // An answer is one to what was said last; a report may be of the whole run.
    const auto last = report || parts_.empty() ? parts_.end() : std::next(parts_.begin());
    const auto goes = std::remove_if(parts_.begin(), last, [&](const Part& part) {
        if (!replaces(said, part.said)) {
            return false;
        }
        replaced = true;
        auto since = told_by(part.since);
        for (auto& owed : told_by(part.said).owed) {
            if (!speaks_of(since, owed)) {
                owed_.push_back(std::move(owed));
            }
        }
        std::ranges::move(since.owed, std::back_inserter(owed_));
        if (report) { // one may be to set; PRs have a row of lol's own
            const auto old = part.said + part.since;
            for (const auto name : left_out(said, old) | std::views::filter(variable)) {
                owed_.push_back({.kind = Owed::Kind::variable, .what = std::string(name)});
            }
        }
        return true;
    });
    parts_.erase(goes, last);
    if (!replaced && !parts_.empty() && (!report || changed_nothing(said))) {
        parts_.front().since += std::format("{}{}", kSince, said);
    } else {
        parts_.insert(parts_.begin(), Part{.said = std::move(said)});
        whole_ = whole_ || report;
    }
    std::erase_if(owed_, [&](const Owed& owed) { return speaks_of(tells, owed); });
    said_.clear();
    for (const auto& part : parts_) {
        said_ += std::format("{}{}{}", said_.empty() ? "" : kBefore, part.said, part.since);
    }
}

void Report::take_owed(std::string& said) {
    for (const auto& [kind, head, between] : kOwed) {
        const auto line = std::format("\n{}: ", head);
        const auto at = said.rfind(line);
        if (at == said.npos) {
            continue;
        }
        const auto end = std::min(said.find('\n', at + 1), said.size());
        const auto from = at + line.size();
        for (const auto what :
             std::views::split(std::string_view(said).substr(from, end - from), between)) {
            owed_.push_back({.kind = kind, .what = std::string(std::string_view(what))});
        }
        said.erase(at, end - at);
        said.erase(said.find_last_not_of('\n') + 1);
    }
}

std::string Report::owed() const {
    std::string out;
    for (const auto& [kind, head, between] : kOwed) {
        std::vector<std::string_view> told; // each once
        for (const auto& owed : owed_) {
            const bool there =
                kind == Owed::Kind::variable && std::ranges::any_of(owed_, [&](const Owed& other) {
                    return other.kind != kind && names(other.what, owed.what);
                });
            if (owed.kind == kind && !there && !std::ranges::contains(told, owed.what)) {
                out += told.empty() ? std::format("{}{}: ", out.empty() ? "\n\n" : "\n", head)
                                    : std::string(between);
                out += owed.what;
                told.push_back(owed.what);
            }
        }
    }
    return out;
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
