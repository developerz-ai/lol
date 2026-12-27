#pragma once

#include "lol/ui/style.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Whose accounts serve the models behind a gateway, and how they stand: the headings of `/model`
// and the pool in `/usage`.
namespace lol::ui {

// NOLINTBEGIN(readability-redundant-member-init)
struct SourceWindow {
    std::string name{}; // the gateway's word: `five_hour`, `seven_day`
    double used = 0;    // 0..1
    std::optional<std::chrono::system_clock::time_point> resets_at{};
    std::optional<double> limit_usd{}; // a cap on spending, with `left_usd`
    std::optional<double> left_usd{};
};

// One vendor's accounts at the gateway (provider::PoolSource, which `ui` may not include).
struct SourceFacts {
    std::string id{};      // `openai-oauth`
    std::string billing{}; // `subscription`, `metered`, `free`; empty = not said
    int accounts = 0;
    int ready = 0;
    int cooling = 0;
    int exhausted = 0;
    int needs_login = 0;
    int disabled = 0;
    std::optional<std::chrono::system_clock::time_point> back_at{}; // the first cooling one
    std::vector<SourceWindow> windows{};
    std::int64_t tokens_today = 0;
    std::optional<double> cost_today{}; // unset = not known
};

// NOLINTEND(readability-redundant-member-init)

// What people call a gateway's source: `ChatGPT` for `openai-oauth`; an id nobody knows as it is.
[[nodiscard]] std::string_view source_name(std::string_view id) noexcept;

// How a billing class is called: `subscription`, `API` for metered, `free`; any other as it is.
[[nodiscard]] std::string_view billing_word(std::string_view billing) noexcept;

// Whose accounts serve a model, for a glance: `sub`, `free`, else the one that sells it by the
// token (`openrouter`; `api` when the gateway does not name it). Empty when it does not say.
[[nodiscard]] std::string_view served_by(std::string_view billing,
                                         std::string_view source) noexcept;

// The heading of what is billed so: `subscriptions`, else billing_word().
[[nodiscard]] std::string_view billing_title(std::string_view billing) noexcept;

// Where it stands in a list: what is paid for already, then what each token costs, then free.
[[nodiscard]] int billing_rank(std::string_view billing) noexcept;

// `2 of 2 ready · 5h 38% used, resets 14:05 · week 61% · 1.2M tok today`, `$185 of $200 left,
// resets 1 Jan`, `cooling until 13:13`, `needs login`, `out of credit`: what matters most first,
// and nothing about what is not known.
// Tokens for a plan, as its dollars are no bill; elsewhere dollars, where they are known.
[[nodiscard]] std::string source_state(const SourceFacts& source,
                                       std::chrono::system_clock::time_point now);

// The same facts as rows under `subscriptions`, `API` and `free` (`pool` where the gateway does
// not say how it is billed). A row too long goes on in the next: no fact is lost.
[[nodiscard]] std::vector<std::string> source_rows(std::span<const SourceFacts> sources,
                                                   std::chrono::system_clock::time_point now,
                                                   std::size_t width,
                                                   const Style& style);

} // namespace lol::ui
