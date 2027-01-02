#include "lol/provider/router.hpp"

#include <algorithm>
#include <format>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace lol::provider {

namespace {

Error cancelled() {
    return Error{.kind = ErrorKind::cancelled, .message = "cancelled while waiting to retry"};
}

// A server that asks for this long a wait is no hiccup: the next model answers meanwhile, or the
// caller waits, who says so on the screen.
constexpr std::chrono::minutes kQuickWait{1};

// Request::patience for a target that was silent for the usual time and is asked all the same: it
// may have been a thought that takes longer. No more than that, or it is hours until the user is
// told that lol waits.
constexpr int kPatienceAfterSilence = 2;

constexpr double kPerMillion = 1'000'000.0;
constexpr double kCacheWriteMarkup = 1.25;
constexpr double kHourWriteMarkup = 2.0;

std::string ref_of(const Target& target) {
    return std::format("{}/{}", target.provider->name(), target.model);
}

// Nobody gets an answer there now: a 5xx, no room, or no connection. Not a 4xx that a wait cures,
// which is about this key or its plan, nor a silence, which has a rest of its own.
bool is_down(const Error& error) {
    return is_retryable(error) && error.silent.count() == 0 &&
           (error.status == 0 || error.status >= 500);
}

// The target out of fuel that is back first.
struct Refill {
    const Target* target;
    SystemTime at;
};

void keep_first(std::optional<Refill>& first, const Target& target, SystemTime at) {
    if (!first || at < first->at) {
        first = Refill{.target = &target, .at = at};
    }
}

// What a longer reply may be refused for: the model gives less than its list says, the balance or
// the key's tokens a minute do not cover it, or nobody behind a gateway serves it.
bool may_be_the_length(const Error& error) {
    constexpr std::array kStatuses{400, 402, 404, 413, 422};
    return !error.output_started && !refuses_content(error) &&
           (std::ranges::contains(kStatuses, error.status) || out_of_credit(error) ||
            over_rate_size(error));
}

// The names in a gateway's refusal, for a line on the screen.
std::string names(const Error& error) {
    constexpr std::size_t kShown = 3;
    const auto verdict = gateway_verdict(error);
    std::string out;
    for (std::size_t i = 0; verdict && i < verdict->cooling.size(); ++i) {
        if (i == kShown) {
            return out + std::format(" and {} more", verdict->cooling.size() - kShown);
        }
        out += (i == 0 ? "" : ", ") + verdict->cooling[i];
    }
    return out;
}

// When the server of a target that failed said to come back; nullopt: it did not say.
std::optional<SystemTime> told_back(const Error& error, SystemTime now) {
    // Of a gateway's word: whoever waits asks again far sooner, and any number may stand there.
    constexpr std::chrono::seconds kMost = std::chrono::hours{24};
    auto wait = retry_after(error.headers, now);
    if (const auto verdict = gateway_verdict(error); verdict && verdict->retry_after) {
        wait = std::max<std::chrono::milliseconds>(wait.value_or(std::chrono::milliseconds{0}),
                                                   std::min(*verdict->retry_after, kMost));
    }
    return wait ? std::optional{now + *wait} : std::nullopt;
}

// Of the failures a wait can cure, the one whose target is back first: whoever waits asks them all
// again then. A target whose server named no time may be back at once.
class Soonest {
public:
    void add(const Error& error, SystemTime now) {
        const auto back = told_back(error, now);
        told_ = told_ || back;
        if (!any_ || !back || (back_ && *back <= *back_)) {
            error_ = error;
            back_ = back;
            any_ = true;
        }
    }

