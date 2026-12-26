#include "lol/app/kv_cache.hpp"

#include "lol/app/log.hpp"
#include "lol/store/kv.hpp"

namespace lol::app {

std::optional<std::string> DbKvCache::get(std::string_view key) {
    const std::scoped_lock lock(mutex_);
    auto value = store::kv::get(db_, key);
    if (!value) {
        log::warn("kv get {}: {}", key, value.error().message);
        return std::nullopt;
    }
    return std::move(*value);
}

void DbKvCache::put(std::string_view key, std::string_view value) {
    const std::scoped_lock lock(mutex_);
    if (auto ok = store::kv::set(db_, key, value); !ok) {
        log::warn("kv put {}: {}", key, ok.error().message);
    }
}

bool DbKvCache::replace_if(std::string_view key,
                           const std::optional<std::string>& expected,
                           std::string_view value) {
    const std::scoped_lock lock(mutex_);
    auto replaced = store::kv::replace_if(db_, key, expected, value);
    if (!replaced) {
        log::warn("kv replace {}: {}", key, replaced.error().message);
    }
    return replaced.value_or(false);
}

namespace {

update::Error io_error(const store::Error& e) {
    return update::Error{.code = update::Code::io, .message = e.message, .fix = e.fix};
}

} // namespace

std::expected<std::optional<std::string>, update::Error> DbUpdateKv::get(std::string_view key) {
    const std::scoped_lock lock(mutex_);
    auto value = store::kv::get(db_, key);
    if (!value) {
        return std::unexpected(io_error(value.error()));
    }
    return std::move(*value);
}

std::expected<void, update::Error> DbUpdateKv::set(std::string_view key, std::string_view value) {
    const std::scoped_lock lock(mutex_);
    if (auto ok = store::kv::set(db_, key, value); !ok) {
        return std::unexpected(io_error(ok.error()));
    }
    return {};
}

std::expected<bool, update::Error> DbUpdateKv::replace_if(
    std::string_view key, const std::optional<std::string>& expected, std::string_view value) {
    const std::scoped_lock lock(mutex_);
    return store::kv::replace_if(db_, key, expected, value).transform_error(io_error);
}

} // namespace lol::app
