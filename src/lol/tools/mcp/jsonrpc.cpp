#include "lol/tools/mcp/jsonrpc.hpp"

#include <format>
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
        return std::format("session expired: {}", e.message);
    case RpcError::Kind::cancelled:
        return "cancelled";
    }
    return e.message;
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
    return std::nullopt;
}

std::optional<Incoming> classify(const json::value& v) {
    if (!v.is_object()) {
        return std::nullopt;
    }
    const auto& o = v.get_object();
    // A log line that happens to carry `id` and `result` is not a reply: JSON-RPC 2.0 messages say
    // so.
    if (const auto* version = o.if_contains("jsonrpc");
        version == nullptr || !version->is_string() || version->get_string() != "2.0") {
        return std::nullopt;
    }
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