    // `quota`: when the first of the targets out of fuel is back. Once any target named a time, in
    // a header or a gateway's body, the error does in its first header, the one retry_after()
    // reads: that host has answered, so its caller may wait (ModelHub::stream).
    [[nodiscard]] Error take(std::optional<SystemTime> quota, SystemTime now) && {
        if (told_ || quota) {
            auto back = back_.value_or(now);
            if (quota) {
                back = std::min(back, *quota);
            }
            const auto wait =
                std::chrono::ceil<std::chrono::milliseconds>(std::max(back, now) - now);
            error_.headers.insert(
                error_.headers.begin(),
                {.name = "retry-after-ms", .value = std::to_string(wait.count())});
        }
        return std::move(error_);
    }

private:
    Error error_{};
    std::optional<SystemTime> back_{};
    bool any_ = false;
    bool told_ = false;
};

// What the cap counts: a call that asked for the hour-long cache whose reply reports its writes
// without the hour split (a router dropped Anthropic's `cache_creation`) may have written them
// all for the hour.
Usage capped(Usage usage, const Request& request) {
    if (request.cache_hour && usage.cache_write > 0 && usage.cache_write_hour == 0) {
        usage.cache_write_hour = usage.cache_write;
    }
    return usage;
}

// Whose call it is, across the calls of a session.
std::string agent_key(const Request& request) {
    return request.session_secret + '\n' + request.agent;
}

UsageRecord record_of(const Target& target, const Request& request, const Usage& usage) {
    return UsageRecord{.agent = request.agent,
                       .profile = target.provider->profile(),
                       .provider = target.provider->name(),
                       .model = target.model,
                       .usage = usage};
}

} // namespace

double cost_ceiling(const Usage& usage, const Pricing& list) {
    if (usage.cost_usd) {
        return *usage.cost_usd;
    }
    const auto pricing = list.at(usage.in + usage.cache_read + usage.cache_write);
    // An hour-long write costs twice the input price, whatever the five-minute price is.
    const auto hour = std::clamp(usage.cache_write_hour, std::int64_t{0}, usage.cache_write);
    return (static_cast<double>(usage.in) * pricing.in +
            static_cast<double>(usage.out) * pricing.out +
            static_cast<double>(usage.cache_read) * pricing.cache_read.value_or(pricing.in) +
            static_cast<double>(usage.cache_write - hour) *
                pricing.cache_write.value_or(pricing.in * kCacheWriteMarkup) +
            static_cast<double>(hour) * pricing.in * kHourWriteMarkup) /
           kPerMillion;
}

std::optional<double> cost_of(const Usage& usage, const Pricing& list) {
    if (usage.cost_usd) {
        return usage.cost_usd;
    }
    const auto pricing = list.at(usage.in + usage.cache_read + usage.cache_write);
    // Hour-long writes are priced from the input price alone (cost_ceiling).
    const auto hour = std::clamp(usage.cache_write_hour, std::int64_t{0}, usage.cache_write);
    if ((usage.cache_read > 0 && !pricing.cache_read) ||
        (usage.cache_write - hour > 0 && !pricing.cache_write)) {
        return std::nullopt;
    }
    return cost_ceiling(usage, list); // every price that counts is known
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
    return Router(std::move(targets), std::move(deps));
}

std::chrono::milliseconds Router::backoff(std::chrono::milliseconds step,
                                          std::optional<std::chrono::milliseconds> told) const {
    // Retry-After: 0 is no reason to drop the ladder; a longer one is the server's to set.
    auto delay = std::max(step, told.value_or(std::chrono::milliseconds{0}));
    if (deps_.roll) {
        constexpr double kSpread = 0.2;
        delay += std::chrono::milliseconds{
            static_cast<std::int64_t>(static_cast<double>(delay.count()) * kSpread * deps_.roll())};
    }
    return delay;
}

void Router::report_usage(const Target& target, const Request& request, const Usage& usage) const {
    if (deps_.listener == nullptr) {
        return;
    }
    auto record = record_of(target, request, usage);
    if (usage.cost_usd) { // the bill itself, for the cap too; no list needed
        record.cost_usd = usage.cost_usd;
        record.ceiling_usd = usage.cost_usd;
    } else if (deps_.catalog != nullptr) {
        if (const auto price = deps_.catalog->run_price(target.provider->name(), target.model)) {
            record.cost_usd = cost_of(usage, price->shown);
            if (!record.cost_usd) { // a cache price the list leaves out, at its upper bound
                record.cost_usd = cost_ceiling(usage, price->shown);
                record.estimated = true;
            }
            record.ceiling_usd = cost_ceiling(capped(usage, request), price->cap);
        }
    }
    deps_.listener->on_usage(record);
}

