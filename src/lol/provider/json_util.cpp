#include "lol/provider/json_util.hpp"

#include "lol/provider/json_writer.hpp"

#include <charconv>
#include <system_error>
#include <utility>

namespace lol::provider::json {

std::string serialized(const boost::json::object& o) {
    Writer out;
    out.value(o);
    return std::move(out).take();
}

std::string serialized(const boost::json::value& v) {
    Writer out;
    out.value(v);
    return std::move(out).take();
}

std::optional<double> number_at(const boost::json::object& o, std::string_view key) {
    const auto* v = o.if_contains(key);
    if (v == nullptr) {
        return std::nullopt;
    }
    if (const auto* d = v->if_double()) {
        return *d;
    }
    if (const auto* i = v->if_int64()) {
        return static_cast<double>(*i);
    }
    if (const auto* u = v->if_uint64()) {
        return static_cast<double>(*u);
    }
    if (const auto* s = v->if_string()) {
        double out = 0;
        const auto* end = s->data() + s->size();
        const auto [ptr, ec] = std::from_chars(s->data(), end, out);
        if (ec == std::errc{} && ptr == end) {
            return out;
        }
    }
    return std::nullopt;
}

} // namespace lol::provider::json
