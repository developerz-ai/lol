#pragma once

// Live model catalog (docs/idea/02-providers-and-profiles.md § Everything else). Names are never
// hard-coded: each provider's `GET /models` is the list. Metadata comes from 1) the provider's
// own list (OpenRouter context_length/pricing/supported_parameters, Anthropic max_input_tokens),
// 2) else the public models.dev catalog matched by normalised id, 3) else what a context-overflow
// error taught. Lists and models.dev are cached; past kTtl the old data still answers, and
// refresh() asks again in the background.

#include "lol/provider/endpoint.hpp"
#include "lol/provider/error.hpp"
#include "lol/provider/public_doc.hpp"
#include "lol/provider/reasoning.hpp"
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
    // A long prompt costs more, all of it: Claude Haiku 5.5 five times as much from 100k tokens.
    struct Step {
        std::int64_t from = 0; // tokens of the prompt, cached ones included
        double in = 0;
        double out = 0;
        std::optional<double> cache_read{};
        std::optional<double> cache_write{};

        bool operator==(const Step&) const = default;
    };

    // What a host asks at some hours, in UTC: DeepSeek twice as much on a weekday morning.
    struct Hours {
        std::uint8_t days = 0; // it begins on: bit 0 is Sunday, bit 6 Saturday
        int from = 0;          // minute of the day
        int to = 0;            // the first minute after it; not past `from`: on the next day
        Step price{};          // of any prompt

        bool operator==(const Hours&) const = default;
    };

    double in = 0;
    double out = 0;
    std::optional<double> cache_read{};
    std::optional<double> cache_write{};
    std::vector<Step> steps{}; // by `from`, ascending
    std::vector<Hours> hours{};

    // What a request with a prompt of that many tokens is billed at: the last step it reaches.
    [[nodiscard]] Pricing at(std::int64_t prompt) const;
    // What holds at that moment, without `hours`: of two that do, the dearer.
    [[nodiscard]] Pricing at_hour(SystemTime now) const;

    bool operator==(const Pricing&) const = default;
};

struct ModelInfo {
    std::string id{}; // exactly as the provider lists it
    std::string name{};
    std::int64_t context = 0; // 0 = unknown
    // When the provider's own list said that `context`, in unix seconds; 0: models.dev did.
    std::int64_t context_at = 0;
    std::int64_t max_output = 0; // 0 = unknown
    std::optional<Pricing> pricing{};
    bool price_varies = false; // listed at -1 (OpenRouter's routers): who answers sets the price
    std::optional<bool> tools{};
    std::optional<bool> reasoning{};
    std::vector<Reasoning>
        efforts{};                // how much it can be told to think, `off` aside; empty: unsaid
    std::optional<bool> images{}; // takes image input
    // Anthropic's list: `capabilities.thinking.types.adaptive.supported`. Unset: not said.
    std::optional<ThinkingForm> thinking_form{};
    std::int64_t created = 0; // unix seconds, 0 = unknown
    // Why lol never picks it by itself, from what its publisher says: "deprecated", "expires",
    // "not final", "uses your data". Empty = nothing said. A name the user gives still reaches it.
    std::string unfit{};
    // How a gateway bills the key for it: "subscription", "metered", "free"; empty = not said. A
    // subscription's price is what the same tokens would cost metered, not what is paid.
    std::string billing{};
    // Whose accounts serve it behind a gateway (`owned_by`: "openai-oauth", "zai"), as the pool
    // names them (PoolSource::id). Empty in any other list: there `owned_by` is anybody's word.
    std::string source{};
    // Metered accounts may serve it beside a subscription or free ones, and then it costs money;
    // `billing` says who serves it now.
    bool also_metered = false;
    // What a gateway says answers for the id where the id alone would mislead: the model an alias
    // stands for ("sonnet", "coder"), else the seller behind a name that says no vendor. Empty:
    // the id says it (Request::stands_for).
    std::string stands_for{};
    // The format a gateway says loses nothing on the way to this model; unset: not said.
    std::optional<Dialect> dialect{};

    bool operator==(const ModelInfo&) const = default;
};

// The window an overflow named, and when. The server may be started anew with another one, and the
// account may move to another tier.
struct LearnedWindow {
    std::int64_t tokens = 0;
    SystemTime at{};

