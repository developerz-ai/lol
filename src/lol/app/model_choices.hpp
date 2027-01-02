#pragma once

#include "lol/app/models.hpp"
#include "lol/provider/catalog.hpp"
#include "lol/provider/fuel.hpp"
#include "lol/provider/scores.hpp"
#include "lol/ui/picker.hpp"
#include "lol/ui/sources.hpp"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What `/model` and `/usage` show of the providers: the catalog's, the gauge's and Epoch's facts in
// the words of `ui`, which knows none of them.
namespace lol::app {

struct ModelListFacts {
    std::function<std::optional<provider::ModelInfo>(std::string_view provider,
                                                     std::string_view model)>
        info;
    std::function<std::optional<provider::FuelReading>(std::string_view provider)> account;
    // Takes the keys out of a gateway's own words; an id stays as it is asked for.
    std::function<std::string(std::string_view said)> scrub;
    const provider::ScoreIndex& scores;
    std::string current; // main's ref
};

// Every listed model with its source, family, context, price and capability. A provider that is no
// gateway is its own source, and OpenRouter's free models are a block apart. A gateway's source has
// the name people know it by, and the gateway's beside it when the profile has several.
[[nodiscard]] std::vector<ui::ModelChoice> model_choices(const ModelListing& listing,
                                                         const ModelListFacts& facts);
// How `choice` is paid and what it costs: for the model that `info` is about, of the provider at
// `url`.
void set_price(ui::ModelChoice& choice, const provider::ModelInfo& info, const std::string& url);
// How each source stands, also one without a model now, and each provider that gave no list.
[[nodiscard]] std::vector<ui::Source>
model_sources(const ModelListing& listing, const ModelListFacts& facts, provider::SystemTime now);

// A gateway's pool in the words of `ui`.
[[nodiscard]] std::vector<ui::SourceFacts>
source_facts(std::span<const provider::PoolSource> sources);

// A router that does not say how a source is billed says it of each model: what most of the
// source's models are.
void add_billing(std::span<ui::SourceFacts> sources, std::span<const ui::ModelChoice> models);

} // namespace lol::app
