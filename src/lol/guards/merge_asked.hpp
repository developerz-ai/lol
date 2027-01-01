#pragma once

// A merge that the user's own words ask for although something stands against it: "merge #7
// although it is red" (09 § Guards, contracts § 3b). lol merges past a red check or an open thread
// on no other word than theirs, and never on a model's.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lol::guards {

struct MergeAsked {
    std::string words{};             // the sentence, as typed
    std::vector<std::int64_t> prs{}; // those it names; empty: the one at hand
    bool checks = false;             // although CI is red, or not over
    bool reviews = false;            // although a thread is open or changes are requested
};

// What the user's line says of it in the end. `forbids`: it takes back what an earlier line asked
// for ("don't merge it").
struct MergeWords {
    std::vector<MergeAsked> asked{};
    bool forbids = false;
};

// Only an order counts, and only one that says what stands against the merge: "merge it" alone asks
// for none of this, "merge it anyway" does not say what it is about, and "merge it once CI is
// green, even if that fails first" has a condition. Of what is not understood the refusal names the
// line to type. What was piped in with the request is not the user's.
[[nodiscard]] MergeWords merge_words(std::string_view text);

} // namespace lol::guards