    // For kLearnedLife, unless the server's own list has named one since. `listed`: nullptr when no
    // list has the model.
    [[nodiscard]] bool holds(const ModelInfo* listed, SystemTime now) const;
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
// limit: {context, output}, cost: {input, output, cache_read, cache_write, tiers: [{…the same…,
// tier: {type: "context", size}}]}, release_date}}}}.
[[nodiscard]] std::expected<ModelsDev, std::string> parse_models_dev(std::string_view body);

// The models.dev provider id of the seller behind an endpoint ("" when unknown).
[[nodiscard]] std::string models_dev_seller(const Endpoint& endpoint);

// How a provider that is no gateway is paid, where its url says it: `metered` at a vendor's or
// seller's API, `subscription` at a coding plan's; else empty.
[[nodiscard]] std::string_view billing_at(const std::string& base_url);

// Fills fields the provider's list left unknown; the provider's own values win. Limits and names
// come from any entry of the same model; a price only from `seller`'s entry for that exact id, so
// an unknown seller (a local server, a router lol has no table for) never gets someone else's.
// What a gateway serves through its OpenRouter account costs what OpenRouter asks for it.
void enrich(std::vector<ModelInfo>& models, const ModelsDev& dev, std::string_view seller);

// multi-ai-router's `GET /v1/catalog` ({"data": [{id, context_length, max_output_tokens,
// pricing: {input_per_mtok, output_per_mtok, cache_read_per_mtok, cache_write_per_mtok,
// long_context: {from_prompt_tokens, …the same…}}}]}) onto the listed models: its window, output
// and prices win (null = unknown, kept). A model that only this list has is added: it is where the
// router names what a metered account passes on (OpenRouter's hundreds), which `/v1/models` leaves
// out.
void apply_gateway_catalog(std::string_view body, std::vector<ModelInfo>& models);

// The real context limit a context-overflow error states, e.g. "maximum context length is
// 131072 tokens" or "prompt is too long: 210000 tokens > 200000 maximum".
[[nodiscard]] std::optional<std::int64_t> context_limit_from_error(std::string_view body);

// The tokens an over_rate_size() error says the key may send at once. That is the key's tier today,
// not the model's window: it bounds this process and is never stored.
[[nodiscard]] std::optional<std::int64_t> rate_size_from_error(const Error& error);

// The request did not fit the model's window: a 400, 413, 422 or 500 (or the same in-stream) that
// states the limit, or says so without a number (then the known window stands), or
// over_rate_size(), whose limit is what the key can send at once. Compaction is the cure, no wait.
[[nodiscard]] bool is_context_overflow(const Error& error);

[[nodiscard]] boost::json::value to_json(const ModelInfo& model);
[[nodiscard]] std::optional<ModelInfo> model_from_json(const boost::json::value& json);

struct CatalogResult {
    std::vector<ModelInfo> models{};
    // models.dev could not be read: the list is unenriched this time, and the caller says so.
    // The raw list is cached apart from models.dev, so the next call tries enrichment again.
    std::optional<Error> metadata_error{};
    SystemTime fetched{}; // when the sources last confirmed it
    bool stale = false;   // older than Catalog::kTtl: refresh() is due
};

// What a model costs during one run.
struct RunPrice {
    Pricing shown{}; // on the list of the run's first use of the model, so numbers do not jump
    Pricing cap{};   // what --max-cost counts: the dearer of `shown` and the latest, per class
};

// What enrich() can read from `dev`, whatever the list: the sellers lol knows, and for every
// other model name the one entry that answers for it. A fraction of the document.
[[nodiscard]] ModelsDev needed_of(const ModelsDev& dev);

class Catalog {
public:
    // How long lists, prices and what models.dev says count as new.
    static constexpr std::chrono::hours kTtl{6};
    static constexpr std::chrono::hours kRetry{1}; // between looks for a missing price or exact id
    static constexpr std::chrono::minutes kAbsent{1};
    static constexpr std::string_view kModelsDevUrl = "https://models.dev/api.json";

    Catalog(Transport& transport, KvCache& cache, const Clock& clock)
        : transport_(transport), cache_(cache), clock_(clock) {}

    // The provider's models, enriched and with learned limits applied; from the cache when there is
    // one, however old (CatalogResult::stale): only a first use waits for the network.
    // The enriched list is cached too, so a warm start never parses models.dev.
    // A cached list is refetched at once when the endpoint's URL, dialect or key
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

