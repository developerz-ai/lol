#pragma once

// How much a model is asked to think, and what becomes of that on a model that knows fewer levels.

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace lol::provider {

// lol picks `high` at most by itself: the two above it are the user's to ask for (`/effort`).
enum class Reasoning : std::uint8_t { off, low, medium, high, xhigh, max };
// By its number, as the user types it and as a vendor calls it.
inline constexpr std::array<std::string_view, 6> kReasoningNames{
    "off", "low", "medium", "high", "xhigh", "max"};

[[nodiscard]] constexpr std::string_view name_of(Reasoning level) noexcept {
    return kReasoningNames.at(std::to_underlying(level));
}

[[nodiscard]] constexpr std::optional<Reasoning> reasoning_from(std::string_view word) noexcept {
    const auto* const at = std::ranges::find(kReasoningNames, word);
    return at == kReasoningNames.end()
               ? std::nullopt
               : std::optional{static_cast<Reasoning>(at - kReasoningNames.begin())};
}

// The level a model that takes `levels` (as its list says; empty: not said) is asked for: over
// `high` only one it is known to take, as another is a 400. Up to `high` the Quirks fit the word.
[[nodiscard]] constexpr Reasoning within(Reasoning wanted,
                                         std::span<const Reasoning> levels) noexcept {
    while (wanted > Reasoning::high && !std::ranges::contains(levels, wanted)) {
        wanted = static_cast<Reasoning>(std::to_underlying(wanted) - 1);
    }
    return wanted;
}

} // namespace lol::provider
