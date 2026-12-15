#pragma once

#include "lol/store/clock.hpp"
#include "lol/store/db.hpp"
#include "lol/store/error.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Cache of each profile's model list (/v1/models): ids, context windows, prices when published
// (contracts § 7). Refetched lazily by /model once older than 24 h.
namespace lol::store::catalog {

struct Model {
    std::string provider;
    std::string id;
    std::int64_t context = 0;
    std::optional<double> price_in;  // USD per million input tokens
    std::optional<double> price_out; // USD per million output tokens
};

// Replaces the profile's whole list in one transaction, stamped with now.
[[nodiscard]] Result<void>
put(Db& db, std::string_view profile, const std::vector<Model>& models, TimePoint now);

[[nodiscard]] Result<std::vector<Model>> list(Db& db, std::string_view profile);

// When the profile's list was fetched; nullopt when never.
[[nodiscard]] Result<std::optional<TimePoint>> fetched_at(Db& db, std::string_view profile);

// True when the list is missing or older than 24 h.
[[nodiscard]] Result<bool> stale(Db& db, std::string_view profile, TimePoint now);

} // namespace lol::store::catalog
