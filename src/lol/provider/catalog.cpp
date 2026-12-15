#include "lol/provider/catalog.hpp"

#include "lol/provider/fuel.hpp"
#include "lol/provider/json_util.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <utility>

namespace lol::provider {

namespace {

constexpr double kPerMillion = 1'000'000.0;
constexpr int kMaxPages = 20;

std::int64_t unix_seconds(SystemTime t) {
    return std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count();
}

bool contains(const boost::json::array* a, std::string_view value) {
    return a != nullptr && std::ranges::any_of(*a, [&](const boost::json::value& v) {
               return v.is_string() && v.get_string() == value;
           });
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
                              .value_or(0);
    }
    if (const auto* p = json::object_at(m, "pricing")) { // OpenRouter: USD per token, as strings
        const auto in = json::number_at(*p, "prompt");
        const auto out = json::number_at(*p, "completion");
        if (in && out) {
            const auto per_million = [](double per_token) { return per_token * kPerMillion; };
            info.pricing = Pricing{
                .in = per_million(*in),
                .out = per_million(*out),
                .cache_read = json::number_at(*p, "input_cache_read").transform(per_million),
                .cache_write = json::number_at(*p, "input_cache_write").transform(per_million)};
        }
    }
    if (const auto* params = json::array_at(m, "supported_parameters")) {
        info.tools = contains(params, "tools");
        info.reasoning = contains(params, "reasoning") || contains(params, "include_reasoning");
    }
    return info;
}

std::optional<std::int64_t> number_after(std::string_view text, std::string_view marker) {
    const auto at = text.find(marker);
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    auto rest = text.substr(at + marker.size());
    const auto start = rest.find_first_of("0123456789");
    if (start == std::string_view::npos || start > 3) {
        return std::nullopt;
    }
    rest.remove_prefix(start);
    std::int64_t value = 0;
    const auto [ptr, ec] = std::from_chars(rest.data(), rest.data() + rest.size(), value);
    return ec == std::errc{} && value > 0 ? std::optional{value} : std::nullopt;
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

std::string list_key(const Endpoint& endpoint) {
    return std::format("catalog:{}:{}", endpoint.name, endpoint_identity(endpoint.base_url));
}

// One record per endpoint ({model: limit}): a cached list costs one lookup, not one per model.
std::string context_key(const Endpoint& endpoint) {
    return std::format("context:{}:{}", endpoint.name, endpoint_identity(endpoint.base_url));
}

Error fetch_error(const net::Error& e, std::string_view provider) {
    return Error{.kind =
                     e.code == net::Code::cancelled ? ErrorKind::cancelled : ErrorKind::transport,
                 .message = e.message,
                 .provider = std::string{provider}};
}

} // namespace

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
                const auto in = json::number_at(*cost, "input");
                const auto out_cost = json::number_at(*cost, "output");
                if (in && out_cost) {
                    info.pricing = Pricing{.in = *in,
                                           .out = *out_cost,
                                           .cache_read = json::number_at(*cost, "cache_read"),
                                           .cache_write = json::number_at(*cost, "cache_write")};
                }
            }
            if (const auto* t = m->if_contains("tool_call"); t != nullptr && t->is_bool()) {
                info.tools = t->get_bool();
            }
            if (const auto* r = m->if_contains("reasoning"); r != nullptr && r->is_bool()) {
                info.reasoning = r->get_bool();
            }
            if (const auto date = json::string_at(*m, "release_date"); date.size() == 10) {
                if (const auto t = parse_rfc3339(std::string{date} + "T00:00:00Z")) {
                    info.created = unix_seconds(*t);
                }
            }
            const bool reseller = raw_id.find('/') != std::string_view::npos;
            // First-party entries (bare ids) win the normalized key over resellers' copies.
            auto key = normalize_id(raw_id);
            if (const auto it = out.find(key);
                it == out.end() || (!reseller && it->second.id.find('/') != std::string::npos)) {
                out.insert_or_assign(std::move(key), std::move(info));
            }
        }
    }
    return out;
}

void enrich(std::vector<ModelInfo>& models, const ModelsDev& dev) {
    for (auto& m : models) {
        const auto it = dev.find(normalize_id(m.id));
        if (it == dev.end()) {
            continue;
        }
        const auto& d = it->second;
        // A reseller's "vendor/x" matched to the first party's "x": limits and names carry over,
        // the price does not (the reseller sets its own). Unknown beats wrong.
        const bool same_seller =
            m.id.find('/') == std::string::npos || d.id.find('/') != std::string::npos;
        if (m.name.empty()) {
            m.name = d.name;
        }
        if (m.context == 0) {
            m.context = d.context;
        }
        if (m.max_output == 0) {
            m.max_output = d.max_output;
        }
        if (!m.pricing && same_seller) {
            m.pricing = d.pricing;
        }
        if (!m.tools) {
            m.tools = d.tools;
        }
        if (!m.reasoning) {
            m.reasoning = d.reasoning;
        }
        if (m.created == 0) {
            m.created = d.created;
        }
    }
}

