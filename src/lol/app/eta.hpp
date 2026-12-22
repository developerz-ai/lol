#pragma once

#include <chrono>
#include <cstddef>
#include <optional>

namespace lol::app {

// How long a run still takes: what the last pulse said, else the pace of its items. Unset without
// evidence: a `?` is worth more than a wrong number. Every time is the run's own, pauses left out.
class Eta {
public:
    struct Estimate {
        std::chrono::seconds left{};
        std::chrono::seconds range{}; // ±, never more than `left`

        bool operator==(const Estimate&) const = default;
    };

    // `items` of the list were ticked off together at `at`.
    void finished(std::size_t items, std::chrono::seconds at);
    // The pulse's estimate, made at `at`: it counts down until its range is used up.
    void said(Estimate estimate, std::chrono::seconds at);

    // At `now`, with `items` of the list open.
    [[nodiscard]] std::optional<Estimate> left(int items, std::chrono::seconds now) const;
    // The same from the pace alone, which bounds what a pulse may say.
    [[nodiscard]] std::optional<Estimate> pace(int items, std::chrono::seconds now) const;

private:
    struct Pace {
        double item = 0;  // seconds an item takes, the latest counting most
        double apart = 0; // how far they are from it
    };

    std::optional<Pace> pace_;
    std::chrono::seconds last_{}; // when an item was last ticked off
    std::optional<Estimate> said_;
    std::chrono::seconds said_at_{};
};

} // namespace lol::app
