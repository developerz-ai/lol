#include "lol/app/models.hpp"

#include "lol/app/log.hpp"
#include "lol/app/provider_fix.hpp"
#include "lol/app/within.hpp"
#include "lol/net/proxy.hpp"
#include "lol/tools/near.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <format>
#include <future>
#include <iterator>
#include <tuple>
#include <utility>

namespace lol::app {

namespace asio = boost::asio;

namespace {

Error config_error(std::string message, std::string fix = {}) {
    return Error{.exit = Exit::config, .message = std::move(message), .fix = std::move(fix)};
}

// On a strand of its own, like Session::start.
template <class T>
std::future<T> start(asio::io_context& io, asio::awaitable<T> task) {
    return asio::co_spawn(asio::make_strand(io), std::move(task), asio::use_future);
}

// The words of a model's name: letters and digits, "claude-opus-5-5" is claude, opus, 5, 5.
std::vector<std::string> words_of(std::string_view name) {
    std::vector<std::string> out;
    bool inside = false;
    for (const char c : name) {
        const bool part = std::isalnum(static_cast<unsigned char>(c)) != 0;
        if (part && !inside) {
            out.emplace_back();
        }
        if (part) {
            out.back() += c;
        }
        inside = part;
    }
    return out;
}

// The model that `typed`, which matches none, was likely meant to be: each of its words as a listed
// id spells the nearest one, "opsu" as "opus". Empty when a word is like none.
std::string meant(std::string_view typed,
                  std::span<const config::CatalogProvider> listed,
                  std::string_view profile) {
    std::string mended;
    for (const auto& word : words_of(typed)) {
        std::size_t limit = word.size() < 6 ? 1 : 2;
        std::string best;
        for (const auto& provider : listed) {
            for (const auto& model : provider.models) {
                for (auto& theirs : words_of(model.id)) {
                    const auto typos = tools::near_distance(word, theirs, limit);
                    if (typos && (best.empty() || *typos < limit)) {
                        limit = *typos;
                        best = std::move(theirs);
                    }
                }
            }
        }
        if (best.empty()) {
            return {};
        }
        mended += (mended.empty() ? "" : " ") + best;
    }
    const auto found = config::resolve(mended, listed, profile);
    return found ? found->ref() : std::string{};
}

} // namespace

void CatalogResolver::use(std::vector<config::CatalogProvider> catalog, std::string profile) {
    const std::scoped_lock lock(mutex_);
    catalog_ = std::move(catalog);
    profile_ = std::move(profile);
}

std::expected<std::string, std::string> CatalogResolver::resolve(std::string_view ref) const {
    const auto split = split_ref(ref);
    if (split &&
        std::ranges::contains(*hub_.providers(), split->provider, &config::Provider::name)) {
        return std::string{ref};
    }
    const std::scoped_lock lock(mutex_);
    auto found = config::resolve(ref, catalog_, profile_);
    if (!found) {
        return std::unexpected(found.error().message);
    }
    return found->ref();
}

asio::awaitable<std::expected<std::string, std::string>>
CatalogResolver::find(std::string ref) const {
    auto known = resolve(ref);
    if (known || !refresh_) {
        co_return known;
    }
    co_await refresh_(ref);
    co_return resolve(ref);
}

std::string Models::provider_of(std::string_view text) const {
    if (split_chain(text).size() > 1) {
        return {}; // a model and its fallbacks: no one provider
    }
    const auto ref = split_ref(text);
    const bool known =
        ref && std::ranges::contains(*hub_.providers(), ref->provider, &config::Provider::name);
    return known ? ref->provider : std::string{};
}

// Every provider is asked at once (one request each), so slow ones do not stack; the answers are
// read back in configured order, which is the selection order.
ModelListing Models::list_once(std::string_view only) {
    using Listing = std::expected<std::vector<provider::ModelInfo>, provider::Error>;
    std::vector<std::future<Listing>> pending;
    std::vector<config::Provider> asked;
    const auto configured = hub_.providers();
    for (const auto& p : *configured) {
        if (only.empty() || p.name == only) {
            asked.push_back(p);
        }
    }
    pending.reserve(asked.size());
    for (const auto& p : asked) {
        pending.push_back(start(io_, hub_.models(p.name)));
    }
    ModelListing out;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        const auto& p = asked[i];
        auto models = pending[i].get();
        if (!models) {
            if (models.error().status == 404 || models.error().status == 405) {
                out.without_list.push_back(p.name);
            }
            // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing in lol writes the environment
            const auto proxy = net::ProxyConfig::from_env(std::getenv);
            const auto none = no_list(p, std::move(models.error()), proxy);
            out.failed.push_back({.line = scrubber_->scrub(std::format("{}: {}", p.name, none.why)),
                                  .fix = scrubber_->scrub(none.fix())});
            log::warn("listing {}", out.failed.back().line);
            continue;
        }
        config::CatalogProvider cp{
            .name = p.name, .profile = p.profile, .url = p.url, .models = {}};
        for (const auto& m : *models) {
            cp.models.push_back(config::CatalogModel{.id = m.id, .created = m.created});
        }
        out.providers.push_back(std::move(cp));
    }
    return out;
}

