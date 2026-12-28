#pragma once

#include <string>
#include <string_view>

// What a reviewer wrote in a review body, a comment or a check's title, read for what it means:
// review bots say in prose, not in a field, that they did not review. Pure.
namespace lol::tools::forge {

// `body` as a reader sees it: HTML comments and tags gone, blank lines collapsed.
[[nodiscard]] std::string visible_text(std::string_view body);

// The sentence in which a bot says that it did not review (out of quota, rate limited, paused,
// skipped, too large, …), on one line; empty when it says no such thing. Only the start of a text
// counts: a real review also names files it did not look at, further down.
[[nodiscard]] std::string refusal(std::string_view body);

// The same sentence, when what a review bot lacks is quota: a rate or usage limit, credits. Empty
// else. A CI service says "out of credits" in the same words, and then no test ran: unless the
// writer is a `reviewer`, the words themselves have to say that a review did not come about.
[[nodiscard]] std::string out_of_quota(std::string_view body, bool reviewer = false);

// Only a review bot writes this: a review, word of one, or that there will be none. Being out of
// quota alone says nothing.
[[nodiscard]] bool by_reviewer(std::string_view body);

// A bot's placeholder: its review is on the way ("Looking for bugs? Check back in a few minutes").
[[nodiscard]] bool in_progress(std::string_view body);

// Is this a review, or word of one? A coverage or preview bot's comment is not.
[[nodiscard]] bool speaks_of_review(std::string_view body);

} // namespace lol::tools::forge
