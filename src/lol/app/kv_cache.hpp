#pragma once

#include "lol/provider/seams.hpp"
#include "lol/store/db.hpp"
#include "lol/update/self_update.hpp"

#include <mutex>

namespace lol::app {

// provider::KvCache on lol.db's kv table: probe results, catalogs and learned quirks survive
// restarts. Its own connection, serialised by a mutex (a Db is one thread at a time). A failed
// read is a miss and a failed write is logged: either costs one refetch later, never a run.
class DbKvCache final : public provider::KvCache {
public:
    explicit DbKvCache(store::Db db) : db_(std::move(db)) {}

    [[nodiscard]] std::optional<std::string> get(std::string_view key) override;
    void put(std::string_view key, std::string_view value) override;
    [[nodiscard]] bool replace_if(std::string_view key,
                                  const std::optional<std::string>& expected,
                                  std::string_view value) override;

private:
    std::mutex mutex_;
    store::Db db_;
};

// update::Kv (the passive update check's timestamp and answer, the tries at an update) on the same
// kv table.
class DbUpdateKv final : public update::Kv {
public:
    explicit DbUpdateKv(store::Db db) : db_(std::move(db)) {}

    [[nodiscard]] std::expected<std::optional<std::string>, update::Error>
    get(std::string_view key) override;
    [[nodiscard]] std::expected<void, update::Error> set(std::string_view key,
                                                         std::string_view value) override;
    [[nodiscard]] std::expected<bool, update::Error>
    replace_if(std::string_view key,
               const std::optional<std::string>& expected,
               std::string_view value) override;

private:
    std::mutex mutex_;
    store::Db db_;
};

} // namespace lol::app
