#include "lol/provider/store_bridge.hpp"

#include "lol/store/catalog.hpp"
#include "lol/store/kv.hpp"

#include <utility>
#include <vector>

namespace lol::provider {

namespace {

Error store_error(const store::Error& error) {
    return Error{.kind = ErrorKind::store, .message = "lol.db: " + error.message};
}

} // namespace

std::optional<std::string> StoreKv::get(std::string_view key) {
    auto value = store::kv::get(db_, key);
    if (!value) {
        last_error_ = std::move(value.error());
        return std::nullopt;
    }
    return std::move(*value);
}

void StoreKv::put(std::string_view key, std::string_view value) {
    if (auto done = store::kv::set(db_, key, value); !done) {
        last_error_ = std::move(done.error());
    }
}

boost::asio::awaitable<std::expected<bool, Error>>
refresh_catalog(Catalog& catalog,
                store::Db& db,
                std::string profile,
                std::span<const Endpoint> endpoints,
                SystemTime now) {
    for (const auto& endpoint : endpoints) {
        if (endpoint.profile != profile) {
            co_return std::unexpected(Error{.kind = ErrorKind::config,
                                            .message = "provider \"" + endpoint.name +
                                                       "\" is not in profile \"" + profile + "\"",
                                            .provider = endpoint.name});
        }
    }
    const auto stale = store::catalog::stale(db, profile, now);
    if (!stale) {
        co_return std::unexpected(store_error(stale.error()));
    }
    if (!*stale) {
        co_return false;
    }
    std::vector<store::catalog::Model> models;
    for (const auto& endpoint : endpoints) {
        auto listed = co_await catalog.models(endpoint);
        if (!listed) {
            co_return std::unexpected(std::move(listed.error()));
        }
        for (const auto& m : listed->models) {
            const auto& price = m.pricing;
            models.push_back(store::catalog::Model{
                .provider = endpoint.name,
                .id = m.id,
                .context = m.context,
                .price_in = price ? std::optional{price->in} : std::nullopt,
                .price_out = price ? std::optional{price->out} : std::nullopt,
            });
        }
    }
    if (auto put = store::catalog::put(db, profile, models, now); !put) {
        co_return std::unexpected(store_error(put.error()));
    }
    co_return true;
}

} // namespace lol::provider
