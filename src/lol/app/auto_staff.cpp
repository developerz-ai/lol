#include "lol/app/auto_staff.hpp"

#include "lol/app/log.hpp"
#include "lol/provider/json_util.hpp"
#include "lol/provider/public_doc.hpp"
#include "lol/provider/scores.hpp"

#include <boost/asio/cancel_after.hpp>
#include <boost/asio/cancellation_state.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <exception>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lol::app {

namespace asio = boost::asio;
namespace json = provider::json;

namespace {

asio::awaitable<std::expected<void, provider::Error>>
ask_again(provider::Transport& transport, provider::KvCache& cache, const provider::Clock& clock) {
    const auto& doc = provider::score_doc();
    if (!provider::claim_refresh(cache, clock.now(), doc.key)) {
        co_return std::expected<void, provider::Error>{};
    }
    auto fetched = co_await provider::fetch_doc(transport, cache, clock, doc);
    if (!fetched) {
        co_return std::unexpected(std::move(fetched.error()));
    }
    co_return std::expected<void, provider::Error>{};
}

// What `task` gives, or why it gave nothing within `limit`. An Esc is no answer: it goes on as the
// exception it came as.
template <class T>
asio::awaitable<std::expected<T, std::string>> within(std::chrono::milliseconds limit,
                                                      asio::awaitable<T> task) {
    std::exception_ptr stopped;
    std::string why;
    try {
        co_return co_await asio::co_spawn(co_await asio::this_coro::executor,
                                          std::move(task),
                                          asio::cancel_after(limit, asio::use_awaitable));
    } catch (const std::exception& e) {
        stopped = std::current_exception();
        why = e.what();
    }
    const asio::cancellation_state esc = co_await asio::this_coro::cancellation_state;
    if (esc.cancelled() != asio::cancellation_type::none) {
        std::rethrow_exception(stopped);
    }
    co_return std::unexpected(std::move(why));
}

boost::json::object pick_json(const agent::Pick& p) {
    return {{"ref", p.ref},
            {"family", p.family},
            {"score", boost::json::array{p.score.value, p.score.low, p.score.high}},
            {"price", p.price}};
}

std::optional<agent::Pick> pick_from(const boost::json::value& v) {
    const auto* o = v.if_object();
    const auto* score = o != nullptr ? json::array_at(*o, "score") : nullptr;
    const auto price = o != nullptr ? json::number_at(*o, "price") : std::nullopt;
    if (score == nullptr || score->size() != 3 || !price ||
        !std::ranges::all_of(*score, [](const auto& n) { return n.is_number(); })) {
        return std::nullopt;
    }
    return agent::Pick{.ref = std::string{json::string_at(*o, "ref")},
                       .family = std::string{json::string_at(*o, "family")},
                       .score = {.value = score->at(0).to_number<double>(),
                                 .low = score->at(1).to_number<double>(),
                                 .high = score->at(2).to_number<double>()},
                       .price = *price};
}

} // namespace

asio::awaitable<std::optional<provider::ScoreIndex>> AutoStaff::scores() {
    const auto& doc = provider::score_doc();
    auto copy = provider::cached_doc(deps_.cache, doc);
    if (!copy) {
        auto fetched = co_await provider::fetch_doc(deps_.transport, deps_.cache, deps_.clock, doc);
        if (!fetched) {
            log::warn("auto staff: no model scores, so prices stand for strength: {}",
                      fetched.error().message);
            co_return std::nullopt;
        }
        copy = std::move(*fetched);
    } else if (deps_.clock.now() - copy->fetched >= provider::Catalog::kTtl) {
        deps_.refresher.want("model scores", [deps = deps_] {
            return ask_again(deps.transport, deps.cache, deps.clock);
        });
    }
    auto index = provider::ScoreIndex::parse(copy->digest);
    if (!index) {
        log::warn("auto staff: model scores cannot be read, so prices stand for strength: {}",
                  index.error());
        co_return std::nullopt;
    }
    co_return std::move(*index);
}

asio::awaitable<std::vector<provider::ModelInfo>> AutoStaff::listed(std::string provider) {
    auto models = co_await within(deps_.first_use, deps_.hub.models(provider));
    if (models && *models) {
        co_return std::move(**models);
    }
    log::info("auto staff: {} lists nothing: {}",
              provider,
              models ? models->error().message : models.error());
    co_return std::vector<provider::ModelInfo>{};
}

