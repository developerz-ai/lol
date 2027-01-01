#include "lol/guards/merge_asked.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <utility>

namespace lol::guards {

std::string merge_line(const MergeAsked& asked) {
    return std::format("merge #{} although {}{}{}",
                       asked.pr,
                       asked.checks ? "it is red" : "",
                       asked.checks && asked.reviews ? " and " : "",
                       asked.reviews ? "its review is open" : "");
}

std::optional<MergeAsked> merge_asked(std::string_view typed) {
    constexpr std::string_view kBlank = " \t\r\n";
    constexpr std::string_view kStart = "merge #";
    const auto from = std::min(typed.find_first_not_of(kBlank), typed.size());
    std::string line(typed.substr(from, typed.find_last_not_of(kBlank) + 1 - from));
    std::ranges::transform(
        line, line.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (line.ends_with('.')) {
        line.pop_back();
    }
    if (!line.starts_with(kStart)) {
        return std::nullopt;
    }
    MergeAsked asked;
    (void)std::from_chars(
        line.data() + kStart.size(), line.data() + line.size(), asked.pr); // no number: stays 0
    for (const auto& [checks, reviews] :
         {std::pair{true, false}, std::pair{false, true}, std::pair{true, true}}) {
        asked.checks = checks;
        asked.reviews = reviews;
        if (asked.pr > 0 && line == merge_line(asked)) {
            return asked;
        }
    }
    return std::nullopt;
}

void MergesAsked::typed(std::string_view line) {
    if (const auto asked = merge_asked(line)) {
        lines_.push_back(*asked);
    } else {
        lines_.clear();
    }
}

std::optional<MergeAsked> MergesAsked::of(std::int64_t pr) const {
    std::optional<MergeAsked> out;
    for (const auto& line : lines_) {
        if (line.pr == pr) {
            out = MergeAsked{.pr = pr,
                             .checks = line.checks || (out && out->checks),
                             .reviews = line.reviews || (out && out->reviews)};
        }
    }
    return out;
}

} // namespace lol::guards