std::optional<std::int64_t> context_limit_from_error(std::string_view body) {
    if (auto n = number_after(body, "maximum context length is")) {
        return n;
    }
    if (auto n = number_before(body, "maximum")) { // "210000 tokens > 200000 maximum"
        return n;
    }
    if (auto n = number_after(body, "context window of")) {
        return n;
    }
    if (auto n = number_after(body, "context length of")) {
        return n;
    }
    return std::nullopt;
}

boost::json::value to_json(const ModelInfo& m) {
    boost::json::object o{{"id", m.id},
                          {"name", m.name},
                          {"context", m.context},
                          {"max_output", m.max_output},
                          {"created", m.created}};
    if (const auto& p = m.pricing) {
        boost::json::object price{{"in", p->in}, {"out", p->out}};
        if (p->cache_read) {
            price["cache_read"] = *p->cache_read;
        }
        if (p->cache_write) {
            price["cache_write"] = *p->cache_write;
        }
        o["pricing"] = std::move(price);
    }
    if (m.tools) {
        o["tools"] = *m.tools;
    }
    if (m.reasoning) {
        o["reasoning"] = *m.reasoning;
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
                .max_output = json::int_at(*o, "max_output").value_or(0),
                .created = json::int_at(*o, "created").value_or(0)};
    if (const auto* p = json::object_at(*o, "pricing")) {
        m.pricing = Pricing{.in = json::number_at(*p, "in").value_or(0),
                            .out = json::number_at(*p, "out").value_or(0),
                            .cache_read = json::number_at(*p, "cache_read"),
                            .cache_write = json::number_at(*p, "cache_write")};
    }
    if (const auto* t = o->if_contains("tools"); t != nullptr && t->is_bool()) {
        m.tools = t->get_bool();
    }
    if (const auto* r = o->if_contains("reasoning"); r != nullptr && r->is_bool()) {
        m.reasoning = r->get_bool();
    }
    return m;
}

std::optional<std::vector<ModelInfo>> Catalog::cached_list(std::string_view key) const {
    const auto raw = cache_.get(key);
    if (!raw) {
        return std::nullopt;
    }
    boost::system::error_code ec{};
    const auto v = boost::json::parse(*raw, ec);
    const auto* o = ec ? nullptr : v.if_object();
    const auto* models = o != nullptr ? json::array_at(*o, "models") : nullptr;
    if (models == nullptr) {
        return std::nullopt;
    }
    const auto fetched =
        SystemTime{std::chrono::seconds{json::int_at(*o, "fetched_at").value_or(0)}};
    if (clock_.now() - fetched >= kTtl) {
        return std::nullopt;
    }
    std::vector<ModelInfo> out{};
    out.reserve(models->size());
    for (const auto& m : *models) {
        if (auto info = model_from_json(m)) {
            out.push_back(std::move(*info));
        }
    }
    return out;
}

void Catalog::apply_learned(const Endpoint& endpoint, std::vector<ModelInfo>& models) const {
    const auto raw = cache_.get(context_key(endpoint));
    if (!raw) {
        return;
    }
    boost::system::error_code ec{};
    const auto v = boost::json::parse(*raw, ec);
    const auto* learned = ec ? nullptr : v.if_object();
    if (learned == nullptr) {
        return;
    }
    for (auto& m : models) {
        if (const auto limit = json::int_at(*learned, m.id); limit && *limit > 0) {
            m.context = *limit;
        }
    }
}

void Catalog::remember(std::string_view provider, const std::vector<ModelInfo>& models) {
    const std::scoped_lock lock(mutex_);
    known_.insert_or_assign(std::string{provider}, models);
}

