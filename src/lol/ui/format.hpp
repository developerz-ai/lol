#pragma once

#include "lol/ui/style.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// The number formats every UI surface shares (status line, agent rows, pulse, reports, titles).
namespace lol::ui::show {

// Token counts with at most 3 significant digits: 950 · 12.4k · 239k · 2.4M · 1.1B · 3T.
[[nodiscard]] std::string tokens(std::uint64_t n);

// Elapsed time, coarse: 45s · 28m · 1h05m · 2d03h.
[[nodiscard]] std::string duration(std::chrono::seconds d);

// An estimate: `~40m`, `~1h10m`, or `?` when there is none yet.
[[nodiscard]] std::string eta(std::optional<std::chrono::seconds> d);

// Dollars: $0.84 · $3.10 · $41 (no cents from $100 up); `<$0.01` below a cent.
[[nodiscard]] std::string money(double usd);

// Whole dollars, rounded, for tight spots: `$3`, `$120`; `<$1` below a dollar.
[[nodiscard]] std::string money_short(double usd);

// How long ago, for pickers: `just now` · `12 min ago` · `3 h ago` · `yesterday` · `5 days ago`.
[[nodiscard]] std::string ago(std::chrono::seconds d);

// Wall-clock `hh:mm` (and `hh:mm:ss`) of a system time, local zone.
[[nodiscard]] std::string clock_hm(std::chrono::system_clock::time_point t);
[[nodiscard]] std::string clock_hms(std::chrono::system_clock::time_point t);

// One log line (10-ui § Log line anatomy): `[<model> <agent> <step> <hh:mm:ss>] <text>`,
// agent coloured, step magenta, time dim. `step` may be empty.
// `{}` keeps GCC's -Wmissing-field-initializers quiet for designated initializers that
// leave fields out; clang-tidy calls it redundant.
// NOLINTBEGIN(readability-redundant-member-init)
struct LogLine {
    std::string_view model{};
    std::string_view agent{};
    std::string_view step{};
    std::string_view time{};
    std::string_view text{};
};

// NOLINTEND(readability-redundant-member-init)

[[nodiscard]] std::string log_line(const LogLine& line, const Style& style);

} // namespace lol::ui::show