// A name nothing matches may be newer than the cached lists: the providers are asked once more.
ModelListing Models::list(std::string_view only, std::span<const std::string> wanted) {
    auto listing = list_once(only);
    std::vector<std::string_view> names; // "a, then b" is two names
    for (const auto& text : wanted) {
        std::ranges::copy(split_chain(text), std::back_inserter(names));
    }
    const auto unmatched = [&](std::string_view name) {
        return !config::resolve(name, listing.providers, "");
    };
    const auto missing = std::ranges::find_if(names, unmatched);
    if (missing == names.end() || listing.providers.empty()) {
        return listing;
    }
    const auto named = provider_of(*missing);
    const auto model = named.empty() ? *missing : missing->substr(named.size() + 1);
    for (const auto& p : listing.providers) {
        (void)catalog_.find(p.name, model); // a miss the next listing must settle
    }
    auto fresh = list_once(only);
    // A refetch that fails must not lose the list its provider's cache still answered with.
    const auto from = [](ModelListing& l, const std::string& name) {
        return std::ranges::find(l.providers, name, &config::CatalogProvider::name);
    };
    std::vector<config::CatalogProvider> merged; // in configured order: the selection order
    const auto configured = hub_.providers();
    for (const auto& p : *configured) {
        if (const auto now = from(fresh, p.name); now != fresh.providers.end()) {
            merged.push_back(std::move(*now));
        } else if (const auto old = from(listing, p.name); old != listing.providers.end()) {
            merged.push_back(std::move(*old));
        }
    }
    fresh.providers = std::move(merged);
    return fresh;
}

void Models::read_accounts(const ModelListing& listing) {
    std::vector<std::future<std::expected<bool, std::string>>> asked;
    asked.reserve(listing.providers.size());
    for (const auto& p : listing.providers) {
        asked.push_back(start(io_, within(accounts_wait_, hub_.account(p.name))));
    }
    for (auto& account : asked) {
        std::ignore = account.get(); // the hub logs one that failed; a late one is its refresh's
    }
}

// --max-cost fails closed: a cap on a model whose price lol does not know would cap nothing.
std::expected<void, Error> Models::check_price(const std::string& model) {
    if (priced_only_) {
        const auto ref = split_ref(model);
        const auto known = ref ? catalog_.find(ref->provider, ref->model) : std::nullopt;
        if (ref && (!known || !known->pricing)) {
            // Fills the catalog; a model that still has no price is refused just below.
            if (auto listed = start(io_, hub_.models(ref->provider)).get(); !listed) {
                log::warn(
                    "--max-cost: listing {} failed: {}", ref->provider, listed.error().message);
            }
        }
        const auto info = ref ? catalog_.find(ref->provider, ref->model) : std::nullopt;
        if (!info || !info->pricing) {
            return std::unexpected(Error{
                .exit = Exit::config,
                .message = std::format("--max-cost needs a priced model, and the price of {} is "
                                       "unknown, so the cap could not be enforced",
                                       model),
                .fix = "pick a model with a known price (lol models), or cap with --max-turns"});
        }
    }
    return {};
}

std::string Models::profile_in_use() const {
    const auto name = provider_of(main_model_());
    const auto configured = hub_.providers();
    const auto p = std::ranges::find(*configured, name, &config::Provider::name);
    return p == configured->end() ? std::string{} : p->profile;
}

