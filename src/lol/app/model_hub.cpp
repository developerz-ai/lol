#include "lol/app/model_hub.hpp"

#include "lol/app/log.hpp"
#include "lol/config/env_profile.hpp"
#include "lol/provider/endpoint.hpp"
#include "lol/provider/probe.hpp"
#include "lol/provider/quirks.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <format>
#include <optional>
#include <random>
#include <ranges>
#include <set>
#include <utility>

namespace lol::app {

namespace asio = boost::asio;

namespace {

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

// The routers_ key of a chain's members: "a/x|b/y".
std::string router_key(std::span<const std::string> refs) {
    std::string key;
    for (const auto& ref : refs) {
        key += (key.empty() ? "" : "|") + ref;
    }
    return key;
}

// `then` checked against `providers`: each a full ref of one, all of one profile; `ref` itself
// left out.
std::expected<std::vector<std::string>, provider::Error>
check_chain(const std::vector<config::Provider>& providers,
            std::string_view ref,
            std::vector<std::string> then) {
    const auto profile_of = [&](std::string_view r) -> std::expected<std::string, provider::Error> {
        const auto split = split_ref(r);
        const auto it = split
                            ? std::ranges::find(providers, split->provider, &config::Provider::name)
                            : providers.end();
        if (it == providers.end()) {
            auto e = unknown_provider(split ? split->provider : r);
            e.message = std::format("{} is no <provider>/<model> of a configured provider", r);
            return std::unexpected(std::move(e));
        }
        return it->profile;
    };
    auto profile = profile_of(ref);
    if (!profile) {
        return std::unexpected(std::move(profile.error()));
    }
    std::erase(then, ref);
    for (const auto& other : then) {
        auto theirs = profile_of(other);
        if (!theirs) {
            return std::unexpected(std::move(theirs.error()));
        }
        if (*theirs != *profile) {
            return std::unexpected(provider::Error{
                .kind = provider::ErrorKind::config,
                .message = std::format("{} cannot stand in for {}: another profile, and failover "
                                       "never crosses profiles",
                                       other,
                                       ref)});
        }
    }
    return then;
}

} // namespace

std::string failover_line(const provider::Error& error, const provider::Target& next) {
    return std::format("▶ failover: {}/{} → {}/{} ({})",
                       error.provider,
                       error.model,
                       next.provider != nullptr ? next.provider->name() : std::string{},
                       next.model,
                       why_down(error));
}

std::optional<ModelRef> split_ref(std::string_view ref) {
    const auto slash = ref.find('/');
    if (slash == std::string_view::npos || slash == 0 || slash + 1 == ref.size()) {
        return std::nullopt;
    }
    return ModelRef{.provider = std::string{ref.substr(0, slash)},
                    .model = std::string{ref.substr(slash + 1)}};
}

Tier tier_of(const std::optional<provider::Pricing>& pricing) {
    return pricing && pricing->in < kCheapInputUsdPerMtok ? Tier::cheap : Tier::smart;
}

provider::Reasoning effort_for(std::string_view agent, Tier tier) {
    const auto role = agent.substr(0, agent.find(':'));
    const bool judgment = role == "judge" || role == "plan" || role == "review";
    if (tier == Tier::cheap) {
        return judgment ? provider::Reasoning::high : provider::Reasoning::medium;
    }
    return judgment ? provider::Reasoning::medium : provider::Reasoning::low;
}

std::vector<std::string_view> split_chain(std::string_view text) {
    std::vector<std::string_view> names;
    const auto trimmed = [](std::string_view s) {
        const auto first = s.find_first_not_of(" \t,");
        if (first == std::string_view::npos) {
            return std::string_view{};
        }
        return s.substr(first, s.find_last_not_of(" \t,") - first + 1);
    };
    constexpr std::string_view kThen = " then ";
    while (true) {
        const auto at = text.find(kThen);
        if (const auto name = trimmed(text.substr(0, at)); !name.empty()) {
            names.emplace_back(name);
        }
        if (at == std::string_view::npos) {
            return names;
        }
        text.remove_prefix(at + kThen.size());
    }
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
    : keys_(keys)
    , deps_(std::move(deps))
    , outages_(deps_.observer)
    , relay_(deps_.listener, deps_.observer) {
    auto fallbacks = checked_fallbacks(providers, std::exchange(deps_.fallbacks, {}));
    config_ = std::make_shared<const HubConfig>(
        HubConfig{.providers = std::move(providers), .fallbacks = std::move(fallbacks)});
}

std::map<std::string, std::vector<std::string>, std::less<>>
ModelHub::checked_fallbacks(const std::vector<config::Provider>& providers,
                            std::vector<config::Fallback> rows) const {
    std::map<std::string, std::vector<std::string>, std::less<>> out;
    for (auto& row : rows) {
        auto then = check_chain(providers, row.ref, std::move(row.then));
        if (!then) {
            log::warn("[fallback] {}: {}", row.ref, then.error().message);
            if (deps_.observer != nullptr) {
                deps_.observer->on_notice("[fallback] left out: " + then.error().message);
            }
            continue;
        }
        if (then->empty()) {
            out.erase(row.ref);
        } else {
            out.insert_or_assign(std::move(row.ref), std::move(*then));
        }
    }
    return out;
}

std::shared_ptr<const ModelHub::HubConfig> ModelHub::snapshot() const {
    const std::scoped_lock lock(mutex_);
    return config_;
}

std::shared_ptr<const std::vector<config::Provider>> ModelHub::providers() const {
    auto snap = snapshot();
    return {snap, &snap->providers}; // keeps its snapshot alive
}

void ModelHub::reconfigure(std::vector<config::Provider> providers,
                           std::vector<config::Fallback> fallbacks) {
    // Checked in full first (a row that does not fit is said before anything changes), then
    // published with the providers in one step: no request sees one without the other.
    auto chains = checked_fallbacks(providers, std::move(fallbacks));
    const std::scoped_lock lock(mutex_);
    auto next = std::make_shared<const HubConfig>(HubConfig{.providers = std::move(providers),
                                                            .fallbacks = std::move(chains),
                                                            .generation = config_->generation + 1});
    // Changed or gone: its connections, key, list and learned limits are of the old entry.
    std::set<std::string, std::less<>> changed;
    for (const auto& old : config_->providers) {
        if (std::ranges::find(next->providers, old) == next->providers.end()) {
            changed.insert(old.name);
        }
    }
    // A router's key is its members' refs, `a/x|b/y`.
    const auto touched = [&changed](std::string_view key) {
        for (const auto part : std::views::split(key, '|')) {
            const std::string_view ref{part};
            if (changed.contains(ref.substr(0, ref.find('/')))) {
                return true;
            }
        }
        return false;
    };
    for (auto it = live_.begin(); it != live_.end();) {
        if (changed.contains(it->second->name())) {
            it = live_.erase(it); // a route still streaming through it keeps it
        } else {
            ++it;
        }
    }
    for (auto it = routers_.begin(); it != routers_.end();) {
        if (touched(it->first)) {
            it = routers_.erase(it); // gone with its last stream
        } else {
            ++it;
        }
    }
    std::erase_if(learned_, [&](const auto& limit) { return touched(limit.first); });
    for (const auto& name : changed) {
        resolved_keys_.erase(name);
        if (const auto it = listed_.find(name); it != listed_.end()) {
            listed_.erase(it);
        }
    }
    // A route over untouched entries stays current; routes are found by their chain, so a chain
    // the new rows changed meets a new route.
    for (auto& [key, route] : routers_) {
        route->generation = next->generation;
    }
    config_ = std::move(next);
}

std::expected<void, provider::Error> ModelHub::set_fallbacks(std::string_view ref,
                                                             std::vector<std::string> then) {
    const std::scoped_lock lock(mutex_); // checked against the providers it is published with
    auto checked = check_chain(config_->providers, ref, std::move(then));
    if (!checked) {
        return std::unexpected(std::move(checked.error()));
    }
    auto next = std::make_shared<HubConfig>(*config_);
    if (checked->empty()) {
        if (const auto it = next->fallbacks.find(ref); it != next->fallbacks.end()) {
            next->fallbacks.erase(it);
        }
    } else {
        next->fallbacks.insert_or_assign(std::string{ref}, std::move(*checked));
    }
    config_ = std::move(next);
    return {};
}

std::vector<std::string> ModelHub::chain(std::string_view ref) const {
    std::vector<std::string> out{std::string{ref}};
    const auto snap = snapshot();
    if (const auto it = snap->fallbacks.find(ref); it != snap->fallbacks.end()) {
        out.insert(out.end(), it->second.begin(), it->second.end());
    }
    return out;
}

void ModelHub::Relay::on_usage(const provider::UsageRecord& record) {
    if (next_ != nullptr) {
        next_->on_usage(record);
    }
}

void ModelHub::Relay::on_park(provider::SystemTime until) {
    if (next_ != nullptr) {
        next_->on_park(until);
    }
}

void ModelHub::Relay::on_failover(const provider::Error& error, const provider::Target& next) {
    if (next_ != nullptr) {
        next_->on_failover(error, next);
    }
    const auto line = failover_line(error, next);
    log::warn("{}: {}", line, provider::describe(error));
    if (observer_ != nullptr) {
        observer_->on_notice(line);
    }
}

std::optional<config::Provider> ModelHub::find(std::string_view name) const {
    const auto snap = snapshot();
    const auto it = std::ranges::find(snap->providers, name, &config::Provider::name);
    return it == snap->providers.end() ? std::nullopt : std::optional{*it};
}

boost::asio::awaitable<std::expected<provider::Endpoint, provider::Error>>
ModelHub::endpoint(std::string_view provider_name, std::string_view model) {
    const auto snap = snapshot();
    const auto it = std::ranges::find(snap->providers, provider_name, &config::Provider::name);
    if (it == snap->providers.end()) {
        co_return std::unexpected(unknown_provider(provider_name));
    }
    co_return co_await connect(*snap, *it, model);
}

boost::asio::awaitable<std::expected<provider::Endpoint, provider::Error>>
ModelHub::connect(const HubConfig& snap, const config::Provider& entry, std::string_view model) {
    const std::string_view provider_name = entry.name;
    std::string key;
    {
        const std::scoped_lock lock(mutex_);
        if (auto it = resolved_keys_.find(provider_name);
            it != resolved_keys_.end() && snap.generation == config_->generation) {
            key = it->second; // of this entry: a changed one's key was dropped with it
        }
    }
    if (key.empty()) {
        auto resolved = keys_.resolve(entry.key);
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
        if (snap.generation == config_->generation) { // never an old entry's key for the new
            resolved_keys_.insert_or_assign(std::string{provider_name}, key);
        }
    }
    provider::Endpoint ep{.name = entry.name,
                          .profile = entry.profile,
                          .base_url = entry.url,
                          .key = std::move(key),
                          .dialect = provider::Dialect::openai_chat,
                          .bearer = config::sends_bearer(entry.key),
                          .quirks = provider::quirks_for_host(provider::host_of(entry.url)),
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
    // A gateway: how many of its accounts are ready. Read once, and not for longer than
    // pool_wait: a slow status endpoint must not hold up the list, cached or not. An outage reads
    // it again (stream()).
    if (listed && !deps_.gauge.reading(provider_name) &&
        std::ranges::any_of(listed->models,
                            [](const provider::ModelInfo& m) { return !m.billing.empty(); })) {
        try {
            co_await asio::co_spawn(co_await asio::this_coro::executor,
                                    read_pool(*ep),
                                    asio::cancel_after(deps_.pool_wait, asio::use_awaitable));
        } catch (const std::exception&) { // the wait ended; read_pool() logs its own failures
            log::warn("{}: no pool status within {} s",
                      provider_name,
                      std::chrono::duration<double>(deps_.pool_wait).count());
        }
    }
    co_return listed;
}

boost::asio::awaitable<void> ModelHub::read_pool(const provider::Endpoint& endpoint) {
    auto reading = co_await provider::read_router_providers(deps_.transport, endpoint);
    if (!reading) {
        log::warn("{}: no pool status: {}", endpoint.name, provider::describe(reading.error()));
        co_return;
    }
    if (auto& got = *reading; got.has_value()) {
        deps_.gauge.update(endpoint.name, std::move(got).value());
    }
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

std::shared_ptr<provider::Provider> ModelHub::live(provider::Endpoint endpoint) {
    const auto key = std::format("{}|{}", endpoint.name, provider::to_string(endpoint.dialect));
    auto it = live_.find(key);
    if (it == live_.end()) {
        auto made = std::make_shared<provider::Provider>(
            std::move(endpoint),
            provider::ProviderDeps{.transport = deps_.transport,
                                   .cache = &deps_.cache,
                                   .gauge = &deps_.gauge,
                                   .clock = &deps_.clock});
        it = live_.emplace(key, std::move(made)).first;
    }
    return it->second;
}

boost::asio::awaitable<std::expected<std::shared_ptr<ModelHub::Route>, provider::Error>>
ModelHub::router(const ModelRef& ref, std::vector<provider::Error>& skipped) {
    struct Member {
        ModelRef ref;
        provider::Endpoint endpoint;
        bool reasons = false;
        std::optional<provider::ThinkingForm> thinking_form{};
    };

    // Each pass reads one snapshot: the chain, the entries and their generation. A reconfigure
    // while its endpoints are read makes another pass, on the config now in use.
    for (;;) {
        std::shared_ptr<const HubConfig> snap;
        std::vector<std::string> names{ref.str()};
        {
            const std::scoped_lock lock(mutex_);
            snap = config_;
            if (const auto it = snap->fallbacks.find(ref.str()); it != snap->fallbacks.end()) {
                names.insert(names.end(), it->second.begin(), it->second.end());
            }
            if (auto it = routers_.find(router_key(names)); it != routers_.end()) {
                co_return it->second; // every member connected before: nothing to ask again
            }
        }

        std::vector<Member> members;
        std::optional<provider::Error> first_error;
        for (const auto& name : names) {
            const auto member = name == ref.str() ? std::optional{ref} : split_ref(name);
            if (!member) {
                continue; // set_fallbacks let only full refs in
            }
            if (name != ref.str() && deps_.priced_only) {
                // The cap could not count its replies (the first ref was checked by the caller).
                const auto info = deps_.catalog.find(member->provider, member->model);
                if (!info || !info->pricing) {
                    log::warn("--max-cost: {} has no known price, so it stands in for nothing",
                              name);
                    continue;
                }
            }
            const auto entry =
                std::ranges::find(snap->providers, member->provider, &config::Provider::name);
            std::expected<provider::Endpoint, provider::Error> ep =
                std::unexpected(unknown_provider(member->provider));
            if (entry != snap->providers.end()) {
                ep = co_await connect(*snap, *entry, member->model);
            }
            if (!ep) {
                // Never answered at all: the chain goes on without it for this call.
                log::warn("{} left out of this call: {}", name, provider::describe(ep.error()));
                if (members.empty()) {
                    auto told = ep.error();
                    told.provider = member->provider; // what the switch line names
                    told.model = member->model;
                    skipped.push_back(std::move(told));
                }
                if (!first_error) {
                    first_error = std::move(ep.error());
                }
                continue;
            }
            // Only what the list says can reason is asked to: a model nothing is known of may
            // refuse the parameter with a 400, which no fallback cures. The list was read before
            // (ask).
            const auto info = deps_.catalog.find(member->provider, member->model);
            members.push_back(Member{.ref = *member,
                                     .endpoint = std::move(*ep),
                                     .reasons = info && info->reasoning == true,
                                     .thinking_form = info ? info->thinking_form : std::nullopt});
        }
        std::vector<std::string> live_names;
        live_names.reserve(members.size());
        for (const auto& member : members) {
            live_names.push_back(member.ref.str());
        }
        const auto key = router_key(live_names);
        const std::scoped_lock lock(mutex_);
        if (snap->generation != config_->generation) {
            // Reconfigured while these endpoints were read: what failed or answered was the old
            // entry's, so neither a route nor an error of it is the answer.
            skipped.clear();
            continue;
        }
        if (members.empty()) {
            // Every member was left out: a --max-cost with no priced one, or none could be
            // reached.
            co_return std::unexpected(first_error.value_or(provider::Error{
                .kind = provider::ErrorKind::config,
                .message = std::format("--max-cost: no model in {}'s chain has a known price",
                                       ref.str())}));
        }
        if (auto it = routers_.find(key); it != routers_.end()) {
            co_return it->second; // made before, or by another agent meanwhile
        }
        auto route = std::make_shared<Route>();
        route->generation = snap->generation;
        std::vector<provider::Target> targets;
        targets.reserve(members.size());
        for (auto& member : members) {
            route->providers.push_back(live(std::move(member.endpoint)));
            targets.push_back(provider::Target{.provider = route->providers.back().get(),
                                               .model = member.ref.model,
                                               .reasons = member.reasons,
                                               .thinking_form = member.thinking_form});
        }
        auto made =
            provider::Router::create(std::move(targets),
                                     provider::RouterDeps{.clock = deps_.clock,
                                                          .gauge = deps_.gauge,
                                                          .catalog = &deps_.catalog,
                                                          .listener = &relay_,
                                                          .roll = deps_.roll ? deps_.roll : roll});
        if (!made) {
            co_return std::unexpected(std::move(made.error()));
        }
        route->router = std::make_unique<provider::Router>(std::move(*made));
        routers_.emplace(key, route);
        co_return route;
    }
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
            // A fallback may have answered: the first ref's provider is not known to work then.
            outages_.answered(reply->provider.empty() ? ref->provider : reply->provider);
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
            // A limit is the host answering: the URL and the network work, so it is waited out. A
            // 429 (free tiers send it all the time), or a 403, which is_retryable() takes only for
            // a plan's window that is used up.
            if (!known_to_work(*ref) && error.status != 429 && error.status != 403) {
                const auto configured = find(ref->provider);
                error.message = std::format(
                    "no reply yet from {}, so lol does not wait for it (check the URL and the "
                    "network): {}",
                    configured ? provider::host_of(configured->url) : ref->provider,
                    error.message.empty() ? provider::to_string(error.kind) : error.message);
                co_return reply;
            }
            if (!waiting || waiting->over()) {
                waiting.reset();
                log::warn("waiting for {}: {}", ref->provider, provider::describe(error));
                if (provider::gateway_verdict(error)) {
                    if (auto ep = co_await endpoint(ref->provider, ref->model)) {
                        co_await read_pool(*ep); // the wait line can say how the pool stands
                    }
                }
                waiting.emplace(outages_, ref->provider, deps_.clock.now(), why_down(error));
            }
            gap = outage_gap(tries++, deps_.roll ? deps_.roll() : roll());
            // A gateway that walked all its accounts says when one is free again.
            if (const auto verdict = provider::gateway_verdict(error);
                verdict && verdict->retry_after) {
                gap = std::max<std::chrono::milliseconds>(gap, *verdict->retry_after);
            }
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

bool ModelHub::renew_key(const std::string& provider_name,
                         const std::string& refused,
                         const Route& route) {
    if (!current(route)) {
        return false; // its entry is gone: renewing it would send to a retired endpoint
    }
    const auto configured = find(provider_name);
    if (!configured) {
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
    if (route.generation != config_->generation) {
        return false; // reconfigured while the command ran: the new entry has its own key
    }
    // Every dialect of it (its Chat and its Anthropic connection): one key, renewed once.
    const auto prefix = provider_name + "|";
    for (const auto& [key, live] : live_) {
        if (key.starts_with(prefix)) {
            live->set_key(*fresh);
        }
    }
    resolved_keys_.insert_or_assign(provider_name, std::move(*fresh));
    return true;
}

bool ModelHub::current(const Route& route) const {
    const std::scoped_lock lock(mutex_);
    return route.generation == config_->generation;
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
    // The fallbacks' prices too: the cost of a reply from one, and whether --max-cost may use it.
    const auto names = chain(ref.str());
    for (const auto& name : names) {
        const auto other = split_ref(name);
        if (!other || name == ref.str()) {
            continue;
        }
        if (!deps_.priced_only) {
            co_await list_once(*other);
        } else if (const auto info = deps_.catalog.find(other->provider, other->model);
                   !info || !info->pricing) {
            (void)co_await models(other->provider); // a miss leaves it out of the chain
        }
    }
    // What is sent: the request, with the reasoning its tier and role ask for, unless its agent
    // was given one. The router passes it on
    // only to a target that reasons (Target::reasons). Built for each send, so the router's
    // by-value copy is the only one.
    const auto sent = [&] {
        provider::Request out = request;
        if (kReasonByDefault && !out.reasoning_chosen &&
            out.reasoning == provider::Reasoning::off) {
            const auto info = deps_.catalog.find(ref.provider, ref.model);
            out.reasoning = effort_for(request.agent, tier_of(info ? info->pricing : std::nullopt));
        }
        return out;
    };
    std::vector<provider::Error> skipped;
    auto r = co_await router(ref, skipped);
    if (!r) {
        co_return std::unexpected(std::move(r.error()));
    }
    auto route = std::move(*r);
    if (!skipped.empty()) {
        // The first ref could not even be reached: that is a switch the user should see too.
        relay_.on_failover(skipped.front(), route->router->targets().front());
    }
    const auto key_of = [&](const std::string& provider_name) {
        const std::scoped_lock lock(mutex_);
        return resolved_keys_[provider_name];
    };
    // Who answered last: the first ref, or the fallback the router turned to.
    const auto failed = [&](const provider::Error& error) {
        return error.provider.empty() ? ref
                                      : ModelRef{.provider = error.provider, .model = error.model};
    };
    auto reply = co_await route->router->stream(sent(), sink);
    if (!reply && reply.error().status == 401 && !reply.error().output_started) {
        const auto who = failed(reply.error()).provider;
        // The key is renewed only while the route that got the 401 is current. Either way the
        // retry takes the chain again from the config in use: a reload meanwhile may have moved
        // the endpoint or dropped a fallback.
        const bool renewed = renew_key(who, key_of(who), *route);
        if (renewed || !current(*route)) {
            skipped.clear();
            auto again = co_await router(ref, skipped);
            if (!again) {
                co_return std::unexpected(std::move(again.error()));
            }
            route = std::move(*again);
            reply = co_await route->router->stream(sent(), sink);
        }
    }
    if (!reply) {
        // Esc ends a turn by an exception; as a provider's error it would be told, or tried again.
        if ((co_await asio::this_coro::cancellation_state).cancelled() !=
            asio::cancellation_type::none) {
            throw boost::system::system_error(asio::error::operation_aborted);
        }
        learn(failed(reply.error()), reply.error(), *route);
    }
    co_return reply;
}

void ModelHub::learn(const ModelRef& ref, const provider::Error& error, const Route& route) {
    if (const auto rate = provider::rate_size_from_error(error)) {
        // The key's limit bounds this run, and no other: another tier lifts it.
        const auto window = known_limits(ref.str()).window;
        const std::scoped_lock lock(mutex_);
        if (route.generation == config_->generation) {
            learned_.insert_or_assign(ref.str(), window > 0 ? std::min(window, *rate) : *rate);
        }
        return;
    }
    if (error.status != 400 && error.status != 413) {
        return;
    }
    const auto window = provider::context_limit_from_error(error.body);
    if (!window) {
        return;
    }
    const std::scoped_lock lock(mutex_);
    if (route.generation != config_->generation) {
        return;
    }
    learned_.insert_or_assign(ref.str(), *window);
    const auto asked =
        std::ranges::find(route.providers, ref.provider, [](const auto& p) { return p->name(); });
    if (asked != route.providers.end()) {
        deps_.catalog.learn_context((*asked)->endpoint(), ref.model, *window);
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
        // No longer than its list_wait. When an Esc stopped it, this one asks.
        (void)co_await busy->async_receive(asio::as_tuple(asio::use_awaitable));
    }
    std::exception_ptr stopped;
    try {
        auto listed =
            co_await asio::co_spawn(co_await asio::this_coro::executor,
                                    models(ref.provider),
                                    asio::cancel_after(deps_.list_wait, asio::use_awaitable));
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
        limits = {.window = info->context,
                  .max_output = info->max_output,
                  .images = info->images,
                  .reasons = info->reasoning};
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
