#include "lol/store/catalog.hpp"

#include "lol/store/sql.hpp"

#include <chrono>

namespace lol::store::catalog {

using detail::guard;

namespace {

void bind_price(SQLite::Statement& q, int index, std::optional<double> price) {
    if (price) {
        q.bind(index, *price);
    } else {
        q.bind(index);
    }
}

std::optional<double> price_of(const SQLite::Column& column) {
    if (column.isNull()) {
        return std::nullopt;
    }
    return column.getDouble();
}

} // namespace

Result<void>
put(Db& db, std::string_view profile, const std::vector<Model>& models, TimePoint now) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    auto written = guard([&] {
        auto clear = db.stmt("DELETE FROM catalog WHERE profile = ?");
        clear->bind(1, std::string(profile));
        clear->exec();
        for (const Model& m : models) {
            auto q = db.stmt("INSERT OR REPLACE INTO catalog (profile, provider, model_id, "
                             "context, price_in, price_out, fetched_at) "
                             "VALUES (?, ?, ?, ?, ?, ?, ?)");
            q->bind(1, std::string(profile));
            q->bind(2, m.provider);
            q->bind(3, m.id);
            q->bind(4, m.context);
            bind_price(*q, 5, m.price_in);
            bind_price(*q, 6, m.price_out);
            q->bind(7, to_ms(now));
            q->exec();
        }
    });
    if (!written) {
        return written;
    }
    return txn->commit();
}

Result<std::vector<Model>> list(Db& db, std::string_view profile) {
    return guard([&] {
        auto q = db.stmt("SELECT provider, model_id, context, price_in, price_out FROM catalog "
                         "WHERE profile = ? ORDER BY provider, model_id");
        q->bind(1, std::string(profile));
        std::vector<Model> models;
        while (q->executeStep()) {
            models.push_back(Model{.provider = q->getColumn(0).getString(),
                                   .id = q->getColumn(1).getString(),
                                   .context = q->getColumn(2).getInt64(),
                                   .price_in = price_of(q->getColumn(3)),
                                   .price_out = price_of(q->getColumn(4))});
        }
        return models;
    });
}

Result<std::optional<TimePoint>> fetched_at(Db& db, std::string_view profile) {
    return guard([&]() -> std::optional<TimePoint> {
        auto q = db.stmt("SELECT MIN(fetched_at) FROM catalog WHERE profile = ?");
        q->bind(1, std::string(profile));
        if (!q->executeStep() || q->getColumn(0).isNull()) {
            return std::nullopt;
        }
        return from_ms(q->getColumn(0).getInt64());
    });
}

Result<bool> stale(Db& db, std::string_view profile, TimePoint now) {
    auto at = fetched_at(db, profile);
    if (!at) {
        return std::unexpected(at.error());
    }
    const std::optional<TimePoint> when = *at;
    return !when.has_value() || now - *when > std::chrono::hours(24);
}

} // namespace lol::store::catalog
