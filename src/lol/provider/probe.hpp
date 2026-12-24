#pragma once

// Which API formats a provider speaks, found once and cached (docs/idea/02 § Everything else):
// the shape of `GET /models` first, then a 1-token request where the shape cannot tell.
// Routers that speak both get Anthropic format for Claude-family models, OpenAI for the rest.

#include "lol/provider/endpoint.hpp"
#include "lol/provider/error.hpp"
#include "lol/provider/seams.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace lol::provider {

struct Capabilities {
    bool anthropic = false;
    bool openai_chat = false;
    bool openai_responses = false;

    bool operator==(const Capabilities&) const = default;
};

enum class ListShape : std::uint8_t { anthropic, openai, unknown };

// Anthropic lists say `"type": "model"` per entry (and `has_more`); OpenAI-style lists say
// `"object": "list"` / `"object": "model"`.
[[nodiscard]] ListShape model_list_shape(std::string_view body);

// `said`: the format a gateway names for the model (ModelInfo::dialect), its own word on what it
// speaks; it beats the name.
[[nodiscard]] Dialect pick_dialect(const Capabilities& caps,
                                   std::string_view model,
                                   std::optional<Dialect> said = std::nullopt);

[[nodiscard]] std::string probe_cache_key(std::string_view name, std::string_view base_url);

// `endpoint.dialect` is ignored: finding it is the point.
[[nodiscard]] boost::asio::awaitable<std::expected<Capabilities, Error>>
probe(Transport& transport, KvCache& cache, const Endpoint& endpoint);

} // namespace lol::provider