// The refs in the `model` of `task` and `set_models` that are not full ones.
std::vector<std::string> Models::fuzzy_names(const boost::json::object& args) const {
    const auto* model = args.if_contains("model");
    if (model == nullptr || !model->is_string()) {
        return {};
    }
    auto names = agent::model_refs(model->get_string());
    std::erase_if(names, [&](const auto& name) { return !provider_of(name).empty(); });
    return names;
}

agent::LocalTool Models::with_catalog(agent::LocalTool tool) {
    tool.run = [this, run = std::move(tool.run)](const provider::ToolCall& call,
                                                 const agent::CallContext& ctx) {
        return run_with_catalog(*this, run, call, ctx);
    };
    return tool;
}

// A coroutine with its own parameters, not a capturing lambda. Listing waits on futures, so it
// runs on the blocking pool; it is a cache read after the first time.
asio::awaitable<agent::CallOutcome>
Models::run_with_catalog(Models& m, ToolRun run, provider::ToolCall call, agent::CallContext ctx) {
    if (auto names = m.fuzzy_names(call.args); !names.empty()) {
        co_await read_catalogs(m, std::move(names));
    }
    co_return co_await run(call, ctx);
}

asio::awaitable<void> Models::read_catalogs(Models& m, std::vector<std::string> names) {
    // On a strand for the same reason as ProcessShell::run: an Esc reaches it there.
    auto listing = co_await asio::co_spawn(
        asio::make_strand(m.blocking_), list_on_pool(m, std::move(names)), asio::use_awaitable);
    m.resolver_.use(std::move(listing.providers), m.profile_in_use());
}

asio::awaitable<ModelListing> Models::list_on_pool(Models& m, std::vector<std::string> wanted) {
    co_return m.list({}, wanted);
}

std::expected<std::vector<std::string>, Error>
Models::match_chain(std::string_view text, const ModelListing& listing) const {
    std::vector<std::string> refs;
    for (const auto name : split_chain(text)) {
        auto ref = match(name, listing);
        if (!ref) {
            return std::unexpected(std::move(ref.error()));
        }
        refs.push_back(std::move(*ref));
    }
    if (refs.empty()) {
        return std::unexpected(config_error("no model named", "name one: /model opus"));
    }
    return refs;
}

std::expected<void, Error> Models::use_chain(std::span<const std::string> refs) {
    if (refs.size() < 2) {
        return {}; // no words for fallbacks: the config's, or the last words', stay
    }
    if (auto set = hub_.set_fallbacks(refs.front(),
                                      std::vector<std::string>(refs.begin() + 1, refs.end()));
        !set) {
        return std::unexpected(
            config_error(set.error().message, "name fallbacks from the same profile"));
    }
    return {};
}

std::expected<std::string, Error> Models::match(std::string_view text,
                                                const ModelListing& listing) const {
    const auto provider = provider_of(text);
    const auto listed =
        std::ranges::find_if(listing.providers, [&](const auto& p) { return p.name == provider; });
    if (!provider.empty() && listed == listing.providers.end()) {
        // An endpoint without a model list still serves models: the ref is taken as typed. One
        // that failed to answer says nothing about it, and a typo must not become the default.
        if (std::ranges::contains(listing.without_list, provider)) {
            return std::string{text};
        }
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("cannot check {}: {} did not answer", text, provider),
                  .fix = "try again, or: lol -m <ref> for one run"});
    }
    if (listed != listing.providers.end() && listed->models.empty()) {
        return std::string{text};
    }
    auto found = config::resolve(text, listing.providers, profile_in_use());
    if (!found) {
        auto message = found.error().message;
        auto fix = found.error().fix;
        if (found.error().code == config::Code::no_match && !listing.failed.empty()) {
            // It may be on the one that did not answer.
            message += std::format(" in the lists that loaded; {}", listing.failed.front().line);
            fix = "try again, or name it in full: lol -m <provider>/<model>";
        } else {
            const auto name = provider.empty() ? text : text.substr(provider.size() + 1);
            if (const auto near = meant(name, listing.providers, profile_in_use()); !near.empty()) {
                message += std::format(": did you mean {}?", near);
            }
        }
        return std::unexpected(config_error(std::move(message), std::move(fix)));
    }
    return found->ref();
}

} // namespace lol::app
