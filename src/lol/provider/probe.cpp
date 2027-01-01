#include "lol/provider/probe.hpp"

#include "lol/provider/dialect_util.hpp"
#include "lol/provider/json_util.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <utility>

namespace lol::provider {

namespace {

std::string first_claude_id(std::string_view body) {
    boost::system::error_code ec{};
    const auto v = boost::json::parse(body, ec);
    const auto* o = ec ? nullptr : v.if_object();
    const auto* data = o != nullptr ? json::array_at(*o, "data") : nullptr;
    if (data == nullptr) {
        return {};
    }
    for (const auto& entry : *data) {
        if (const auto* m = entry.if_object()) {
            if (const auto id = json::string_at(*m, "id"); detail::is_claude(id)) {
                return std::string{id};
            }
        }
    }
    return {};
}

boost::json::value to_json(const Capabilities& c) {
    return {{"anthropic", c.anthropic},
            {"openai_chat", c.openai_chat},
            {"openai_responses", c.openai_responses}};
}

} // namespace

ListShape model_list_shape(std::string_view body) {
    boost::system::error_code ec{};
    const auto v = boost::json::parse(body, ec);
    const auto* o = ec ? nullptr : v.if_object();
    if (o == nullptr) {
        return ListShape::unknown;
    }
    if (json::string_at(*o, "object") == "list") {
        return ListShape::openai;
    }
    const auto* data = json::array_at(*o, "data");
    if (data == nullptr) {
        return ListShape::unknown;
    }
    for (const auto& entry : *data) {
        if (const auto* m = entry.if_object()) {
            if (json::string_at(*m, "type") == "model") {
                return ListShape::anthropic;
            }
            if (json::string_at(*m, "object") == "model") {
                return ListShape::openai;
            }
        }
    }
    return o->contains("has_more") ? ListShape::anthropic : ListShape::openai;
}

Dialect
pick_dialect(const Capabilities& caps, std::string_view model, std::optional<Dialect> said) {
    if (said) {
        return *said;
    }
    if (caps.anthropic &&
        (detail::is_claude(model) || (!caps.openai_chat && !caps.openai_responses))) {
        return Dialect::anthropic;
    }
    if (caps.openai_responses) {
        return Dialect::openai_responses;
    }
    if (caps.openai_chat) {
        return Dialect::openai_chat;
    }
    return caps.anthropic ? Dialect::anthropic : Dialect::openai_chat;
}

namespace {

// An Anthropic Messages response: {"type": "message", ...}.
bool is_message(std::string_view body) {
    boost::system::error_code ec{};
    const auto v = boost::json::parse(body, ec);
    const auto* o = ec ? nullptr : v.if_object();
    return o != nullptr && json::string_at(*o, "type") == "message";
}

// An Anthropic error: {"type": "error", "error": {"type": …}}. No other format has the outer type.
bool is_anthropic_error(std::string_view body) {
    boost::system::error_code ec{};
    const auto v = boost::json::parse(body, ec);
    const auto* o = ec ? nullptr : v.if_object();
    const auto* error = o != nullptr ? json::object_at(*o, "error") : nullptr;
    return error != nullptr && json::string_at(*o, "type") == "error" &&
           !json::string_at(*error, "type").empty();
}

bool is_2xx(const net::Response& response) {
    return response.status >= 200 && response.status < 300;
}

bool refuses_key(const net::Response& response) {
    return response.status == 401 || response.status == 403;
}

// One token of `model`: the same body in Anthropic's format and in Chat's.
net::Request one_token(const Endpoint& endpoint, Dialect dialect, std::string_view model) {
    const boost::json::object body{
        {"model", model},
        {"max_tokens", 1},
        {"messages", boost::json::array{{{"role", "user"}, {"content", "hi"}}}}};
    const bool anthropic = dialect == Dialect::anthropic;
    auto headers = auth_headers(dialect, endpoint.key, anthropic && endpoint.bearer);
    headers.push_back({"content-type", "application/json"});
    return net::Request{
        .method = net::Method::post,
        .url = api_url(endpoint.base_url, anthropic ? "/messages" : "/chat/completions"),
        .headers = std::move(headers),
        .body = boost::json::serialize(body)};
}

// Whether a host has the path one_token() went to, by its answer: somebody who finds the request
// wrong, or the model unknown, has read it. nullopt: it does not say. A refused key is no word on
// it, as that may be looked at before the path.
std::optional<bool> has_path(const net::Response& answer) {
    constexpr std::array<unsigned, 4> kRead{400, 402, 413, 422};
    if (std::ranges::contains(kRead, answer.status)) {
        return true;
    }
    if (answer.status != 404 && answer.status != 405) {
        return std::nullopt;
    }
    boost::system::error_code ec{};
    const auto v = boost::json::parse(answer.body, ec);
    const auto* o = ec ? nullptr : v.if_object();
    return o != nullptr && o->contains("error") && answer.body.contains("model");
}

} // namespace

std::string probe_cache_key(std::string_view name, std::string_view base_url) {
    // v3: a v2 answer took every host without a model list for OpenAI's format, a v1 one may come
    // from a router's Anthropic view of its list (see probe): they are simply not read, and the
    // provider is asked once more.
    return std::format("probe:v3:{}:{}", name, endpoint_identity(base_url));
}

boost::asio::awaitable<std::expected<Capabilities, Error>>
probe(Transport& transport, KvCache& cache, const Endpoint& endpoint) {
    if (auto safe = check_endpoint(endpoint); !safe) {
        co_return std::unexpected(std::move(safe.error()));
    }
    const auto key = probe_cache_key(endpoint.name, endpoint.base_url);
    if (const auto raw = cache.get(key)) {
        boost::system::error_code ec{};
        const auto v = boost::json::parse(*raw, ec);
        if (const auto* o = ec ? nullptr : v.if_object()) {
            co_return Capabilities{.anthropic = json::bool_at(*o, "anthropic"),
                                   .openai_chat = json::bool_at(*o, "openai_chat"),
                                   .openai_responses = json::bool_at(*o, "openai_responses")};
        }
    }

    // The OpenAI way first, without a trace of Anthropic: a router that speaks both (OpenRouter)
    // answers a request with an `anthropic-version` header in Anthropic's shape, which hides that
    // it speaks Chat, and its prices. Anthropic itself refuses a Bearer key, so a refusal is asked
    // again its way.
    const auto url = api_url(endpoint.base_url, "/models");
    auto list =
        co_await transport.request(http_get(url, auth_headers(Dialect::openai_chat, endpoint.key)));
    if (!list) {
        co_return std::unexpected(from_net(list.error(), endpoint.name));
    }
    if (list->status == 400 || list->status == 401 || list->status == 403) {
        auto other = co_await transport.request(
            http_get(url, auth_headers(Dialect::anthropic, endpoint.key, endpoint.bearer)));
        if (!other) {
            co_return std::unexpected(from_net(other.error(), endpoint.name));
        }
        // "No such path" to the second way does not take back that the first was refused.
        if (other->status != 404 && other->status != 405) {
            list = std::move(other);
        }
    }
    if (refuses_key(*list)) {
        co_return std::unexpected(Error{.kind = ErrorKind::http,
                                        .status = static_cast<int>(list->status),
                                        .message = "the key was refused",
                                        .body = redact(std::move(list->body), endpoint),
                                        .provider = endpoint.name});
    }

    // No list endpoint (404/405) is an answer. Anything else non-2xx (429, 5xx) says nothing about
    // the endpoint and must not be cached as if it did.
    const bool listed = is_2xx(*list);
    if (!listed && list->status != 404 && list->status != 405) {
        co_return std::unexpected(Error{.kind = ErrorKind::http,
                                        .status = static_cast<int>(list->status),
                                        .message = "the model list is unavailable",
                                        .body = redact(std::move(list->body), endpoint),
                                        .provider = endpoint.name});
    }
    Capabilities caps{};
    if (!listed) {
        // Many gateways made for Claude Code (ANTHROPIC_BASE_URL) have the Messages API and no
        // list; asked in Chat's format, all they ever said was 404. The model is no real one, as
        // none is known: it need not answer, only be read. Whoever has Messages may have Chat too,
        // for the models that are no Claude.
        constexpr std::string_view kAny = "claude";
        auto one = co_await transport.request(one_token(endpoint, Dialect::anthropic, kAny));
        if (!one) {
            co_return std::unexpected(from_net(one.error(), endpoint.name));
        }
        const auto messages = is_message(one->body) || is_anthropic_error(one->body)
                                  ? std::optional{true}
                                  : has_path(*one);
        caps.anthropic = messages.value_or(false);
        caps.openai_chat = !caps.anthropic;
        bool conclusive = messages.has_value();
        if (caps.anthropic) {
            auto other =
                co_await transport.request(one_token(endpoint, Dialect::openai_chat, kAny));
            if (!other && other.error().code == net::Code::cancelled) {
                co_return std::unexpected(from_net(other.error(), endpoint.name));
            }
            // A 429, a 5xx, a page or nothing at all does not say: Messages serves this run, and
            // whether there is Chat for the models that are no Claude is asked again next time.
            std::optional<bool> chat{};
            if (other && is_2xx(*other) && other->body.contains("\"choices\"")) {
                chat = true;
            } else if (other && refuses_key(*other) && !refuses_key(*one)) {
                chat = false; // Messages took it
            } else if (other) {
                chat = has_path(*other);
            }
            conclusive = chat.has_value();
            caps.openai_chat = chat.value_or(false);
        }
        caps.openai_responses = caps.openai_chat && host_of(endpoint.base_url) == "api.openai.com";
        if (conclusive) {
            cache.put(key, boost::json::serialize(to_json(caps)));
        }
        co_return caps;
    }
    const auto shape = model_list_shape(list->body);
    // A 200 that is no model list (a maintenance page) says nothing: assume Chat for now, but
    // ask again next time.
    bool conclusive = shape != ListShape::unknown;
    if (shape == ListShape::anthropic) {
        caps.anthropic = true;
    } else {
        caps.openai_chat = true;
        caps.openai_responses = host_of(endpoint.base_url) == "api.openai.com";
        // A router listing Claude models may also speak the Anthropic format: one token to see.
        // One that says how it bills a model (multi-ai-router) speaks it, whatever it lists today
        // and also while its Claude accounts are spent.
        if (list->body.contains("\"billing_class\"")) {
            caps.anthropic = true;
        } else if (const auto claude = first_claude_id(list->body); !claude.empty()) {
            auto one = co_await transport.request(one_token(endpoint, Dialect::anthropic, claude));
            if (!one) {
                co_return std::unexpected(from_net(one.error(), endpoint.name));
            }
            // Support needs a real Messages answer, not just a 200 (a router's HTML fallback).
            caps.anthropic = is_2xx(*one) && is_message(one->body);
            // 400/401/403/404/405: the Messages API is refused. 429, 5xx or a 200 that is no
            // message: no answer yet, so use the result for now and probe again next time.
            constexpr std::array<unsigned, 6> kRefused{400, 401, 403, 404, 405, 422};
            conclusive =
                conclusive && (caps.anthropic || std::ranges::contains(kRefused, one->status));
        }
    }
    if (conclusive) {
        cache.put(key, boost::json::serialize(to_json(caps)));
    }
    co_return caps;
}

} // namespace lol::provider
