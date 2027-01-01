#include "lol/tools/mcp/jsonrpc.hpp"

#include "lol/simd/utf8.hpp"

#include <boost/json/error.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/parse_options.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <system_error>
#include <utility>

namespace lol::tools::mcp {

namespace json = boost::json;

std::string describe(const RpcError& e) {
    switch (e.kind) {
    case RpcError::Kind::server:
        return std::format("server error {}: {}", e.code, e.message);
    case RpcError::Kind::timeout:
        return std::format("timeout: {}", e.message);
    case RpcError::Kind::transport:
        return e.message;
    case RpcError::Kind::session_expired:
        return std::format("session expired: {}; the next call opens a new one", e.message);
    case RpcError::Kind::cancelled:
        return "cancelled";
    }
    return e.message;
}

std::expected<json::value, boost::system::error_code> parse_json(std::string_view text) {
    constexpr std::string_view kByteOrderMark = "\xEF\xBB\xBF";
    if (text.starts_with(kByteOrderMark)) {
        text.remove_prefix(kByteOrderMark.size());
    }
    json::parse_options options;
    options.max_depth = kMaxJsonDepth;
    options.allow_invalid_utf16 = true;
    boost::system::error_code ec;
    auto v = json::parse(text, ec, {}, options);
    if (ec && ec != json::error::too_deep) {
        if (const auto valid = simd::valid_utf8(std::string(text)); valid != text) {
            v = json::parse(valid, ec, {}, options);
        }
    }
    if (ec) {
        return std::unexpected(ec);
    }
    return v;
}

std::optional<std::int64_t> id_of_deep(std::string_view message) {
    constexpr std::string_view kBlank = " \t\r\n";
    // Behind the string that starts at `i`.
    const auto past_string = [&message](std::size_t i) {
        for (++i; i < message.size() && message[i] != '"'; ++i) {
            i += message[i] == '\\' ? 1U : 0U;
        }
        return std::min(i + 1, message.size());
    };
    int depth = 0;
    for (std::size_t i = 0; i < message.size(); ++i) {
        const char c = message[i];
        if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            --depth;
        } else if (c == '"') {
            const auto from = i;
            const auto end = past_string(i);
            i = end - 1;
            const auto colon = message.find_first_not_of(kBlank, end);
            if (depth != 1 || message.substr(from, end - from) != R"("id")" ||
                colon == std::string_view::npos || message[colon] != ':') {
                continue;
            }
            // All of its value, which is then read as in a reply that parses: `"7x"` is not 7.
            const auto value =
                std::min(message.find_first_not_of(kBlank, colon + 1), message.size());
            const auto behind = message.substr(value).starts_with('"')
                                    ? past_string(value)
                                    : message.find_first_of(" \t\r\n,}", value);
            const auto id = parse_json(message.substr(value, behind - value));
            return id ? id_of(*id) : std::nullopt;
        }
    }
    return std::nullopt;
}

json::object make_request(std::int64_t id, std::string_view method, json::value params) {
    json::object o{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}};
    if (!params.is_null()) {
        o["params"] = std::move(params);
    }
    return o;
}

json::object make_notification(std::string_view method, json::value params) {
    json::object o{{"jsonrpc", "2.0"}, {"method", method}};
    if (!params.is_null()) {
        o["params"] = std::move(params);
    }
    return o;
}

