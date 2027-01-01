#pragma once

// The one line by which the user lets a merge go past what stands against it (09 § Guards,
// contracts § 3b). No other words of theirs do, and none of a model's: free text was read once, and
// "I don't want you to merge it although it is red" merged.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::guards {

struct MergeAsked {
    std::int64_t pr = 0;
    bool checks = false;  // although it is red
    bool reviews = false; // although a thread is open or changes are requested

    bool operator==(const MergeAsked&) const = default;
};

// The line to type: `merge #7 although it is red`, `merge #7 although its review is open` or
// `merge #7 although it is red and its review is open`.
[[nodiscard]] std::string merge_line(const MergeAsked& asked);

// What `typed` lets pass when all of it is such a line, in any case, with blanks around it or a
// full stop behind it; nullopt: nothing.
[[nodiscard]] std::optional<MergeAsked> merge_asked(std::string_view typed);

// What the user's lines let pass by now. They hold until the user types anything else.
class MergesAsked {
public:
    // The user's next line, whole. Empty: one that they did not type alone (a paste, a file), took
    // back, or an Esc.
    void typed(std::string_view line);
    [[nodiscard]] std::optional<MergeAsked> of(std::int64_t pr) const;

private:
    std::vector<MergeAsked> lines_;
};

} // namespace lol::guards
