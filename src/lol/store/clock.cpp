#include "lol/store/clock.hpp"

#include <format>

namespace lol::store {

std::string utc_day(TimePoint t) {
    const std::chrono::year_month_day ymd{std::chrono::floor<std::chrono::days>(t)};
    return std::format("{:%F}", ymd);
}

} // namespace lol::store