json::object make_result(const json::value& id, json::value result) {
    return json::object{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
}

json::object make_error(const json::value& id, std::int64_t code, std::string_view message) {
    return json::object{{"jsonrpc", "2.0"},
                        {"id", id},
                        {"error", json::object{{"code", code}, {"message", message}}}};
}

std::optional<std::int64_t> id_of(const json::value& id) {
    if (id.is_int64()) {
        return id.get_int64();
    }
    if (id.is_uint64()) {
        return static_cast<std::int64_t>(id.get_uint64());
    }
    if (const auto* text = id.if_string()) {
        std::int64_t n = 0;
        const auto* end = text->data() + text->size();
        const auto read = std::from_chars(text->data(), end, n);
        return read.ec == std::errc{} && read.ptr == end ? std::optional(n) : std::nullopt;
    }
    if (const auto* number = id.if_double()) {
        constexpr double kExact = 9'007'199'254'740'992.0; // 2^53: beyond it a double skips some
        if (std::abs(*number) <= kExact && std::trunc(*number) == *number) {
            return static_cast<std::int64_t>(*number);
        }
    }
    return std::nullopt;
}

std::string strange_answer(const json::value& id, std::int64_t last) {
    const auto n = id_of(id);
    if (id.is_null() || (n && *n >= 1 && *n <= last)) {
        return {};
    }
    return std::format("; the server sent an answer with {}, which no request had",
                       id.is_number() ? "id " + json::serialize(id) : "an id that is no number");
}

json::object reply_to(const Incoming& request) {
    constexpr std::int64_t kNoSuchMethod = -32601;
    return request.method == "ping"
               ? make_result(request.id, json::object{})
               : make_error(request.id, kNoSuchMethod, "method not supported by lol");
}

namespace {

// A log line that happens to carry `id` and `result` is not a reply: JSON-RPC 2.0 messages say so.
bool is_message(const json::value& v) {
    const auto* o = v.if_object();
    const auto* version = o == nullptr ? nullptr : o->if_contains("jsonrpc");
    return version != nullptr && version->is_string() && version->get_string() == "2.0";
}

} // namespace

std::optional<BadReply> bad_reply(const json::value& v) {
    if (!is_message(v) || classify(v)) {
        return std::nullopt;
    }
    const auto& o = v.get_object();
    const auto* id = o.if_contains("id");
    if (id == nullptr || o.contains("method")) {
        return std::nullopt;
    }
    const auto* said = o.if_contains("error");
    if (const auto* error = said == nullptr ? nullptr : said->if_object()) {
        said = error->if_contains("message");
    }
    const auto* text = said == nullptr ? nullptr : said->if_string();
    return BadReply{.id = *id,
                    .message = text == nullptr ? std::string("neither a result nor an error")
                                               : std::string(*text)};
}

std::optional<Incoming> classify(const json::value& v) {
    if (!is_message(v)) {
        return std::nullopt;
    }
    const auto& o = v.get_object();
    Incoming in;
    const auto* method = o.if_contains("method");
    const auto* id = o.if_contains("id");
    if (method != nullptr) {
        if (!method->is_string()) {
            return std::nullopt;
        }
        in.method = std::string(method->get_string());
        if (const auto* p = o.if_contains("params")) {
            in.params = *p;
        }
        if (id != nullptr && !id->is_null()) {
            in.kind = Incoming::Kind::request;
            in.id = *id;
        } else {
            in.kind = Incoming::Kind::notification;
        }
        return in;
    }
    if (id == nullptr) {
        return std::nullopt;
    }
    in.kind = Incoming::Kind::response;
    in.id = *id;
    // Exactly one of result and error (JSON-RPC 2.0 § 5): both is malformed, never a success.
    if (o.contains("result") && o.contains("error")) {
        return std::nullopt;
    }
    if (const auto* r = o.if_contains("result")) {
        in.result = *r;
        return in;
    }
    if (const auto* e = o.if_contains("error"); e != nullptr && e->is_object()) {
        RpcError err;
        // An error code is an integer; anything else (1.5, "x", absent) is a malformed reply.
        const auto* c = e->get_object().if_contains("code");
        if (c == nullptr || !c->is_int64()) {
            return std::nullopt;
        }
        err.code = c->get_int64();
        if (const auto* m = e->get_object().if_contains("message");
            m != nullptr && m->is_string()) {
            err.message = std::string(m->get_string());
        }
        in.error = std::move(err);
        return in;
    }
    return std::nullopt;
}

std::expected<void, std::string>
LineFramer::feed(std::string_view bytes, const std::function<void(std::string_view)>& on_line) {
    while (!bytes.empty()) {
        const auto nl = bytes.find('\n');
        const auto chunk = bytes.substr(0, nl);
        if (partial_.size() + chunk.size() > cap_) {
            partial_.clear();
            return std::unexpected(std::format(
                "server is not framing its stream (a message passed {} bytes without a newline)",
                cap_));
        }
        if (nl == std::string_view::npos) {
            partial_.append(chunk);
            return {};
        }
        if (partial_.empty()) {
            on_line(chunk);
        } else {
            partial_.append(chunk);
            on_line(partial_);
            partial_.clear();
        }
        bytes.remove_prefix(nl + 1);
    }
    return {};
}

} // namespace lol::tools::mcp
