#include "lol/store/kv.hpp"

#include "lol/store/sql.hpp"

namespace lol::store::kv {

using detail::guard;

Result<std::optional<std::string>> get(Db& db, std::string_view key) {
    return guard([&]() -> std::optional<std::string> {
        auto q = db.stmt("SELECT value FROM kv WHERE key = ?");
        q->bind(1, std::string(key));
        if (!q->executeStep()) {
            return std::nullopt;
        }
        return q->getColumn(0).getString();
    });
}

Result<void> set(Db& db, std::string_view key, std::string_view value) {
    return guard([&] {
        auto q = db.stmt("INSERT INTO kv (key, value) VALUES (?, ?) "
                         "ON CONFLICT (key) DO UPDATE SET value = excluded.value");
        q->bind(1, std::string(key));
        q->bind(2, std::string(value));
        q->exec();
    });
}

Result<void> erase(Db& db, std::string_view key) {
    return guard([&] {
        auto q = db.stmt("DELETE FROM kv WHERE key = ?");
        q->bind(1, std::string(key));
        q->exec();
    });
}

Result<bool> replace_if(Db& db,
                        std::string_view key,
                        const std::optional<std::string>& expected,
                        std::string_view value) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    auto current = get(db, key);
    if (!current) {
        return std::unexpected(current.error());
    }
    if (*current != expected) {
        return false;
    }
    if (auto written = set(db, key, value); !written) {
        return std::unexpected(written.error());
    }
    if (auto committed = txn->commit(); !committed) {
        return std::unexpected(committed.error());
    }
    return true;
}

} // namespace lol::store::kv
