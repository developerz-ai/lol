#pragma once

// One configured provider as the wire layer sees it: where, how to authenticate, which dialect.

#include "lol/net/https_client.hpp"
#include "lol/provider/quirks.hpp"

#include <boost/json/object.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::provider {

enum class Dialect : std::uint8_t { anthropic, openai_chat, openai_responses };

[[nodiscard]] std::string_view to_string(Dialect dialect);
[[nodiscard]] std::optional<Dialect> dialect_from_string(std::string_view name);

struct Endpoint {
    std::string name{};    // config name, e.g. "openrouter" or "personal.zai"
    std::string profile{}; // part before the dot; "" for the default profile
    std::string base_url{};
    std::string key{};
    Dialect dialect = Dialect::openai_chat;
    Quirks quirks{};
    boost::json::object openrouter_routing{}; // order / sort / only / ignore, passed through
};

// Host of a URL, lower-cased, without port: "https://API.z.ai:443/x" → "api.z.ai".
[[nodiscard]] std::string host_of(std::string_view url);

// The versioned API root: a base ending in "/v<digits>" is used as is, anything else gets "/v1".
// "https://openrouter.ai/api/v1" stays; "https://router.example.com" → ".../v1".
[[nodiscard]] std::string api_root(std::string_view base_url);

// Anthropic dialect: x-api-key + anthropic-version; OpenAI dialects: Bearer.
[[nodiscard]] std::vector<net::Header> auth_headers(Dialect dialect, std::string_view key);

// A GET without a body: model lists, key status, pool status.
[[nodiscard]] net::Request http_get(std::string url, std::vector<net::Header> headers);

} // namespace lol::provider
