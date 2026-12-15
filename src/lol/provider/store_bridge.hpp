#pragma once

// The provider layer on lol.db: the KvCache that quirks, probes and the catalog persist through,
// and the 24 h refetch of a profile's model list into store::catalog (what /model lists).

#include "lol/provider/catalog.hpp"
#include "lol/provider/endpoint.hpp"
#include "lol/provider/error.hpp"
#include "lol/provider/seams.hpp"
#include "lol/store/db.hpp"
#include "lol/store/error.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace lol::provider {

// KvCache over the kv table. A cache has no error channel: a failed read is a miss and a failed
// write leaves the cache cold, and either is kept in last_error() for the caller to log.
// Not thread-safe, like the Db it borrows (one connection per thread).
class StoreKv final : public KvCache {
public:
    explicit StoreKv(store::Db& db) : db_(db) {}

    [[nodiscard]] std::optional<std::string> get(std::string_view key) override;
    void put(std::string_view key, std::string_view value) override;

    [[nodiscard]] const std::optional<store::Error>& last_error() const { return last_error_; }

private:
    store::Db& db_;
    std::optional<store::Error> last_error_{};
};

// Refetches the profile's model list into store::catalog when store::catalog::stale() says so
// (missing or older than 24 h), through Catalog::models() of each endpoint. Returns whether it
// fetched. Every endpoint must belong to `profile`. A failed listing leaves the stored list as it
// was: a partial list would hide models until the next refetch a day later.
[[nodiscard]] boost::asio::awaitable<std::expected<bool, Error>>
refresh_catalog(Catalog& catalog,
                store::Db& db,
                std::string profile,
                std::span<const Endpoint> endpoints,
                SystemTime now);

} // namespace lol::provider
