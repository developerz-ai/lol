#include "lol/guards/merge_asked.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

namespace lol::guards {

namespace {

using Tokens = std::vector<std::string>;
using List = std::initializer_list<std::string_view>;

constexpr std::string_view kPause = ","; // a comma, a colon or a dash between two words
constexpr std::string_view kQuote = "\"";

bool is(std::string_view word, List words) {
    return std::ranges::contains(words, word);
}

// The words of a sentence in lower case, without the marks around them.
Tokens tokens_of(std::string_view sentence) {
    Tokens out;
    for (const auto part : std::views::split(sentence, ' ')) {
        std::string word;
        for (const char c : std::string_view(part)) {
            word += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        constexpr std::string_view kApostrophe = "\u2019";
        if (const auto at = word.find(kApostrophe); at != std::string::npos) {
            word.replace(at, kApostrophe.size(), "'");
        }
        const auto from = word.find_first_not_of("\"'`(*_\t\r");
        if (from == std::string::npos || is(word, {"-", "\u2013", "\u2014"})) {
            out.emplace_back(kPause);
            continue;
        }
        if (word.substr(0, from).find_first_of("\"'`") != std::string::npos) {
            out.emplace_back(kQuote); // what somebody or something says, no order
        }
        const auto to = word.find_last_not_of("\"'`)*_\t\r,:.!?;") + 1;
        const bool pause = word.find_first_of(",:", to) != std::string::npos;
        if (to > from) {
            out.push_back(word.substr(from, to - from));
        }
        if (pause) {
            out.emplace_back(kPause);
        }
    }
    return out;
}

bool denies(std::string_view word) {
    return word.ends_with("n't") ||
           is(word, {"not", "never", "no", "dont", "without", "cannot", "nothing", "none"});
}

// Whether one of the `most` words before `at` denies it, a pause between them or not reached.
bool denied(const Tokens& t, std::size_t at, int most = 4) {
    for (; at > 0 && most > 0 && t[at - 1] != kPause; --at, --most) {
        if (denies(t[at - 1])) {
            return true;
        }
    }
    return false;
}

// Does `merge` at `at` begin an order? "please merge", "and merge", "you can merge"; not "the bot
// should merge", "how to merge", "'merge".
bool orders(const Tokens& t, std::size_t at) {
    if (at == 0) {
        return true;
    }
    const auto before = [&t, at](std::size_t n) {
        return at >= n ? std::string_view(t[at - n]) : std::string_view();
    };
    const auto modal = [](std::string_view word) {
        return is(word, {"can", "may", "should", "must", "could", "would", "will"});
    };
    return is(before(1),
              {kPause,
               "and",
               "but",
               "then",
               "so",
               "please",
               "just",
               "now",
               "ok",
               "okay",
               "yes",
               "yep",
               "well",
               "anyway",
               "still",
               "simply",
               "also",
               "ahead"}) ||
           (modal(before(1)) && before(2) == "you") || (before(1) == "you" && modal(before(2))) ||
           (before(1) == "to" && is("you", {before(2), before(3)}));
}

std::optional<std::int64_t> number_in(std::string_view word) {
    if (const auto at = word.find("/pull/"); at != std::string_view::npos) {
        word.remove_prefix(at + 6);
        word = word.substr(0, word.find_first_of("/?#"));
    } else if (word.starts_with('#')) {
        word.remove_prefix(1);
    }
    std::int64_t n = 0;
    const auto [end, ec] = std::from_chars(word.data(), word.data() + word.size(), n);
    return ec == std::errc{} && end == word.data() + word.size() && n > 0 ? std::optional(n)
                                                                          : std::nullopt;
}

// Is what stands behind `merge` a PR? Not "merge main into it", "merge requests", "merge PRs".
bool means_a_pr(const Tokens& t, std::size_t at) {
    const auto word = [&t](std::size_t i) {
        return i < t.size() ? std::string_view(t[i]) : std::string_view();
    };
    return number_in(word(at)) ||
           is(word(at),
              {"it",
               "this",
               "that",
               "them",
               "these",
               "those",
               "both",
               "all",
               "anyway",
               "now",
               "pr",
               "regardless",
               "despite",
               "although",
               "though",
               "even",
               "ignoring",
               "without"}) ||
           (is(word(at), {"prs", "pull"}) &&
            (number_in(word(at + 1)) || word(at + 1) == "request")) ||
           (is(word(at), {"the", "my", "our", "your"}) &&
            is(word(at + 1), {"pr", "prs", "pull", "stack", "rest"}));
}

// What the words of a part say stands against the merge.
struct Against {
    bool state = false; // and that it is so: "red", "not green", "a thread is open"
    bool checks = false;
    bool reviews = false;
};

Against against(const Tokens& t, std::size_t from, std::size_t to) {
    Against out;
    bool open = false;
    for (auto i = from; i < std::min(to, t.size()); ++i) {
        const std::string_view w = t[i];
        if (is(w,
               {"red",
                "fail",
                "fails",
                "failed",
                "failing",
                "failure",
                "failures",
                "broken",
                "pending",
                "running",
                "unfinished"}) ||
            (is(w, {"green", "pass", "passed", "passing", "succeed"}) && denied(t, i))) {
            out.state = out.checks = true;
        } else if (is(w, {"unresolved", "unanswered", "requested"}) ||
                   (is(w, {"approved", "reviewed", "resolved", "answered"}) && denied(t, i))) {
            out.state = out.reviews = true;
        } else if (is(w,
                      {"ci",
                       "check",
                       "checks",
                       "lint",
                       "linter",
                       "test",
                       "tests",
                       "build",
                       "pipeline",
                       "pipelines"})) {
            out.checks = true;
        } else if (is(w,
                      {"review",
                       "reviews",
                       "reviewer",
                       "reviewers",
                       "thread",
                       "threads",
                       "comment",
                       "comments",
                       "approval"})) {
            out.reviews = true;
        } else if (w == "open") {
            open = true;
        } else if (is(w, {"long", "slow", "takes"})) {
            return {}; // "however long CI takes"
        }
    }
    out.state = out.state || (open && out.reviews);
    return out;
}

// "Once CI is green", "only if", "when": then it is no merge past anything.
bool has_condition(const Tokens& t) {
    for (std::size_t i = 0; i < t.size(); ++i) {
        const std::string_view w = t[i];
        const auto before = i > 0 ? std::string_view(t[i - 1]) : std::string_view();
        const auto next = i + 1 < t.size() ? std::string_view(t[i + 1]) : std::string_view();
        if (is(w, {"once", "until", "till", "unless", "only", "whenever", "after"}) ||
            (is(w, {"if", "when"}) && before != "even") || (w == "as" && next == "soon") ||
            (w == "wait" && !denied(t, i)) ||
            (is(w, {"green", "pass", "passes", "passed", "passing", "succeeds"}) &&
             !denied(t, i))) {
            return true;
        }
    }
    return false;
}

// What the sentence lets pass, and where it begins to say so.
struct Past {
    bool checks = false;
    bool reviews = false;
    std::size_t at = 0;
};

Past past_of(const Tokens& t) {
    constexpr std::size_t kNear = 7; // words behind "despite": "despite the two failing checks"
    Past out{.at = t.size()};
    const auto let = [&out](const Against& what, std::size_t at) {
        out.checks = out.checks || what.checks;
        out.reviews = out.reviews || what.reviews;
        out.at = std::min(out.at, at);
    };
    for (std::size_t i = 0; i < t.size(); ++i) {
        const std::string_view w = t[i];
        const auto next = i + 1 < t.size() ? std::string_view(t[i + 1]) : std::string_view();
        const bool although = is(w, {"although", "though"}) ||
                              (w == "even" && is(next, {"if", "though", "when", "with"}));
        const bool anyway = w == "anyway" || (w == "regardless" && next != "of");
        if (although || anyway) { // what is so has to be said: "merge it anyway" says nothing
            if (const auto what = against(t, anyway ? 0 : i, t.size()); what.state) {
                let(what, i);
            }
        } else if (is(w, {"despite", "spite", "ignore", "ignoring", "regardless"}) ||
                   (w == "matter" && i > 0 && t[i - 1] == "no") ||
                   (is(w, {"wait", "waiting"}) && denied(t, i))) {
            let(against(t, i + 1, i + 1 + kNear), i);
        }
    }
    return out;
}

// The end of the sentence that begins at `from` in `line`.
std::size_t sentence_end(std::string_view line, std::size_t from) {
    for (auto at = line.find_first_of(".!?;", from); at != std::string_view::npos;
         at = line.find_first_of(".!?;", at + 1)) {
        if (at + 1 == line.size() || line[at + 1] == ' ') {
            return at + 1;
        }
    }
    return line.size();
}

void read_sentence(std::string_view sentence, MergeWords& out) {
    constexpr std::size_t kShown = 200;
    const auto t = tokens_of(sentence);
    for (std::size_t at = 0; at < t.size(); ++at) {
        if (t[at] != "merge") {
            continue;
        }
        if (denied(t, at, 3)) {
            out = {.asked = {}, .forbids = true};
            return;
        }
        if (!orders(t, at) || !means_a_pr(t, at + 1) || has_condition(t)) {
            continue;
        }
        const auto past = past_of(t);
        if (!past.checks && !past.reviews) {
            continue;
        }
        MergeAsked asked{.checks = past.checks, .reviews = past.reviews};
        const auto numbers = [&](std::size_t from, std::size_t to) {
            for (auto i = from; i < to; ++i) {
                if (const auto n = number_in(t[i])) {
                    asked.prs.push_back(*n);
                }
            }
        };
        numbers(at + 1, std::max(past.at, at + 1)); // "merge #7 although #8 is red" means #7
        if (asked.prs.empty()) {                    // "#7 is red, merge it anyway"
            numbers(0, at);
        }
        const auto from = sentence.find_first_not_of(" \t");
        asked.words = sentence.substr(from, kShown);
        out.asked.push_back(std::move(asked));
        return;
    }
}

// Whether `line` has the verb: a pasted log of megabytes is passed over.
bool merges(std::string_view line) {
    constexpr std::string_view kVerb = "erge";
    for (auto at = line.find(kVerb); at != std::string_view::npos; at = line.find(kVerb, at + 1)) {
        if (at > 0 && (line[at - 1] == 'm' || line[at - 1] == 'M')) {
            return true;
        }
    }
    return line.contains("MERGE");
}

void read_lines(std::string_view text, MergeWords& out) {
    for (const auto part : std::views::split(text, '\n')) {
        const std::string_view line(part);
        for (std::size_t from = merges(line) ? 0 : line.size(); from < line.size();) {
            const auto end = sentence_end(line, from);
            read_sentence(line.substr(from, end - from), out);
            from = end;
        }
    }
}

} // namespace

MergeWords merge_words(std::string_view text) {
    MergeWords out;
    // `gh issue view 7 | lol -p "fix it"` (app::with_stdin): what is piped in may be anybody's. To
    // the last end of it, as that text can hold one too.
    constexpr std::string_view kEnd = "</stdin>";
    const auto piped = text.find("<stdin>\n");
    read_lines(text.substr(0, piped), out);
    if (piped != std::string_view::npos) {
        const auto end = text.rfind(kEnd);
        read_lines(end == std::string_view::npos || end < piped ? std::string_view()
                                                                : text.substr(end + kEnd.size()),
                   out);
    }
    return out;
}

} // namespace lol::guards
