#pragma once

#include <boost/json/value.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What the judge's answer means: read from its text, and held to what the user asked for.
namespace lol::agent {

struct Evidence;

// What a verdict asked for and nobody owes: the done-when item it was about (empty: none) and the
// judge's words for what is open.
struct LeftOpen {
    std::string item{};
    std::string what{};
    bool operator==(const LeftOpen&) const = default;
};

struct Verdict {
    bool met = false;
    std::vector<std::string> gaps;
    bool progress = false;
    bool progress_said = false; // the judge wrote `progress`; else `progress` is a default
    // Not met, and the goal needs the result of something that still runs; unset: the judge did not
    // say.
    std::optional<bool> wait{};
    bool answer = false; // the goal asks for an answer only, says the judge

    // Which call proved which done-when item: `"proved": [{"item": 1, "call": 37}]`, the item by
    // its number in the list (or its text), the call by its `#n` in the evidence.
    struct Proof {
        std::size_t item = 0; // 1-based; 0: by text
        std::string text{};
        std::uint64_t call = 0;
        bool operator==(const Proof&) const = default;
    };

    std::vector<Proof> proved{};
    // The done-when items (from 1) that no words of the user ask for: the agent's own wishes.
    std::vector<std::size_t> wishes{};
    // Those that the user's words ask for and, says the judge, no call proves.
    std::vector<std::size_t> unproved{};

    // The words that ask for an item, as the judge copied them.
    struct Asked {
        std::size_t item = 0;
        std::string words{};
        bool operator==(const Asked&) const = default;
    };

    std::vector<Asked> asked{};
    std::vector<LeftOpen> dropped{}; // what without_wishes() took out
};

// The judge's JSON, tolerant of prose or a code fence around it.
[[nodiscard]] std::expected<Verdict, std::string> parse_verdict(std::string_view text);
// Every whole JSON object and array in an answer, in order, a comma behind a last item forgiven.
// Prose around them may hold braces of its own; what is nested in one is no value of its own.
[[nodiscard]] std::vector<boost::json::value> json_in(std::string_view text);

// Without the gaps that cost the user a round for nothing they asked for (contracts § 4, "Whose
// words"): a wish of the agent's own, as the judge says; a look with a browser this machine does
// not have; and what was sent back once and no words of the user ask for. With no gap left the goal
// is met, unless there is something to wait for, or an item the user asked for has no proof: then
// that is the gap. A data file of the user's that changed is always one, and so is a check that the
// run broke, unless that browser is all it lacks.
[[nodiscard]] Verdict without_wishes(Verdict verdict,
                                     std::string_view goal,
                                     const std::vector<std::string>& done_when,
                                     const Evidence& evidence);
// Adds what `verdict` dropped to `open`, one thing once, and takes out what it says is proved by
// now: `done_when` is the list it was asked about.
void keep_open(std::vector<LeftOpen>& open,
               const Verdict& verdict,
               const std::vector<std::string>& done_when);
// What a `met` leaves open, for the end of the report; empty when nothing was dropped.
[[nodiscard]] std::string left_open(const std::vector<LeftOpen>& open);

} // namespace lol::agent
