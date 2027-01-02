#include "lol/app/model_hub.hpp"

#include "lol/app/log.hpp"
#include "lol/app/observers.hpp"
#include "lol/app/provider_fix.hpp"
#include "lol/app/within.hpp"
#include "lol/config/env_profile.hpp"
#include "lol/config/host_order.hpp"
#include "lol/provider/endpoint.hpp"
#include "lol/provider/probe.hpp"
#include "lol/provider/quirks.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <ranges>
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

// Of an outage, whatever `retry-after` a page put up in a hurry says: asking costs nothing.
constexpr std::chrono::milliseconds kLongestGap{std::chrono::hours{1}};

// The rounds of quick tries before a 5xx may be the request's own fault: a short outage is over by
// then, and a provider that fails now and then has let one of fifteen tries through.
constexpr std::size_t kRoundsOfDoubt = 3;

// How long a tiny request that got no answer stands for all who wait: it may have met a limit or
// the end of an outage. In an outage of a day that makes 48 of them.
constexpr std::chrono::minutes kQuestionHolds{30};

// How long a request that its provider breaks on is asked on for (Request::ask_on), from its first
// failure: one that is ill for a while refuses the long requests first.
constexpr std::chrono::minutes kBrokenFor{30};

// The longest reply that is asked for, whatever a model's list says: as much as Claude and GPT
// give. Lists name up to nine tenths of a window of a million, half an hour's writing at the least.
constexpr std::int64_t kLongestReply = 128'000;

// As much of a line as the screen shows (agent::opening).
constexpr std::size_t kShown = 160;

// Before a key command that had no new key is run again for a call that a fallback can answer.
constexpr std::chrono::minutes kKeyAgain{1};

// Before a list that a call missed something in is looked at again.
constexpr std::chrono::minutes kListAgain{5};

double roll() {
    std::random_device device;
    return std::uniform_real_distribution<double>{0.0, 1.0}(device);
}

// The routers_ key of a chain's members: "a/x|b/y".
std::string router_key(std::span<const std::string> refs) {
    std::string key;
    for (const auto& ref : refs) {
        key += (key.empty() ? "" : "|") + ref;
    }
    return key;
}

// `ref` by the name that its provider has in `providers`. One of the environment goes without its
// `env.` too, by the rule of -m (config::resolve). The lists are not read by now, so each of those
// providers stands there with the one model the ref names; nothing looser than that counts.
std::string full_name(const std::vector<config::Provider>& providers, std::string ref) {
    const auto split = split_ref(ref);
    if (!split || std::ranges::contains(providers, split->provider, &config::Provider::name)) {
        return ref;
    }
    std::vector<config::CatalogProvider> from_env;
    for (const auto& p : providers) {
        if (p.profile == config::kEnvProfile) {
            from_env.push_back({.name = p.name,
                                .profile = p.profile,
                                .url = p.url,
                                .models = {{.id = config::listed_id(split->model)}}});
        }
    }
    const auto found = config::resolve(ref, from_env, config::kEnvProfile);
    return found && found->ref().ends_with(ref) ? found->ref() : ref;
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

// Of a chain's member, whose name the switch line shows.
provider::Error error_of(const ModelRef& ref, provider::Error error) {
    error.provider = ref.provider;
    error.model = ref.model;
    return error;
}

provider::Error unpriced(const ModelRef& ref) {
    return {.kind = provider::ErrorKind::config,
            .message = std::format("--max-cost needs a priced model, and the price of {} is "
                                   "unknown, so the cap could not count it",
                                   ref.str()),
            .provider = ref.provider,
            .model = ref.model};
}

} // namespace

std::string failover_line(const provider::Error& error, const provider::Target& next) {
    return std::format("▶ failover: {}/{} → {}/{} ({})",
                       error.provider,
                       error.model,
                       next.provider != nullptr ? next.provider->name() : std::string{},
                       next.model,
                       provider::in_brief(error));
}

std::int64_t dear_from(const provider::ModelInfo& model) {
    // Below it a compaction would leave too little room to work in (Qwen's first step is at 32k);
    // a smaller rise is not worth a shorter memory.
    constexpr std::int64_t kSmallest = 100'000;
    constexpr double kRise = 1.5;
    if (!model.pricing || model.billing == "subscription" || model.billing == "free") {
        return 0;
    }
    auto below = model.pricing->in;
    for (const auto& step : model.pricing->steps) {
        if (step.from >= kSmallest && step.in >= below * kRise) {
            return step.from;
        }
        below = step.in;
    }
    return 0;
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
    return pricing && pricing->in < kCheapInputUsdPerMtok && pricing->out < kCheapOutputUsdPerMtok
               ? Tier::cheap
               : Tier::smart;
}

namespace {

// Is a judgment this agent's work? It is named by its role.
bool judges(std::string_view agent) {
    const auto role = agent.substr(0, agent.find(':'));
    return role == "judge" || role == "plan" || role == "review";
}

} // namespace

provider::Reasoning effort_for(std::string_view agent, Tier tier) {
    if (tier == Tier::cheap) {
        return judges(agent) ? provider::Reasoning::high : provider::Reasoning::medium;
    }
    return judges(agent) ? provider::Reasoning::medium : provider::Reasoning::low;
}

void ModelHub::set_effort(std::optional<provider::Reasoning> level) {
    const std::scoped_lock lock(mutex_);
    effort_ = level;
}

std::optional<provider::Reasoning> ModelHub::effort() const {
    const std::scoped_lock lock(mutex_);
    return effort_;
}

provider::Reasoning ModelHub::default_effort(std::string_view agent, const ModelRef& ref) const {
    const auto info = deps_.catalog.find(ref.provider, ref.model);
    return kReasonByDefault ? effort_for(agent, tier_of(info ? info->pricing : std::nullopt))
                            : provider::Reasoning::off;
}

provider::Reasoning ModelHub::effort_of(std::string_view agent, const ModelRef& ref) const {
    const auto own = default_effort(agent, ref);
    const auto set = effort();
    if (!set) {
        return own;
    }
    // A verdict made cheap costs a round of the whole run, but the levels over `high` are for the
    // work: a judge reads it, and is asked again each round.
    return judges(agent) ? std::max(std::min(*set, provider::Reasoning::high), own) : *set;
}

std::vector<provider::Reasoning> ModelHub::efforts(const ModelRef& ref) const {
    auto info = deps_.catalog.find(ref.provider, ref.model);
    return info ? std::move(info->efforts) : std::vector<provider::Reasoning>{};
}

