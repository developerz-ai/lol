#pragma once

// Exception-free field access over Boost.JSON for decoders: a missing or mistyped field reads as
// empty, so a provider that omits an optional field never throws on the hot path.

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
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

// Integers, and doubles that hold an integer (some providers send `12.0`). Anything outside
// the signed 64-bit range, fractional or non-finite is not an integer: nullopt.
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
        if (*u > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            return std::nullopt;
        }
        return static_cast<std::int64_t>(*u);
    }
    if (const auto* d = v->if_double()) {
        // 2^63 is exact as a double; the half-open range keeps the cast defined.
        constexpr double kLimit = 9223372036854775808.0;
        if (!std::isfinite(*d) || *d < -kLimit || *d >= kLimit || std::trunc(*d) != *d) {
            return std::nullopt;
        }
        return static_cast<std::int64_t>(*d);
    }
    return std::nullopt;
}

// Numbers, and numeric strings (OpenRouter prices are strings: "0.000003").
[[nodiscard]] std::optional<double> number_at(const boost::json::object& o, std::string_view key);

// The bytes boost::json::serialize gives. That one goes byte by byte from the first escape of a
// string to its end, so in any text of more than one line, and a request holds the whole history.
[[nodiscard]] std::string serialized(const boost::json::object& o);
[[nodiscard]] std::string serialized(const boost::json::value& v);

[[nodiscard]] inline bool bool_at(const boost::json::object& o, std::string_view key) {
    const auto* v = o.if_contains(key);
    return v != nullptr && v->is_bool() && v->get_bool();
}

} // namespace lol::provider::json
