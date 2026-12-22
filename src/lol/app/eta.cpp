#include "lol/app/eta.hpp"

#include <algorithm>
#include <cmath>

namespace lol::app {

namespace {

constexpr double kNewest = 0.3; // the weight of the latest item

// Items ticked off before that are the list being made, or work done before it was: no pace.
constexpr std::chrono::seconds kEvidence{60};

std::chrono::seconds rounded(double seconds) {
    return std::chrono::seconds{std::llround(seconds)};
}

} // namespace

void Eta::finished(std::size_t items, std::chrono::seconds at) {
    const auto took = static_cast<double>(std::max(at - last_, std::chrono::seconds{0}).count()) /
                      static_cast<double>(std::max<std::size_t>(items, 1));
    if (at < kEvidence) {
        return; // their time counts for the next one
    }
    if (!pace_) {
        pace_ = {.item = took, .apart = took / 2}; // one time says little of the next
    } else {
        pace_->apart += kNewest * (std::abs(took - pace_->item) - pace_->apart);
        pace_->item += kNewest * (took - pace_->item);
    }
    last_ = at;
}

void Eta::said(Estimate estimate, std::chrono::seconds at) {
    said_ = estimate;
    said_at_ = at;
}

std::optional<Eta::Estimate> Eta::left(int items, std::chrono::seconds now) const {
    if (said_) {
        const auto passed = now - said_at_;
        const auto most = said_->left + said_->range - passed;
        const auto least = std::max(said_->left - said_->range - passed, std::chrono::seconds{0});
        if (most > std::chrono::seconds{0}) {
            return Estimate{.left = (most + least) / 2, .range = (most - least) / 2};
        }
    }
    return pace(items, now);
}

std::optional<Eta::Estimate> Eta::pace(int items, std::chrono::seconds now) const {
    if (!pace_ || items <= 0) {
        return std::nullopt;
    }
    const auto open = static_cast<double>(std::max(now - last_, std::chrono::seconds{0}).count());
    // What has taken longer than the others is not about to end: half as long again, at least.
    const auto this_one = std::max(pace_->item - open, open / 2);
    const auto left = this_one + (pace_->item * (items - 1));
    const auto range = (pace_->apart * std::sqrt(items)) + std::max(open - pace_->item, 0.0);
    return Estimate{.left = rounded(left), .range = rounded(std::min(range, left))};
}

} // namespace lol::app
