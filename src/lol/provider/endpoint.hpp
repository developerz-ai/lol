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
    // Anthropic format with `Authorization: Bearer` instead of x-api-key: a token, not an API key
    // (ANTHROPIC_AUTH_TOKEN, as Claude Code sends it to a gateway).
    bool bearer = false;
    Quirks quirks{};
    boost::json::object openrouter_routing{}; // OpenRouter's `provider`: `sort` from the config
    // The thinking form a 400 asked for (Anthropic format), for the model this copy is sent to:
    // it wins over the list and the name.
    std::optional<ThinkingForm> thinking{};
    // The model this copy is sent to, by the name that says what it is: behind a gateway an id can
    // be an alias (Request::stands_for). Empty: the id.
    std::string stands_for{};
};

// Host of a URL, lower-cased, without port: "https://API.z.ai:443/x" → "api.z.ai".
[[nodiscard]] std::string host_of(std::string_view url);

// The versioned API root: a base ending in "/v<digits>" is used as is, anything else gets "/v1".
// "https://openrouter.ai/api/v1" stays; "https://router.example.com" → ".../v1".
[[nodiscard]] std::string api_root(std::string_view base_url);

// An API path under the versioned root, with the base URL's query kept after it:
// ("https://x.test/v1?api-version=1", "/models") → "https://x.test/v1/models?api-version=1".
[[nodiscard]] std::string api_url(std::string_view base_url, std::string_view path);

// The base URL as cache keys may hold it: no userinfo or fragment, and the query only as a
// short SHA-256 ("?#<16 hex>"). A tenant still tells endpoints apart; nothing in the query,
// a credential under any name included, reaches lol.db.
[[nodiscard]] std::string endpoint_identity(std::string_view base_url);

// "%2B" → "+"; a malformed escape is kept as written. `form` also turns '+' into a space (query
// strings); elsewhere '+' is literal.
[[nodiscard]] std::string percent_decoded(std::string_view text, bool form = false);

// Everything secret an endpoint carries: its key, its userinfo, query values named as
// credentials or (unless `credentials_only`) 4+ characters long; each also percent-decoded and
// JSON-escaped.
[[nodiscard]] std::vector<std::string> secrets_of(const Endpoint& endpoint,
                                                  bool credentials_only = false);

// redact() for each of secrets_of(endpoint).
[[nodiscard]] std::string redact(std::string text, const Endpoint& endpoint);

// The response headers an Error keeps: only those retry and quota decisions read, by exact
// name (retry-after, retry-after-ms, the rate-limit windows), with secrets redacted.
[[nodiscard]] std::vector<net::Header> decision_headers(std::vector<net::Header> headers,
                                                        const Endpoint& endpoint);

// Whether a key may go there, whatever `endpoint` holds: https, or http to this machine. Never in
// clear text over a network.
[[nodiscard]] std::expected<void, Error> check_endpoint(const Endpoint& endpoint);

// Whether a request may go out to it as it is: where a key may go, and without one also in clear
// text over one's own network. That is a literal private or link-local address, but for those that
// clouds keep a machine's credentials at, `host.docker.internal`, and a name that ends in `.local`.
[[nodiscard]] std::expected<void, Error> check_request(const Endpoint& endpoint);

// Anthropic dialect: x-api-key + anthropic-version, or Bearer + anthropic-version for a token;
// OpenAI dialects: Bearer.
[[nodiscard]] std::vector<net::Header>
auth_headers(Dialect dialect, std::string_view key, bool bearer = false);

// A GET without a body: model lists, key status, pool status. A server in clear text on one's own
// network cannot send it on: that would reach hosts which check_request() refuses.
[[nodiscard]] net::Request http_get(std::string url, std::vector<net::Header> headers);

} // namespace lol::provider
