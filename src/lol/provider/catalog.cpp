#include "lol/provider/catalog.hpp"

#include "lol/config/host_order.hpp"
#include "lol/net/digest.hpp"
#include "lol/provider/fuel.hpp"
#include "lol/provider/json_util.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <set>
#include <utility>

namespace lol::provider {

namespace {

constexpr double kPerMillion = 1'000'000.0;
constexpr int kMaxPages = 20;

struct Seller {
    std::string_view host, id;
};

constexpr std::string_view kOpenRouter = "openrouter"; // models.dev's id, and a gateway's word

constexpr std::array<Seller, 10> kSellers{{
    {"api.openai.com", "openai"},
    {"api.anthropic.com", "anthropic"},
    {"openrouter.ai", kOpenRouter},
    {"api.deepseek.com", "deepseek"},
    {"open.bigmodel.cn", "zhipuai"},
    {"api.moonshot.ai", "moonshotai"},
    {"api.moonshot.cn", "moonshotai-cn"},
    {"dashscope.aliyuncs.com", "alibaba"},
    {"api.groq.com", "groq"},
    {"api.mistral.ai", "mistral"},
}};

constexpr std::string_view kZai = "zai";
constexpr std::string_view kZaiPlan = "zai-coding-plan";

std::int64_t unix_seconds(SystemTime t) {
    return std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count();
}

bool contains(const boost::json::array* a, std::string_view value) {
    return a != nullptr && std::ranges::any_of(*a, [&](const boost::json::value& v) {
               return v.is_string() && v.get_string() == value;
           });
}

// What the publisher of a model says that rules out an automatic pick.
std::string unfit_by(const boost::json::object& m) {
    if (const auto status = json::string_at(m, "status");
        status == "deprecated" || status == "alpha" || status == "beta") {
        return status == "deprecated" ? "deprecated" : "not final";
    }
    if (!json::string_at(m, "expiration_date").empty()) { // OpenRouter
        return "expires";
    }
    // Their code would go there: the wordings of the lists of 2026-12-16 that say so.
    std::string said{json::string_at(m, "description")};
    std::ranges::transform(
        said, said.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    constexpr std::array kUses{std::string_view{"interaction data"},
                               std::string_view{"contributor"},
                               std::string_view{"may be logged"},
                               std::string_view{"are logged"},
                               std::string_view{"used for training"},
                               std::string_view{"used to train"},
                               std::string_view{"used to improve"}};
    return std::ranges::any_of(kUses, [&](auto use) { return said.contains(use); })
               ? "uses your data"
               : "";
}

// The levels among `words` that lol can ask for, the least first (`minimal` and `none` are none).
std::vector<Reasoning> levels_of(const boost::json::array* words) {
    std::vector<Reasoning> out;
    for (std::size_t i = 1; i < kReasoningNames.size(); ++i) {
        if (contains(words, kReasoningNames.at(i))) {
            out.push_back(static_cast<Reasoning>(i));
        }
    }
    return out;
}

// capabilities.thinking: {supported, types: {enabled: {supported}, adaptive: {supported}}}, and
// capabilities.effort: {supported, low: {supported}, …, max: {supported}}.
void read_thinking(const boost::json::object& caps, ModelInfo& info) {
    const auto supported = [](const boost::json::object& o) -> std::optional<bool> {
        const auto* v = o.if_contains("supported");
        return v != nullptr && v->is_bool() ? std::optional{v->get_bool()} : std::nullopt;
    };
    if (const auto* effort = json::object_at(caps, "effort")) {
        for (std::size_t i = 1; i < kReasoningNames.size(); ++i) {
            const auto* level = json::object_at(*effort, kReasoningNames.at(i));
            if (level != nullptr && supported(*level) == true) {
                info.efforts.push_back(static_cast<Reasoning>(i));
            }
        }
    }
    const auto* thinking = json::object_at(caps, "thinking");
    if (thinking == nullptr) {
        return;
    }
    info.reasoning = supported(*thinking);
    const auto* types = json::object_at(*thinking, "types");
    if (types == nullptr) {
        return;
    }
    const auto* adaptive = json::object_at(*types, "adaptive");
    const auto* enabled = json::object_at(*types, "enabled");
    if (adaptive != nullptr && supported(*adaptive) == true) {
        info.thinking_form = ThinkingForm::adaptive;
    } else if (enabled != nullptr && supported(*enabled) == true) {
        info.thinking_form = ThinkingForm::budget;
    }
}

// What a list calls each price, and how many of its units make USD per million tokens.
struct PriceNames {
    std::string_view in;
    std::string_view out;
    std::string_view cache_read;
    std::string_view cache_write;
    double scale = 1;
};

constexpr PriceNames kOpenRouterPrices{.in = "prompt",
                                       .out = "completion",
                                       .cache_read = "input_cache_read",
                                       .cache_write = "input_cache_write",
                                       .scale = kPerMillion}; // USD per token, as strings
constexpr PriceNames kModelsDevPrices{
    .in = "input", .out = "output", .cache_read = "cache_read", .cache_write = "cache_write"};
constexpr PriceNames kGatewayPrices{.in = "input_per_mtok",
                                    .out = "output_per_mtok",
                                    .cache_read = "cache_read_per_mtok",
                                    .cache_write = "cache_write_per_mtok"};
constexpr PriceNames kStoredPrices{
    .in = "in", .out = "out", .cache_read = "cache_read", .cache_write = "cache_write"};

// nullopt without an input and an output price.
std::optional<Pricing> read_prices(const boost::json::object& o, const PriceNames& names) {
    // Below zero is no price: OpenRouter lists "-1" for its routers, whose cost depends on who
    // answers. Taken as one, a single reply would lower the total by thousands of dollars.
    const auto price = [&](std::string_view name) -> std::optional<double> {
        const auto listed = json::number_at(o, name);
        return listed && std::isfinite(*listed) && *listed >= 0
                   ? std::optional{*listed * names.scale}
                   : std::nullopt;
    };
    const auto in = price(names.in);
    const auto out = price(names.out);
    if (!in || !out) {
        return std::nullopt;
    }
    return Pricing{.in = *in,
                   .out = *out,
                   .cache_read = price(names.cache_read),
                   .cache_write = price(names.cache_write)};
}

constexpr int kDayMinutes = 24 * 60;

Pricing flat(const Pricing::Step& p) {
    return {.in = p.in, .out = p.out, .cache_read = p.cache_read, .cache_write = p.cache_write};
}

Pricing::Step step_of(const Pricing& p, std::int64_t from = 0) {
    return {.from = from,
            .in = p.in,
            .out = p.out,
            .cache_read = p.cache_read,
            .cache_write = p.cache_write};
}

// A price class one of the two leaves out stays unknown: cost_ceiling() then takes its bound.
Pricing dearer(const Pricing& a, const Pricing& b) {
    const auto both = [](std::optional<double> x, std::optional<double> y) {
        return x && y ? std::optional{std::max(*x, *y)} : std::nullopt;
    };
    const auto prices = [&](const Pricing& x, const Pricing& y) {
        return Pricing{.in = std::max(x.in, y.in),
                       .out = std::max(x.out, y.out),
                       .cache_read = both(x.cache_read, y.cache_read),
                       .cache_write = both(x.cache_write, y.cache_write)};
    };
    auto out = prices(a, b);
    std::set<std::int64_t> thresholds{};
    for (const auto* p : {&a, &b}) {
        for (const auto& step : p->steps) {
            thresholds.insert(step.from);
        }
    }
    for (const auto from : thresholds) {
        const auto p = prices(a.at(from), b.at(from));
        out.steps.push_back(step_of(p, from));
    }
    return out;
}

// One step of a price that grows with the prompt; a list that names no threshold, or a price in it
// that is not one, adds none.
void add_step(Pricing& pricing,
              std::optional<std::int64_t> from,
              const boost::json::object& prices,
              const PriceNames& names) {
    const auto p = read_prices(prices, names);
    if (!p || !from || *from <= 0) {
        return;
    }
    pricing.steps.push_back(step_of(*p, *from));
    std::ranges::sort(pricing.steps, {}, &Pricing::Step::from);
}

// OpenRouter's `100` is 01:00 and `2400` the midnight after it: as a minute of the day.
std::optional<int> minute_of(const boost::json::object& o, std::string_view key) {
    const auto clock = json::int_at(o, key).value_or(0);
    const auto minute = clock % 100;
    if (clock < 0 || clock > 2400 || minute > 59) {
        return std::nullopt;
    }
    return static_cast<int>((clock / 100 * 60 + minute) % kDayMinutes);
}

// An OpenRouter override that holds at some hours: without days on all of them, without hours the
// whole day. One that names a day or an hour lol cannot read adds none.
void add_hours(Pricing& pricing, const boost::json::object& o) {
    constexpr std::array kDays{std::string_view{"sunday"},
                               std::string_view{"monday"},
                               std::string_view{"tuesday"},
                               std::string_view{"wednesday"},
                               std::string_view{"thursday"},
                               std::string_view{"friday"},
                               std::string_view{"saturday"}};
    const auto* days = json::array_at(o, "utc_days");
    if (days == nullptr && !o.contains("utc_start") && !o.contains("utc_end")) {
        return;
    }
    std::uint8_t on = 0;
    for (std::size_t day = 0; day < kDays.size(); ++day) {
        if (days == nullptr || contains(days, kDays[day])) {
            on = static_cast<std::uint8_t>(on | (1U << day));
        }
    }
    const auto from = minute_of(o, "utc_start");
    const auto to = minute_of(o, "utc_end");
    const auto p = read_prices(o, kOpenRouterPrices);
    if (on == 0 || !from || !to || !p) {
        return;
    }
    pricing.hours.push_back({.days = on, .from = *from, .to = *to, .price = step_of(*p)});
}

// The entries of the array `key`, those that are objects.
template <class Each>
void each_object(const boost::json::object& o, std::string_view key, Each each) {
    if (const auto* list = json::array_at(o, key)) {
        for (const auto& entry : *list) {
            if (const auto* object = entry.if_object()) {
                each(*object);
            }
        }
    }
}

// Who answers for a gateway's model, how that is billed and in which format to ask
// (multi-ai-router's rows: `resolved_model` on an alias, `owned_by` = the provider of an account
// behind it, `billing_classes`, `preferred_dialect`).
void read_gateway_row(const boost::json::object& m, ModelInfo& info) {
    const auto owner = json::string_at(m, "owned_by");
    info.source = gateway_word(owner);
    const auto* classes = json::array_at(m, "billing_classes");
    info.also_metered = contains(classes, "metered") &&
                        (contains(classes, "subscription") || contains(classes, "free"));
    info.stands_for = json::string_at(m, "resolved_model");
    if (info.stands_for.empty() && !says_vendor(info.id) && says_vendor(owner)) {
        info.stands_for = owner;
    }
    info.dialect = dialect_from_string(json::string_at(m, "preferred_dialect"));
    if (!info.dialect && (owner == "openai-oauth" || owner == "openai-api")) {
        // Before it said so itself (2.97): an OpenAI account's sealed reasoning comes back, and
        // with it the prompt cache of a tool loop, only in Anthropic's format.
        info.dialect = Dialect::anthropic;
    }
}

std::optional<ModelInfo> model_from_list_entry(const boost::json::object& m) {
    ModelInfo info{.id = std::string{json::string_at(m, "id")}};
    if (info.id.empty()) {
        return std::nullopt;
    }
    info.name = json::string_at(m, "display_name");
    if (info.name.empty()) {
        info.name = json::string_at(m, "name");
    }
    if (const auto created = json::int_at(m, "created")) {
        info.created = *created;
    } else if (const auto at = parse_rfc3339(json::string_at(m, "created_at"))) {
        info.created = unix_seconds(*at);
    }
    info.context = json::int_at(m, "context_length")
                       .or_else([&] { return json::int_at(m, "max_input_tokens"); })
                       .or_else([&] { return json::int_at(m, "context_window"); })
                       .or_else([&] { return json::int_at(m, "max_model_len"); }) // vLLM
                       .or_else([&]() -> std::optional<std::int64_t> {            // llama-server
                           const auto* meta = json::object_at(m, "meta");
                           return meta != nullptr ? json::int_at(*meta, "n_ctx") : std::nullopt;
                       })
                       .value_or(0);
    if (const auto* top = json::object_at(m, "top_provider")) {
        info.max_output = json::int_at(*top, "max_completion_tokens").value_or(0);
        if (info.context == 0) {
            info.context = json::int_at(*top, "context_length").value_or(0);
        }
    }
    if (info.max_output == 0) {
        info.max_output = json::int_at(m, "max_tokens")
                              .or_else([&] { return json::int_at(m, "max_output_tokens"); })
                              .or_else([&] { return json::int_at(m, "max_completion_tokens"); })
                              .value_or(0);
    }
    // A gateway's own fields (multi-ai-router): `reasoning: {supported, effort?}` and how the key
    // is billed for the model. OpenRouter's `reasoning: {supported_efforts}`.
    if (const auto* r = json::object_at(m, "reasoning")) {
        const auto* words = json::array_at(*r, "effort");
        info.efforts =
            levels_of(words != nullptr ? words : json::array_at(*r, "supported_efforts"));
        if (const auto* supported = r->if_contains("supported");
            supported != nullptr && supported->is_bool()) {
            info.reasoning = supported->get_bool();
        }
    }
    info.billing = gateway_word(json::string_at(m, "billing_class"));
    if (!info.billing.empty()) {
        read_gateway_row(m, info);
    }
    if (const auto* p = json::object_at(m, "pricing")) { // OpenRouter
        info.pricing = read_prices(*p, kOpenRouterPrices);
        info.price_varies = std::min(json::number_at(*p, kOpenRouterPrices.in).value_or(0),
                                     json::number_at(*p, kOpenRouterPrices.out).value_or(0)) < 0;
        if (info.pricing) {
            each_object(*p, "overrides", [&](const auto& other) {
                if (const auto from = json::int_at(other, "min_prompt_tokens")) {
                    add_step(*info.pricing, from, other, kOpenRouterPrices);
                } else {
                    add_hours(*info.pricing, other);
                }
            });
        }
    }
    if (const auto* params = json::array_at(m, "supported_parameters")) {
        info.tools = contains(params, "tools");
        info.reasoning = contains(params, "reasoning") || contains(params, "include_reasoning");
    }
    if (const auto* shape = json::object_at(m, "architecture")) { // OpenRouter
        if (const auto* inputs = json::array_at(*shape, "input_modalities")) {
            info.images = contains(inputs, "image");
        }
    }
    if (const auto* caps = json::object_at(m, "capabilities")) { // Anthropic
        read_thinking(*caps, info);
    }
    info.unfit = unfit_by(m);
    return info;
}

// The number behind the first `marker` that has one, a bracket or two characters between them.
std::optional<std::int64_t> number_after(std::string_view text, std::string_view marker) {
    for (auto at = text.find(marker); at != std::string_view::npos; at = text.find(marker, at)) {
        at += marker.size();
        const auto digits = text.find_first_of("0123456789", at);
        if (digits == std::string_view::npos) {
            return std::nullopt;
        }
        if (digits - at > 3) {
            continue;
        }
        std::int64_t value = 0;
        const auto [ptr, ec] =
            std::from_chars(text.data() + digits, text.data() + text.size(), value);
        if (ec == std::errc{} && value > 0) {
            return value;
        }
    }
    return std::nullopt;
}

std::optional<std::int64_t> number_before(std::string_view text, std::string_view marker) {
    const auto at = text.find(marker);
    if (at == std::string_view::npos || at == 0) {
        return std::nullopt;
    }
    auto end = at;
    while (end > 0 && text[end - 1] == ' ') {
        --end;
    }
    auto begin = end;
    while (begin > 0 && std::isdigit(static_cast<unsigned char>(text[begin - 1])) != 0) {
        --begin;
    }
    std::int64_t value = 0;
    const auto [ptr, ec] = std::from_chars(text.data() + begin, text.data() + end, value);
    return ec == std::errc{} && begin < end && value > 0 ? std::optional{value} : std::nullopt;
}

std::string lower(std::string_view text) {
    std::string out{text};
    std::ranges::transform(out, out.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    });
    return out;
}

// How servers say that a request is longer than the model's window, in lower case. Each stands in
// tests/provider_catalog_test.cpp as its server sends it, with where that is known from; so do the
// other 400s that sound alike. The window's size comes right behind these.
constexpr std::array<std::string_view, 18> kWindowBehind{
    "maximum context length is",                    // OpenAI, vLLM, SGLang, DeepSeek, OpenRouter
    "maximum context length of",                    // LiteLLM
    "maximum context length (",                     // vLLM
    "maximum context length:",                      // Fireworks
    "maximum prompt length is",                     // xAI
    "maximum model length of",                      // vLLM
    "exceeds the maximum number of tokens allowed", // Gemini
    "maximum allowed input length of",              // Poolside, by way of OpenRouter
    "exceeds the available context size",           // llama.cpp
    "longer than the model's context length",       // Together AI
    "context length is only",                       // vLLM until 2026
    "context length of only",                       // LM Studio until 2026
    "context length of",
    "context window of",
    "exceeded model token limit",                    // Kimi
    "range of input length should be [1,",           // Alibaba
    "`inputs` tokens + `max_new_tokens` must be <=", // Hugging Face's TGI, Together AI
    "`inputs` must have less than",                  // TGI
};

// The same without a number, or with one that is not looked for: the known window stands.
constexpr std::array<std::string_view, 18> kTooLong{
    "context_length_exceeded", // OpenAI, Codex, Groq, Cerebras
    "context length exceeded",
    "context window exceeded",               // LiteLLM, before it asks anybody
    "prompt is too long",                    // Anthropic, Fireworks
    "prompt too long",                       // z.ai, Ollama's cloud
    "prompt-too-long",                       // a gateway's signal
    "prompt exceeds max length",             // z.ai in China
    "token length too long",                 // z.ai
    "exceeds the model's context window",    // a Claude subscription behind a gateway
    "exceeds the context window",            // OpenAI
    "exceed context limit",                  // Anthropic
    "exceed_context_size_error",             // llama.cpp
    "exceeds the available context size",    // llama.cpp before it named the size
    "greater than the context length",       // LM Studio
    "when context the overflows",            // LM Studio until 2026
    "context window exceeds limit",          // MiniMax
    "exceeds the context length",            // Ollama
    "input is too long for requested model", // Amazon Bedrock
};

// Of a text in lower case.
std::optional<std::int64_t> window_in(std::string_view text) {
    for (const auto words : kWindowBehind) {
        if (auto n = number_after(text, words)) {
            return n;
        }
    }
    if (auto n = number_before(text, "maximum context length")) { // Mistral: "with 32768 maximum …"
        return n;
    }
    // Anthropic: "prompt is too long: 210000 tokens > 200000 maximum", and "input length and
    // `max_tokens` exceed context limit: 188240 + 21333 > 200000".
    if (text.contains("prompt is too long")) {
        return number_before(text, "maximum");
    }
    if (const auto at = text.find("exceed context limit"); at != std::string_view::npos) {
        return number_after(text.substr(at), ">");
    }
    return std::nullopt;
}

bool says_too_long(std::string_view said) {
    const auto text = lower(said);
    return std::ranges::any_of(kTooLong, [&](auto words) { return text.contains(words); }) ||
           window_in(text);
}

// v6: a v5 list lacks the prices that hold at some hours (v4: the levels a model thinks at and what
// only a gateway's catalog names; v3: whose accounts serve a model), so it is simply not read and
// is fetched again.
std::string list_key(const Endpoint& endpoint) {
    return std::format("catalog:v6:{}:{}:{}",
                       endpoint.name,
                       endpoint_identity(endpoint.base_url),
                       to_string(endpoint.dialect));
}

// The same list after models.dev enrichment, before learned limits.
std::string enriched_key(const Endpoint& endpoint) {
    return "enriched:" + list_key(endpoint);
}

// When the list was last asked again for a price, answered or not.
std::string relisted_key(const Endpoint& endpoint) {
    return "relisted:" + list_key(endpoint);
}

// Tells a list fetched with another API key apart (another account can serve other models)
// without storing the key: 64 bits of its SHA-256.
std::string key_digest(const Endpoint& endpoint) {
    const auto digest = net::sha256_of(endpoint.key);
    std::string out{};
    for (std::size_t i = 0; i < 8; ++i) {
        out += std::format("{:02x}", digest.at(i));
    }
    return out;
}

// The exact id, else the one entry with the same priced_id(): two candidates at different rates
// would make the cost depend on list order, so that is no match, though the model is listed.
struct Lookup {
    const ModelInfo* match = nullptr;
    bool listed = false;
};

Lookup lookup_as_written(const std::vector<ModelInfo>& models, std::string_view model) {
    if (const auto m = std::ranges::find(models, model, &ModelInfo::id); m != models.end()) {
        return {.match = &*m, .listed = true};
    }
    const ModelInfo* match = nullptr;
    const auto wanted = priced_id(model);
    for (const auto& info : models) {
        if (priced_id(info.id) == wanted) {
            if (match != nullptr) {
                return {.match = nullptr, .listed = true};
            }
            match = &info;
        }
    }
    return {.match = match, .listed = match != nullptr};
}

// The same for the model of a request, which may say on which host: "z-ai/glm-5.4:nitro".
Lookup lookup(const std::vector<ModelInfo>& models, std::string_view model) {
    const auto found = lookup_as_written(models, model);
    if (found.listed || !model.contains(':')) {
        return found;
    }
    return lookup_as_written(models, config::listed_id(model));
}

// Whether models.dev could still price `model`: listed without a price, by a seller it knows.
bool awaits_price(const std::vector<ModelInfo>& models,
                  std::string_view model,
                  std::string_view seller) {
    if (model.empty() || seller.empty()) {
        return false;
    }
    const auto* match = lookup(models, model).match;
    return match != nullptr && !match->pricing && !match->price_varies;
}

// One record per endpoint ({model: {tokens, at}}): a cached list costs one lookup, not one per
// model. v3: a v1 record may hold a key's tokens per minute for a model's window, and a v2 one does
// not say since when it holds; one refusal teaches a real window again.
std::string context_key(const Endpoint& endpoint) {
    return std::format("context:v3:{}:{}", endpoint.name, endpoint_identity(endpoint.base_url));
}

} // namespace

Pricing Pricing::at(std::int64_t prompt) const {
    Pricing now{.in = in, .out = out, .cache_read = cache_read, .cache_write = cache_write};
    for (const auto& step : steps) {
        if (prompt >= step.from) {
            now = flat(step);
        }
    }
    return now;
}

Pricing Pricing::at_hour(SystemTime now) const {
    const auto today = std::chrono::floor<std::chrono::days>(now);
    const auto minute =
        static_cast<int>(std::chrono::duration_cast<std::chrono::minutes>(now - today).count());
    const auto day = std::chrono::weekday{today}.c_encoding();
    const auto holds = [&](const Hours& h) {
        const auto end = h.to > h.from ? h.to : h.to + kDayMinutes;
        const auto on = [&](unsigned d) { return ((h.days >> (d % 7)) & 1U) != 0; };
        // Begun today, or yesterday and not over at midnight.
        return (on(day) && minute >= h.from && minute < end) ||
               (on(day + 6) && minute + kDayMinutes < end);
    };
    std::optional<Pricing> dearest{};
    for (const auto& h : hours) {
        if (holds(h)) {
            dearest = dearest ? dearer(*dearest, flat(h.price)) : flat(h.price);
        }
    }
    auto holding = dearest.value_or(at(0));
    holding.steps = steps;
    return holding;
}

std::string normalize_id(std::string_view id) {
    if (const auto slash = id.rfind('/'); slash != std::string_view::npos) {
        id.remove_prefix(slash + 1);
    }
    id = id.substr(0, id.find(':'));
    std::string out(id);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string_view priced_id(std::string_view id) {
    for (const std::string_view dialect : {"anthropic/", "openai/"}) {
        if (id.starts_with(dialect) && id.substr(dialect.size()).contains('/')) {
            return id.substr(dialect.size());
        }
    }
    return id;
}

std::expected<std::vector<ModelInfo>, std::string> parse_model_list(std::string_view body) {
    boost::system::error_code ec{};
    const auto v = boost::json::parse(body, ec);
    if (ec) {
        return std::unexpected(std::format("model list is not JSON: {}", ec.message()));
    }
    const boost::json::array* data = v.if_array();
    if (const auto* o = v.if_object(); data == nullptr && o != nullptr) {
        data = json::array_at(*o, "data");
        if (data == nullptr) {
            data = json::array_at(*o, "models");
        }
    }
    if (data == nullptr) {
        return std::unexpected(std::string{"model list has no data array"});
    }
    std::vector<ModelInfo> out{};
    out.reserve(data->size());
    for (const auto& entry : *data) {
        if (const auto* m = entry.if_object()) {
            if (auto info = model_from_list_entry(*m)) {
                out.push_back(std::move(*info));
            }
        }
    }
    return out;
}

std::expected<ModelsDev, std::string> parse_models_dev(std::string_view body) {
    boost::system::error_code ec{};
    const auto v = boost::json::parse(body, ec);
    const auto* root = ec ? nullptr : v.if_object();
    if (root == nullptr) {
        return std::unexpected(std::string{"models.dev answer is not a JSON object"});
    }
    ModelsDev out{};
    for (const auto& [provider_id, provider] : *root) {
        const auto* p = provider.if_object();
        const auto* models = p != nullptr ? json::object_at(*p, "models") : nullptr;
        if (models == nullptr) {
            continue;
        }
        for (const auto& [model_id, model] : *models) {
            const auto* m = model.if_object();
            if (m == nullptr) {
                continue;
            }
            const std::string_view raw_id = model_id;
            ModelInfo info{.id = std::string{raw_id},
                           .name = std::string{json::string_at(*m, "name")}};
            if (const auto* limit = json::object_at(*m, "limit")) {
                info.context = json::int_at(*limit, "context").value_or(0);
                info.max_output = json::int_at(*limit, "output").value_or(0);
            }
            if (const auto* cost = json::object_at(*m, "cost")) {
                info.pricing = read_prices(*cost, kModelsDevPrices);
                if (info.pricing) {
                    each_object(*cost, "tiers", [&](const auto& step) {
                        const auto* tier = json::object_at(step, "tier");
                        if (tier != nullptr && json::string_at(*tier, "type") == "context") {
                            add_step(
                                *info.pricing, json::int_at(*tier, "size"), step, kModelsDevPrices);
                        }
                    });
                }
            }
            if (const auto* t = m->if_contains("tool_call"); t != nullptr && t->is_bool()) {
                info.tools = t->get_bool();
            }
            if (const auto* r = m->if_contains("reasoning"); r != nullptr && r->is_bool()) {
                info.reasoning = r->get_bool();
            }
            each_object(*m, "reasoning_options", [&](const auto& option) {
                if (json::string_at(option, "type") == "effort") {
                    info.efforts = levels_of(json::array_at(option, "values"));
                }
            });
            if (const auto* shape = json::object_at(*m, "modalities")) {
                if (const auto* inputs = json::array_at(*shape, "input")) {
                    info.images = contains(inputs, "image");
                }
            }
            info.unfit = unfit_by(*m);
            if (const auto date = json::string_at(*m, "release_date"); date.size() == 10) {
                if (const auto t = parse_rfc3339(std::string{date} + "T00:00:00Z")) {
                    info.created = unix_seconds(*t);
                }
            }
            out.insert_or_assign(std::string{std::string_view{provider_id}} + "/" +
                                     std::string{raw_id},
                                 std::move(info));
        }
    }
    return out;
}

std::string_view billing_at(const std::string& base_url) {
    const auto seller = models_dev_seller({.base_url = base_url});
    return seller.empty() ? "" : seller.ends_with("-coding-plan") ? "subscription" : "metered";
}

std::string models_dev_seller(const Endpoint& endpoint) {
    const auto host = host_of(endpoint.base_url);

    if (host == "api.z.ai") { // the coding plan is a subscription, priced apart from the API
        return endpoint.base_url.find("/coding/") != std::string::npos ? std::string{kZaiPlan}
                                                                       : std::string{kZai};
    }
    if (config::at_openrouter(endpoint.base_url)) { // or a region of it
        return std::string{kOpenRouter};
    }
    const auto* it = std::ranges::find(kSellers, host, &Seller::host);
    return it != kSellers.end() ? std::string{it->id} : std::string{};
}

namespace {

// Limits and names may come from any seller's entry of the same model, the first party's (a bare
// id) preferred. Prices only from the serving seller's own entry for that exact id.
std::map<std::string, const ModelInfo*, std::less<>> best_by_name(const ModelsDev& dev) {
    std::map<std::string, const ModelInfo*, std::less<>> by_name{};
    for (const auto& [key, info] : dev) {
        auto name = normalize_id(info.id);
        const auto it = by_name.find(name);
        if (it == by_name.end() || (info.id.find('/') == std::string::npos &&
                                    it->second->id.find('/') != std::string::npos)) {
            by_name.insert_or_assign(std::move(name), &info);
        }
    }
    return by_name;
}

std::expected<std::string, std::string> models_dev_digest(std::string_view body) {
    auto all = parse_models_dev(body);
    if (!all) {
        return std::unexpected(std::move(all.error()));
    }
    boost::json::object models{};
    for (const auto& [key, m] : needed_of(*all)) {
        models[key] = to_json(m);
    }
    return boost::json::serialize(models);
}

// v5: what needed_of() keeps, with the levels a model thinks at.
constexpr PublicDoc kModelsDev{.key = "models.dev:v5",
                               .url = Catalog::kModelsDevUrl,
                               .name = "models.dev",
                               .digest = models_dev_digest};

boost::json::object stored_prices(double in,
                                  double out,
                                  std::optional<double> cache_read,
                                  std::optional<double> cache_write) {
    boost::json::object o{{kStoredPrices.in, in}, {kStoredPrices.out, out}};
    if (cache_read) {
        o[kStoredPrices.cache_read] = *cache_read;
    }
    if (cache_write) {
        o[kStoredPrices.cache_write] = *cache_write;
    }
    return o;
}

} // namespace

ModelsDev needed_of(const ModelsDev& dev) {
    std::set<const ModelInfo*> best{};
    for (const auto& [name, info] : best_by_name(dev)) {
        best.insert(info);
    }
    const auto known = [](std::string_view key) {
        const auto seller = key.substr(0, key.find('/'));
        return seller == kZai || seller == kZaiPlan ||
               std::ranges::contains(kSellers, seller, &Seller::id);
    };
    ModelsDev out{};
    for (const auto& [key, info] : dev) {
        if (best.contains(&info) || known(key)) {
            out.emplace(key, info);
        }
    }
    return out;
}

void enrich(std::vector<ModelInfo>& models, const ModelsDev& dev, std::string_view seller) {
    const auto by_name = best_by_name(dev);
    for (auto& m : models) {
        const ModelInfo* own = nullptr;
        std::optional<Pricing> own_price{};
        const auto sold_by = m.source == kOpenRouter ? kOpenRouter : seller;
        if (!sold_by.empty()) {
            // The exact id first, then its dialect alias; a price may come from the alias when
            // the exact entry has none.
            const auto id = config::listed_id(m.id); // a gateway may list one as "…:floor"
            const auto exact = dev.find(std::string{sold_by} + "/" + id);
            const auto alias = dev.find(std::string{sold_by} + "/" + std::string{priced_id(id)});
            if (exact != dev.end()) {
                own = &exact->second;
            } else if (alias != dev.end()) {
                own = &alias->second;
            }
            if (alias != dev.end() && own != nullptr && own != &alias->second && !own->pricing &&
                alias->second.pricing) {
                own_price = alias->second.pricing;
            }
        }
        const ModelInfo* any = own;
        if (any == nullptr) {
            const auto it = by_name.find(normalize_id(m.id));
            any = it != by_name.end() ? it->second : nullptr;
        }
        if (any == nullptr) {
            continue;
        }
        const auto& d = *any;
        if (m.name.empty()) {
            m.name = d.name;
        }
        if (m.context == 0) {
            m.context = d.context;
        }
        if (m.max_output == 0) {
            m.max_output = d.max_output;
        }
        if (!m.pricing && !m.price_varies && own != nullptr) {
            m.pricing = own->pricing ? own->pricing : own_price;
        }
        if (!m.tools) {
            m.tools = d.tools;
        }
        if (!m.reasoning) {
            m.reasoning = d.reasoning;
        }
        if (m.efforts.empty()) {
            m.efforts = d.efforts;
        }
        if (!m.images) {
            m.images = d.images;
        }
        if (m.created == 0) {
            m.created = d.created;
        }
        if (m.unfit.empty()) {
            m.unfit = own != nullptr ? own->unfit : std::string{}; // another seller's terms differ
        }
    }
}

namespace {

// A model only the gateway's catalog names: what an account that is billed by the token passes on.
std::optional<ModelInfo> passed_on(const boost::json::object& entry) {
    auto info = model_from_list_entry(entry);
    const auto* providers = json::array_at(entry, "providers");
    const auto* first =
        providers == nullptr || providers->empty() ? nullptr : providers->front().if_string();
    if (!info || first == nullptr) { // whose it is decides what it costs
        return std::nullopt;
    }
    info->source = gateway_word(*first);
    if (info->billing.empty()) { // before it said so itself (2.101)
        info->billing = "metered";
    }
    return info;
}

} // namespace

void apply_gateway_catalog(std::string_view body, std::vector<ModelInfo>& models) {
    boost::system::error_code ec{};
    const auto v = boost::json::parse(body, ec);
    const auto* root = ec ? nullptr : v.if_object();
    const auto* data = root != nullptr ? json::array_at(*root, "data") : nullptr;
    if (data == nullptr) {
        return;
    }
    for (const auto& e : *data) {
        const auto* entry = e.if_object();
        if (entry == nullptr) {
            continue;
        }
        auto it = std::ranges::find(models, json::string_at(*entry, "id"), &ModelInfo::id);
        if (it == models.end()) {
            auto more = passed_on(*entry);
            if (!more) {
                continue;
            }
            it = models.insert(models.end(), std::move(*more));
        }
        // The smallest window and output of every account behind the name: what any takes.
        if (const auto context = json::int_at(*entry, "context_length"); context && *context > 0) {
            it->context = *context;
        }
        if (const auto output = json::int_at(*entry, "max_output_tokens"); output && *output > 0) {
            it->max_output = *output;
        }
        if (const auto* p = json::object_at(*entry, "pricing")) {
            if (auto pricing = read_prices(*p, kGatewayPrices)) {
                if (const auto* dear = json::object_at(*p, "long_context")) {
                    add_step(
                        *pricing, json::int_at(*dear, "from_prompt_tokens"), *dear, kGatewayPrices);
                }
                it->pricing = std::move(pricing);
            }
        }
    }
}

std::optional<std::int64_t> context_limit_from_error(std::string_view body) {
    return window_in(lower(body));
}

std::optional<std::int64_t> rate_size_from_error(const Error& error) {
    return over_rate_size(error) ? number_after(error.body, "): Limit") : std::nullopt;
}

bool is_context_overflow(const Error& error) {
    if (over_rate_size(error)) {
        return !error.output_started;
    }
    // 422: Hugging Face's TGI, and Together AI. 500: LM Studio, whose `internal_error` it is.
    constexpr std::array kStatuses{400, 413, 422, 500};
    return !error.output_started && std::ranges::contains(kStatuses, error.status) &&
           (error.kind == ErrorKind::http || error.kind == ErrorKind::stream) &&
           (says_too_long(error.body) || says_too_long(error.message));
}

boost::json::value to_json(const ModelInfo& m) {
    boost::json::object o{{"id", m.id},
                          {"name", m.name},
                          {"context", m.context},
                          {"max_output", m.max_output},
                          {"created", m.created}};
    if (m.context_at > 0) {
        o["context_at"] = m.context_at;
    }
    if (const auto& p = m.pricing) {
        auto price = stored_prices(p->in, p->out, p->cache_read, p->cache_write);
        if (!p->steps.empty()) {
            auto& steps = price["steps"].emplace_array();
            for (const auto& s : p->steps) {
                auto step = stored_prices(s.in, s.out, s.cache_read, s.cache_write);
                step["from"] = s.from;
                steps.push_back(std::move(step));
            }
        }
        if (!p->hours.empty()) {
            auto& hours = price["hours"].emplace_array();
            for (const auto& h : p->hours) {
                auto entry =
                    stored_prices(h.price.in, h.price.out, h.price.cache_read, h.price.cache_write);
                entry["days"] = h.days;
                entry["from"] = h.from;
                entry["to"] = h.to;
                hours.push_back(std::move(entry));
            }
        }
        o["pricing"] = std::move(price);
    }
    if (m.price_varies) {
        o["price_varies"] = true;
    }
    if (m.tools) {
        o["tools"] = *m.tools;
    }
    if (m.reasoning) {
        o["reasoning"] = *m.reasoning;
    }
    if (!m.efforts.empty()) {
        auto& efforts = o["efforts"].emplace_array();
        for (const auto level : m.efforts) {
            efforts.emplace_back(name_of(level));
        }
    }
    if (m.images) {
        o["images"] = *m.images;
    }
    if (!m.billing.empty()) {
        o["billing"] = m.billing;
    }
    if (!m.source.empty()) {
        o["source"] = m.source;
    }
    if (m.also_metered) {
        o["also_metered"] = true;
    }
    if (!m.stands_for.empty()) {
        o["stands_for"] = m.stands_for;
    }
    if (m.dialect) {
        o["dialect"] = to_string(*m.dialect);
    }
    if (m.thinking_form) {
        o["thinking_form"] = *m.thinking_form == ThinkingForm::adaptive ? "adaptive" : "budget";
    }
    if (!m.unfit.empty()) {
        o["unfit"] = m.unfit;
    }
    return o;
}

std::optional<ModelInfo> model_from_json(const boost::json::value& v) {
    const auto* o = v.if_object();
    if (o == nullptr || json::string_at(*o, "id").empty()) {
        return std::nullopt;
    }
    ModelInfo m{.id = std::string{json::string_at(*o, "id")},
                .name = std::string{json::string_at(*o, "name")},
                .context = json::int_at(*o, "context").value_or(0),
                .context_at = json::int_at(*o, "context_at").value_or(0),
                .max_output = json::int_at(*o, "max_output").value_or(0),
                .created = json::int_at(*o, "created").value_or(0),
                .unfit = std::string{json::string_at(*o, "unfit")},
                .billing = std::string{json::string_at(*o, "billing")},
                .source = std::string{json::string_at(*o, "source")},
                .also_metered = json::bool_at(*o, "also_metered"),
                .stands_for = std::string{json::string_at(*o, "stands_for")},
                .dialect = dialect_from_string(json::string_at(*o, "dialect"))};
    if (const auto* p = json::object_at(*o, "pricing")) {
        m.pricing = read_prices(*p, kStoredPrices);
        if (m.pricing) {
            each_object(*p, "steps", [&](const auto& step) {
                add_step(*m.pricing, json::int_at(step, "from"), step, kStoredPrices);
            });
            each_object(*p, "hours", [&](const auto& h) {
                if (const auto price = read_prices(h, kStoredPrices)) {
                    m.pricing->hours.push_back(
                        {.days = static_cast<std::uint8_t>(json::int_at(h, "days").value_or(0)),
                         .from = static_cast<int>(json::int_at(h, "from").value_or(0)),
                         .to = static_cast<int>(json::int_at(h, "to").value_or(0)),
                         .price = step_of(*price)});
                }
            });
        }
    }
    m.price_varies = json::bool_at(*o, "price_varies");
    if (const auto* t = o->if_contains("tools"); t != nullptr && t->is_bool()) {
        m.tools = t->get_bool();
    }
    if (const auto* r = o->if_contains("reasoning"); r != nullptr && r->is_bool()) {
        m.reasoning = r->get_bool();
    }
    m.efforts = levels_of(json::array_at(*o, "efforts"));
    if (const auto* i = o->if_contains("images"); i != nullptr && i->is_bool()) {
        m.images = i->get_bool();
    }
    if (const auto form = json::string_at(*o, "thinking_form"); !form.empty()) {
        m.thinking_form = form == "adaptive" ? ThinkingForm::adaptive : ThinkingForm::budget;
    }
    return m;
}

std::optional<Catalog::Stamped<std::vector<ModelInfo>>> Catalog::cached_list(
    std::string_view key, const Endpoint& endpoint, std::string_view wanted) const {
    const auto raw = cache_.get(key);
    if (!raw) {
        return std::nullopt;
    }
    boost::system::error_code ec{};
    const auto v = boost::json::parse(*raw, ec);
    const auto* o = ec ? nullptr : v.if_object();
    const auto* models = o != nullptr ? json::array_at(*o, "models") : nullptr;
    if (models == nullptr || json::string_at(*o, "key") != key_digest(endpoint)) {
        return std::nullopt;
    }
    const auto fetched =
        SystemTime{std::chrono::seconds{json::int_at(*o, "fetched_at").value_or(0)}};
    std::vector<ModelInfo> out{};
    out.reserve(models->size());
    for (const auto& m : *models) {
        if (auto info = model_from_json(m)) {
            out.push_back(std::move(*info));
        }
    }
    if (!wanted.empty()) {
        // An ambiguous alias may be a new exact id by now: look again, but not on every call.
        const auto [match, listed] = lookup(out, wanted);
        if (!listed || (match == nullptr && clock_.now() - fetched >= kRetry)) {
            return std::nullopt;
        }
    }
    return Stamped{.value = std::move(out), .fetched = fetched};
}

void Catalog::cache_list(std::string_view key,
                         const Endpoint& endpoint,
                         const Stamped<std::vector<ModelInfo>>& list) {
    boost::json::array stored{};
    for (const auto& m : list.value) {
        stored.push_back(to_json(m));
    }
    cache_.put(
        key,
        boost::json::serialize(boost::json::object{{"fetched_at", unix_seconds(list.fetched)},
                                                   {"key", key_digest(endpoint)},
                                                   {"models", std::move(stored)}}));
}

bool LearnedWindow::holds(const ModelInfo* listed, SystemTime now) const {
    return now - at < kLearnedLife &&
           (listed == nullptr || listed->context <= 0 || listed->context_at <= unix_seconds(at));
}

Catalog::LearnedWindows Catalog::stored_windows(const Endpoint& endpoint) const {
    LearnedWindows out{};
    const auto raw = cache_.get(context_key(endpoint));
    boost::system::error_code ec{};
    const auto v = raw ? boost::json::parse(*raw, ec) : boost::json::value{};
    const auto* rows = ec ? nullptr : v.if_object();
    if (rows == nullptr) {
        return out;
    }
    for (const auto& [id, row] : *rows) {
        const auto* o = row.if_object();
        const auto tokens = o != nullptr ? json::int_at(*o, "tokens").value_or(0) : 0;
        if (tokens > 0) {
            out.emplace(id,
                        LearnedWindow{.tokens = tokens,
                                      .at = SystemTime{std::chrono::seconds{
                                          json::int_at(*o, "at").value_or(0)}}});
        }
    }
    return out;
}

void Catalog::store_windows(const Endpoint& endpoint, const LearnedWindows& windows) {
    boost::json::object rows{};
    for (const auto& [id, window] : windows) {
        if (window.holds(nullptr, clock_.now())) {
            rows[id] =
                boost::json::object{{"tokens", window.tokens}, {"at", unix_seconds(window.at)}};
        }
    }
    cache_.put(context_key(endpoint), boost::json::serialize(rows));
}

std::string Catalog::id_of(std::string_view provider, std::string_view model) const {
    const auto known = known_.find(provider);
    const auto* listed = known == known_.end() ? nullptr : lookup(known->second.value, model).match;
    return std::string{listed != nullptr ? std::string_view{listed->id} : model};
}

void Catalog::apply_learned(std::string_view provider, ModelInfo& model) const {
    const auto windows = windows_.find(provider);
    if (windows == windows_.end()) {
        return;
    }
    const auto learned = windows->second.find(model.id);
    if (learned != windows->second.end() && learned->second.holds(&model, clock_.now())) {
        model.context = learned->second.tokens;
    }
}

void Catalog::remember(const Endpoint& endpoint,
                       Stamped<std::vector<ModelInfo>> list,
                       std::vector<ModelInfo>* models) {
    const std::scoped_lock lock(mutex_);
    known_.insert_or_assign(endpoint.name, std::move(list));
    windows_.insert_or_assign(endpoint.name, stored_windows(endpoint));
    if (models != nullptr) {
        for (auto& m : *models) {
            apply_learned(endpoint.name, m);
        }
    }
}

bool Catalog::stale(std::string_view provider) const {
    const std::scoped_lock lock(mutex_);
    const auto it = known_.find(provider);
    return it != known_.end() && expired(it->second.fetched);
}

void Catalog::begin_run() {
    const std::scoped_lock lock(mutex_);
    started_.clear();
}

std::optional<RunPrice> Catalog::run_price(std::string_view provider,
                                           std::string_view model) const {
    const auto latest = find(provider, model).and_then(&ModelInfo::pricing);
    const std::scoped_lock lock(mutex_);
    const std::pair key{std::string{provider}, std::string{model}};
    auto at = started_.find(key);
    if (at == started_.end()) {
        if (!latest) {
            return std::nullopt;
        }
        at = started_.emplace(key, *latest).first;
    }
    const auto now = clock_.now();
    const auto shown = at->second.at_hour(now);
    return RunPrice{.shown = shown, .cap = latest ? dearer(shown, latest->at_hour(now)) : shown};
}

boost::asio::awaitable<std::expected<Catalog::Stamped<ModelsDev>, Error>>
Catalog::models_dev(bool refetch) {
    auto copy = refetch ? std::nullopt : cached_doc(cache_, kModelsDev);
    if (!copy) {
        auto fetched = co_await fetch_doc(transport_, cache_, clock_, kModelsDev);
        if (!fetched) {
            co_return std::unexpected(std::move(fetched.error()));
        }
        copy = std::move(*fetched);
    }
    Stamped<ModelsDev> out{.value = {}, .fetched = copy->fetched};
    boost::system::error_code ec{};
    const auto v = boost::json::parse(copy->digest, ec);
    if (const auto* models = ec ? nullptr : v.if_object()) {
        for (const auto& [key, m] : *models) {
            if (auto info = model_from_json(m)) {
                out.value.emplace(std::string{key}, std::move(*info));
            }
        }
    }
    co_return out;
}

boost::asio::awaitable<std::expected<Catalog::Stamped<ModelsDev>, Error>>
Catalog::latest_models_dev() {
    const auto copy = cached_doc(cache_, kModelsDev);
    const bool ask =
        !copy || (expired(copy->fetched) && claim_refresh(cache_, clock_.now(), kModelsDev.key));
    if (ask) {
        auto fetched = co_await models_dev(true);
        if (fetched || !copy || fetched.error().kind == ErrorKind::cancelled) {
            co_return fetched;
        }
    }
    co_return co_await models_dev(false);
}

boost::asio::awaitable<void> Catalog::warm() {
    if (!cached_doc(cache_, kModelsDev)) {
        (void)co_await fetch_doc(transport_, cache_, clock_, kModelsDev);
    }
}

boost::asio::awaitable<std::expected<void, Error>> Catalog::refresh(const Endpoint& endpoint) {
    if (auto safe = check_endpoint(endpoint); !safe) {
        co_return std::unexpected(std::move(safe.error()));
    }
    const auto take_new = [&] { // another process may have been at it
        auto cached = cached_list(enriched_key(endpoint), endpoint, {});
        if (!cached || expired(cached->fetched)) {
            return false;
        }
        remember(endpoint, std::move(*cached));
        return true;
    };
    if (take_new() || !claim_refresh(cache_, clock_.now(), list_key(endpoint)) || take_new()) {
        co_return std::expected<void, Error>{};
    }
    auto fetched = co_await fetch_list(endpoint);
    if (!fetched) {
        co_return std::unexpected(std::move(fetched.error()));
    }
    Stamped<std::vector<ModelInfo>> list{.value = std::move(*fetched), .fetched = clock_.now()};
    cache_list(list_key(endpoint), endpoint, list);
    auto dev = co_await latest_models_dev();
    if (!dev) {
        co_return std::unexpected(std::move(dev.error()));
    }
    enrich(list.value, dev->value, models_dev_seller(endpoint));
    list.fetched = std::min(list.fetched, dev->fetched); // expires with the older
    cache_list(enriched_key(endpoint), endpoint, list);
    remember(endpoint, std::move(list));
    co_return std::expected<void, Error>{};
}

boost::asio::awaitable<std::expected<std::vector<ModelInfo>, Error>>
Catalog::fetch_list(const Endpoint& endpoint) {
    auto models = co_await fetch_pages(endpoint);
    if (models &&
        std::ranges::any_of(*models, [](const ModelInfo& m) { return !m.billing.empty(); })) {
        // A gateway: its own catalog has the prices and the window every account can take. Not
        // there (an older gateway, a hiccup): the list stands, priced by models.dev as before.
        auto r = co_await transport_.request(
            http_get(api_url(endpoint.base_url, "/catalog"),
                     auth_headers(endpoint.dialect, endpoint.key, endpoint.bearer)));
        if (r && r->status == 200) {
            apply_gateway_catalog(r->body, *models);
        }
    }
    if (models) {
        const auto now = unix_seconds(clock_.now());
        for (auto& m : *models) {
            m.context_at = m.context > 0 ? now : 0;
        }
    }
    co_return models;
}

boost::asio::awaitable<std::expected<std::vector<ModelInfo>, Error>>
Catalog::fetch_pages(const Endpoint& endpoint) {
    std::vector<ModelInfo> models{};
    std::string after{}; // Anthropic pagination; other lists come in one page
    for (int page = 0;; ++page) {
        if (page == kMaxPages) {
            co_return std::unexpected(
                Error{.kind = ErrorKind::http,
                      .status = 200,
                      .message = std::format("model list still has more after {} pages", kMaxPages),
                      .provider = endpoint.name});
        }
        std::string path = "/models";
        if (endpoint.dialect == Dialect::anthropic) {
            path += "?limit=1000";
            if (!after.empty()) {
                path += "&after_id=" + after;
            }
        }
        auto r = co_await transport_.request(
            http_get(api_url(endpoint.base_url, path),
                     auth_headers(endpoint.dialect, endpoint.key, endpoint.bearer)));
        if (!r) {
            co_return std::unexpected(from_net(r.error(), endpoint.name));
        }
        if (r->status != 200) {
            co_return std::unexpected(
                Error{.kind = ErrorKind::http,
                      .status = static_cast<int>(r->status),
                      .message = "model list",
                      .body = redact(std::move(r->body), endpoint),
                      .headers = decision_headers(std::move(r->headers), endpoint),
                      .provider = endpoint.name});
        }
        auto parsed = parse_model_list(r->body);
        if (!parsed) {
            co_return std::unexpected(Error{.kind = ErrorKind::http,
                                            .status = 200,
                                            .message = parsed.error(),
                                            .provider = endpoint.name});
        }
        std::ranges::move(*parsed, std::back_inserter(models));
        if (endpoint.dialect != Dialect::anthropic) {
            co_return models;
        }
        boost::system::error_code ec{};
        const auto v = boost::json::parse(r->body, ec);
        const auto* o = ec ? nullptr : v.if_object();
        if (o == nullptr || !json::bool_at(*o, "has_more")) {
            co_return models;
        }
        const auto next = json::string_at(*o, "last_id");
        if (next.empty() || next == after) {
            co_return std::unexpected(Error{.kind = ErrorKind::http,
                                            .status = 200,
                                            .message = "model list pagination did not advance",
                                            .provider = endpoint.name});
        }
        after = next;
    }
}

boost::asio::awaitable<std::expected<CatalogResult, Error>>
Catalog::models(const Endpoint& endpoint) {
    if (auto safe = check_endpoint(endpoint); !safe) {
        co_return std::unexpected(std::move(safe.error()));
    }
    const auto missed = take_missed(endpoint.name);
    const auto seller = models_dev_seller(endpoint);
    // What find() missed and models.dev could still price; empty when there is nothing.
    const auto to_price = [&](const std::vector<ModelInfo>& models) -> std::string_view {
        for (const std::string_view model : {missed.unlisted, missed.unpriced}) {
            if (awaits_price(models, model, seller)) {
                return model;
            }
        }
        return {};
    };
    auto enriched = cached_list(enriched_key(endpoint), endpoint, missed.unlisted);
    const auto answer = [&] {
        remember(endpoint, *enriched, &enriched->value);
        return CatalogResult{.models = std::move(enriched->value),
                             .metadata_error = {},
                             .fetched = enriched->fetched,
                             .stale = expired(enriched->fetched)};
    };
    if (enriched && missed.unlisted.empty() && missed.unpriced.empty()) {
        co_return answer(); // the usual case: one read
    }
    auto listed = cached_list(list_key(endpoint), endpoint, missed.unlisted);
    // Listed without a price, by a provider that prices its own models or that models.dev does not
    // know: its list may have the price by now.
    const auto unpriced = [&](std::string_view model) {
        const auto& models = enriched ? enriched->value : listed->value;
        const auto* match = model.empty() ? nullptr : lookup(models, model).match;
        return match != nullptr && !match->pricing;
    };
    const bool relist = listed && clock_.now() - listed->fetched >= kRetry &&
                        clock_.now() - relisted_at(endpoint) >= kRetry &&
                        (unpriced(missed.unlisted) || unpriced(missed.unpriced)) &&
                        (seller.empty() || std::ranges::any_of(listed->value, [](const auto& m) {
                             return m.pricing.has_value();
                         }));
    if (enriched && !relist && to_price(enriched->value).empty()) {
        co_return answer();
    }
    if (relist) {
        // Before the fetch: a provider whose list hangs or fails is not asked on every start.
        cache_.put(relisted_key(endpoint), std::format("{}", unix_seconds(clock_.now())));
    }
    // The raw list is cached apart from the enriched one, which is stored only when models.dev
    // answered: an outage during one refetch does not leave the list unenriched for a day.
    Stamped<std::vector<ModelInfo>> list{};
    const bool ask = !listed || relist;
    if (listed) {
        list = std::move(*listed);
    }
    if (ask) {
        auto fetched = co_await fetch_list(endpoint);
        if (fetched) {
            list = {.value = std::move(*fetched), .fetched = clock_.now()};
            cache_list(list_key(endpoint), endpoint, list);
            if (!missed.unlisted.empty() && !lookup(list.value, missed.unlisted).listed) {
                const std::scoped_lock lock(mutex_);
                std::erase_if(absent_,
                              [&](const auto& a) { return list.fetched - a.second >= kAbsent; });
                absent_[{endpoint.name, missed.unlisted}] = list.fetched;
            }
        } else if (!relist || fetched.error().kind == ErrorKind::cancelled) {
            co_return std::unexpected(std::move(fetched.error()));
        } // else asked only for a price: the cached list still answers
    }

    CatalogResult result{.models = {}, .metadata_error = {}, .fetched = list.fetched};
    auto models = list.value; // enriched from the raw list each time: enrich() keeps what is set
    auto dev = co_await models_dev(false);
    if (dev) {
        enrich(models, dev->value, seller);
        // No price yet: ask for today's models.dev, unless the cached one is as new as the list
        // and under an hour old (a model nobody prices must not cost a download per start).
        if (!to_price(models).empty() &&
            (dev->fetched < list.fetched || clock_.now() - dev->fetched >= kRetry)) {
            dev = co_await models_dev(true);
            if (dev) {
                models = list.value;
                enrich(models, dev->value, seller);
            } else {
                put_back(endpoint.name, missed); // still unpriced: the next models() asks again
            }
        }
    }
    if (dev) {
        result.fetched = std::min(list.fetched, dev->fetched); // expires with the older
        cache_list(enriched_key(endpoint), endpoint, {.value = models, .fetched = result.fetched});
    } else if (dev.error().kind == ErrorKind::cancelled) {
        co_return std::unexpected(std::move(dev.error())); // cancelled, not a metadata outage
    } else {
        result.metadata_error = std::move(dev.error());
    }
    remember(endpoint, {.value = models, .fetched = result.fetched}, &models);
    result.models = std::move(models);
    result.stale = expired(result.fetched);
    co_return result;
}

void Catalog::learn_context(const Endpoint& endpoint,
                            std::string_view model,
                            std::int64_t context) {
    // One lock across read, merge and write: two models learned at once must not drop either.
    const std::scoped_lock lock(mutex_);
    auto windows = stored_windows(endpoint);
    windows.insert_or_assign(id_of(endpoint.name, model),
                             LearnedWindow{.tokens = context, .at = clock_.now()});
    store_windows(endpoint, windows);
    windows_.insert_or_assign(endpoint.name, std::move(windows));
}

void Catalog::note_prompt(const Endpoint& endpoint, std::string_view model, std::int64_t tokens) {
    const std::scoped_lock lock(mutex_);
    const auto known = windows_.find(endpoint.name);
    if (known == windows_.end()) {
        return;
    }
    const auto id = id_of(endpoint.name, model);
    const auto learned = known->second.find(id);
    if (learned == known->second.end() || learned->second.tokens >= tokens) {
        return; // of nearly every reply
    }
    auto windows = stored_windows(endpoint);
    if (const auto it = windows.find(id); it != windows.end() && it->second.tokens < tokens) {
        windows.erase(it);
        store_windows(endpoint, windows);
    }
    known->second = std::move(windows);
}

std::optional<ModelInfo> Catalog::find(std::string_view provider, std::string_view model) const {
    const std::scoped_lock lock(mutex_);
    if (const auto it = known_.find(provider); it != known_.end()) {
        if (const auto* match = lookup(it->second.value, model).match; match != nullptr) {
            if (!match->pricing) {
                missed_[std::string{provider}].unpriced = model;
            }
            auto info = *match;
            apply_learned(provider, info);
            return info;
        }
    }
    missed_[std::string{provider}].unlisted = model;
    return std::nullopt;
}

void Catalog::put_back(std::string_view provider, const Missed& missed) {
    const std::scoped_lock lock(mutex_);
    auto& now = missed_[std::string{provider}]; // a newer miss wins
    if (now.unlisted.empty()) {
        now.unlisted = missed.unlisted;
    }
    if (now.unpriced.empty()) {
        now.unpriced = missed.unpriced;
    }
}

SystemTime Catalog::relisted_at(const Endpoint& endpoint) const {
    const auto raw = cache_.get(relisted_key(endpoint)).value_or(std::string{});
    std::int64_t at = 0; // never, also when the record is unreadable
    (void)std::from_chars(raw.data(), raw.data() + raw.size(), at);
    return SystemTime{std::chrono::seconds{at}};
}

Catalog::Missed Catalog::take_missed(std::string_view provider) {
    const std::scoped_lock lock(mutex_);
    const auto it = missed_.find(provider);
    if (it == missed_.end()) {
        return {};
    }
    auto missed = std::move(it->second);
    missed_.erase(it);
    if (const auto absent = absent_.find({std::string{provider}, missed.unlisted});
        absent != absent_.end() && clock_.now() - absent->second < kAbsent) {
        missed.unlisted.clear();
    }
    return missed;
}

} // namespace lol::provider
