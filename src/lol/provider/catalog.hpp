#pragma once

// Live model catalog (docs/idea/02-providers-and-profiles.md § Everything else). Names are never
// hard-coded: each provider's `GET /models` is the list. Metadata comes from 1) the provider's
// own list (OpenRouter context_length/pricing/supported_parameters, Anthropic max_input_tokens),
// 2) else the public models.dev catalog matched by normalised id, 3) else what a context-overflow
// error taught. Lists and models.dev are cached 24 h.

#include "lol/provider/endpoint.hpp"
#include "lol/provider/error.hpp"
#include "lol/provider/seams.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/value.hpp>

#include <cstdint>
#include <expected>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::provider {

// USD per million tokens. A cache price the provider does not publish stays unknown, never 0:
// a turn that used that token class then has no cost rather than a wrong one.
struct Pricing {
    double in = 0;
    double out = 0;
    std::optional<double> cache_read{};
    std::optional<double> cache_write{};

    bool operator==(const Pricing&) const = default;
};

struct ModelInfo {
    std::string id{}; // exactly as the provider lists it
    std::string name{};
    std::int64_t context = 0;    // 0 = unknown
    std::int64_t max_output = 0; // 0 = unknown
    std::optional<Pricing> pricing{};
    std::optional<bool> tools{};
    std::optional<bool> reasoning{};
    std::optional<bool> images{}; // takes image input
    std::int64_t created = 0;     // unix seconds, 0 = unknown

    bool operator==(const ModelInfo&) const = default;
};

// models.dev, reduced to what lol reads, keyed "<models.dev provider id>/<model id>" exactly
// ("openai/gpt-5", "openrouter/openai/gpt-5").
using ModelsDev = std::map<std::string, ModelInfo, std::less<>>;

// "openai/GPT-5.5:free" → "gpt-5.5": lower case, vendor prefix and ":variant" dropped.
[[nodiscard]] std::string normalize_id(std::string_view id);

// The id a seller prices: a dialect prefix in front of "<vendor>/<model>" is dropped
// ("anthropic/openai/gpt-5" → "openai/gpt-5", how OpenRouter's Anthropic-compatible view names
// models); anything else is returned as is ("openai/gpt-5", "claude-sonnet-4-5").
[[nodiscard]] std::string_view priced_id(std::string_view id);

// OpenAI ({object: list, data: [{id, created, …}]}), OpenRouter (same + context_length, pricing
// per token, supported_parameters, top_provider.max_completion_tokens) and Anthropic
// ({data: [{type: model, id, display_name, created_at, max_input_tokens?, max_tokens?}]}).
[[nodiscard]] std::expected<std::vector<ModelInfo>, std::string>
parse_model_list(std::string_view body);

// https://models.dev/api.json: {provider: {models: {id: {name, tool_call, reasoning,
// limit: {context, output}, cost: {input, output, cache_read, cache_write}, release_date}}}}.
[[nodiscard]] std::expected<ModelsDev, std::string> parse_models_dev(std::string_view body);

// The models.dev provider id of the seller behind an endpoint ("" when unknown).
[[nodiscard]] std::string models_dev_seller(const Endpoint& endpoint);

// Fills fields the provider's list left unknown; the provider's own values win. Limits and names
// come from any entry of the same model; a price only from `seller`'s entry for that exact id, so
// an unknown seller (a local server, a router lol has no table for) never gets someone else's.
void enrich(std::vector<ModelInfo>& models, const ModelsDev& dev, std::string_view seller);

// The real context limit a context-overflow error states, e.g. "maximum context length is
// 131072 tokens" or "prompt is too long: 210000 tokens > 200000 maximum".
[[nodiscard]] std::optional<std::int64_t> context_limit_from_error(std::string_view body);

[[nodiscard]] boost::json::value to_json(const ModelInfo& model);
[[nodiscard]] std::optional<ModelInfo> model_from_json(const boost::json::value& json);

struct CatalogResult {
    std::vector<ModelInfo> models{};
    // models.dev could not be read: the list is unenriched this time, and the caller says so.
    // The raw list is cached apart from models.dev, so the next call tries enrichment again.
    std::optional<Error> metadata_error{};
};