    // Asks the provider and models.dev again when the cached list is older than kTtl. One lol
    // process does; the others take its answer from the cache the next time. An error leaves the
    // old list in use.
    [[nodiscard]] boost::asio::awaitable<std::expected<void, Error>>
    refresh(const Endpoint& endpoint);
    // Downloads models.dev when no copy is cached, for a first use: ready before the user has
    // typed a key. A failure is models()' to report; a models() meanwhile downloads its own.
    [[nodiscard]] boost::asio::awaitable<void> warm();
    // The list in use is older than kTtl. False when none was loaded yet.
    [[nodiscard]] bool stale(std::string_view provider) const;

    // A run starts: prices seen from here on are the ones it shows.
    void begin_run();
    // At this hour; nullopt = no price known.
    [[nodiscard]] std::optional<RunPrice> run_price(std::string_view provider,
                                                    std::string_view model) const;

    // Records a context-overflow limit for one model; it outlives the cached list, for as long as
    // it holds (LearnedWindow::holds).
    void learn_context(const Endpoint& endpoint, std::string_view model, std::int64_t context);
    // The model answered a prompt of so many tokens: a learned window below that is none any more.
    void note_prompt(const Endpoint& endpoint, std::string_view model, std::int64_t tokens);

    // From the last models() result of that provider: the exact id, else the one entry with the
    // same priced_id() (a dialect prefix on either side); nothing when that is ambiguous. An id
    // that ends in OpenRouter's `:floor` or `:nitro` is its base entry (config::listed_id). A model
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

    // The cached list under `key`, however old, fetched with this endpoint's API key, and holding
    // `wanted` (empty: any list will do).
    [[nodiscard]] std::optional<Stamped<std::vector<ModelInfo>>>
    cached_list(std::string_view key, const Endpoint& endpoint, std::string_view wanted) const;
    void cache_list(std::string_view key,
                    const Endpoint& endpoint,
                    const Stamped<std::vector<ModelInfo>>& list);
    // From the cache, however old, unless `refetch`.
    [[nodiscard]] boost::asio::awaitable<std::expected<Stamped<ModelsDev>, Error>>
    models_dev(bool refetch);
    // Asked again when older than kTtl; the old copy when that fails.
    [[nodiscard]] boost::asio::awaitable<std::expected<Stamped<ModelsDev>, Error>>
    latest_models_dev();

    [[nodiscard]] bool expired(SystemTime fetched) const { return clock_.now() - fetched >= kTtl; }

    void put_back(std::string_view provider, const Missed& missed);
    // Without the unlisted model when it is known absent.
    [[nodiscard]] SystemTime relisted_at(const Endpoint& endpoint) const;
    [[nodiscard]] Missed take_missed(std::string_view provider);
    using LearnedWindows = std::map<std::string, LearnedWindow, std::less<>>; // by model id
    [[nodiscard]] LearnedWindows stored_windows(const Endpoint& endpoint) const;
    void store_windows(const Endpoint& endpoint, const LearnedWindows& windows);
    // The id the last list of that provider has `model` under, else `model`. Requires mutex_.
    [[nodiscard]] std::string id_of(std::string_view provider, std::string_view model) const;
    // The window that was learned in place of the listed one, while it holds. Requires mutex_.
    void apply_learned(std::string_view provider, ModelInfo& model) const;
    // The provider's list, and for a gateway (a list that says `billing_class`) its own catalog.
    [[nodiscard]] boost::asio::awaitable<std::expected<std::vector<ModelInfo>, Error>>
    fetch_list(const Endpoint& endpoint);
    [[nodiscard]] boost::asio::awaitable<std::expected<std::vector<ModelInfo>, Error>>
    fetch_pages(const Endpoint& endpoint);
    // For find(), as the sources said it; `models` with the learned windows.
    void remember(const Endpoint& endpoint,
                  Stamped<std::vector<ModelInfo>> list,
                  std::vector<ModelInfo>* models = nullptr);

    Transport& transport_;
    KvCache& cache_;
    const Clock& clock_;
    mutable std::mutex mutex_;
    std::map<std::string, Stamped<std::vector<ModelInfo>>, std::less<>> known_{};
    std::map<std::string, LearnedWindows, std::less<>> windows_{}; // by provider
    // {provider, model} → its price when this run first used it.
    mutable std::map<std::pair<std::string, std::string>, Pricing> started_{};
    mutable std::map<std::string, Missed, std::less<>> missed_{}; // by provider
    // {provider, model} a fetched list lacked, and when that was.
    std::map<std::pair<std::string, std::string>, SystemTime> absent_{};
};

} // namespace lol::provider