void Router::report_estimate(const Target& target,
                             const Request& request,
                             Estimate estimate) const {
    if (deps_.listener == nullptr) {
        return;
    }
    auto& likely = estimate.likely;
    if (likely.cost_usd) { // cut after its last event: nothing is left to estimate
        report_usage(target, request, likely);
        return;
    }
    if (likely.cache_read + likely.cache_write == 0) {
        likely.cache_read = std::min(likely.in, likely_cached(target, request));
        likely.in -= likely.cache_read;
    }
    auto record = record_of(target, request, likely);
    record.estimated = true;
    if (deps_.catalog != nullptr) {
        if (const auto price = deps_.catalog->run_price(target.provider->name(), target.model)) {
            record.cost_usd = cost_ceiling(likely, price->shown);
            // Written to the cache or not: the dearer of the two, whatever a list asks for a write.
            auto plain = estimate.most;
            plain.in += std::exchange(plain.cache_write, 0);
            record.ceiling_usd = std::max(cost_ceiling(capped(estimate.most, request), price->cap),
                                          cost_ceiling(plain, price->cap));
        }
    }
    deps_.listener->on_usage(record);
}

void Router::report(const Target& target,
                    const Request& request,
                    std::expected<Message, Error>& result) const {
    if (!result) {
        const auto& error = result.error();
        if (error.at_most != Usage{}) { // cut off or stopped: billed all the same
            report_estimate(target, request, {.likely = error.likely, .most = error.at_most});
        }
        return;
    }
    auto& usage = result->usage;
    const auto bytes = text_bytes(*result);
    if (usage == Usage{} || (usage.out == 0 && bytes > 0 && !usage.cost_usd)) {
        // The server never says, or lol stopped reading before it did.
        const auto counted = estimate_usage(request, bytes, usage);
        if (usage != Usage{}) {
            usage.out = counted.likely.out;
        }
        report_estimate(target, request, counted);
    } else {
        report_usage(target, request, usage);
    }
}

std::int64_t Router::likely_cached(const Target& target, const Request& request) const {
    const std::scoped_lock lock(gaps_->mutex);
    const auto it = gaps_->by_agent.find(agent_key(request));
    if (it == gaps_->by_agent.end() || it->second.provider != target.provider->name() ||
        it->second.model != target.model) {
        return 0;
    }
    return it->second.cached;
}

bool Router::still_refuses(const Target& target, const Request& request) const {
    const std::scoped_lock lock(gaps_->mutex);
    const auto it = gaps_->by_agent.find(agent_key(request));
    return it != gaps_->by_agent.end() &&
           std::ranges::any_of(it->second.refusals, [&](const Refusal& r) {
               return r.provider == target.provider->name() && r.model == target.model &&
                      request.messages.holds(r.newest);
           });
}

void Router::note_refusal(const Target& target, const Request& request) {
    if (request.messages.empty()) {
        return;
    }
    const std::scoped_lock lock(gaps_->mutex);
    auto& known = gaps_->by_agent[agent_key(request)];
    known.started = deps_.clock.now(); // else call_ended() of another agent forgets it at once
    auto& refusals = known.refusals;
    std::erase_if(refusals, [&](const Refusal& r) {
        return r.newest.expired() ||
               (r.provider == target.provider->name() && r.model == target.model);
    });
    refusals.push_back({.provider = target.provider->name(),
                        .model = target.model,
                        .newest = request.messages.watch(request.messages.size() - 1)});
}

std::chrono::milliseconds Router::down_rest(std::size_t n,
                                            std::optional<std::chrono::milliseconds> told) const {
    constexpr std::chrono::milliseconds kFirst{std::chrono::seconds{15}};
    constexpr std::chrono::milliseconds kLongest{std::chrono::minutes{5}};
    constexpr std::chrono::milliseconds kLongestTold{std::chrono::hours{1}};
    constexpr std::size_t kDoublings = 5; // past the longest
    if (told) {
        told = std::min(*told, kLongestTold);
    }
    return backoff(std::min(kFirst * (1U << std::min(n, kDoublings)), kLongest), told);
}

