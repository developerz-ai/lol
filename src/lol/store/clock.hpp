#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>

namespace lol::store {

// Everything time-dependent in the store takes a Now, so tests drive time with a fake clock
// instead of sleeping. Rows store unix milliseconds.
using TimePoint = std::chrono::system_clock::time_point;
using Now = std::function<TimePoint()>;

[[nodiscard]] inline Now system_now() {
    return [] { return std::chrono::system_clock::now(); };
}

[[nodiscard]] inline std::int64_t to_ms(TimePoint t) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count();
}

[[nodiscard]] inline TimePoint from_ms(std::int64_t ms) {
    return TimePoint{std::chrono::milliseconds{ms}};
}

// UTC calendar day of a time point, "YYYY-MM-DD": the key of usage_daily.
[[nodiscard]] std::string utc_day(TimePoint t);

} // namespace lol::store
