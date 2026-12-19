#include "lol/provider/router.hpp"

#include <algorithm>
#include <utility>
#include <vector>

namespace lol::provider {

namespace {

Error cancelled() {
    return Error{.kind = ErrorKind::cancelled, .message = "cancelled while waiting to retry"};
}

constexpr double kPerMillion = 1'000'000.0;
constexpr double kCacheWriteMarkup = 1.25;

void keep_earliest(std::optional<SystemTime>& earliest, SystemTime t) {
    earliest = earliest ? std::min(*earliest, t) : t;
}

} // namespace

double cost_ceiling(const Usage& usage, const Pricing& pricing) {
    return (static_cast<double>(usage.in) * pricing.in +
            static_cast<double>(usage.out) * pricing.out +
            static_cast<double>(usage.cache_read) * pricing.cache_read.value_or(pricing.in) +
            static_cast<double>(usage.cache_write) *
                pricing.cache_write.value_or(pricing.in * kCacheWriteMarkup)) /
           kPerMillion;
}

std::optional<double> cost_of(const Usage& usage, const Pricing& pricing) {
    if ((usage.cache_read > 0 && !pricing.cache_read) ||
        (usage.cache_write > 0 && !pricing.cache_write)) {
        return std::nullopt;
    }
    return cost_ceiling(usage, pricing); // every price that counts is known
}

std::expected<Router, Error> Router::create(std::vector<Target> targets, RouterDeps deps) {
    if (targets.empty()) {
        return std::unexpected(
            Error{.kind = ErrorKind::config, .message = "no model for this role"});
    }
    for (const auto& t : targets) {
        if (t.provider == nullptr || t.model.empty()) {
            return std::unexpected(Error{.kind = ErrorKind::config,
                                         .message = "a role target has no provider or model"});
        }
        if (t.provider->profile() != targets.front().provider->profile()) {
            return std::unexpected(Error{.kind = ErrorKind::config,
                                         .message = "one role mixes profiles \"" +
                                                    targets.front().provider->profile() +
                                                    "\" and \"" + t.provider->profile() +
                                                    "\"; failover never crosses profiles"});
        }
    }
    return Router(std::move(targets), deps);
}

void Router::report_usage(const Target& target, const Usage& usage) const {
    if (deps_.listener == nullptr) {
        return;
    }
    UsageRecord record{.profile = target.provider->profile(),
                       .provider = target.provider->name(),
                       .model = target.model,
                       .usage = usage};
    const bool reported = usage != Usage{};
    // No usage event: the turn's size is unknown, so its cost is too (never a made-up $0).
    if (deps_.catalog != nullptr && reported) {
        if (const auto price = deps_.catalog->run_price(target.provider->name(), target.model)) {
            record.cost_usd = cost_of(usage, price->shown);
            record.ceiling_usd = cost_ceiling(usage, price->cap);
        }
    }
    deps_.listener->on_usage(record);
}

// Its cost is unknown; what it can be at most still counts for --max-cost.
void Router::report_cut(const Target& target, const Error& error) const {
    if (deps_.listener == nullptr) {
        return;
    }
    UsageRecord record{.profile = target.provider->profile(),
                       .provider = target.provider->name(),
                       .model = target.model,
                       .usage = error.usage};
    if (deps_.catalog != nullptr) {
        if (const auto price = deps_.catalog->run_price(target.provider->name(), target.model)) {
            record.ceiling_usd = cost_ceiling(error.at_most, price->cap);
        }
    }
    deps_.listener->on_usage(record);
}

boost::asio::awaitable<std::expected<Message, Error>> Router::stream(Request request,
                                                                     EventSink& sink) {
    const auto wanted = request.reasoning;
    while (true) {
        std::optional<Error> last{};
        std::optional<Error> failed{}; // the last target that failed for a reason other than fuel
        std::optional<SystemTime> earliest_reset{};
        std::vector<const Target*> pass{};
        for (const auto& target : targets_) {
            pass.push_back(&target);
        }

        while (!pass.empty()) {
            std::vector<const Target*> skipped{};
            for (const auto* target : pass) {
                const auto& name = target->provider->name();
                if (const auto until = deps_.gauge.exhausted_until(name, deps_.clock.now())) {
                    keep_earliest(earliest_reset, *until);
                    skipped.push_back(target);
                    continue;
                }
                if (last && deps_.listener != nullptr) {
                    deps_.listener->on_failover(*last, *target);
                }
                request.model = target->model;
                request.reasoning = target->reasons ? wanted : Reasoning::off;

                bool out_of_fuel = false;
                for (std::size_t attempt = 0;; ++attempt) {
                    auto result = co_await target->provider->stream(request, sink);
                    if (result) {
                        report_usage(*target, result->usage);
                        co_return std::move(*result);
                    }
                    Error error = std::move(result.error());
                    if (error.output_started && error.kind != ErrorKind::cancelled) {
                        report_cut(*target, error);
                    }
                    const auto now = deps_.clock.now();
                    const auto reset = error.kind == ErrorKind::cancelled
                                           ? std::nullopt
                                           : usage_limit_reset(error, now);
                    if (reset) {
                        // Recorded even when output already went out: the next turn must not
                        // call a provider that is out of fuel.
                        deps_.gauge.mark_exhausted(name, *reset);
                    }
                    if (error.output_started || error.kind == ErrorKind::cancelled) {
                        co_return std::unexpected(std::move(error)); // never retry after output
                    }
                    if (reset) { // a wait, not a failure: no retries
                        keep_earliest(earliest_reset, *reset);
                        out_of_fuel = true;
                        last = std::move(error);
                        break;
                    }
                    if (!is_retryable(error) || attempt == kBackoff.size()) {
                        last = std::move(error);
                        break;
                    }
                    const auto delay =
                        retry_after(error.headers, now).value_or(kBackoff.at(attempt));
                    if (!co_await deps_.clock.sleep_for(delay)) {
                        co_return std::unexpected(cancelled());
                    }
                }
                if (out_of_fuel) {
                    skipped.push_back(target); // its quota may be back after the others' backoffs
                } else {
                    if (!can_fail_over(*last)) {
                        co_return std::unexpected(std::move(*last)); // a 400 fails anywhere
                    }
                    failed = last;
                }
            }
            // The backoffs took time: a target skipped for fuel may have its quota back. Give
            // those one more try before giving up.
            pass.clear();
            if (failed) {
                for (const auto* target : skipped) {
                    if (!deps_.gauge.exhausted_until(target->provider->name(), deps_.clock.now())) {
                        pass.push_back(target);
                    }
                }
            }
        }

        // Park only when every target is out of fuel: a target that failed otherwise has had
        // its retries, and waiting for another's quota would retry it forever.
        if (failed) {
            co_return std::unexpected(std::move(*failed));
        }
        if (!earliest_reset) {
            co_return std::unexpected(
                last ? std::move(*last)
                     : Error{.kind = ErrorKind::config, .message = "no target could be tried"});
        }
        if (deps_.listener != nullptr) {
            deps_.listener->on_park(*earliest_reset);
        }
        if (!co_await sleep_until(deps_.clock, *earliest_reset)) {
            co_return std::unexpected(cancelled());
        }
    }
}

} // namespace lol::provider