std::optional<Router::Rest> Router::rest_of(const Target& target) {
    const std::scoped_lock lock(gaps_->mutex);
    const auto it = gaps_->resting.find(ref_of(target));
    if (it == gaps_->resting.end()) {
        return std::nullopt;
    }
    auto found = it->second;
    if (found.until <= deps_.clock.now()) {
        if (found.silent()) {
            gaps_->resting.erase(it);
            return std::nullopt;
        }
        if (found.asking.expired()) {
            found.over = std::make_shared<const bool>(true);
            it->second.asking = found.over;
        }
    }
    return found;
}

void Router::note_silence(const Target& target, const Error& error) {
    const std::scoped_lock lock(gaps_->mutex);
    gaps_->resting.insert_or_assign(
        ref_of(target), Rest{.until = deps_.clock.now() + rest_after(error), .why = error});
}

void Router::note_down(const Target& target,
                       const Error& error,
                       SystemTime since,
                       bool after_rest) {
    const auto ref = ref_of(target);
    const auto now = deps_.clock.now();
    const std::scoped_lock lock(gaps_->mutex);
    const auto answered = gaps_->answered.find(ref);
    if (may_be_the_request(error) && answered != gaps_->answered.end() &&
        answered->second > since) {
        return; // it answers others: the fault of this request, and no reason to keep them away
    }
    const auto [it, first] = gaps_->resting.try_emplace(ref);
    auto& rest = it->second;
    if (!first && !after_rest) {
        return; // others found out before, or it was asked as nobody else answered
    }
    rest.asked += after_rest ? 1 : 0;
    std::optional<std::chrono::milliseconds> told;
    if (const auto back = told_back(error, now)) {
        told = std::chrono::ceil<std::chrono::milliseconds>(*back - now);
    }
    rest.until = now + down_rest(rest.asked, told);
    rest.why = error;
}

void Router::note_answer(const Target& target) {
    const auto ref = ref_of(target);
    const std::scoped_lock lock(gaps_->mutex);
    gaps_->no_help.erase(ref);
    gaps_->resting.erase(ref);
    gaps_->answered.insert_or_assign(ref, deps_.clock.now());
}

void Router::end_rest(const Target& target) {
    const std::scoped_lock lock(gaps_->mutex);
    gaps_->resting.erase(ref_of(target));
}

bool Router::is_told(const Error& down, const Target& next) {
    const std::scoped_lock lock(gaps_->mutex);
    const auto it = gaps_->resting.find(std::format("{}/{}", down.provider, down.model));
    return it != gaps_->resting.end() && !it->second.told.insert(ref_of(next)).second;
}

bool Router::is_no_help(const Target& target) const {
    const std::scoped_lock lock(gaps_->mutex);
    return gaps_->no_help.contains(ref_of(target));
}

bool Router::waits_long(std::string_view agent) {
    const std::scoped_lock lock(gaps_->mutex);
    const auto it = gaps_->by_agent.find(agent);
    if (it == gaps_->by_agent.end()) {
        return false;
    }
    auto& known = it->second;
    known.long_waits = known.long_waits || deps_.clock.now() - known.started > kLongGap;
    return known.long_waits;
}

std::size_t Router::remembered_agents() const {
    const std::scoped_lock lock(gaps_->mutex);
    return gaps_->by_agent.size();
}

void Router::call_ended(std::string_view agent, SystemTime started, const Message* reply) {
    const std::scoped_lock lock(gaps_->mutex);
    const auto now = deps_.clock.now();
    auto it = gaps_->by_agent.find(agent);
    if (it == gaps_->by_agent.end()) {
        // An agent idle past an hour-long mark's life has nothing cached left to keep: forgotten,
        // so a run that spawns worker after worker keeps only the recent ones.
        std::erase_if(gaps_->by_agent,
                      [&](const auto& entry) { return now - entry.second.started > kForgetAfter; });
        it = gaps_->by_agent.try_emplace(std::string{agent}).first;
    }
    auto& known = it->second;
    known.started = started;
    if (reply != nullptr) {
        const auto& u = reply->usage;
        known.provider = reply->provider;
        known.model = reply->model;
        known.cached = u.cache_read + u.cache_write > 0 ? u.in + u.cache_read + u.cache_write : 0;
    }
}