boost::asio::awaitable<std::expected<ModelsDev, Error>> Catalog::models_dev() {
    constexpr std::string_view kKey = "models.dev";
    if (const auto raw = cache_.get(kKey)) {
        boost::system::error_code ec{};
        const auto v = boost::json::parse(*raw, ec);
        if (const auto* o = ec ? nullptr : v.if_object()) {
            const auto fetched =
                SystemTime{std::chrono::seconds{json::int_at(*o, "fetched_at").value_or(0)}};
            const auto* models = json::object_at(*o, "models");
            if (models != nullptr && clock_.now() - fetched < kTtl) {
                ModelsDev out;
                for (const auto& [key, m] : *models) {
                    if (auto info = model_from_json(m)) {
                        out.emplace(std::string{key}, std::move(*info));
                    }
                }
                co_return out;
            }
        }
    }
    // Built before the co_await: GCC 16 ICEs on a braced header list inside it.
    auto request = http_get(std::string{kModelsDevUrl}, {{"accept", "application/json"}});
    auto r = co_await transport_.request(std::move(request));
    if (!r) {
        co_return std::unexpected(fetch_error(r.error(), "models.dev"));
    }
    if (r->status != 200) {
        co_return std::unexpected(Error{.kind = ErrorKind::http,
                                        .status = static_cast<int>(r->status),
                                        .message = "models.dev",
                                        .provider = "models.dev"});
    }
    auto parsed = parse_models_dev(r->body);
    if (!parsed) {
        co_return std::unexpected(Error{.kind = ErrorKind::http,
                                        .status = 200,
                                        .message = parsed.error(),
                                        .provider = "models.dev"});
    }
    boost::json::object models{};
    for (const auto& [key, m] : *parsed) {
        models[key] = to_json(m);
    }
    cache_.put(kKey,
               boost::json::serialize(boost::json::object{
                   {"fetched_at", unix_seconds(clock_.now())}, {"models", std::move(models)}}));
    co_return std::move(*parsed);
}

boost::asio::awaitable<std::expected<std::vector<ModelInfo>, Error>>
Catalog::fetch_list(const Endpoint& endpoint) {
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
        auto r = co_await transport_.request(http_get(
            api_url(endpoint.base_url, path), auth_headers(endpoint.dialect, endpoint.key)));
        if (!r) {
            co_return std::unexpected(fetch_error(r.error(), endpoint.name));
        }
        if (r->status != 200) {
            co_return std::unexpected(Error{.kind = ErrorKind::http,
                                            .status = static_cast<int>(r->status),
                                            .message = "model list",
                                            .body = redact(std::move(r->body), endpoint.key),
                                            .headers = std::move(r->headers),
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
    // The raw list is what is cached; enrichment runs on every call, so a models.dev outage
    // during one refetch does not leave the list unenriched for a day.
    std::vector<ModelInfo> models{};
    if (auto cached = cached_list(list_key(endpoint))) {
        models = std::move(*cached);
    } else {
        auto fetched = co_await fetch_list(endpoint);
        if (!fetched) {
            co_return std::unexpected(std::move(fetched.error()));
        }
        models = std::move(*fetched);
        boost::json::array stored{};
        for (const auto& m : models) {
            stored.push_back(to_json(m));
        }
        cache_.put(list_key(endpoint),
                   boost::json::serialize(boost::json::object{
                       {"fetched_at", unix_seconds(clock_.now())}, {"models", std::move(stored)}}));
    }

    CatalogResult result{};
    auto dev = co_await models_dev();
    if (dev) {
        enrich(models, *dev);
    } else {
        result.metadata_error = std::move(dev.error());
    }
    apply_learned(endpoint, models);
    remember(endpoint.name, models);
    result.models = std::move(models);
    co_return result;
}

void Catalog::learn_context(const Endpoint& endpoint,
                            std::string_view model,
                            std::int64_t context) {
    const auto key = context_key(endpoint);
    boost::json::object learned{};
    if (const auto raw = cache_.get(key)) {
        boost::system::error_code ec{};
        auto v = boost::json::parse(*raw, ec);
        if (auto* o = ec ? nullptr : v.if_object()) {
            learned = std::move(*o);
        }
    }
    learned[model] = context;
    cache_.put(key, boost::json::serialize(learned));
    const std::scoped_lock lock(mutex_);
    if (const auto it = known_.find(endpoint.name); it != known_.end()) {
        for (auto& m : it->second) {
            if (m.id == model) {
                m.context = context;
            }
        }
    }
}

std::optional<ModelInfo> Catalog::find(std::string_view provider, std::string_view model) const {
    const std::scoped_lock lock(mutex_);
    const auto it = known_.find(provider);
    if (it == known_.end()) {
        return std::nullopt;
    }
    const auto m = std::ranges::find(it->second, model, &ModelInfo::id);
    return m != it->second.end() ? std::optional{*m} : std::nullopt;
}

} // namespace lol::provider
