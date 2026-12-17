#pragma once

// Public documents lol reads facts from (models.dev): fetched without a key, kept in lol.db as a
// digest of what lol needs, asked again with their ETag so an unchanged one costs a 304. Old
// data is never thrown away: how old is too old is the caller's decision.

#include "lol/provider/error.hpp"
#include "lol/provider/seams.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace lol::provider {

struct PublicDoc {
    std::string_view key{}; // in the cache; holds the digest's format version
    std::string_view url{};
    std::string_view name{}; // for errors
    // The part of the body lol keeps; an error when the document is not what it was.
    std::expected<std::string, std::string> (*digest)(std::string_view body) = nullptr;
};

struct DocCopy {
    std::string digest{};
    SystemTime fetched{}; // when the source last confirmed it
};

// The cached copy, however old.
[[nodiscard]] std::optional<DocCopy> cached_doc(KvCache& cache, const PublicDoc& doc);

// Asks the source. Its copy stays as it was when that fails.
[[nodiscard]] boost::asio::awaitable<std::expected<DocCopy, Error>>
fetch_doc(Transport& transport, KvCache& cache, const Clock& clock, PublicDoc doc);

// Single-flight across lol processes: true for one caller, who may refresh `what` now. False
// while another may be at it, or did it (or failed to) less than two minutes ago.
[[nodiscard]] bool claim_refresh(KvCache& cache, SystemTime now, std::string_view what);

} // namespace lol::provider