boost::asio::awaitable<std::expected<Message, Error>> Router::try_once(const Target& target,
                                                                       const Request& request,
                                                                       EventSink& sink,
                                                                       const NewKey& new_key) {
    const auto key = target.provider->endpoint().key;
    auto result = co_await target.provider->stream(request, sink);
    if (!result && result.error().status == 401 && !result.error().output_started && new_key) {
        const bool another = co_await new_key(target, key);
        if (another) {
            result = co_await target.provider->stream(request, sink);
        }
    }
    co_return result;
}

boost::asio::awaitable<std::expected<Message, Error>>
Router::try_long(const Target& target,
                 Request& request,
                 std::int64_t usual,
                 EventSink& sink,
                 const NewKey& new_key) const {
    auto result = co_await try_once(target, request, sink, new_key);
    if (result || request.max_tokens <= usual || !may_be_the_length(result.error())) {
        co_return result;
    }
    request.max_tokens = usual;
    result = co_await try_once(target, request, sink, new_key);
    if (result) {
        const std::scoped_lock lock(gaps_->mutex);
        gaps_->short_only = true;
    }
    co_return result;
}

boost::asio::awaitable<bool>
Router::answers_at_all(const Target& target, const Request& like, NewKey new_key) const {
    constexpr std::int64_t kFewestTokens = 16; // the least that OpenAI takes
    // Nothing of the conversation, and no thinking: who breaks on that is asked without it.
    Request tiny{.model = target.model, .max_tokens = kFewestTokens};
    tiny.messages.push_back(Message{.parts = {Text{"hi"}}});
    tiny.reasons = target.reasons;
    tiny.thinking_form = target.thinking_form;
    tiny.stands_for = target.stands_for;
    tiny.deny_data_collection = like.deny_data_collection;
    tiny.agent = like.agent;
    tiny.session_secret = like.session_secret;
    tiny.cache = false;
    NullSink sink;
    auto result = co_await try_once(target, tiny, sink, new_key);
    report(target, tiny, result);
    co_return result.has_value();
}

void Router::aim(Request& request, const Target& target, Reasoning wanted) {
    request.model = target.model;
    request.reasoning = target.reasons ? within(wanted, target.efforts) : Reasoning::off;
    request.reasons = target.reasons;
    request.efforts = target.efforts;
    request.thinking_form = target.thinking_form;
    request.stands_for = target.stands_for;
}

bool Router::can_warm(const Request& request) const {
    const auto& target = targets_.front();
    const auto& name = target.provider->name();
    {
        const std::scoped_lock lock(gaps_->mutex);
        const auto it = gaps_->by_agent.find(agent_key(request));
        // Once it is gone, such a request would write it all anew.
        if (it == gaps_->by_agent.end() || it->second.long_waits || it->second.cached == 0 ||
            it->second.provider != name || it->second.model != target.model ||
            deps_.clock.now() - it->second.started >= kLongGap) {
            return false;
        }
    }
    return target.provider->keeps_warm(request) &&
           !deps_.gauge.exhausted_until(name, target.model, deps_.clock.now());
}

boost::asio::awaitable<std::expected<Message, Error>> Router::keep_warm(Request request) {
    const auto& target = targets_.front();
    aim(request, target, request.reasoning);
    if (!can_warm(request)) {
        co_return Message{};
    }
    const auto started = deps_.clock.now();
    auto result = co_await target.provider->keep_warm(request);
    if (!result && result.error().at_most != Usage{}) { // it was still cached: read, if anything
        result.error().likely = {.cache_read = likely_cached(target, request)};
        result.error().at_most = result.error().likely;
    }
    report(target, request, result);
    if (result) {
        call_ended(agent_key(request), started, &*result);
    } else if (result.error().kind != ErrorKind::cancelled) {
        co_return Message{};
    }
    co_return result;
}