class Catalog {
public:
    static constexpr std::chrono::hours kTtl{24};
    static constexpr std::chrono::hours kRetry{1}; // between looks for a missing price or exact id
    static constexpr std::chrono::minutes kAbsent{1};
    static constexpr std::string_view kModelsDevUrl = "https://models.dev/api.json";

    Catalog(Transport& transport, KvCache& cache, const Clock& clock)
        : transport_(transport), cache_(cache), clock_(clock) {}

    // The provider's models, enriched and with learned limits applied; from cache when fresh.
    // The enriched list is cached too, so a warm start never parses models.dev (megabytes).
    // A cached list is refetched before its 24 h are up when the endpoint's URL, dialect or key
    // changed, or when find() missed a model it does not have: a provider's new model is usable
    // the day it ships. A listed model find() saw without a price has models.dev asked again, at
    // most once per kRetry; a failed ask is a metadata_error, is not cached, and is retried. The
    // list of a provider that prices its own models, or that models.dev does not know, is
    // refetched for it too, as often; when that fails the cached list still answers. A model a
    // fresh list lacked is taken as absent for kAbsent: repeating a wrong name does not ask again
    // each time. Caches are keyed by provider name and endpoint_identity(): a changed URL
    // refetches.
    [[nodiscard]] boost::asio::awaitable<std::expected<CatalogResult, Error>>
    models(const Endpoint& endpoint);

    // models.dev, from cache when fresh.
    [[nodiscard]] boost::asio::awaitable<std::expected<ModelsDev, Error>> models_dev();

    // Records a context-overflow limit for one model; it outlives the 24 h list cache.
    void learn_context(const Endpoint& endpoint, std::string_view model, std::int64_t context);

    // From the last models() result of that provider: the exact id, else the one entry with the
    // same priced_id() (a dialect prefix on either side); nothing when that is ambiguous. A model
    // that is absent or has no price is remembered for the next models() of that provider, so
    // find, models, find sees the truth.
    [[nodiscard]] std::optional<ModelInfo> find(std::string_view provider,
                                                std::string_view model) const;

private:
    // A catalog and when it was fetched: what is derived from it expires with it.
    template <class T>
    struct Stamped {
        T value;
        SystemTime fetched;
    };

    // What find() could not answer since the last models(), the latest of each kind.
    struct Missed {
        std::string unlisted{}; // absent, or an ambiguous alias
        std::string unpriced{}; // listed without a price
    };

    // The cached list under `key`, when fresh, fetched with this endpoint's API key, and holding
    // `wanted` (empty: any list will do).
    [[nodiscard]] std::optional<Stamped<std::vector<ModelInfo>>>
    cached_list(std::string_view key, const Endpoint& endpoint, std::string_view wanted) const;
    void cache_list(std::string_view key,
                    const Endpoint& endpoint,
                    const Stamped<std::vector<ModelInfo>>& list);
    [[nodiscard]] boost::asio::awaitable<std::expected<Stamped<ModelsDev>, Error>>
    stamped_models_dev(bool refetch = false);
    void put_back(std::string_view provider, const Missed& missed);
    // Without the unlisted model when it is known absent.
    [[nodiscard]] SystemTime relisted_at(const Endpoint& endpoint) const;
    [[nodiscard]] Missed take_missed(std::string_view provider);
    void apply_learned(const Endpoint& endpoint, std::vector<ModelInfo>& models) const;
    [[nodiscard]] boost::asio::awaitable<std::expected<std::vector<ModelInfo>, Error>>
    fetch_list(const Endpoint& endpoint);
    void remember(std::string_view provider, const std::vector<ModelInfo>& models);

    Transport& transport_;
    KvCache& cache_;
    const Clock& clock_;
    mutable std::mutex mutex_;
    std::map<std::string, std::vector<ModelInfo>, std::less<>> known_{};
    mutable std::map<std::string, Missed, std::less<>> missed_{}; // by provider
    // {provider, model} a fetched list lacked, and when that was.
    std::map<std::pair<std::string, std::string>, SystemTime> absent_{};
};

} // namespace lol::provider
