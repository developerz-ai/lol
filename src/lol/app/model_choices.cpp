#include "lol/app/model_choices.hpp"

#include "lol/agent/context.hpp"
#include "lol/config/host_order.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <map>
#include <utility>

namespace lol::app {

namespace {

// `zai` of `personal.zai`: the profile is a level of its own.
std::string own_name(std::string_view provider) {
    return std::string{provider.substr(provider.rfind('.') + 1)};
}

// `openrouter` of the environment is called as one behind a gateway is: OpenRouter.
std::string shown_name(std::string_view provider) {
    return std::string{ui::source_name(own_name(provider))};
}

bool costs_nothing(const provider::ModelInfo& info) {
    return info.pricing && info.pricing->in == 0 && info.pricing->out == 0 && !info.price_varies;
}

// `z-ai/glm-5.3:free`, `kilo-auto/free`, `solar-mini-4-5-free`.
bool named_free(std::string_view id) {
    return std::ranges::any_of(std::array{":free", "/free", "-free"},
                               [id](std::string_view end) { return id.ends_with(end); });
}

// Which of a model's hosts OpenRouter is asked to prefer; empty: none.
std::string_view host_first(const config::CatalogProvider& p) {
    const auto sort = config::sort_at(p.url, p.sort);
    return sort == "price"        ? "cheapest host first"
           : sort == "throughput" ? "fastest host first"
           : sort == "latency"    ? "lowest-latency host first"
                                  : "";
}

std::string profile_of(const config::CatalogProvider& p) {
    return p.profile.empty() ? "default" : p.profile;
}

// What the sources of `p` are called. Two gateways of one profile may both have a Claude: then
// each source says which one it is behind.
class SourceNames {
public:
    SourceNames(const ModelListing& listing,
                const ModelListFacts& facts,
                const config::CatalogProvider& p)
        : provider_(own_name(p.name)) {
        const auto rival = [&](const config::CatalogProvider& other) {
            return other.profile == p.profile && other.name != p.name &&
                   std::ranges::any_of(other.models, [&](const auto& m) {
                       const auto info = facts.info(other.name, m.id);
                       return info && !info->source.empty();
                   });
        };
        alone_ = std::ranges::none_of(listing.providers, rival);
    }

