#pragma once

#include "lol/agent/ports.hpp"
#include "lol/agent/staff.hpp"
#include "lol/agent/toolset.hpp"
#include "lol/app/error.hpp"
#include "lol/app/live_scrubber.hpp"
#include "lol/app/model_hub.hpp"
#include "lol/config/config.hpp"
#include "lol/config/refs.hpp"
#include "lol/provider/catalog.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/json/object.hpp>

#include <expected>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Which models the configured providers serve, and which of them a name means. Who runs on which
// model is agent::StaffBoard's.
namespace lol::app {

// What the configured providers serve, as of the last refresh.
struct ModelListing {
    std::vector<config::CatalogProvider> providers; // those that answered, in configured order
    std::vector<std::string> failed;                // `name: why` for the others
    std::vector<std::string> without_list; // of those, the endpoints that have no model list
};

// agent::ModelResolver over the configured providers: `provider/model` with a known
// provider as typed, anything else (`glm 5.4`) matched against their catalogs (contracts § 5).
class CatalogResolver final : public agent::ModelResolver {
public:
    explicit CatalogResolver(const std::vector<config::Provider>& providers)
        : providers_(providers) {}

    // What names other than full refs are matched against; ties go to `profile`.
    void use(std::vector<config::CatalogProvider> catalog, std::string profile);

    [[nodiscard]] std::expected<std::string, std::string>
    resolve(std::string_view ref) const override;

private:
    const std::vector<config::Provider>& providers_;
    mutable std::mutex mutex_; // agents resolve from their own strands
    std::vector<config::CatalogProvider> catalog_;
    std::string profile_;
};

struct ModelsDeps {
    const std::vector<config::Provider>& providers;
    ModelHub& hub;
    const provider::Catalog& catalog;
    const LiveScrubber& scrubber;            // the one in use: a renewed key is in it
    boost::asio::io_context& io;             // runs the requests
    boost::asio::thread_pool& blocking;      // waits for them
    std::function<std::string()> main_model; // any thread; ties go to its profile
    bool priced_only = false;                // --max-cost
};

// All but with_catalog()'s tool block the calling thread, never an io thread.
class Models {
public:
    explicit Models(ModelsDeps deps)
        : providers_(deps.providers)
        , hub_(deps.hub)
        , catalog_(deps.catalog)
        , scrubber_(deps.scrubber)
        , io_(deps.io)
        , blocking_(deps.blocking)
        , main_model_(std::move(deps.main_model))
        , priced_only_(deps.priced_only)
        , resolver_(providers_) {}

    // `only`: that provider alone, so a slow one nobody named is not waited for. `wanted`: names
    // the caller will match; one the cached lists lack has the providers asked once more.
    [[nodiscard]] ModelListing list(std::string_view only = {},
                                    std::span<const std::string> wanted = {});
    // The provider a full ref names; empty when `text` is no full ref.
    [[nodiscard]] std::string provider_of(std::string_view text) const;
    // `opus`, `glm 5.4 from z.ai` or a full ref → `provider/model`; ties go to the profile in use.
    [[nodiscard]] std::expected<std::string, Error> match(std::string_view text,
                                                          const ModelListing& listing) const;
    // "a, then b" (decision 016) → [a's ref, b's ref]; one name → one ref. Changes nothing: the
    // caller switches to the first, and only then calls use_chain.
    [[nodiscard]] std::expected<std::vector<std::string>, Error>
    match_chain(std::string_view text, const ModelListing& listing) const;
    // The rest of `refs` stand in for the first, for this lol process (replacing its list); one
    // ref changes nothing. The config's [fallback] is what lasts.
    [[nodiscard]] std::expected<void, Error> use_chain(std::span<const std::string> refs);
    // Refuses `model` under --max-cost when its price is unknown.
    [[nodiscard]] std::expected<void, Error> check_price(const std::string& model);

    // `tool`, with the provider catalogs read first when a model name in its call is fuzzy.
    [[nodiscard]] agent::LocalTool with_catalog(agent::LocalTool tool);

    [[nodiscard]] const agent::ModelResolver& resolver() const { return resolver_; }

private:
    using ToolRun = decltype(agent::LocalTool::run);
    static boost::asio::awaitable<agent::CallOutcome>
    run_with_catalog(Models& m, ToolRun run, provider::ToolCall call, agent::CallContext ctx);
    static boost::asio::awaitable<ModelListing> list_on_pool(Models& m,
                                                             std::vector<std::string> wanted);
    [[nodiscard]] ModelListing list_once(std::string_view only);
    [[nodiscard]] std::vector<std::string> fuzzy_names(const boost::json::object& args) const;
    [[nodiscard]] std::string profile_in_use() const;

    const std::vector<config::Provider>& providers_;
    ModelHub& hub_;
    const provider::Catalog& catalog_;
    const LiveScrubber& scrubber_;
    boost::asio::io_context& io_;
    boost::asio::thread_pool& blocking_;
    std::function<std::string()> main_model_;
    bool priced_only_;
    CatalogResolver resolver_;
};

} // namespace lol::app
