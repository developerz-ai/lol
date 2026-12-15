#include "lol/provider/probe.hpp"

#include "lol/provider/json_util.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <format>
#include <utility>

namespace lol::provider {

namespace {

bool is_claude(std::string_view model) {
    return model.find("claude") != std::string_view::npos;
}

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
            if (const auto id = json::string_at(*m, "id"); is_claude(id)) {
                return std::string{id};
            }
        }
    }
    return {};
}

Error transport_error(const net::Error& e, const Endpoint& endpoint) {
    return Error{.kind =
                     e.code == net::Code::cancelled ? ErrorKind::cancelled : ErrorKind::transport,
                 .message = e.message,
                 .provider = endpoint.name};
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

Dialect pick_dialect(const Capabilities& caps, std::string_view model) {
    if (caps.anthropic && (is_claude(model) || (!caps.openai_chat && !caps.openai_responses))) {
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

std::string probe_cache_key(std::string_view name, std::string_view base_url) {
    return std::format("probe:{}:{}", name, base_url);
}

boost::asio::awaitable<std::expected<Capabilities, Error>>
probe(Transport& transport, KvCache& cache, const Endpoint& endpoint) {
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

    // Both auth styles at once: the list endpoint accepts whichever it understands.
    auto headers = auth_headers(Dialect::anthropic, endpoint.key);
    std::ranges::move(auth_headers(Dialect::openai_chat, endpoint.key),
                      std::back_inserter(headers));
    const auto root = api_root(endpoint.base_url);
    auto list = co_await transport.request(http_get(root + "/models", headers));
    if (!list) {
        co_return std::unexpected(transport_error(list.error(), endpoint));
    }
    if (list->status == 401 || list->status == 403) {
        co_return std::unexpected(Error{.kind = ErrorKind::http,
                                        .status = static_cast<int>(list->status),
                                        .message = "the key was refused",
                                        .body = std::move(list->body),
                                        .provider = endpoint.name});
    }

    Capabilities caps{};
    const auto shape = list->status == 200 ? model_list_shape(list->body) : ListShape::unknown;
    if (shape == ListShape::anthropic) {
        caps.anthropic = true;
    } else {
        caps.openai_chat = true;
        caps.openai_responses = host_of(endpoint.base_url) == "api.openai.com";
        // A router listing Claude models may also speak the Anthropic format: one token to see.
        if (const auto claude = list->status == 200 ? first_claude_id(list->body) : std::string{};
            !claude.empty()) {
            const boost::json::object body{
                {"model", claude},
                {"max_tokens", 1},
                {"messages", boost::json::array{{{"role", "user"}, {"content", "hi"}}}}};
            auto h = auth_headers(Dialect::anthropic, endpoint.key);
            h.push_back({"content-type", "application/json"});
            auto one =
                co_await transport.request(net::Request{.method = net::Method::post,
                                                        .url = root + "/messages",
                                                        .headers = std::move(h),
                                                        .body = boost::json::serialize(body)});
            if (!one) {
                co_return std::unexpected(transport_error(one.error(), endpoint));
            }
            caps.anthropic = one->status >= 200 && one->status < 300;
        }
    }
    cache.put(key, boost::json::serialize(to_json(caps)));
    co_return caps;
}

} // namespace lol::provider
