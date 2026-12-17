#include "lol/app/model_hub.hpp"

#include "lol/app/log.hpp"
#include "lol/provider/endpoint.hpp"
#include "lol/provider/probe.hpp"
#include "lol/provider/quirks.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <array>
#include <chrono>
#include <exception>
#include <format>
#include <optional>
#include <random>
#include <utility>

namespace lol::app {

namespace asio = boost::asio;

namespace {

constexpr auto kListWait = std::chrono::seconds{5};

// Before a reply that was cut off is asked again. One more cut in a row ends the call: each costs
// tokens, and what cuts every long reply would never let one through.
constexpr std::array<std::chrono::milliseconds, 5> kCutGaps{std::chrono::seconds{2},
                                                            std::chrono::seconds{10},
                                                            std::chrono::seconds{30},
                                                            std::chrono::seconds{60},
                                                            std::chrono::seconds{120}};

double roll() {
    std::random_device device;
    return std::uniform_real_distribution<double>{0.0, 1.0}(device);
}

std::string why_down(const provider::Error& error) {
    return error.status != 0       ? std::to_string(error.status)
           : error.message.empty() ? std::string{provider::to_string(error.kind)}
                                   : error.message;
}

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
    : providers_(std::move(providers))
    , keys_(keys)
    , deps_(std::move(deps))
    , outages_(deps_.observer) {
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

boost::asio::awaitable<std::expected<provider::CatalogResult, provider::Error>>
ModelHub::listing(std::string_view provider_name) {
    auto ep = co_await endpoint(provider_name, "");
    if (!ep) {
        co_return std::unexpected(std::move(ep.error()));
    }
    auto listed = co_await deps_.catalog.models(*ep);
    if (listed && listed->stale && deps_.on_stale) {
        deps_.on_stale(std::string{provider_name});
    }
    co_return listed;
}

boost::asio::awaitable<std::expected<std::vector<provider::ModelInfo>, provider::Error>>
ModelHub::models(std::string_view provider_name) {
    auto listed = co_await listing(provider_name);
    if (!listed) {
        co_return std::unexpected(std::move(listed.error()));
    }
    co_return std::move(listed->models);
}

boost::asio::awaitable<std::expected<void, provider::Error>>
ModelHub::refresh(std::string_view provider_name) {
    auto ep = co_await endpoint(provider_name, "");
    if (!ep) {
        co_return std::unexpected(std::move(ep.error()));
    }
    co_return co_await deps_.catalog.refresh(*ep);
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

boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
ModelHub::stream(const provider::Request& request, provider::EventSink& sink) {
    const auto ref = split_ref(request.model);
    if (!ref) {
        auto e = unknown_provider(request.model);
        e.message = std::format("model {} is not provider/model", request.model);
        co_return std::unexpected(std::move(e));
    }
    std::size_t tries = 0;
    std::size_t cuts = 0; // since the last complete reply: an outage between two does not reset it
    std::optional<Outages::Wait> waiting;
    for (;;) {
        auto reply = co_await ask(*ref, request, sink);
        if (reply) {
            outages_.answered(ref->provider);
            co_return reply;
        }
        auto& error = reply.error();
        std::chrono::milliseconds gap{0};
        if (provider::is_cut_off(error)) {
            outages_.answered(ref->provider);
            waiting.reset();
            tries = 0;
            if (cuts == kCutGaps.size()) {
                error.message = std::format(
                    "the reply was cut off {} times in a row: {}", cuts + 1, error.message);
                co_return reply;
            }
            log::warn("asking again: {}", provider::describe(error));
            sink.on_restart();
            gap = kCutGaps.at(cuts++);
        } else if (provider::is_retryable(error) && request.wait_out_outages) {
            if (!known_to_work(*ref)) {
                const auto* configured = find(ref->provider);
                error.message = std::format(
                    "no reply yet from {}, so lol does not wait for it (check the URL and the "
                    "network): {}",
                    configured != nullptr ? provider::host_of(configured->url) : ref->provider,
                    error.message.empty() ? provider::to_string(error.kind) : error.message);
                co_return reply;
            }
            if (!waiting || waiting->over()) {
                waiting.reset();
                log::warn("waiting for {}: {}", ref->provider, provider::describe(error));
                waiting.emplace(outages_, ref->provider, deps_.clock.now(), why_down(error));
            }
            gap = outage_gap(tries++, roll());
        } else {
            co_return reply;
        }
        if (!co_await provider::sleep_until(deps_.clock, deps_.clock.now() + gap, gap)) {
            co_return std::unexpected(provider::Error{.kind = provider::ErrorKind::cancelled,
                                                      .message = "cancelled",
                                                      .provider = ref->provider,
                                                      .model = ref->model});
        }
    }
}

bool ModelHub::renew_key(const std::string& provider_name, const std::string& refused) {
    const auto* configured = find(provider_name);
    if (configured == nullptr) {
        return false;
    }
    auto fresh = keys_.renew(configured->key, refused);
    if (!fresh) {
        log::warn(
            "{} refused its key, and no new one came: {}", provider_name, fresh.error().message);
        return false;
    }
    if (*fresh == refused) {
        return false;
    }
    if (deps_.on_new_key) {
        deps_.on_new_key(); // before the key is used anywhere
    }
    log::info("{} refused its key: going on with a new one from its command", provider_name);
    const std::scoped_lock lock(mutex_);
    for (const auto& [name, live] : live_) {
        if (live->name() == provider_name) {
            live->set_key(*fresh);
        }
    }
    resolved_keys_.insert_or_assign(provider_name, std::move(*fresh));
    return true;
}

bool ModelHub::known_to_work(const ModelRef& ref) const {
    {
        const std::scoped_lock lock(mutex_);
        if (resumed_providers_.contains(ref.provider)) {
            return true;
        }
    }
    return outages_.has_answered(ref.provider) ||
           (outages_.any_answered() && deps_.catalog.find(ref.provider, ref.model));
}

boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
ModelHub::ask(const ModelRef& ref, const provider::Request& request, provider::EventSink& sink) {
    if (!deps_.priced_only) {
        // The reply's cost comes from the list; without it, the cost stays blank.
        co_await list_once(ref);
    }
    if (deps_.priced_only) {
        auto info = deps_.catalog.find(ref.provider, ref.model);
        if (!info || !info->pricing) {
            // Not listed or priced yet: list the provider once, then look again.
            if (auto listed = co_await models(ref.provider); !listed) {
                co_return std::unexpected(std::move(listed.error()));
            }
            info = deps_.catalog.find(ref.provider, ref.model);
        }
        if (!info || !info->pricing) {
            co_return std::unexpected(provider::Error{
                .kind = provider::ErrorKind::config,
                .message = std::format("--max-cost needs a priced model, and the price of {} is "
                                       "unknown, so the cap could not count it",
                                       request.model),
                .provider = ref.provider,
                .model = ref.model});
        }
    }
    auto r = co_await router(ref);
    if (!r) {
        co_return std::unexpected(std::move(r.error()));
    }
    const auto key = [&] {
        const std::scoped_lock lock(mutex_);
        return resolved_keys_[ref.provider];
    }();
    auto reply = co_await (*r)->stream(request, sink);
    if (!reply && reply.error().status == 401 && !reply.error().output_started &&
        renew_key(ref.provider, key)) {
        reply = co_await (*r)->stream(request, sink);
    }
    if (!reply) {
        co_await learn(ref, reply.error());
    }
    co_return reply;
}

asio::awaitable<void> ModelHub::learn(const ModelRef& ref, const provider::Error& error) {
    if (error.status != 400 && error.status != 413) {
        co_return;
    }
    const auto window = provider::context_limit_from_error(error.body);
    if (!window) {
        co_return;
    }
    {
        const std::scoped_lock lock(mutex_);
        learned_.insert_or_assign(ref.str(), *window);
    }
    if (auto ep = co_await endpoint(ref.provider, ref.model)) {
        deps_.catalog.learn_context(*ep, ref.model, *window);
    }
}

asio::awaitable<void> ModelHub::list_once(const ModelRef& ref) {
    const auto mine = std::make_shared<Done>(co_await asio::this_coro::executor);
    for (;;) {
        if (deps_.catalog.find(ref.provider, ref.model)) {
            co_return;
        }
        std::shared_ptr<Done> busy;
        {
            const std::scoped_lock lock(mutex_);
            if (listed_.contains(ref.provider)) {
                co_return;
            }
            if (const auto [at, first] = listing_.try_emplace(ref.provider, mine); !first) {
                busy = at->second;
            }
        }
        if (!busy) {
            break;
        }
        // No longer than its kListWait. When an Esc stopped it, this one asks.
        (void)co_await busy->async_receive(asio::as_tuple(asio::use_awaitable));
    }
    std::exception_ptr stopped;
    try {
        auto listed = co_await asio::co_spawn(co_await asio::this_coro::executor,
                                              models(ref.provider),
                                              asio::cancel_after(kListWait, asio::use_awaitable));
        if (!listed) {
            log::warn("prices and limits of {}: {}", ref.str(), listed.error().message);
        }
    } catch (const std::exception& e) {
        stopped = std::current_exception();
        log::warn("prices and limits of {}: {}", ref.str(), e.what());
    }
    // Esc, not the time limit: the next turn may ask again.
    const bool by_user = stopped && (co_await asio::this_coro::cancellation_state).cancelled() !=
                                        asio::cancellation_type::none;
    {
        const std::scoped_lock lock(mutex_);
        if (!by_user) {
            listed_.insert(ref.provider);
        }
        listing_.erase(ref.provider);
    }
    mine->close();
    if (by_user) {
        std::rethrow_exception(stopped);
    }
}

agent::ModelLimits ModelHub::known_limits(std::string_view model) const {
    agent::ModelLimits limits;
    const auto ref = split_ref(model);
    if (!ref) {
        return limits;
    }
    if (const auto info = deps_.catalog.find(ref->provider, ref->model)) {
        limits = {.window = info->context, .max_output = info->max_output, .images = info->images};
    }
    const std::scoped_lock lock(mutex_);
    if (const auto it = learned_.find(model); it != learned_.end()) {
        limits.window = it->second;
    }
    return limits;
}

asio::awaitable<agent::ModelLimits> ModelHub::limits(std::string model) {
    if (const auto ref = split_ref(model)) {
        co_await list_once(*ref);
    }
    co_return known_limits(model);
}

} // namespace lol::app
