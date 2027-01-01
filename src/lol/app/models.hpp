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

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/json/object.hpp>

#include <chrono>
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

// A provider that gave no list.
struct FailedList {
    std::string line; // `name: why`
    std::string fix;
    std::string provider{};
    std::string profile{};
    std::string why{};
};

// What the configured providers serve, as of the last refresh.
struct ModelListing {
    std::vector<config::CatalogProvider> providers; // those that answered, in configured order
    std::vector<FailedList> failed;                 // the others
    std::vector<std::string> without_list; // of those, the endpoints that have no model list
};

// agent::ModelResolver over the configured providers: `provider/model` with a known
// provider as typed, anything else (`glm 5.4`) matched against their catalogs (contracts § 5).
class CatalogResolver final : public agent::ModelResolver {
public:
    // Reads the catalogs for a name (use()).
    using Refresh = std::function<boost::asio::awaitable<void>(std::string ref)>;

    // `hub` names the configured providers; it outlives the resolver.
    explicit CatalogResolver(const ModelHub& hub) : hub_(hub) {}

    // What names other than full refs are matched against; ties go to `profile`, that of `main`,
    // the model in use.
    void use(ModelListing listing, std::string profile, std::string main);

    // How find() reads them. Set once, before any agent asks.
    void refresh_with(Refresh refresh) { refresh_ = std::move(refresh); }

    // Against the catalogs read so far.
    [[nodiscard]] std::expected<std::string, std::string>
    resolve(std::string_view ref) const override;
    [[nodiscard]] std::expected<std::string, std::string>
    resolve_said(std::string_view ref) const override;
    // The same, with the catalogs read first when none so far has the name.
    [[nodiscard]] boost::asio::awaitable<std::expected<std::string, std::string>>
    find(std::string ref) const override;
    [[nodiscard]] bool may_run_on(const std::string& ref, std::string_view name) const override;
    [[nodiscard]] std::vector<std::string> near(std::string_view ref) const override;

private:
    // `in_use`: what a tie goes to; empty: none.
    [[nodiscard]] std::expected<std::string, std::string> look_up(std::string_view ref,
                                                                  std::string_view in_use) const;

    const ModelHub& hub_;
    Refresh refresh_;
    mutable std::mutex mutex_; // agents resolve from their own strands
    ModelListing listing_;
    std::string profile_;
    std::string main_;
};

struct ModelsDeps {
    ModelHub& hub; // its providers are the configured ones
    const provider::Catalog& catalog;
    const LiveScrubber& scrubber;            // the one in use: a renewed key is in it
    boost::asio::io_context& io;             // runs the requests
    boost::asio::any_io_executor blocking;   // waits for them
    std::function<std::string()> main_model; // any thread; ties go to its profile
    bool priced_only = false;                // --max-cost
    // How long the screen waits for what is left on the accounts, however many are asked.
    std::chrono::milliseconds accounts_wait{1500};
};

// All but with_catalog()'s tool block the calling thread, never an io thread.
class Models {
public:
    explicit Models(ModelsDeps deps)
        : hub_(deps.hub)
        , catalog_(deps.catalog)
        , scrubber_(deps.scrubber)
        , io_(deps.io)
        , blocking_(deps.blocking)
        , main_model_(std::move(deps.main_model))
        , priced_only_(deps.priced_only)
        , accounts_wait_(deps.accounts_wait)
        , resolver_(hub_) {
        resolver_.refresh_with([this](std::string ref) {
            return read_catalogs(*this, std::vector<std::string>{std::move(ref)});
        });
    }

    Models(const Models&) = delete; // resolver_ refers to it
    Models& operator=(const Models&) = delete;
    Models(Models&&) = delete;
    Models& operator=(Models&&) = delete;
    ~Models() = default;

    // `only`: that provider alone, so a slow one nobody named is not waited for. `wanted`: names
    // the caller will match; one the cached lists lack has the providers asked once more.
    [[nodiscard]] ModelListing list(std::string_view only = {},
                                    std::span<const std::string> wanted = {});
    // Before a screen shows how the accounts of the listed providers stand: each that tells it is
    // asked, all at once, unless it answered in the last minutes. One that takes too long is not
    // waited for: it shows the next time.
    void read_accounts(const ModelListing& listing);
    // The same for one provider. False: it took too long, so nobody knows how it stands.
    [[nodiscard]] bool read_account(std::string_view provider);
    // The provider a full ref names; empty when `text` is no full ref.
    [[nodiscard]] std::string provider_of(std::string_view text) const;
    // `opus`, `glm 5.4 from z.ai` or a full ref → `provider/model`; ties go to the profile in use.
    [[nodiscard]] std::expected<std::string, Error> match(std::string_view text,
                                                          const ModelListing& listing) const;
    // "a, then b" (decision 016) → [a's ref, b's ref]; one name → one ref. Changes nothing: the
    // caller switches to the first, and only then calls use_chain.
    [[nodiscard]] std::expected<std::vector<std::string>, Error>
    match_chain(std::string_view text, const ModelListing& listing, bool of_a_file = false) const;
    // The rest of `refs` stand in for the first, for this lol process (replacing its list); one
    // ref changes nothing. The config's [fallback] is what lasts.
    [[nodiscard]] std::expected<void, Error> use_chain(std::span<const std::string> refs);
    // Refuses `model` under --max-cost when its price is unknown.
    [[nodiscard]] std::expected<void, Error> check_price(const std::string& model);

    // `tool`, with the provider catalogs read first when a model name in its call is fuzzy.
    [[nodiscard]] agent::LocalTool with_catalog(agent::LocalTool tool);

    [[nodiscard]] const agent::ModelResolver& resolver() const { return resolver_; }

    [[nodiscard]] std::string profile_in_use() const;

private:
    using ToolRun = decltype(agent::LocalTool::run);
    static boost::asio::awaitable<agent::CallOutcome>
    run_with_catalog(Models& m, ToolRun run, provider::ToolCall call, agent::CallContext ctx);
    // What the providers list goes to the resolver, for `names`.
    static boost::asio::awaitable<void> read_catalogs(Models& m, std::vector<std::string> names);
    static boost::asio::awaitable<ModelListing> list_on_pool(Models& m,
                                                             std::vector<std::string> wanted);
    // `alone`: nobody else can answer, so a slow list is waited for.
    [[nodiscard]] ModelListing list_from(const std::vector<config::Provider>& asked, bool alone);
    [[nodiscard]] std::vector<std::string> fuzzy_names(const boost::json::object& args) const;

    ModelHub& hub_;
    const provider::Catalog& catalog_;
    const LiveScrubber& scrubber_;
    boost::asio::io_context& io_;
    boost::asio::any_io_executor blocking_;
    std::function<std::string()> main_model_;
    bool priced_only_;
    std::chrono::milliseconds accounts_wait_;
    CatalogResolver resolver_;
};

} // namespace lol::app