    [[nodiscard]] std::string of(std::string_view source) const {
        const auto name = ui::source_name(source);
        return alone_ ? std::string{name} : std::format("{} ({})", name, provider_);
    }

private:
    std::string provider_;
    bool alone_ = true;
};

} // namespace

std::vector<ui::ModelChoice> model_choices(const ModelListing& listing,
                                           const ModelListFacts& facts) {
    std::vector<ui::ModelChoice> out;
    const auto current = config::listed_id(facts.current); // whatever its hosts
    for (const auto& p : listing.providers) {
        const SourceNames names{listing, facts, p};
        for (const auto& m : p.models) {
            const auto info = facts.info(p.name, m.id).value_or(provider::ModelInfo{});
            const std::string_view meant =
                info.stands_for.empty() ? std::string_view{m.id} : info.stands_for;
            const auto score = facts.scores.find(meant);
            const auto source = facts.scrub(info.source);
            ui::ModelChoice choice{
                .profile = profile_of(p),
                .provider = p.name,
                .model = m.id,
                .source = source.empty() ? own_name(p.name) : source,
                .name = source.empty() ? shown_name(p.name) : names.of(source),
                .family = agent::model_family(meant),
                .context = static_cast<std::uint64_t>(std::max<std::int64_t>(info.context, 0)),
                .intel = score ? std::optional{score->value} : std::nullopt,
                .current = current == p.name + "/" + m.id};
            set_price(choice, info, p.url);
            out.push_back(std::move(choice));
        }
    }
    return out;
}

void set_price(ui::ModelChoice& choice, const provider::ModelInfo& info, const std::string& url) {
    choice.price_in = info.pricing ? std::optional{info.pricing->in} : std::nullopt;
    choice.price_out = info.pricing ? std::optional{info.pricing->out} : std::nullopt;
    choice.billing = info.billing;
    if (choice.billing.empty()) {
        const auto paid = provider::billing_at(url);
        choice.billing = paid == "metered" && costs_nothing(info) ? "free" : paid;
    }
    // A router bills by the account: a free model of a metered one costs nothing all the same.
    if (choice.billing == "metered" && named_free(choice.model)) {
        choice.billing = "free";
    }
}

std::vector<ui::Source>
model_sources(const ModelListing& listing, const ModelListFacts& facts, provider::SystemTime now) {
    std::vector<ui::Source> out;
    for (const auto& p : listing.providers) {
        const auto account = facts.account(p.name);
        if (!account || account->sources.empty()) {
            // The key's credit is what a paid model spends: it says nothing of the free ones.
            auto state = account ? facts.scrub(account->label) : std::string{};
            if (const auto first = host_first(p); !first.empty()) {
                state += (state.empty() ? "" : " · ") + std::string{first};
            }
            if (account || !state.empty()) {
                out.push_back({.profile = profile_of(p),
                               .provider = p.name,
                               .id = own_name(p.name),
                               .name = shown_name(p.name),
                               .billing = std::string{provider::billing_at(p.url)},
                               .state = std::move(state)});
            }
            continue;
        }
        const SourceNames names{listing, facts, p};
        for (const auto& source : source_facts(account->sources)) {
            const auto id = facts.scrub(source.id);
            out.push_back({.profile = profile_of(p),
                           .provider = p.name,
                           .id = id,
                           .name = names.of(id),
                           .billing = source.billing,
                           .state = facts.scrub(ui::source_state(source, now)),
                           .idle = source.accounts > 0 && source.ready == 0});
        }
    }
    for (const auto& f : listing.failed) {
        const bool serves = std::ranges::contains(listing.without_list, f.provider);
        out.push_back({.profile = f.profile.empty() ? "default" : f.profile,
                       .provider = f.provider,
                       .id = own_name(f.provider),
                       .name = f.provider,
                       .state = serves ? "has no list of its models" : f.why,
                       .cut_off = !serves,
                       .fix = f.fix});
    }
    return out;
}

std::vector<ui::SourceFacts> source_facts(std::span<const provider::PoolSource> sources) {
    std::vector<ui::SourceFacts> out;
    std::ranges::transform(sources, std::back_inserter(out), [](const provider::PoolSource& s) {
        ui::SourceFacts facts{.id = s.id,
                              .billing = s.billing,
                              .accounts = s.accounts,
                              .ready = s.ready,
                              .cooling = s.cooling,
                              .exhausted = s.exhausted,
                              .needs_login = s.needs_login,
                              .disabled = s.disabled,
                              .back_at = s.back_at};
        for (const auto& w : s.windows) {
            facts.windows.push_back({.name = w.name,
                                     .used = w.used,
                                     .resets_at = w.resets_at,
                                     .limit_usd = w.limit_usd,
                                     .left_usd = w.left_usd});
        }
        if (s.usage) {
            facts.tokens_today = s.usage->tokens;
            facts.cost_today = s.usage->cost_usd;
        }
        return facts;
    });
    return out;
}

void add_billing(std::span<ui::SourceFacts> sources, std::span<const ui::ModelChoice> models) {
    for (auto& source : sources) {
        if (!source.billing.empty()) {
            continue;
        }
        std::map<std::string_view, int> count;
        for (const auto& m : models) {
            if (m.source == source.id && !m.billing.empty()) {
                ++count[m.billing];
            }
        }
        if (const auto most =
                std::ranges::max_element(count, {}, &decltype(count)::value_type::second);
            most != count.end()) {
            source.billing = most->first;
        }
    }
}

} // namespace lol::app
