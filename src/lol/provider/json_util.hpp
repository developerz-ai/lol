#pragma once

// Exception-free field access over Boost.JSON for decoders: a missing or mistyped field reads as
// empty, so a provider that omits an optional field never throws on the hot path.

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>

#include <cstdint>
#include <optional>
#include <string_view>

namespace lol::provider::json {

[[nodiscard]] inline const boost::json::object* object_at(const boost::json::object& o,
                                                          std::string_view key) {
    const auto* v = o.if_contains(key);
    return v != nullptr ? v->if_object() : nullptr;
}

[[nodiscard]] inline const boost::json::array* array_at(const boost::json::object& o,
                                                        std::string_view key) {
    const auto* v = o.if_contains(key);
    return v != nullptr ? v->if_array() : nullptr;
}

[[nodiscard]] inline std::string_view string_at(const boost::json::object& o,
                                                std::string_view key) {
    const auto* v = o.if_contains(key);
    if (v == nullptr) {
        return {};
    }
    const auto* s = v->if_string();
    return s != nullptr ? std::string_view{*s} : std::string_view{};
}

// Integers, and doubles that hold an integer (some providers send `12.0`).
[[nodiscard]] inline std::optional<std::int64_t> int_at(const boost::json::object& o,
                                                        std::string_view key) {
    const auto* v = o.if_contains(key);
    if (v == nullptr) {
        return std::nullopt;
    }
    if (const auto* i = v->if_int64()) {
        return *i;
    }
    if (const auto* u = v->if_uint64()) {
        return static_cast<std::int64_t>(*u);
    }
    if (const auto* d = v->if_double()) {
        return static_cast<std::int64_t>(*d);
    }
    return std::nullopt;
}

// Numbers, and numeric strings (OpenRouter prices are strings: "0.000003").
[[nodiscard]] std::optional<double> number_at(const boost::json::object& o, std::string_view key);

[[nodiscard]] inline bool bool_at(const boost::json::object& o, std::string_view key) {
    const auto* v = o.if_contains(key);
    return v != nullptr && v->is_bool() && v->get_bool();
}

} // namespace lol::provider::json