boost::asio::awaitable<std::expected<Message, Error>>
Router::stream(Request request, EventSink& sink, NewKey new_key, Answers answers) {
    if (request.keep_warm) {
        co_return co_await keep_warm(std::move(request));
    }
    // One-shot requests (cache off) have no next call to keep a cache for.
    const auto agent = request.cache ? agent_key(request) : std::string{};
    const auto started = deps_.clock.now();
    request.cache_hour = request.cache_hour || (!agent.empty() && waits_long(agent));
    auto result =
        co_await stream_targets(std::move(request), sink, std::move(new_key), std::move(answers));
    if (!agent.empty()) {
        call_ended(agent, started, result ? &*result : nullptr);
    }
    co_return result;
}

boost::asio::awaitable<std::expected<Message, Error>>
Router::stream_targets(Request request, EventSink& sink, NewKey new_key, Answers answers) {
    const auto wanted = request.reasoning;
    const auto usual = request.max_tokens;
    std::vector<Target> stand_ins{};    // RouterDeps::fallback, as far as this call needed them
    stand_ins.reserve(deps_.fallbacks); // `pass` and `skipped` point into it
    std::size_t looked_up = 0;
    bool all_answer = false; // others than this request: they were asked, and it is their last try
    const bool alone = targets_.size() + deps_.fallbacks == 1;
    while (true) {
        const auto asked_again = deps_.gauge.asked_again(); // after it, nobody is passed over
        std::optional<Error> last{};
        std::optional<Error> why{}; // the last of those worth a switch: who is of no use is not
        // The last target that failed for a reason other than fuel, and not for good.
        std::optional<Error> failed{};
        std::vector<Error> no_help{}; // those that did
        Soonest soonest{};
        std::optional<Refill> refill{};
        std::vector<const Target*> unsure{}; // may_be_the_request()
        bool may_be_back = false;            // one that failed in another way a wait cures
        std::vector<const Target*> pass{};
        const auto add = [&pass](const std::vector<Target>& targets) {
            for (const auto& target : targets) {
                pass.push_back(&target);
            }
        };
        add(targets_);
        add(stand_ins);

        std::vector<const Target*> skipped{};
        std::vector<const Target*> refusers{}; // of this conversation: asked if nobody else can be
        bool nobody_else = false;
        std::vector<const Target*> resting{}; // silent or down: asked once nobody else answered
        bool silence = false;                 // that is one of them
        bool last_resort = all_answer;        // they are asked now
        std::optional<Error> too_long{};      // for who stands in; who rests may have the room

        struct PassedOver {
            const Target* target;
            SystemTime until;
            std::optional<Error> why; // it rests; none: it is out of fuel
        };

        std::optional<PassedOver> passed_over{}; // the first not asked
        const auto tell_switch = [&](const Target& next, bool anew) {
            if (deps_.listener == nullptr) {
                return;
            }
            const auto* error = why ? &*why : nullptr;
            if (error == nullptr) {
                if (!passed_over || passed_over->target == &next) {
                    return;
                }
                error = passed_over->why ? &*passed_over->why : nullptr;
                if (error == nullptr || !is_down(*error)) {
                    deps_.listener->on_skip(*passed_over->target, passed_over->until, next, error);
                    return;
                }
            }
            if (!is_down(*error) || !is_told(*error, next) || anew) {
                deps_.listener->on_failover(*error, next);
            }
        };
        while (!pass.empty()) {
            for (const auto* target : pass) {
                const auto& name = target->provider->name();
                if (const auto until =
                        deps_.gauge.exhausted_until(name, target->model, deps_.clock.now())) {
                    keep_first(refill, *target, *until);
                    skipped.push_back(target);
                    if (!passed_over) {
                        passed_over.emplace(target, *until, std::nullopt);
                    }
                    continue;
                }
                if (!nobody_else && still_refuses(*target, request)) {
                    refusers.push_back(target);
                    continue;
                }
                auto rest = rest_of(*target); // nothing above it: it may be this call's to ask now
                if (rest && !last_resort && !rest->over) {
                    silence = silence || rest->silent();
                    resting.push_back(target);
                    if (!passed_over) {
                        passed_over.emplace(target, rest->until, std::move(rest->why));
                    }
                    continue;
                }
                const bool after_rest = rest && !last_resort;
                if (last && last->output_started) {
                    sink.on_restart(); // refused in mid-reply: the next one starts anew
                }
                const bool of_no_use = target != &targets_.front() && is_no_help(*target);
                // One that was down is no switch before it answers: it may be down still.
                const bool told_late = of_no_use || (rest && !rest->silent());
                if (!told_late) {
                    tell_switch(*target, false);
                }
                aim(request, *target, wanted);
                request.patience = rest && rest->silent() ? kPatienceAfterSilence : 1;
                const auto room =
                    target->max_output > 0 ? std::min(usual, target->max_output) : usual;
                request.max_tokens = room;
                if (target == &targets_.front() && request.reasoning > Reasoning::high &&
                    target->provider->says_over_high(target->model, target->stands_for)) {
                    const std::scoped_lock lock(gaps_->mutex);
                    request.max_tokens =
                        gaps_->short_only ? room : std::max(room, request.longest_reply);
                }

                bool out_of_fuel = false;
                const auto since = deps_.clock.now();
                for (std::size_t attempt = 0;; ++attempt) {
                    const auto seen = deps_.gauge.asked_again();
                    FirstOutput first(sink, [&] {
                        if (told_late) {
                            tell_switch(*target, of_no_use);
                        }
                        note_answer(*target);
                        if (deps_.listener != nullptr) {
                            deps_.listener->on_answer(*target);
                        }
                    });
                    auto result = co_await try_long(*target, request, room, first, new_key);
                    report(*target, request, result);
                    if (result) {
                        first.begin();
                        co_return std::move(*result);
                    }
                    Error error = std::move(result.error());
                    const auto now = deps_.clock.now();
                    const auto reset = error.kind == ErrorKind::cancelled
                                           ? std::nullopt
                                           : usage_limit_reset(error, now);
                    if (reset) {
                        // Recorded even when output already went out: the next turn must not
                        // call a model that is out of fuel.
                        deps_.gauge.mark_exhausted(name, target->model, *reset, names(error), seen);
                    }
                    if (after_rest && !is_down(error) && error.kind != ErrorKind::cancelled) {
                        end_rest(*target); // it is back, though this is no reply
                    }
                    const bool silent = error.silent.count() > 0;
                    if (silent) {
                        note_silence(*target, error); // in mid-reply too, for the call after this
                    }
                    if (refuses_content(error)) {
                        note_refusal(*target, request);
                    } else if (error.output_started || error.kind == ErrorKind::cancelled) {
                        co_return std::unexpected(std::move(error)); // never retry after output
                    }
                    if (reset) { // a wait, not a failure: no retries
                        keep_first(refill, *target, *reset);
                        out_of_fuel = true;
                        last = std::move(error);
                        break;
                    }
                    if (silent) {
                        if (!alone || request.patience > 1) {
                            last = std::move(error);
                            break;
                        }
                        request.patience = kPatienceAfterSilence;
                        if (deps_.listener != nullptr) {
                            deps_.listener->on_ask_again(error);
                        }
                        continue;
                    }
                    const auto told = retry_after(error.headers, now);
                    if (!is_retryable(error) || attempt == kBackoff.size() || after_rest ||
                        gateway_verdict(error) || told >= kQuickWait) {
                        last = std::move(error);
                        break;
                    }
                    const auto delay = backoff(kBackoff.at(attempt), told);
                    if (!co_await deps_.clock.sleep_for(delay)) {
                        co_return std::unexpected(cancelled());
                    }
                }
                if (!of_no_use) {
                    why = last;
                }
                if (out_of_fuel) {
                    skipped.push_back(target); // its quota may be back after the others' backoffs
                } else {
                    if (!can_fail_over(*last)) {
                        // A 400 fails anywhere; but a model that was down may have a larger window,
                        // and is asked before the caller shortens the conversation for good.
                        if (resting.empty() || silence || !is_context_overflow(*last)) {
                            co_return std::unexpected(std::move(*last));
                        }
                        too_long = last;
                        break;
                    }
                    if (is_down(*last) && !alone) {
                        note_down(*target, *last, since, rest && rest->over);
                        if (after_rest) { // once more, with its quick tries, if nobody answers
                            resting.push_back(target);
                            continue;
                        }
                    }
                    if (is_retryable(*last)) {
                        soonest.add(*last, deps_.clock.now());
                        if (may_be_the_request(*last)) {
                            unsure.push_back(target);
                        } else {
                            may_be_back = true;
                        }
                    }
                    if (fails_for_good(*last)) {
                        no_help.push_back(*last);
                        const std::scoped_lock lock(gaps_->mutex);
                        gaps_->no_help.insert(ref_of(*target));
                    } else {
                        failed = last;
                    }
                }
            }
            pass.clear();
            while (pass.empty() && !too_long && looked_up < deps_.fallbacks) {
                auto found = co_await deps_.fallback(looked_up++);
                if (found && found->provider != nullptr &&
                    found->provider->profile() == targets_.front().provider->profile()) {
                    pass.push_back(&stand_ins.emplace_back(std::move(*found)));
                }
            }
            if (!pass.empty()) {
                continue;
            }
            if (!resting.empty()) {
                last_resort = true;
                pass = std::exchange(resting, {});
                continue;
            }
            if (too_long) {
                co_return std::unexpected(std::move(*too_long));
            }
            if (!failed && !refill && no_help.empty() && !refusers.empty()) {
                nobody_else = true;
                pass = std::exchange(refusers, {});
                continue;
            }
            // The backoffs took time: a target skipped for fuel may have its quota back. Give
            // those one more try before giving up.
            if (failed) {
                for (const auto* target : std::exchange(skipped, {})) {
                    if (!deps_.gauge.exhausted_until(
                            target->provider->name(), target->model, deps_.clock.now())) {
                        pass.push_back(target);
                    }
                }
            }
        }

        // Park only when every target is out of fuel: a target that failed otherwise has had
        // its retries, and waiting for another's quota would retry it forever.
        if (failed) {
            if (!is_retryable(*failed)) {
                co_return std::unexpected(std::move(*failed));
            }
            auto error = std::move(soonest).take(refill ? std::optional{refill->at} : std::nullopt,
                                                 deps_.clock.now());
            error.no_help = std::move(no_help);
            if (!answers || may_be_back || refill) {
                co_return std::unexpected(std::move(error));
            }
            if (all_answer) {
                error.only_this = true;
                co_return std::unexpected(std::move(error));
            }
            all_answer = true;
            for (std::size_t i = 0; all_answer && i < unsure.size(); ++i) {
                all_answer = co_await answers(*unsure[i]);
            }
            if (!all_answer) {
                co_return std::unexpected(std::move(error));
            }
            continue;
        }
        if (!refill && !no_help.empty()) {
            auto first = std::move(no_help.front());
            first.no_help.assign(std::next(no_help.begin()), no_help.end());
            co_return std::unexpected(std::move(first));
        }
        if (!refill) {
            co_return std::unexpected(
                last ? std::move(*last)
                     : Error{.kind = ErrorKind::config, .message = "no target could be tried"});
        }
        if (deps_.gauge.asked_again() != asked_again) {
            continue; // the user wrote meanwhile: nobody waits on an answer from before that
        }
        const auto& [spent, back] = *refill;
        if (!request.wait_out_outages ||
            (request.longest_park && back - deps_.clock.now() > *request.longest_park)) {
            co_return std::unexpected(Error{.kind = ErrorKind::http,
                                            .status = 429,
                                            .message = "out of quota",
                                            .provider = spent->provider->name(),
                                            .model = spent->model,
                                            .back_at = back,
                                            .no_help = std::move(no_help)});
        }
        if (deps_.listener != nullptr) {
            const auto& asked = targets_.front();
            deps_.listener->on_park(
                {.until = back,
                 .model = ref_of(asked),
                 .stand_in = spent == &asked ? std::string{} : ref_of(*spent),
                 .accounts = deps_.gauge.accounts_of(spent->provider->name(), spent->model),
                 .no_help = std::move(no_help)});
        }
        if (!co_await deps_.gauge.wait_until(deps_.clock, back, asked_again)) {
            co_return std::unexpected(cancelled());
        }
    }
}

} // namespace lol::provider
