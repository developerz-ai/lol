#include "lol/tools/forge/review_text.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <utility>

namespace lol::tools::forge {

namespace {

bool is_space(char c) {
    return std::isspace(static_cast<unsigned char>(c)) != 0;
}

// The first `max` bytes of what `body` shows, lower case, on one line.
std::string opening(std::string_view body, std::size_t max) {
    std::string out;
    for (const char c : visible_text(body)) {
        if (out.size() >= max) {
            break;
        }
        if (is_space(c)) {
            if (!out.empty() && out.back() != ' ') {
                out += ' ';
            }
        } else {
            out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    constexpr std::string_view kCurly = "\u2019"; // as in "couldn’t"
    for (auto at = out.find(kCurly); at != std::string::npos; at = out.find(kCurly, at)) {
        out.replace(at, kCurly.size(), "'");
    }
    return out;
}

constexpr std::size_t kOpening = 300;

constexpr std::array<std::string_view, 32> kRefusals{"unable to review",
                                                     "didn't review",
                                                     "did not review",
                                                     "couldn't review",
                                                     "could not review",
                                                     "cannot review",
                                                     "can't review",
                                                     "will not review",
                                                     "able to review any",
                                                     "complete this review",
                                                     "pr not reviewed",
                                                     "pull request not reviewed",
                                                     "was not reviewed",
                                                     "not automatically reviewed",
                                                     "too large to review",
                                                     "review skipped",
                                                     "reviews skipped",
                                                     "skipped review",
                                                     "skipping review",
                                                     "review limit reached",
                                                     "review limit exceeded",
                                                     "review rate limited",
                                                     "reviews are paused",
                                                     "review paused",
                                                     "reviews paused",
                                                     "reviews are disabled",
                                                     "not receive automatic reviews",
                                                     "remaining quota",
                                                     "quota exceeded",
                                                     "usage limits for code review",
                                                     "usage limit reached",
                                                     "out of credits"};

// `words` in `text`, not as the end of a longer word: a "deploy preview rate limited" is no review.
std::size_t find_words(std::string_view text, std::string_view words) {
    for (auto at = text.find(words); at != text.npos; at = text.find(words, at + 1)) {
        if (at == 0 || std::isalnum(static_cast<unsigned char>(text[at - 1])) == 0) {
            return at;
        }
    }
    return text.npos;
}

struct Refusal {
    std::string_view phrase; // of kRefusals; empty: none
    std::string sentence;
};

// In the opening() of a text.
Refusal refusal_in(const std::string& text) {
    for (const auto phrase : kRefusals) {
        const auto at = find_words(text, phrase);
        if (at == text.npos) {
            continue;
        }
        const auto from = text.rfind(". ", at);
        const auto begin = from == text.npos ? 0 : from + 2;
        const auto end = text.find(". ", at);
        return {.phrase = phrase,
                .sentence = text.substr(begin, end == text.npos ? end : end - begin)};
    }
    return {};
}

// The length of the code at `at`, which is a backtick: up to the next run of as many backticks, for
// one or two of them in the same paragraph. Just the backticks when nothing closes them.
std::size_t code_length(std::string_view body, std::size_t at) {
    const auto run = [body](std::size_t from) {
        return std::min(body.find_first_not_of('`', from), body.size()) - from;
    };
    const auto ticks = run(at);
    const auto end = ticks > 2 ? body.size()
                               : std::min({body.find("\n\n", at),
                                           body.find("\n\r\n", at), // as typed in a browser
                                           body.size()});
    for (auto next = body.find('`', at + ticks); next < end; next = body.find('`', next)) {
        const auto n = run(next);
        next += n;
        if (n == ticks) {
            return next - at;
        }
    }
    return ticks;
}

} // namespace

std::string visible_text(std::string_view body) {
    std::string out;
    out.reserve(body.size());
    for (std::size_t i = 0; i < body.size();) {
        if (body[i] == '`') { // code: a tag in it is what the reviewer talks about
            const auto length = code_length(body, i);
            out += body.substr(i, length);
            i += length;
            continue;
        }
        if (body.substr(i).starts_with("<!--")) {
            const auto end = body.find("-->", i + 4);
            i = end == std::string_view::npos ? body.size() : end + 3;
            continue;
        }
        // A tag, not `a < b` or `vector<int>`: a letter or `/` follows, and it is one of HTML's.
        if (body[i] == '<' && i + 1 < body.size()) {
            static constexpr std::array<std::string_view, 46> kTags{"a",
                                                                    "b",
                                                                    "blockquote",
                                                                    "br",
                                                                    "code",
                                                                    "dd",
                                                                    "del",
                                                                    "details",
                                                                    "div",
                                                                    "dl",
                                                                    "dt",
                                                                    "em",
                                                                    "h1",
                                                                    "h2",
                                                                    "h3",
                                                                    "h4",
                                                                    "h5",
                                                                    "h6",
                                                                    "hr",
                                                                    "i",
                                                                    "img",
                                                                    "ins",
                                                                    "kbd",
                                                                    "li",
                                                                    "ol",
                                                                    "p",
                                                                    "picture",
                                                                    "pre",
                                                                    "relative-time",
                                                                    "s",
                                                                    "samp",
                                                                    "small",
                                                                    "source",
                                                                    "span",
                                                                    "strong",
                                                                    "sub",
                                                                    "summary",
                                                                    "sup",
                                                                    "table",
                                                                    "tbody",
                                                                    "td",
                                                                    "th",
                                                                    "thead",
                                                                    "tr",
                                                                    "u",
                                                                    "ul"};
            const std::size_t name = i + (body[i + 1] == '/' ? 2 : 1);
            const auto stop = std::min(body.find_first_of(" \t\n/>", name), body.size());
            const auto close = body.find('>', stop);
            if (std::ranges::contains(kTags, body.substr(name, stop - name)) &&
                close != std::string_view::npos) {
                i = close + 1;
                continue;
            }
        }
        if (body.substr(i).starts_with("&nbsp;")) {
            out += ' ';
            i += 6;
            continue;
        }
        out += body[i++];
    }
    // Lines of blanks only, and more than one of them in a row, say nothing.
    std::string tidy;
    bool blank = true;
    for (std::size_t at = 0; at < out.size();) {
        const auto end = std::min(out.find('\n', at), out.size());
        const std::string_view line{out.data() + at, end - at};
        const bool empty = std::ranges::all_of(line, is_space);
        if (!empty) {
            tidy += line;
            tidy += '\n';
        } else if (!blank) {
            tidy += '\n';
        }
        blank = empty;
        at = end + 1;
    }
    while (!tidy.empty() && is_space(tidy.back())) {
        tidy.pop_back();
    }
    return tidy;
}

std::string refusal(std::string_view body) {
    return refusal_in(opening(body, kOpening)).sentence;
}

std::string out_of_quota(std::string_view body, bool reviewer) {
    static constexpr std::array<std::string_view, 6> kMarks{
        "rate limit", "usage limit", "review limit", "limit reached", "quota", "credits"};
    auto [phrase, sentence] = refusal_in(opening(body, kOpening));
    const bool quota = std::ranges::any_of(
        kMarks, [&sentence](auto mark) { return find_words(sentence, mark) != sentence.npos; });
    return quota && (reviewer || phrase.contains("review")) ? std::move(sentence) : std::string();
}

bool in_progress(std::string_view body) {
    const auto text = opening(body, kOpening);
    static constexpr std::array<std::string_view, 8> kMarks{"looking for bugs",
                                                            "back in a few minutes",
                                                            "again in a few minutes",
                                                            "currently processing",
                                                            "review in progress",
                                                            "review queued",
                                                            "analysing this pull request",
                                                            "analyzing this pull request"};
    return std::ranges::any_of(kMarks, [&text](auto mark) { return text.contains(mark); });
}

bool by_reviewer(std::string_view body) {
    static constexpr std::array<std::string_view, 8> kMarks{"code review",
                                                            "reviewed commit",
                                                            "last reviewed",
                                                            "review summary",
                                                            "reviewer's guide",
                                                            "review completed",
                                                            "review info",
                                                            "actionable comment"};
    const auto text = opening(body, 4000);
    return refusal_in(opening(body, kOpening)).phrase.contains("review") ||
           std::ranges::any_of(kMarks,
                               [&text](auto mark) { return find_words(text, mark) != text.npos; });
}

bool speaks_of_review(std::string_view body) {
    return !refusal(body).empty() || by_reviewer(body);
}

} // namespace lol::tools::forge