asio::awaitable<agent::StaffPicks> AutoStaff::pick(std::string main_ref) {
    const agent::StaffPicks nothing = agent::pick_staff(main_ref, {}, {});
    const auto ref = split_ref(main_ref);
    const auto providers = deps_.hub.providers(); // kept: the config may be read again meanwhile
    const auto mine = ref ? std::ranges::find(*providers, ref->provider, &config::Provider::name)
                          : providers->end();
    if (mine == providers->end()) {
        co_return nothing;
    }
    try {
        // Side by side: together they take no longer than the slowest one may.
        const auto here = co_await asio::this_coro::executor;
        using Op = decltype(asio::co_spawn(here, listed({}), asio::deferred));
        std::vector<Op> ops;
        std::vector<std::string> names;
        for (const auto& p : *providers) {
            if (p.profile == mine->profile) { // a work model never spends a personal account
                names.push_back(p.name);
                ops.push_back(asio::co_spawn(here, listed(p.name), asio::deferred));
            }
        }
        auto [order, errors, lists] =
            co_await asio::experimental::make_parallel_group(std::move(ops))
                .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
        for (const auto& e : errors) {
            if (e) {
                std::rethrow_exception(e);
            }
        }
        std::vector<agent::ServedModel> served;
        for (std::size_t i = 0; i < names.size(); ++i) {
            for (auto& m : lists[i]) {
                auto full = names[i] + "/" + m.id;
                served.push_back({.ref = std::move(full), .info = std::move(m)});
            }
        }
        // Nothing to choose from: Epoch is not even asked.
        if (std::ranges::count_if(
                served, [](const auto& m) { return agent::unfit_reason(m.info).empty(); }) < 2) {
            co_return nothing;
        }
        const auto index = co_await within(deps_.first_use, scores());
        if (!index) {
            log::warn("auto staff: no model scores, so prices stand for strength: {}",
                      index.error());
        }
        // Without Epoch's index, pick_staff falls back to prices.
        auto picks =
            agent::pick_staff(main_ref, served, index && *index ? **index : provider::ScoreIndex{});
        log::info("auto staff: picked: plan {}, worker {}", picks.plan, picks.worker);
        co_return picks;
    } catch (const std::exception& e) { // Esc
        log::warn("auto staff: every role runs on main: {}", e.what());
    }
    co_return nothing;
}

boost::json::value to_json(const agent::StaffPicks& picks) {
    boost::json::object o{{"plan", picks.plan},
                          {"worker", picks.worker},
                          {"explore", picks.explore},
                          {"compact", picks.compact}};
    if (picks.main) {
        o["main"] = pick_json(*picks.main);
    }
    for (const auto& [key, list] :
         {std::pair{"judges", &picks.judges}, std::pair{"choices", &picks.choices}}) {
        boost::json::array out;
        for (const auto& p : *list) {
            out.push_back(pick_json(p));
        }
        o[key] = std::move(out);
    }
    return o;
}

std::optional<agent::StaffPicks> picks_from_json(const boost::json::value& v) {
    const auto* o = v.if_object();
    const auto* main = o != nullptr ? o->if_contains("main") : nullptr;
    auto main_pick = main != nullptr ? pick_from(*main) : std::nullopt;
    if (!main_pick) {
        return std::nullopt;
    }
    agent::StaffPicks picks{.main = std::move(main_pick),
                            .plan = std::string{json::string_at(*o, "plan")},
                            .worker = std::string{json::string_at(*o, "worker")},
                            .explore = std::string{json::string_at(*o, "explore")},
                            .compact = std::string{json::string_at(*o, "compact")},
                            .judges = {},
                            .choices = {}};
    for (const auto* role : {&picks.plan, &picks.worker, &picks.explore, &picks.compact}) {
        if (role->empty()) {
            return std::nullopt;
        }
    }
    for (const auto& [key, list] :
         {std::pair{"judges", &picks.judges}, std::pair{"choices", &picks.choices}}) {
        if (const auto* stored = json::array_at(*o, key)) {
            for (const auto& entry : *stored) {
                if (auto p = pick_from(entry)) {
                    list->push_back(std::move(*p));
                }
            }
        }
    }
    return picks;
}

bool picks_in_profile(const agent::StaffPicks& picks,
                      const std::vector<config::Provider>& providers) {
    const auto profile_of = [&](std::string_view ref) -> std::optional<std::string> {
        const auto split = split_ref(ref);
        const auto it = split
                            ? std::ranges::find(providers, split->provider, &config::Provider::name)
                            : providers.end();
        return it != providers.end() ? std::optional{it->profile} : std::nullopt;
    };
    if (!picks.main) {
        return true; // nothing was picked
    }
    const auto mine = profile_of(picks.main->ref);
    const auto same = [&](std::string_view ref) { return ref.empty() || profile_of(ref) == mine; };
    const auto same_pick = [&](const agent::Pick& p) { return same(p.ref); };
    return mine && same(picks.plan) && same(picks.worker) && same(picks.explore) &&
           same(picks.compact) && std::ranges::all_of(picks.judges, same_pick) &&
           std::ranges::all_of(picks.choices, same_pick);
}

} // namespace lol::app
