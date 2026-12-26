#include "lol/app/eta.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <optional>

using namespace lol::app;
using namespace std::chrono_literals;

namespace {

std::optional<std::chrono::seconds> left_of(const std::optional<Eta::Estimate>& estimate) {
    return estimate ? std::optional{estimate->left} : std::nullopt;
}

// The end of the range; -1 without an estimate.
std::chrono::seconds most_of(const std::optional<Eta::Estimate>& estimate) {
    return estimate ? estimate->left + estimate->range : -1s;
}

// The range as a part of what is left; -1 without an estimate.
std::int64_t percent_of(const std::optional<Eta::Estimate>& estimate) {
    return estimate ? estimate->range * 100 / estimate->left : -1;
}

} // namespace

TEST_CASE("app eta: no evidence is no number", "[app]") {
    Eta eta;
    CHECK_FALSE(eta.left(3, 20min)); // nothing finished
    eta.finished(2, 9s);             // two items ticked off in seconds say nothing of the third
    CHECK_FALSE(eta.left(1, 9s));
    CHECK_FALSE(eta.left(1, 30min));
    eta.finished(1, 31min);
    CHECK(eta.left(1, 31min));
    CHECK_FALSE(eta.left(0, 31min)); // all ticked off: what still runs has no item
}

TEST_CASE("app eta: the open item's time counts, and an overrun makes it longer", "[app]") {
    Eta eta;
    eta.finished(1, 10min);
    CHECK(most_of(eta.left(3, 10min)) == 50min); // one of the three may take three times as long
    CHECK(most_of(eta.left(3, 14min)) == 46min);
    // It never sits at a minute: an item three times over its time is not about to be done.
    CHECK(eta.left(1, 40min) == Eta::Estimate{.left = 15min, .range = 15min});
}

TEST_CASE("app eta: a last item three times as big as the others is in the range", "[app]") {
    Eta eta;
    for (const auto at : {5min, 10min, 15min, 20min}) {
        eta.finished(1, at);
    }
    // It ends at 35 min: at no look before that was the range over sooner.
    for (auto now = 20min; now < 35min; ++now) {
        INFO(now.count() << " min in");
        CHECK(now + most_of(eta.left(1, now)) >= 35min);
    }
    // With much left it counts for little: the estimate stays one number (show::eta).
    CHECK(percent_of(eta.left(20, 20min)) < 25);
}

TEST_CASE("app eta: the range is how much the items' times differ", "[app]") {
    Eta same;
    Eta mixed;
    for (const auto at : {10min, 20min, 30min, 40min, 50min, 60min}) {
        same.finished(1, at);
    }
    for (const auto at : {2min, 20min, 22min, 40min, 42min, 60min}) {
        mixed.finished(1, at);
    }
    const auto even = percent_of(same.left(4, 60min));
    CHECK(even >= 0);
    CHECK(even < 25);
    const auto uneven = percent_of(mixed.left(4, 60min));
    CHECK(uneven > 25);
    CHECK(uneven <= 100);
}

TEST_CASE("app eta: a pulse's estimate counts down within its range, then the pace is back",
          "[app]") {
    Eta eta;
    eta.finished(1, 10min);
    eta.said({.left = 40min, .range = 10min}, 12min);
    CHECK(eta.left(3, 12min) == Eta::Estimate{.left = 40min, .range = 10min});
    CHECK(eta.left(3, 22min) == Eta::Estimate{.left = 30min, .range = 10min});
    CHECK(eta.left(3, 57min) == Eta::Estimate{.left = 150s, .range = 150s}); // 0 to 5 min
    CHECK(eta.left(3, 62min) == eta.pace(3, 62min));
    // Good for a run without a list, too.
    Eta bare;
    bare.said({.left = 40min, .range = 0s}, 0s);
    CHECK(left_of(bare.left(0, 10min)) == 30min);
    CHECK_FALSE(bare.left(0, 60min));
}
