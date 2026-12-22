#pragma once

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

// An estimate: `~40m`, `~1h10m`, or `?` when there is none yet. With a `range` (±) of more than a
// quarter of it, from when to when: `20m–1h`, `<1h` when it may land any minute.
[[nodiscard]] std::string eta(std::optional<std::chrono::seconds> d,
                              std::optional<std::chrono::seconds> range = {});

// Dollars: $0.84 · $3.10 · $41 (no cents from $100 up); `<$0.01` below a cent.
[[nodiscard]] std::string money(double usd);

// Whole dollars, rounded, for tight spots: `$3`, `$120`; `<$1` below a dollar.
[[nodiscard]] std::string money_short(double usd);

// How long ago, for pickers: `just now` · `12 min ago` · `3 h ago` · `yesterday` · `5 days ago`.
[[nodiscard]] std::string ago(std::chrono::seconds d);

// A model ref for a glance: `opus` for `openrouter/anthropic/opus`, the part after the last `/`.
[[nodiscard]] std::string_view model(std::string_view ref);

// Wall-clock `hh:mm` of a system time, local zone.
[[nodiscard]] std::string clock_hm(std::chrono::system_clock::time_point t);

} // namespace lol::ui::show
