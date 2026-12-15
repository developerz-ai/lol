#pragma once

// One configured provider as the wire layer sees it: where, how to authenticate, which dialect.

#include "lol/net/https_client.hpp"
#include "lol/provider/error.hpp"
#include "lol/provider/quirks.hpp"

#include <boost/json/object.hpp>

#include <cstdint>
#include <expected>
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

// An API path under the versioned root, with the base URL's query kept after it:
// ("https://x.test/v1?api-version=1", "/models") → "https://x.test/v1/models?api-version=1".
[[nodiscard]] std::string api_url(std::string_view base_url, std::string_view path);

// The base URL as cache keys may hold it: no userinfo or fragment, and query parameters kept
// with credential values ("key", "token", "sig", …) replaced by "*". A tenant or API version
// still tells endpoints apart; a key in the URL never reaches lol.db.
[[nodiscard]] std::string endpoint_identity(std::string_view base_url);

// Everything secret an endpoint carries: its key, a userinfo password, credential query values.
[[nodiscard]] std::vector<std::string> secrets_of(const Endpoint& endpoint);

// redact() for each of secrets_of(endpoint).
[[nodiscard]] std::string redact(std::string text, const Endpoint& endpoint);

// The response headers an Error keeps: only those retry and quota decisions read (retry-after*,
// *ratelimit*), with secrets redacted.
[[nodiscard]] std::vector<net::Header> decision_headers(std::vector<net::Header> headers,
                                                        const Endpoint& endpoint);

// Refuses to send the key in clear text: https, or http to a loopback host (a local model).
[[nodiscard]] std::expected<void, Error> check_endpoint(const Endpoint& endpoint);

// Anthropic dialect: x-api-key + anthropic-version; OpenAI dialects: Bearer.
[[nodiscard]] std::vector<net::Header> auth_headers(Dialect dialect, std::string_view key);

// A GET without a body: model lists, key status, pool status.
[[nodiscard]] net::Request http_get(std::string url, std::vector<net::Header> headers);

} // namespace lol::provider