std::optional<bool> ModelHub::thinks(const ModelRef& ref) const {
    const auto info = deps_.catalog.find(ref.provider, ref.model);
    return info ? info->reasoning : std::nullopt;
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
    : keys_(keys), deps_(std::move(deps)), outages_(deps_.observer), relay_(deps_, *this) {
    if (deps_.blocking) {
        deps_.blocking = asio::make_strand(deps_.blocking);
    }
    auto fallbacks = checked_fallbacks(providers, std::exchange(deps_.fallbacks, {}), left_out_);
    config_ = std::make_shared<const HubConfig>(
        HubConfig{.providers = std::move(providers), .fallbacks = std::move(fallbacks)});
}

std::map<std::string, std::vector<std::string>, std::less<>>
ModelHub::checked_fallbacks(const std::vector<config::Provider>& providers,
                            std::vector<config::Fallback> rows,
                            std::vector<std::string>& left_out) {
    std::map<std::string, std::vector<std::string>, std::less<>> out;
    for (auto& row : rows) {
        row.ref = full_name(providers, std::move(row.ref));
        for (auto& other : row.then) {
            other = full_name(providers, std::move(other));
        }
        auto then = check_chain(providers, row.ref, std::move(row.then));
        if (!then) {
            log::warn("[fallback] {}: {}", row.ref, then.error().message);
            left_out.push_back("[fallback] left out: " + then.error().message);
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

std::span<const std::string> ModelHub::HubConfig::then(std::string_view ref) const {
    auto it = fallbacks.find(ref);
    if (it == fallbacks.end()) {
        it = fallbacks.find(config::listed_id(ref));
    }
    return it == fallbacks.end() ? std::span<const std::string>{} : std::span{it->second};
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
    std::vector<std::string> left_out;
    auto chains = checked_fallbacks(providers, std::move(fallbacks), left_out);
    for (const auto& row : left_out) {
        if (deps_.observer != nullptr) {
            deps_.observer->on_notice(row);
        }
    }
    const std::scoped_lock lock(mutex_);
    auto next = std::make_shared<const HubConfig>(HubConfig{.providers = std::move(providers),
                                                            .fallbacks = std::move(chains),
                                                            .generation = config_->generation + 1});
    // Changed or gone: its connections, key, list, account and learned limits are of the old entry.
    std::map<std::string, bool, std::less<>> changed; // → still at the same URL
    for (const auto& old : config_->providers) {
        const auto now = std::ranges::find(next->providers, old.name, &config::Provider::name);
        const bool there = now != next->providers.end();
        if (!there || *now != old) {
            changed.emplace(old.name, there && now->url == old.url);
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
    for (const auto& [name, same_url] : changed) {
        resolved_keys_.erase(name);
        no_new_key_.erase(name);
        if (const auto it = key_runs_.find(name); it != key_runs_.end()) {
            it->second->over.close(); // who waits for the old entry's key goes on with the new one
            key_runs_.erase(it);
        }
        if (const auto it = listed_.find(name); it != listed_.end()) {
            listed_.erase(it);
        }
        // What was read of its account goes, and what is being read is dropped (read_account()).
        deps_.gauge.forget(name);
        if (const auto it = accounts_.find(name); it != accounts_.end()) {
            if (same_url) {
                it->second = {}; // the same server, so it tells: the new key's is due
            } else {
                accounts_.erase(it);
            }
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
    std::ranges::copy(snap->then(ref), std::back_inserter(out));
    return out;
}

void ModelHub::Relay::on_usage(const provider::UsageRecord& record) {
    if (next_ != nullptr) {
        next_->on_usage(record);
    }
}

void ModelHub::Relay::on_park(const provider::Park& park) {
    for (const auto& error : park.no_help) {
        {
            const std::scoped_lock lock(mutex_);
            auto& told = told_[{std::format("{}/{}", error.provider, error.model), park.model}];
            if (told > clock_.now()) {
                continue; // by another agent that waits for the same
            }
            told = park.until;
        }
        if (observer_ != nullptr) {
            observer_->on_notice(hub_.no_help(error));
        }
    }
    if (next_ != nullptr) {
        next_->on_park(park);
    }
}

void ModelHub::Relay::on_failover(const provider::Error& error, const provider::Target& next) {
    const ModelRef spent{.provider = error.provider, .model = error.model};
    if (const auto until = gauge_.exhausted_until(spent.provider, spent.model, clock_.now())) {
        (void)knows(spent.str(), next, *until); // this line says it for the calls to come too
    }
    if (error.silent.count() > 0) {
        const auto until = clock_.now() + provider::Router::rest_after(error);
        (void)knows(spent.str(), next, until);
        tell(left_alone(error, until), next);
        return;
    }
    tell(error, next);
}

void ModelHub::Relay::on_unreached(const provider::Error& error, const provider::Target& next) {
    const ModelRef from{.provider = error.provider, .model = error.model};
    const ModelRef to{.provider = next.provider->name(), .model = next.model};
    {
        const std::scoped_lock lock(mutex_);
        if (!unreached_[from.str()].insert(to.str()).second) {
            return;
        }
    }
    on_failover(error, next);
}

void ModelHub::Relay::reached(const ModelRef& ref) {
    const std::scoped_lock lock(mutex_);
    unreached_.erase(ref.str());
}

provider::Error ModelHub::Relay::left_alone(provider::Error silent,
                                            provider::SystemTime until) const {
    silent.message += ", not asked until " + until_text(until, clock_.now());
    return silent;
}

void ModelHub::Relay::on_ask_again(const provider::Error& error) {
    log::warn("asking again: {}", provider::describe(error));
    if (observer_ != nullptr) {
        observer_->on_notice(std::format("{}/{}: {}, so lol asks once more",
                                         error.provider,
                                         error.model,
                                         provider::in_brief(error)));
    }
}

void ModelHub::Relay::on_answer(const provider::Target& target) {
    hub_.note_answer(target.provider->name());
}

void ModelHub::Relay::on_skip(const provider::Target& spent,
                              provider::SystemTime until,
                              const provider::Target& next,
                              const provider::Error* silent) {
    const ModelRef ref{.provider = spent.provider->name(), .model = spent.model};
    if (knows(ref.str(), next, until)) {
        return;
    }
    if (silent != nullptr) {
        tell(left_alone(*silent, until), next);
        return;
    }
    tell(provider::Error{.kind = provider::ErrorKind::http,
                         .message = "out of quota until " + until_text(until, clock_.now()),
                         .provider = ref.provider,
                         .model = ref.model},
         next);
}

void ModelHub::Relay::begin_run() {
    const std::scoped_lock lock(mutex_);
    told_.clear();
}

bool ModelHub::Relay::knows(const std::string& spent,
                            const provider::Target& next,
                            provider::SystemTime until) {
    const ModelRef to{.provider = next.provider->name(), .model = next.model};
    const std::scoped_lock lock(mutex_);
    auto& told = told_[{spent, to.str()}];
    const bool before = told > clock_.now();
    told = std::max(told, until); // "in 300 s" moves a little with every agent that asks
    return before;
}

void ModelHub::Relay::tell(const provider::Error& error, const provider::Target& next) {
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
    co_return co_await connect(*snap, *it, model, true);
}

template <class Send>
std::invoke_result_t<Send&, const provider::Endpoint&>
ModelHub::renewing(const config::Provider& entry, provider::Endpoint& ep, bool alone, Send send) {
    auto reply = co_await send(ep);
    if (!reply && reply.error().status == 401 && entry.key.starts_with('!')) {
        auto key = co_await fetch_key(entry, ep.key, alone);
        if (key) {
            ep.key = std::move(*key);
            reply = co_await send(ep);
        }
    }
    co_return reply;
}

boost::asio::awaitable<std::expected<provider::Endpoint, provider::Error>> ModelHub::connect(
    const HubConfig& snap, const config::Provider& entry, std::string_view model, bool alone) {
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
        std::expected<std::string, config::Error> resolved;
        if (entry.key.starts_with('!')) {
            // Not from the resolver, which has it before on_new_key has told of it.
            resolved = co_await fetch_key(entry, {}, alone);
        } else {
            resolved = keys_.resolve(entry.key);
        }
        if (!resolved) {
            auto e = unknown_provider(provider_name);
            const bool unset = resolved.error().code == config::Code::missing_key;
            e.kind = unset ? provider::ErrorKind::unset : provider::ErrorKind::key;
            // Without the provider's name: describe() puts Error::provider in front.
            e.message = std::move(resolved.error().message);
            e.fix = unset ? no_list(entry, e, {}).fix() : std::move(resolved.error().fix);
            co_return std::unexpected(std::move(e));
        }
        key = std::move(*resolved);
        const std::scoped_lock lock(mutex_);
        if (snap.generation == config_->generation) {
            // Never an old entry's key for the new, nor over one that was renewed meanwhile.
            key = resolved_keys_.try_emplace(entry.name, key).first->second;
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
    if (const auto sort = config::sort_at(entry.url, entry.sort); !sort.empty()) {
        ep.openrouter_routing["sort"] = sort;
    }
    auto caps = co_await renewing(entry, ep, alone, [&](const provider::Endpoint& at) {
        return provider::probe(deps_.transport, deps_.cache, at);
    });
    if (!caps) {
        co_return std::unexpected(std::move(caps.error()));
    }
    // What a gateway's list says of the model, else its name: an alias ("sonnet") by what it is.
    const auto info = model.empty() ? std::nullopt : deps_.catalog.find(entry.name, model);
    const bool alias = info && !info->stands_for.empty();
    ep.dialect = provider::pick_dialect(
        *caps, alias ? info->stands_for : model, info ? info->dialect : std::nullopt);
    co_return ep;
}

boost::asio::awaitable<std::expected<provider::CatalogResult, provider::Error>>
ModelHub::listing(std::string_view provider_name, bool alone) {
    const auto snap = snapshot();
    const auto entry = std::ranges::find(snap->providers, provider_name, &config::Provider::name);
    if (entry == snap->providers.end()) {
        co_return std::unexpected(unknown_provider(provider_name));
    }
    auto ep = co_await connect(*snap, *entry, "", alone);
    if (!ep) {
        co_return std::unexpected(std::move(ep.error()));
    }
    auto listed = co_await renewing(
        *entry, *ep, alone, [&](const provider::Endpoint& at) { return deps_.catalog.models(at); });
    if (!listed) {
        co_return listed;
    }
    // OpenRouter says what is left of the key's credit, a gateway how many of its accounts are
    // ready (one that lists nothing may be a gateway without any). Only the screen shows it, so no
    // list and no request waits for it.
    if (provider::sells_credit(ep->base_url) || listed->models.empty() ||
        std::ranges::any_of(listed->models, [](const auto& m) { return !m.billing.empty(); })) {
        const std::scoped_lock lock(mutex_);
        accounts_.try_emplace(std::string{provider_name});
    }
    if ((listed->stale || account_due(provider_name)) && deps_.on_stale) {
        deps_.on_stale(std::string{provider_name});
    }
    co_return listed;
}

bool ModelHub::account_due(std::string_view provider_name) const {
    const std::scoped_lock lock(mutex_);
    const auto it = accounts_.find(provider_name);
    return it != accounts_.end() && it->second.due(deps_.clock.now());
}

bool ModelHub::account_read(std::string_view provider_name) const {
    const std::scoped_lock lock(mutex_);
    const auto it = accounts_.find(provider_name);
    return it != accounts_.end() && !it->second.due(deps_.clock.now());
}

boost::asio::awaitable<bool> ModelHub::account(std::string provider_name) {
    if (account_due(provider_name)) {
        co_await read_account(provider_name);
    }
    const auto reading = deps_.gauge.reading(provider_name);
    co_return reading && reading->account;
}

boost::asio::awaitable<std::expected<std::optional<provider::FuelReading>, provider::Error>>
ModelHub::ask_account(std::string_view provider_name) {
    const auto ep = co_await endpoint(provider_name, "");
    if (!ep) {
        co_return std::unexpected(ep.error());
    }
    co_return co_await provider::read_account(deps_.transport, *ep);
}

boost::asio::awaitable<void> ModelHub::read_account(std::string provider_name) {
    for (;;) {
        const auto mine = std::make_shared<Done>(co_await asio::this_coro::executor);
        std::shared_ptr<Done> busy;
        {
            const std::scoped_lock lock(mutex_);
            if (!std::ranges::contains(
                    config_->providers, provider_name, &config::Provider::name)) {
                co_return;
            }
            auto& reading = accounts_[provider_name].reading;
            busy = reading;
            if (!busy) {
                reading = mine;
            }
        }
        if (busy) {
            (void)co_await busy->async_receive(asio::as_tuple(asio::use_awaitable));
            if (account_read(provider_name)) {
                co_return;
            }
            continue; // that one was given up on, or was of an old key: this one asks
        }
        std::exception_ptr stopped;
        std::expected<std::optional<provider::FuelReading>, provider::Error> said;
        try {
            said = co_await ask_account(provider_name); // with the key the config has from here on
        } catch (const std::exception&) {
            stopped = std::current_exception();
        }
        const asio::cancellation_state esc = co_await asio::this_coro::cancellation_state;
        const bool given_up =
            stopped || (!said && esc.cancelled() != asio::cancellation_type::none);
        bool current = false; // else a reload changed the entry: this was the old key's
        {
            const std::scoped_lock lock(mutex_);
            const auto it = accounts_.find(provider_name);
            current = it != accounts_.end() && it->second.reading == mine;
            if (current) {
                it->second.reading.reset();
                if (!given_up) {
                    it->second.asked = deps_.clock.now(); // whatever came of it
                }
                if (said && *said) {
                    deps_.gauge.update(provider_name, **said);
                }
            }
        }
        mine->close();
        if (stopped) {
            std::rethrow_exception(stopped);
        }
        if (!said && !given_up) {
            log::warn("{}: account not read: {}", provider_name, provider::describe(said.error()));
        }
        if (current) {
            co_return;
        }
    }
}

boost::asio::awaitable<std::expected<std::vector<provider::ModelInfo>, provider::Error>>
ModelHub::models(std::string_view provider_name, bool alone) {
    auto listed = co_await listing(provider_name, alone);
    if (!listed) {
        co_return std::unexpected(std::move(listed.error()));
    }
    co_return std::move(listed->models);
}

boost::asio::awaitable<std::expected<std::vector<provider::ModelInfo>, provider::Error>>
ModelHub::models_in_time(std::string provider_name) {
    return models_within(deps_.list_wait, std::move(provider_name), false);
}

boost::asio::awaitable<std::expected<std::vector<provider::ModelInfo>, provider::Error>>
ModelHub::models_within(std::chrono::milliseconds limit, std::string provider_name, bool alone) {
    auto listed = co_await within(limit, models(provider_name, alone));
    if (listed) {
        co_return std::move(*listed);
    }
    if (deps_.on_stale) {
        deps_.on_stale(provider_name);
    }
    co_return std::unexpected(
        provider::Error{.kind = provider::ErrorKind::transport,
                        .message = std::format("no model list within {} s",
                                               std::chrono::duration<double>(limit).count()),
                        .provider = std::move(provider_name)});
}

boost::asio::awaitable<std::expected<void, provider::Error>>
ModelHub::refresh(std::string_view provider_name) {
    auto ep = co_await endpoint(provider_name, "");
    if (!ep) {
        co_return std::unexpected(std::move(ep.error()));
    }
    auto refreshed = co_await deps_.catalog.refresh(*ep);
    if (account_due(provider_name)) {
        co_await read_account(std::string{provider_name});
    }
    co_return refreshed;
}

std::shared_ptr<provider::Provider> ModelHub::live(provider::Endpoint endpoint) {
    const auto key = std::format("{}|{}", endpoint.name, provider::to_string(endpoint.dialect));
    auto it = live_.find(key);
    if (it == live_.end()) {
        // As it is now: another call may have renewed it while this endpoint was probed.
        if (const auto now = resolved_keys_.find(endpoint.name); now != resolved_keys_.end()) {
            endpoint.key = now->second;
        }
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

boost::asio::awaitable<std::expected<ModelHub::Member, provider::Error>>
ModelHub::member(std::shared_ptr<const HubConfig> snap, ModelRef ref, bool alone) {
    const auto failed = [&ref](provider::Error error) {
        return std::unexpected(error_of(ref, std::move(error)));
    };
    const auto usable = co_await look_up(ref, false);
    if (!usable) {
        co_return failed(usable.error());
    }
    if (!*usable) {
        co_return failed(unpriced(ref));
    }
    const auto entry = std::ranges::find(snap->providers, ref.provider, &config::Provider::name);
    if (entry == snap->providers.end()) {
        co_return failed(unknown_provider(ref.provider));
    }
    auto ep = co_await connect(*snap, *entry, ref.model, alone);
    if (!ep) {
        co_return failed(std::move(ep.error()));
    }
    // Only what the list says can reason is asked to: a model nothing is known of may refuse the
    // parameter with a 400, which no fallback cures.
    const auto info = deps_.catalog.find(ref.provider, ref.model);
    co_return Member{.endpoint = std::move(*ep),
                     .model = std::move(ref.model),
                     .reasons = info && info->reasoning == true,
                     .thinking_form = info ? info->thinking_form : std::nullopt,
                     .stands_for = info ? info->stands_for : std::string{},
                     .efforts = info ? info->efforts : std::vector<provider::Reasoning>{},
                     .max_output = info ? info->max_output : 0};
}

provider::Target ModelHub::target_locked(Route& route, Member member) {
    auto made = live(std::move(member.endpoint));
    auto* const provider = made.get();
    if (!std::ranges::contains(route.providers, made)) {
        route.providers.push_back(std::move(made));
    }
    return {.provider = provider,
            .model = std::move(member.model),
            .reasons = member.reasons,
            .thinking_form = member.thinking_form,
            .stands_for = std::move(member.stands_for),
            .efforts = std::move(member.efforts),
            .max_output = member.max_output};
}

boost::asio::awaitable<std::optional<provider::Target>>
ModelHub::stand_in(Route& route, std::string name, bool alone) {
    std::shared_ptr<const HubConfig> snap;
    {
        const std::scoped_lock lock(mutex_);
        snap = config_;
        if (route.generation != snap->generation) {
            co_return std::nullopt;
        }
    }
    auto ref = split_ref(name);
    if (!ref) {
        co_return std::nullopt; // set_fallbacks let only full refs in
    }
    auto found = co_await member(snap, std::move(*ref), alone);
    if (!found) {
        log::warn("{} left out of this call: {}", name, provider::describe(found.error()));
        co_return std::nullopt;
    }
    const std::scoped_lock lock(mutex_);
    if (route.generation != config_->generation) {
        co_return std::nullopt;
    }
    co_return target_locked(route, std::move(*found));
}

boost::asio::awaitable<std::expected<std::shared_ptr<ModelHub::Route>, provider::Error>>
ModelHub::router(const ModelRef& ref, std::optional<provider::Error>& missed) {
    // Each pass reads one snapshot: the chain, the entries and their generation. A reconfigure
    // while its endpoints are read makes another pass, on the config now in use.
    for (;; missed.reset()) {
        std::shared_ptr<const HubConfig> snap;
        std::vector<std::string> names{ref.str()};
        {
            const std::scoped_lock lock(mutex_);
            snap = config_;
            std::ranges::copy(snap->then(ref.str()), std::back_inserter(names));
            if (missed) {
                names.erase(names.begin()); // asked for just now, in vain
            }
            if (auto it = routers_.find(router_key(names)); it != routers_.end()) {
                co_return it->second; // its first member connected before: nothing to ask again
            }
        }

        // The first that can be connected. Those after it wait until a call needs them.
        std::optional<Member> first;
        while (!first && !names.empty()) {
            auto next = split_ref(names.front());
            if (!next) {
                names.erase(names.begin()); // set_fallbacks let only full refs in
                continue;
            }
            const bool alone = all_spent(std::span{names}.subspan(1));
            auto found = co_await member(snap, std::move(*next), alone);
            if (found) {
                first = std::move(*found);
                break;
            }
            // Never answered at all: the chain goes on without it for this call.
            log::warn(
                "{} left out of this call: {}", names.front(), provider::describe(found.error()));
            if (!missed) {
                missed = std::move(found.error());
            }
            names.erase(names.begin());
        }
        const auto key = router_key(names);
        const std::scoped_lock lock(mutex_);
        if (snap->generation != config_->generation) {
            // Reconfigured while these endpoints were read: what failed or answered was the old
            // entry's, so neither a route nor an error of it is the answer.
            continue;
        }
        if (!first) {
            co_return std::unexpected(missed.value_or(unknown_provider(ref.str())));
        }
        if (auto it = routers_.find(key); it != routers_.end()) {
            co_return it->second; // made before, or by another agent meanwhile
        }
        auto route = std::make_shared<Route>();
        route->generation = snap->generation;
        std::vector<provider::Target> targets{target_locked(*route, std::move(*first))};
        names.erase(names.begin());
        const auto fallbacks = names.size();
        auto made = provider::Router::create(
            std::move(targets),
            provider::RouterDeps{
                .clock = deps_.clock,
                .gauge = deps_.gauge,
                .catalog = &deps_.catalog,
                .listener = &relay_,
                .roll = deps_.roll ? deps_.roll : roll,
                .fallbacks = fallbacks,
                // The route owns the router that holds this, and a call holds the route.
                .fallback = [this, owner = route.get(), names = std::move(names)](std::size_t nth) {
                    return stand_in(
                        *owner, names[nth], all_spent(std::span{names}.subspan(nth + 1)));
                }});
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
    Waits waits;
    auto round = deps_.clock.now();
    const bool patient = request.ask_on && request.wait_out_outages;
    auto broken_since = request.broken_since;
    if (patient && broken_since) {
        waits.until = *broken_since + kBrokenFor;
    }
    // Who is waited for: the model asked for, or who may be back in its place.
    const auto awaited = [&ref](const provider::Error& error) {
        const bool gone = std::ranges::any_of(error.no_help, [&ref](const auto& other) {
            return other.provider == ref->provider && other.model == ref->model;
        });
        return gone ? ModelRef{.provider = error.provider, .model = error.model} : *ref;
    };
    std::optional<provider::SystemTime> shown; // Waits::until, as the user was told it
    std::set<std::string> named;               // no_help(), told in this call
    for (;;) {
        waits.since = std::exchange(round, deps_.clock.now());
        waits.broke = false;
        // Who waited has a reply as it begins, also one of a fallback while the first is down.
        provider::FirstOutput heard(sink, [&waiting] { waiting.reset(); });
        auto reply = co_await ask(*ref, request, heard, waits);
        if (reply) {
            // A fallback may have answered: it is that one's account that was spent from.
            const auto& answered = reply->provider.empty() ? ref->provider : reply->provider;
            if (deps_.on_stale && account_due(answered)) {
                deps_.on_stale(answered); // in the background: what is left changes as it is spent
            }
            co_return reply;
        }
        auto& error = reply.error();
        if (error.back_at) {
            error.message += " until " + until_text(*error.back_at, deps_.clock.now());
            if (const auto accounts = deps_.gauge.accounts_of(error.provider, error.model);
                !accounts.empty()) {
                error.message += ": " + accounts;
            }
            log::warn("not waiting for it: {}", provider::describe(error));
            co_return reply;
        }
        if (waits.broke && (error.only_this || provider::may_be_the_request(error))) {
            broken_since = broken_since.value_or(round);
            ++waits.broken;
        } else { // an outage, or half a reply: what breaks after it does so anew
            broken_since.reset();
            waits.broken = 0;
            waits.until.reset();
        }
        if (error.only_this) {
            const auto until = broken_since.value_or(round) + kBrokenFor;
            if (!patient || deps_.clock.now() >= until) {
                error.broken_since = broken_since;
                co_return reply;
            }
            waits.until = until;
        }
        std::chrono::milliseconds gap{0};
        if (waits.until) {
            const auto until = *waits.until;
            waiting.reset(); // it is not down
            if (shown != until) {
                shown = until;
                log::warn("asking on: {}", provider::describe(error));
                if (deps_.observer != nullptr) {
                    deps_.observer->on_notice(std::format(
                        "⏸ {} answers other requests, but not this one ({}): lol asks again until "
                        "{}, then the run ends",
                        awaited(error).provider,
                        provider::in_brief(error),
                        until_text(until, deps_.clock.now())));
                }
            }
            const auto left =
                std::chrono::ceil<std::chrono::milliseconds>(until - deps_.clock.now());
            gap = std::clamp(left,
                             std::chrono::milliseconds{0},
                             outage_gap(tries++, deps_.roll ? deps_.roll() : roll()));
        } else if (provider::is_cut_off(error)) { // it had begun: nobody waits any more
            tries = 0;
            if (cuts == kCutGaps.size()) {
                error.message = std::format(
                    "the reply was cut off {} times in a row: {}", cuts + 1, error.message);
                co_return reply;
            }
            if (error.silent.count() > 0) {
                relay_.on_ask_again(error); // the user saw the reply stand still for minutes
            } else {
                log::warn("asking again: {}", provider::describe(error));
            }
            sink.on_restart();
            gap = kCutGaps.at(cuts++);
        } else if (provider::is_retryable(error) && request.wait_out_outages) {
            // A limit is the host answering, and so is when to come back: the URL and the network
            // work, so it is waited out. A 429 (free tiers send it all the time), or a 403 or 402,
            // which is_retryable() takes only for a plan's window that is used up and for money
            // other requests still hold. So is the outage of a fallback that has carried the run
            // since its first ref was found dead.
            const auto who = awaited(error);
            const auto told = provider::retry_after(error.headers, deps_.clock.now());
            if (!told && !known_to_work(who) &&
                !known_to_work({.provider = error.provider, .model = error.model}) &&
                error.status != 429 && error.status != 403 && error.status != 402) {
                const auto configured = find(who.provider);
                error.message = std::format(
                    "no reply yet from {}, so lol does not wait for it (check the URL and the "
                    "network): {}",
                    configured ? provider::host_of(configured->url) : who.provider,
                    error.message.empty() ? provider::to_string(error.kind) : error.message);
                co_return reply;
            }
            // Another one than before: the first model is gone for good, or it may be back after
            // all.
            const bool moved = waiting && waiting->provider() != who.provider;
            if (moved) {
                waits.questions.erase(waiting->provider());
            }
            if (!waiting || moved || waiting->over()) {
                waiting.reset();
                log::warn("waiting for {}: {}", who.provider, provider::describe(error));
                if (provider::gateway_verdict(error)) {
                    co_await read_account(who.provider); // the screen says how the pool stands
                }
                auto why = provider::in_brief(error);
                for (const auto& other : error.no_help) {
                    const auto line = "; " + no_help(other);
                    if (why.size() + line.size() > kShown) {
                        break; // a line of its own, below
                    }
                    why += line;
                    named.insert(line.substr(2));
                }
                waiting.emplace(outages_, who.provider, deps_.clock.now(), why);
                (void)question(who.provider, waits); // one for all who wait by now
            }
            gap = outage_gap(tries++, deps_.roll ? deps_.roll() : roll());
            if (told) { // by a server, or a gateway in its body (the router puts it in a header)
                gap = std::max(gap, std::min(*told, kLongestGap));
            }
        } else {
            co_return reply;
        }
        for (const auto& other : error.no_help) { // that the line above does not name
            const auto [line, added] = named.insert(no_help(other));
            if (added && deps_.observer != nullptr) {
                deps_.observer->on_notice(*line);
            }
        }
        if (!co_await provider::sleep_until(deps_.clock, deps_.clock.now() + gap, gap)) {
            co_return std::unexpected(provider::Error{.kind = provider::ErrorKind::cancelled,
                                                      .message = "cancelled",
                                                      .provider = ref->provider,
                                                      .model = ref->model});
        }
    }
}

bool ModelHub::all_spent(std::span<const std::string> refs) const {
    return std::ranges::all_of(refs, [&](const auto& name) {
        const auto ref = split_ref(name);
        return ref && deps_.gauge.exhausted_until(ref->provider, ref->model, deps_.clock.now());
    });
}

asio::awaitable<bool> ModelHub::renew_key(const ModelRef& asked,
                                          const provider::Target& target,
                                          const std::string& refused,
                                          const Route& route,
                                          std::vector<config::Provider>& renewed) {
    const auto& name = target.provider->name();
    const auto now = chain(asked.str());
    const auto here = std::ranges::find(now, name + "/" + target.model);
    if (here == now.end()) {
        co_return false;
    }
    std::optional<config::Provider> entry;
    {
        const std::scoped_lock lock(mutex_);
        const auto at = std::ranges::find(config_->providers, name, &config::Provider::name);
        // Not once its entry is gone: that would send to a retired endpoint.
        if (route.generation == config_->generation && at != config_->providers.end()) {
            entry = *at;
        }
    }
    if (!entry || !entry->key.starts_with('!') || std::ranges::contains(renewed, *entry)) {
        co_return false; // lol cannot get another one
    }
    // Those before it did not answer. One after it that is out of quota will not either.
    const bool alone = all_spent({here + 1, now.end()});
    const auto fetched = co_await fetch_key(*entry, refused, alone);
    if (!fetched || !current(route)) { // reconfigured meanwhile: the new entry has its own key
        co_return false;
    }
    renewed.push_back(std::move(*entry));
    co_return true;
}

asio::awaitable<std::expected<std::string, config::Error>>
ModelHub::fetch_key(config::Provider entry, std::string refused, bool alone) {
    const config::Error none{
        .code = config::Code::command_failed,
        .message = "a `!command` key has not come yet",
        .fix = "run that key's command from ~/.lol/config.toml in a shell to see why"};
    // Both under mutex_.
    const auto in_use = [&] { return std::ranges::contains(config_->providers, entry); };
    const auto published = [&]() -> std::optional<std::string> {
        const auto key = resolved_keys_.find(entry.name);
        return key != resolved_keys_.end() && key->second != refused ? std::optional{key->second}
                                                                     : std::nullopt;
    };
    auto run = std::make_shared<KeyRun>(co_await asio::this_coro::executor);
    bool first = false;
    {
        const std::scoped_lock lock(mutex_);
        if (!in_use()) {
            co_return std::unexpected(none);
        }
        if (auto key = published()) {
            co_return std::move(*key); // got for another call meanwhile
        }
        const auto it = no_new_key_.find(entry.name);
        if (!alone && it != no_new_key_.end() && deps_.clock.now() - it->second < kKeyAgain) {
            co_return std::unexpected(none);
        }
        const auto [at, added] = key_runs_.try_emplace(entry.name, run);
        run = at->second;
        first = added;
    }
    if (first && deps_.blocking && keys_.runs_command(entry.key, refused)) {
        asio::post(deps_.blocking,
                   [this, entry, refused, run] { run_key_command(entry, refused, *run); });
    } else if (first) {
        run_key_command(entry, refused, *run); // known, as from the start: only published
    }
    const auto over = [](std::shared_ptr<KeyRun> its) -> asio::awaitable<bool> {
        (void)co_await its->over.async_receive(asio::as_tuple(asio::use_awaitable));
        co_return true;
    };
    if (alone) {
        (void)co_await over(run);
    } else {
        const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - run->since);
        const auto left = std::max(deps_.key_wait - waited, std::chrono::milliseconds{0});
        (void)co_await within(left, over(run));
    }
    std::expected<std::string, config::Error> got;
    {
        const std::scoped_lock lock(mutex_);
        const bool same = in_use(); // else a reload changed it
        if (auto key = same ? published() : std::nullopt) {
            got = std::move(*key);
        } else {
            got = std::unexpected(run->error.value_or(none));
        }
        if (same && !got) {
            no_new_key_.insert_or_assign(entry.name, deps_.clock.now());
        }
    }
    const asio::cancellation_state esc = co_await asio::this_coro::cancellation_state;
    if (esc.cancelled() != asio::cancellation_type::none) {
        throw boost::system::system_error(asio::error::operation_aborted);
    }
    co_return got;
}

void ModelHub::run_key_command(const config::Provider& entry,
                               const std::string& refused,
                               KeyRun& run) {
    const auto fresh = keys_.renew(entry.key, refused);
    const bool another = fresh && *fresh != refused;
    const bool renews = !refused.empty(); // else who asked for a first key says what came of it
    if (!fresh && renews) {
        log::warn("{} refused its key, and no new one came: {}", entry.name, fresh.error().message);
    }
    if (another && deps_.on_new_key) {
        deps_.on_new_key(); // before the key is used anywhere
    }
    if (another && renews) {
        log::info("{} refused its key: going on with a new one from its command", entry.name);
    }
    {
        const std::scoped_lock lock(mutex_);
        if (!fresh) {
            run.error = fresh.error();
        }
        const auto it = key_runs_.find(entry.name);
        if (it != key_runs_.end() && it->second.get() == &run) { // else reconfigured meanwhile
            key_runs_.erase(it);
            if (another) {
                // Every dialect of it (its Chat and its Anthropic connection): one key.
                const auto prefix = entry.name + "|";
                for (const auto& [key, live] : live_) {
                    if (key.starts_with(prefix)) {
                        live->set_key(*fresh);
                    }
                }
                resolved_keys_.insert_or_assign(entry.name, *fresh);
                no_new_key_.erase(entry.name);
            }
        }
    }
    run.over.close();
}

std::int64_t ModelHub::longest_reply(const ModelRef& ref, const provider::Request& request) const {
    if (!request.long_reply || request.reasoning <= provider::Reasoning::high ||
        deps_.priced_only) { // one reply can pass the cap by all it costs
        return 0;
    }
    const auto limits = known_limits(ref.str());
    if (limits.window <= 0 || !limits.reasons.value_or(false)) {
        return 0;
    }
    const auto prompt = provider::estimate_usage(request, 0).most;
    const auto room = limits.window - limits.window / 20 - prompt.in - prompt.cache_write;
    auto longest = std::min(limits.max_output, kLongestReply);
    while (longest > room && longest > request.max_tokens) {
        longest /= 2;
    }
    return longest > request.max_tokens ? longest : 0;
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

std::shared_ptr<ModelHub::Question> ModelHub::question(const std::string& provider_name,
                                                       Waits& waits) {
    const std::scoped_lock lock(mutex_);
    auto& open = questions_[provider_name];
    auto held = open.lock();
    if (!held) {
        held = std::make_shared<Question>();
        open = held;
    }
    waits.questions.insert_or_assign(provider_name, held);
    return held;
}

std::string ModelHub::no_help(const provider::Error& error) const {
    if (!error.fix.empty()) {
        return std::format(
            "{}/{}: {}, fix: {}", error.provider, error.model, error.message, error.fix);
    }
    const std::string_view what = provider::out_of_credit(error) ? "no credit"
                                  : error.status == 401          ? "key refused"
                                  : error.status == 404          ? "no such model"
                                                                 : "refused";
    std::string fix = "lol models lists what it has";
    if (const auto entry = find(error.provider); entry && error.status != 404) {
        fix = no_list(*entry, error, {}).fix(); // of an answer: no proxy is to blame
    }
    return std::format(
        "{}/{}: {} ({}), fix: {}", error.provider, error.model, what, error.status, fix);
}

void ModelHub::note_answer(std::string_view provider_name) {
    outages_.answered(provider_name);
    const std::scoped_lock lock(mutex_);
    if (const auto it = questions_.find(provider_name); it != questions_.end()) {
        questions_.erase(it);
    }
}

boost::asio::awaitable<bool> ModelHub::answers(const provider::Target& target,
                                               const provider::Request& request,
                                               const provider::Router& router,
                                               provider::NewKey new_key,
                                               Waits& waits) {
    waits.broke = true;
    if (waits.until) {
        co_return deps_.clock.now() >= *waits.until; // then the next round is the last
    }
    if (waits.broken + 1 < kRoundsOfDoubt) {
        co_return false;
    }
    const auto& name = target.provider->name();
    const auto open = question(name, waits);
    {
        const std::scoped_lock lock(mutex_);
        // Of another call, for the same model, while this one's request failed.
        if (open->answered && open->model == target.model && open->asked >= waits.since) {
            co_return true;
        }
        if (open->asked && !open->answered && deps_.clock.now() - *open->asked < kQuestionHolds) {
            co_return false; // what comes of it is there in the next round
        }
        *open = {.model = target.model, .asked = deps_.clock.now()};
    }
    bool answered = false;
    std::exception_ptr esc; // which may also be told by a value
    try {
        answered = co_await router.answers_at_all(target, request, std::move(new_key));
    } catch (const std::exception&) {
        esc = std::current_exception();
    }
    const auto stopped = (co_await asio::this_coro::cancellation_state).cancelled();
    {
        const std::scoped_lock lock(mutex_);
        open->answered = answered;
        if (!answered && (esc || stopped != asio::cancellation_type::none)) {
            open->asked.reset(); // the next one who waits asks
        }
    }
    if (esc) {
        std::rethrow_exception(esc);
    }
    if (!answered) {
        log::warn("{} answers no tiny request either: it is down", name);
    } else {
        log::warn("{} answers a tiny request: this one may be what it breaks on", name);
        outages_.answered(name);
    }
    co_return answered;
}

boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
ModelHub::ask(const ModelRef& ref,
              const provider::Request& request,
              provider::EventSink& sink,
              Waits& waits) {
    // The reply's cost comes from the list; without it, the cost stays blank. One that cannot be
    // read is no reason to stop here: the chain may hold a model that answers.
    const auto usable = co_await look_up(ref, chain(ref.str()).size() == 1);
    if (usable && !*usable) {
        co_return std::unexpected(unpriced(ref));
    }
    // What is sent: the request, with the reasoning `/effort` or its tier and role ask for, unless
    // its agent was given one. The router passes it on
    // only to a target that reasons (Target::reasons). Built for each send, so the router's
    // by-value copy is the only one.
    std::optional<provider::Error> missed;
    const auto sent = [&] {
        provider::Request out = request;
        if (!out.reasoning_chosen && out.reasoning == provider::Reasoning::off) {
            out.reasoning = effort_of(request.agent, ref);
        }
        out.longest_reply = missed ? 0 : longest_reply(ref, out);
        return out;
    };
    if (!usable) {
        missed = error_of(ref, usable.error());
    }
    auto r = co_await router(ref, missed);
    if (!r) {
        co_return std::unexpected(std::move(r.error()));
    }
    auto route = std::move(*r);
    // The first ref could not even be reached: that is a switch the user should see too, once.
    const bool of_no_use = missed && route->router->is_no_help(route->router->targets().front());
    if (!missed) {
        relay_.reached(ref);
    } else if (!of_no_use) {
        relay_.on_unreached(*missed, route->router->targets().front());
    }
    std::vector<config::Provider> renewed;
    const provider::NewKey new_key = [&](const provider::Target& target,
                                         const std::string& refused) {
        return renew_key(ref, target, refused, *route, renewed);
    };
    const provider::Answers answer = [&](const provider::Target& target) {
        return answers(target, request, *route->router, new_key, waits);
    };
    // Who answered last: the first ref, or the fallback the router turned to.
    const auto failed = [&](const provider::Error& error) {
        return error.provider.empty() ? ref
                                      : ModelRef{.provider = error.provider, .model = error.model};
    };
    auto reply = co_await route->router->stream(sent(), sink, new_key, answer);
    if (!reply && !reply.error().output_started &&
        (reply.error().status == 401 || provider::can_fail_over(reply.error())) &&
        !current(*route)) {
        // A reload meanwhile moved the endpoint or a fallback, or dropped one: the chain is taken
        // again from the config in use.
        missed.reset();
        auto again = co_await router(ref, missed);
        if (!again) {
            co_return std::unexpected(std::move(again.error()));
        }
        route = std::move(*again);
        reply = co_await route->router->stream(sent(), sink, new_key, answer);
    }
    if (reply && missed && of_no_use &&
        !route->router->is_no_help(route->router->targets().front())) {
        relay_.on_failover(*missed, route->router->targets().front()); // it is of use again
    }
    const bool gone = missed && provider::fails_for_good(*missed);
    if (!reply && gone && (provider::is_retryable(reply.error()) || reply.error().only_this)) {
        // The other one is waited for, or breaks on this request alone: its error, and what keeps
        // the first one away behind it.
        reply.error().no_help.push_back(std::move(*missed));
    } else if (!reply && missed && (gone || provider::is_retryable(*missed)) &&
               provider::fails_for_good(reply.error())) {
        // The first ref could not be reached. It may be back, and who stood in ends nothing; or
        // neither will, and the user hears of both.
        auto first = std::move(reply.error());
        missed->no_help = std::exchange(first.no_help, {});
        missed->no_help.insert(missed->no_help.begin(), std::move(first));
        reply = std::unexpected(std::move(*missed));
    }
    if (!reply) {
        // Esc ends a turn by an exception; as a provider's error it would be told, or tried again.
        if ((co_await asio::this_coro::cancellation_state).cancelled() !=
            asio::cancellation_type::none) {
            throw boost::system::system_error(asio::error::operation_aborted);
        }
        learn(failed(reply.error()), reply.error(), *route);
    } else {
        note_prompt(*reply, *route);
    }
    co_return reply;
}

void ModelHub::learn(const ModelRef& ref, const provider::Error& error, const Route& route) {
    if (const auto rate = provider::rate_size_from_error(error)) {
        // The key's limit bounds this run, and no other: another tier lifts it.
        const auto window = known_limits(ref.str()).window;
        const std::scoped_lock lock(mutex_);
        if (route.generation == config_->generation) {
            learned_.insert_or_assign(
                ref.str(),
                Learned{.window = {.tokens = window > 0 ? std::min(window, *rate) : *rate},
                        .of_key = true});
        }
        return;
    }
    if (!provider::is_context_overflow(error)) {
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
    learned_.insert_or_assign(ref.str(),
                              Learned{.window = {.tokens = *window, .at = deps_.clock.now()}});
    const auto asked =
        std::ranges::find(route.providers, ref.provider, [](const auto& p) { return p->name(); });
    if (asked != route.providers.end()) {
        deps_.catalog.learn_context((*asked)->endpoint(), ref.model, *window);
    }
}

void ModelHub::note_prompt(const provider::Message& reply, const Route& route) {
    const auto& usage = reply.usage;
    const auto prompt = usage.in + usage.cache_read + usage.cache_write;
    const ModelRef ref{.provider = reply.provider, .model = reply.model};
    const std::scoped_lock lock(mutex_);
    if (route.generation != config_->generation) {
        return;
    }
    if (const auto it = learned_.find(ref.str());
        it != learned_.end() && !it->second.of_key && it->second.window.tokens < prompt) {
        learned_.erase(it);
    }
    const auto asked =
        std::ranges::find(route.providers, ref.provider, [](const auto& p) { return p->name(); });
    if (asked != route.providers.end()) {
        deps_.catalog.note_prompt((*asked)->endpoint(), ref.model, prompt);
    }
}

asio::awaitable<std::expected<bool, provider::Error>> ModelHub::look_up(const ModelRef& ref,
                                                                        bool alone) {
    if (!deps_.priced_only) {
        co_await list_once(ref);
        co_return true;
    }
    const auto priced = [&] {
        const auto info = deps_.catalog.find(ref.provider, ref.model);
        return info && info->pricing;
    };
    if (!priced()) {
        // Not listed or priced yet: list the provider once, then look again.
        // Cut short only when somebody else can answer: a slow list beats no run at all.
        const auto limit =
            alone ? std::chrono::milliseconds{std::chrono::minutes{2}} : deps_.list_wait;
        if (const auto listed = co_await models_within(limit, ref.provider, alone); !listed) {
            co_return std::unexpected(listed.error());
        }
    }
    co_return priced();
}

asio::awaitable<void> ModelHub::list_once(const ModelRef& ref) {
    const auto mine = std::make_shared<Done>(co_await asio::this_coro::executor);
    for (;;) {
        if (deps_.catalog.find(ref.provider, ref.model)) {
            co_return;
        }
        std::shared_ptr<Done> busy;
        bool later = false;
        {
            const std::scoped_lock lock(mutex_);
            if (const auto it = listed_.find(ref.provider); it != listed_.end()) {
                // It never came, or lacks the model. A run can go on for days, and without a price
                // and a window: looked at again now and then, and no call waits for it.
                const auto now = deps_.clock.now();
                if (now - it->second < kListAgain || !deps_.on_stale) {
                    co_return;
                }
                it->second = now;
                later = true;
            } else if (const auto [at, first] = listing_.try_emplace(ref.provider, mine); !first) {
                busy = at->second;
            }
        }
        if (later) {
            deps_.on_stale(ref.provider);
            co_return;
        }
        if (!busy) {
            break;
        }
        // No longer than its list_wait. When an Esc stopped it, this one asks.
        (void)co_await busy->async_receive(asio::as_tuple(asio::use_awaitable));
    }
    std::exception_ptr esc; // the time limit is no exception: within()
    try {
        if (const auto listed = co_await models_in_time(ref.provider); !listed) {
            log::warn("prices and limits of {}: {}", ref.str(), listed.error().message);
        }
    } catch (const std::exception&) {
        esc = std::current_exception();
    }
    {
        const std::scoped_lock lock(mutex_);
        if (!esc) { // else the next turn may ask again
            listed_.insert_or_assign(ref.provider, deps_.clock.now());
        }
        listing_.erase(ref.provider);
    }
    mine->close();
    if (esc) {
        std::rethrow_exception(esc);
    }
}

agent::ModelLimits ModelHub::known_limits(std::string_view model) const {
    agent::ModelLimits limits;
    const auto ref = split_ref(model);
    if (!ref) {
        return limits;
    }
    const auto info = deps_.catalog.find(ref->provider, ref->model);
    if (info) {
        limits = {.window = info->context,
                  .max_output = info->max_output,
                  .images = info->images,
                  .reasons = info->reasoning,
                  .dear_from = dear_from(*info)};
    }
    const std::scoped_lock lock(mutex_);
    if (const auto it = learned_.find(model);
        it != learned_.end() &&
        (it->second.of_key ||
         it->second.window.holds(info ? &*info : nullptr, deps_.clock.now()))) {
        limits.window = it->second.window.tokens;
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
