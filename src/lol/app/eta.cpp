#include "lol/app/eta.hpp"

#include <algorithm>
#include <cmath>

namespace lol::app {

namespace {

constexpr double kNewest = 0.3; // the weight of the latest item

// One of the open items may take this many times what the others did, as the last of a list (a
// gate, a PR) often does. Of 2,500 simulated runs whose last item was twice as big, the end lay
// past the range in 24 % of the looks with this and in 37 % without.
constexpr double kBiggest = 3;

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
    const auto rest_of = [&](double item) { return std::max(item - open, open / 2); };
    const auto others = pace_->item * (items - 1);
    const auto left = rest_of(pace_->item) + others;
    const auto apart =
        std::min((pace_->apart * std::sqrt(items)) + std::max(open - pace_->item, 0.0), left);
    const auto least = left - apart;
    const auto most = std::max(left + apart, rest_of(kBiggest * pace_->item) + others);
    return Estimate{.left = rounded((most + least) / 2), .range = rounded((most - least) / 2)};
}

} // namespace lol::app
