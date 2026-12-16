#pragma once

#include "lol/agent/ports.hpp"
#include "lol/config/config.hpp"
#include "lol/config/keys.hpp"
#include "lol/config/refs.hpp"
#include "lol/provider/catalog.hpp"
#include "lol/provider/fuel.hpp"
#include "lol/provider/provider.hpp"
#include "lol/provider/router.hpp"
#include "lol/provider/seams.hpp"

#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace lol::app {

// A model ref split: `env.anthropic/claude-x`, `openrouter/anthropic/claude-x` (the provider
// name never holds a slash; the model id may).
struct ModelRef {
    std::string provider;
    std::string model;

    [[nodiscard]] std::string str() const { return provider + "/" + model; }
};

[[nodiscard]] std::optional<ModelRef> split_ref(std::string_view ref);

struct HubDeps {
    provider::Transport& transport;
    provider::KvCache& cache;
    provider::Clock& clock;
    provider::FuelGauge& gauge;
    provider::Catalog& catalog;
    provider::RouterListener* listener = nullptr;
    // --max-cost: a request to a model without a known price is refused before it is sent,
    // whoever picked the model (a command, /model, set_models), since the cap could not count it.
    bool priced_only = false;
};

// Every configured provider, connected on first use: key resolved, dialect probed (cached in
// lol.db), one provider::Provider per (provider, dialect) and one Router per model ref. It is
// the agent's Model: a request goes to the router of its `model` ref, so judge, compaction,
// workers and main share one seam and each still runs on its own model.
class ModelHub final : public agent::Model {
public:
    ModelHub(std::vector<config::Provider> providers, config::KeyResolver& keys, HubDeps deps);

    [[nodiscard]] const std::vector<config::Provider>& providers() const { return providers_; }

    // The endpoint of a configured provider, connected (key + dialect for `model`).
    [[nodiscard]] boost::asio::awaitable<std::expected<provider::Endpoint, provider::Error>>
    endpoint(std::string_view provider_name, std::string_view model);

    // The provider's model ids (catalog: live list, cached 24 h).
    [[nodiscard]] boost::asio::awaitable<
        std::expected<std::vector<provider::ModelInfo>, provider::Error>>
    models(std::string_view provider_name);

    boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
    stream(const provider::Request& request, provider::EventSink& sink) override;

private:
    [[nodiscard]] const config::Provider* find(std::string_view name) const;
    boost::asio::awaitable<std::expected<provider::Router*, provider::Error>>
    router(const ModelRef& ref);
    // True once per provider: stream() lists it for its prices.
    [[nodiscard]] bool first_listing(std::string_view provider_name);

    std::vector<config::Provider> providers_;
    config::KeyResolver& keys_;
    HubDeps deps_;
    std::mutex mutex_;
    std::map<std::string, std::string, std::less<>> resolved_keys_;                 // provider →
    std::map<std::string, std::unique_ptr<provider::Provider>, std::less<>> live_;  // name|dialect
    std::map<std::string, std::unique_ptr<provider::Router>, std::less<>> routers_; // ref →
    std::set<std::string, std::less<>> listed_; // asked for prices once, whatever the answer
};

// "anthropic/claude-x: …" style config error for a provider name that is not configured.
[[nodiscard]] provider::Error unknown_provider(std::string_view name);

} // namespace lol::app
