#include "lol/app/model_choices.hpp"

#include "lol/agent/context.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <map>
#include <utility>

namespace lol::app {

namespace {

// `zai` of `personal.zai`: the profile is a level of its own.
std::string own_name(std::string_view provider) {
    return std::string{provider.substr(provider.rfind('.') + 1)};
}

bool costs_nothing(const provider::ModelInfo& info) {
    return info.pricing && info.pricing->in == 0 && info.pricing->out == 0 && !info.price_varies;
}

// `z-ai/glm-5.3:free`, `kilo-auto/free`, `solar-mini-4-5-free`.
bool named_free(std::string_view id) {
    return std::ranges::any_of(std::array{":free", "/free", "-free"},
                               [id](std::string_view end) { return id.ends_with(end); });
}

} // namespace

std::vector<ui::ModelChoice> model_choices(const ModelListing& listing,
                                           const ModelListFacts& facts) {
    std::vector<ui::ModelChoice> out;
    for (const auto& p : listing.providers) {
        const bool sells = provider::sells_credit(p.url);
        for (const auto& m : p.models) {
            const auto info = facts.info(p.name, m.id).value_or(provider::ModelInfo{});
            const std::string_view meant =
                info.stands_for.empty() ? std::string_view{m.id} : info.stands_for;
            const auto score = facts.scores.find(meant);
            ui::ModelChoice choice{
                .profile = p.profile.empty() ? "default" : p.profile,
                .provider = p.name,
                .model = m.id,
                .source = info.source.empty() ? own_name(p.name) : facts.scrub(info.source),
                .billing = info.billing,
                .family = agent::model_family(meant),
                .context = static_cast<std::uint64_t>(std::max<std::int64_t>(info.context, 0)),
                .price_in = info.pricing ? std::optional{info.pricing->in} : std::nullopt,
                .price_out = info.pricing ? std::optional{info.pricing->out} : std::nullopt,
                .intel = score ? std::optional{score->value} : std::nullopt,
                .current = facts.current == p.name + "/" + m.id};
            if (sells && choice.billing.empty()) {
                choice.billing = costs_nothing(info) ? "free" : "metered";
            }
            // A router bills by the account: a free model of a metered one costs nothing all the
            // same.
            if (choice.billing == "metered" && named_free(m.id)) {
                choice.billing = "free";
            }
            out.push_back(std::move(choice));
        }
    }
    return out;
}

std::vector<ui::Source>
model_sources(const ModelListing& listing, const ModelListFacts& facts, provider::SystemTime now) {
    std::vector<ui::Source> out;
    for (const auto& p : listing.providers) {
        const auto account = facts.account(p.name);
        if (!account) {
            continue;
        }
        if (account->sources.empty()) {
            // The key's credit is what a paid model spends: it says nothing of the free ones.
            out.push_back({.provider = p.name,
                           .id = own_name(p.name),
                           .billing = provider::sells_credit(p.url) ? "metered" : "",
                           .state = facts.scrub(account->label)});
            continue;
        }
        for (const auto& source : source_facts(account->sources)) {
            out.push_back({.provider = p.name,
                           .id = facts.scrub(source.id),
                           .billing = source.billing,
                           .state = facts.scrub(ui::source_state(source, now))});
        }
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
            facts.windows.push_back({.name = w.name, .used = w.used, .resets_at = w.resets_at});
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
