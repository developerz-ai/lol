#include "lol/app/model_hub.hpp"

#include "lol/app/log.hpp"
#include "lol/provider/endpoint.hpp"
#include "lol/provider/probe.hpp"
#include "lol/provider/quirks.hpp"

#include <boost/asio/cancel_after.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <chrono>
#include <format>
#include <utility>

namespace lol::app {

namespace asio = boost::asio;

namespace {

constexpr auto kPriceWait = std::chrono::seconds{5};

} // namespace

std::optional<ModelRef> split_ref(std::string_view ref) {
    const auto slash = ref.find('/');
    if (slash == std::string_view::npos || slash == 0 || slash + 1 == ref.size()) {
        return std::nullopt;
    }
    return ModelRef{.provider = std::string{ref.substr(0, slash)},
                    .model = std::string{ref.substr(slash + 1)}};
}

provider::Error unknown_provider(std::string_view name) {
    return provider::Error{.kind = provider::ErrorKind::config,
                           .status = 0,
                           .message = std::format("no provider named {} (run: lol init)", name),
                           .body = {},
                           .headers = {},
                           .output_started = false,
                           .provider = std::string{name},
                           .model = {}};
}

ModelHub::ModelHub(std::vector<config::Provider> providers, config::KeyResolver& keys, HubDeps deps)
    : providers_(std::move(providers)), keys_(keys), deps_(deps) {
}

const config::Provider* ModelHub::find(std::string_view name) const {
    for (const auto& p : providers_) {
        if (p.name == name) {
            return &p;
        }
    }
    return nullptr;
}

boost::asio::awaitable<std::expected<provider::Endpoint, provider::Error>>
ModelHub::endpoint(std::string_view provider_name, std::string_view model) {
    const auto* configured = find(provider_name);
    if (configured == nullptr) {
        co_return std::unexpected(unknown_provider(provider_name));
    }
    std::string key;
    {
        const std::scoped_lock lock(mutex_);
        if (auto it = resolved_keys_.find(provider_name); it != resolved_keys_.end()) {
            key = it->second;
        }
    }
    if (key.empty()) {
        auto resolved = keys_.resolve(configured->key);
        if (!resolved) {
            auto e = unknown_provider(provider_name);
            e.message =
                std::format("{}: {} {}",
                            provider_name,
                            resolved.error().message,
                            resolved.error().fix.empty() ? "" : "(" + resolved.error().fix + ")");
            co_return std::unexpected(std::move(e));
        }
        key = std::move(*resolved);
        const std::scoped_lock lock(mutex_);
        resolved_keys_.insert_or_assign(std::string{provider_name}, key);
    }
    provider::Endpoint ep{.name = configured->name,
                          .profile = configured->profile,
                          .base_url = configured->url,
                          .key = std::move(key),
                          .dialect = provider::Dialect::openai_chat,
                          .quirks = provider::quirks_for_host(provider::host_of(configured->url)),
                          .openrouter_routing = {}};
    auto caps = co_await provider::probe(deps_.transport, deps_.cache, ep);
    if (!caps) {
        co_return std::unexpected(std::move(caps.error()));
    }
    ep.dialect = provider::pick_dialect(*caps, model);
    co_return ep;
}

boost::asio::awaitable<std::expected<std::vector<provider::ModelInfo>, provider::Error>>
ModelHub::models(std::string_view provider_name) {
    auto ep = co_await endpoint(provider_name, "");
    if (!ep) {
        co_return std::unexpected(std::move(ep.error()));
    }
    auto listed = co_await deps_.catalog.models(*ep);
    if (!listed) {
        co_return std::unexpected(std::move(listed.error()));
    }
    co_return std::move(listed->models);
}

boost::asio::awaitable<std::expected<provider::Router*, provider::Error>>
ModelHub::router(const ModelRef& ref) {
    const auto key = ref.str();
    {
        const std::scoped_lock lock(mutex_);
        if (auto it = routers_.find(key); it != routers_.end()) {
            co_return it->second.get();
        }
    }
    auto ep = co_await endpoint(ref.provider, ref.model);
    if (!ep) {
        co_return std::unexpected(std::move(ep.error()));
    }
    const std::scoped_lock lock(mutex_);
    if (auto it = routers_.find(key); it != routers_.end()) {
        co_return it->second.get(); // another agent connected it meanwhile
    }
    const auto live_key = std::format("{}|{}", ep->name, provider::to_string(ep->dialect));
    auto live = live_.find(live_key);
    if (live == live_.end()) {
        auto made = std::make_unique<provider::Provider>(
            std::move(*ep),
            provider::ProviderDeps{.transport = deps_.transport,
                                   .cache = &deps_.cache,
                                   .gauge = &deps_.gauge,
                                   .clock = &deps_.clock});
        live = live_.emplace(live_key, std::move(made)).first;
    }
    auto made = provider::Router::create(
        {provider::Target{.provider = live->second.get(), .model = ref.model}},
        provider::RouterDeps{.clock = deps_.clock,
                             .gauge = deps_.gauge,
                             .catalog = &deps_.catalog,
                             .listener = deps_.listener});
    if (!made) {
        co_return std::unexpected(std::move(made.error()));
    }
    auto owned = std::make_unique<provider::Router>(std::move(*made));
    auto* raw = owned.get();
    routers_.emplace(key, std::move(owned));
    co_return raw;
}

bool ModelHub::first_listing(std::string_view provider_name) {
    const std::scoped_lock lock(mutex_);
    return listed_.emplace(provider_name).second;
}

boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
ModelHub::stream(const provider::Request& request, provider::EventSink& sink) {
    const auto ref = split_ref(request.model);
    if (!ref) {
        auto e = unknown_provider(request.model);
        e.message = std::format("model {} is not provider/model", request.model);
        co_return std::unexpected(std::move(e));
    }
    auto info = deps_.catalog.find(ref->provider, ref->model);
    if (!deps_.priced_only && !info && first_listing(ref->provider)) {
        // The reply's cost comes from the catalog, which an exact ref has not loaded yet. Once
        // per provider and bounded: without a price the cost stays blank, the turn still runs.
        auto listed = co_await asio::co_spawn(co_await asio::this_coro::executor,
                                              models(ref->provider),
                                              asio::cancel_after(kPriceWait, asio::use_awaitable));
        if (!listed) {
            log::warn("no prices for {}: {}", ref->provider, listed.error().message);
        }
    }
    if (deps_.priced_only) {
        if (!info || !info->pricing) {
            // Not listed or priced yet: list the provider once, then look again.
            if (auto listed = co_await models(ref->provider); !listed) {
                co_return std::unexpected(std::move(listed.error()));
            }
            info = deps_.catalog.find(ref->provider, ref->model);
        }
        if (!info || !info->pricing) {
            co_return std::unexpected(provider::Error{
                .kind = provider::ErrorKind::config,
                .message = std::format("--max-cost needs a priced model, and the price of {} is "
                                       "unknown, so the cap could not count it",
                                       request.model),
                .provider = ref->provider,
                .model = ref->model});
        }
    }
    auto r = co_await router(*ref);
    if (!r) {
        co_return std::unexpected(std::move(r.error()));
    }
    co_return co_await (*r)->stream(request, sink);
}

} // namespace lol::app
