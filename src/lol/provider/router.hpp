#pragma once

// One model ref and its fallbacks (e.g. [zai/glm-5.4, openrouter/z-ai/glm-5.4], decision 016)
// behind one call. Contracts § 2 Retry: 408, 429, every 5xx but 501 and 505, and connect errors →
// backoff 1 s, 2 s, 4 s, 8 s (a longer retry-after wins; up to 20 % spread), only before the
// first byte of output; a gateway's own refusal (`error.router`) is tried once, as each try walks
// all its accounts, and the outage wait takes it from there, as it does a retry-after of a minute
// or more; one that sent only keep-alives (Error::silent) is not asked twice while another may
// answer, nor for a while after that; then the next model in the list (also after 401, 403, 404 and
// 402, and after refused content, in mid-reply too), and one that was down rests, so the next calls
// go to that one at once; then the error. One that fails_for_good() ends nothing while another may
// be back. Never across profiles: a work key never spends a personal account.
// Out of fuel everywhere → park until the earliest reset, then start over (docs/idea/02 § Fuel).
// Every target broke on the request with a 5xx, and each answers another one → the request's fault
// (Error::only_this), for a caller that asks (Answers).

#include "lol/provider/catalog.hpp"
#include "lol/provider/error.hpp"
#include "lol/provider/estimate.hpp"
#include "lol/provider/events.hpp"
#include "lol/provider/fuel.hpp"
#include "lol/provider/provider.hpp"
#include "lol/provider/request.hpp"
#include "lol/provider/seams.hpp"

#include <boost/asio/awaitable.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace lol::provider {

struct Target {
    Provider* provider = nullptr;
    std::string model{};
    // Takes a reasoning request. False: the request's reasoning is dropped for this target, so a
    // fallback that cannot reason gets no parameter it would refuse with a 400.
    bool reasons = true;
    // How the model list says it takes thinking (Request::thinking_form); unset = not said.
    std::optional<ThinkingForm> thinking_form{};
    std::string stands_for{}; // Request::stands_for, from the model list
    // The levels its list says it takes (ModelInfo::efforts): a request for a higher one asks for
    // the highest of them.
    std::vector<Reasoning> efforts{};
    std::int64_t max_output = 0; // the most it writes in a reply (ModelInfo::max_output); 0: unsaid
};

struct UsageRecord {
    std::string agent{}; // Request::agent: "main", a subagent's name, "judge"; empty = unnamed
    std::string profile{};
    std::string provider{};
    std::string model{};
    Usage usage{};
    std::optional<double> cost_usd{}; // no known price → nullopt, never 0
    // What --max-cost counts: the cost, or the most it can be when it is estimated or a price went
    // up since the run began.
    std::optional<double> ceiling_usd{};
    // `cost_usd` is lol's estimate, shown as one (`~$0.12`). The reply was cut off, stopped with
    // Esc or came without usage, so `usage` is counted from its bytes; or it used the cache and
    // the list has no price for that.
    bool estimated = false;
};

// What the router tells the agent/UI besides the stream itself.
class RouterListener {
public:
    RouterListener() = default;
    RouterListener(const RouterListener&) = delete;
    RouterListener& operator=(const RouterListener&) = delete;
    RouterListener(RouterListener&&) = delete;
    RouterListener& operator=(RouterListener&&) = delete;
    virtual ~RouterListener() = default;

    virtual void on_usage(const UsageRecord& record) = 0;
    // Every target is out of fuel: this call waits ("⏸ resumes 14:05").
    virtual void on_park(const Park& park) = 0;
    // A target failed and the next one takes over.
    virtual void on_failover(const Error& error, const Target& next) = 0;

    // `spent` was not asked: it is known to be out of fuel until `until`, or, with `silent`, was
    // silent for so long that it is left alone until then. So `next` is, in its place. Every call
    // that does so says it; to tell the user once is the listener's. Not said of a model that rests
    // as it was down: on_failover was, once an outage for each `next`.
    virtual void on_skip(const Target& /*spent*/,
                         SystemTime /*until*/,
                         const Target& /*next*/,
                         const Error* /*silent*/) {}

    // `target` answers: before the first output of its reply reaches the sink, or at the end of one
    // without any. Once a try. Not said of an error inside a stream, nor of answers_at_all().
    virtual void on_answer(const Target& /*target*/) {}

    // Its server sent only keep-alives (Error::silent), nobody else can be asked, and it is asked
    // once more: that may take as long again, and longer.
    virtual void on_ask_again(const Error& /*error*/) {}
};

struct RouterDeps {
    Clock& clock;
    FuelGauge& gauge;
    const Catalog* catalog = nullptr; // prices for cost; nullptr = cost unknown
    RouterListener* listener = nullptr;
    // Uniform in [0, 1): spreads each backoff wait up to 20 % longer, so the agents of a hive that
    // failed together do not retry in step. Empty: no spread (tests).
    std::function<double()> roll{};
    // How many stand in for create()'s targets, and how to look up the nth of them (from 0). Each
    // is looked up only by a call that has nobody else to ask, at most once a call: one that does
    // not answer holds up nothing another can do. nullopt: not usable now. What it returns lives as
    // long as the router. Same profile as the targets.
    std::size_t fallbacks = 0;
    std::function<boost::asio::awaitable<std::optional<Target>>(std::size_t nth)> fallback{};
};

// A 401 to `refused`, which was sent `key`: whether its provider has another one now, so that the
// same try goes out again with that.
using NewKey =
    std::function<boost::asio::awaitable<bool>(const Target& refused, const std::string& key)>;

// Whether `failed`, which may_be_the_request() is said of, answers other requests now. Asked of
// each target in turn, once a call, and only when all of them failed so: one that is down, or out
// of fuel, may be back.
using Answers = std::function<boost::asio::awaitable<bool>(const Target& failed)>;

// Cost of one call: what the server says it charged (Usage::cost_usd), else from per-million
// prices; nullopt when the call used a token class (cache read or write) whose price is unknown.
// Never of several calls summed: the size of the one prompt decides whether the list's long-prompt
// prices apply (Pricing::at).
[[nodiscard]] std::optional<double> cost_of(const Usage& usage, const Pricing& list);

// The same, with a cache price the list leaves out taken at its upper bound: a cached token read
// for the full input price, a written one for 1.25 times it (Anthropic's five-minute cache); an
// hour-long write is twice the input price either way. For a spending cap, never for display.
[[nodiscard]] double cost_ceiling(const Usage& usage, const Pricing& list);

class Router {
public:
    static constexpr std::array<std::chrono::milliseconds, 4> kBackoff{std::chrono::seconds{1},
                                                                       std::chrono::seconds{2},
                                                                       std::chrono::seconds{4},
                                                                       std::chrono::seconds{8}};

    // For how long a target that failed with such an error (Error::silent) is not asked while
    // another answers. Four times as long as it was listened to: so one that stays silent costs a
    // run a fifth of its time at most.
    [[nodiscard]] static std::chrono::milliseconds rest_after(const Error& silent) {
        constexpr int kTimes = 4;
        return silent.silent * kTimes;
    }

    // Fails on an empty list, a null provider, or targets from more than one profile.
    [[nodiscard]] static std::expected<Router, Error> create(std::vector<Target> targets,
                                                             RouterDeps deps);

    [[nodiscard]] const std::vector<Target>& targets() const { return targets_; }

    // `request.model` is replaced by each target's model in turn, and its reasoning is sent only
    // to a target that reasons. An agent that once waited past kLongGap between calls gets hour
    // long cache marks from then on (Request::cache_hour). `new_key` (empty: never) is asked before
    // a refused key counts as a failure. `answers` (empty: never): when every target says yes, each
    // is asked for `request` once more, and what fails so again is Error::only_this.
    // Request::keep_warm is one try of the model that answered this agent last, and no error but an
    // Esc: what cannot be kept (another host or model, marks of an hour, a refusal) is an empty
    // reply, and nobody hears of it. What it took is reported as any other call's.
    [[nodiscard]] boost::asio::awaitable<std::expected<Message, Error>>
    stream(Request request, EventSink& sink, NewKey new_key = {}, Answers answers = {});

    // One tiny request to `target` in the name of the agent of `like`, billed as any other: whether
    // a reply came. A refused key is renewed as in stream(), and is no reply.
    [[nodiscard]] boost::asio::awaitable<bool>
    answers_at_all(const Target& target, const Request& like, NewKey new_key) const;

    // How many agents' call gaps the router keeps: those that called within kForgetAfter.
    [[nodiscard]] std::size_t remembered_agents() const;

    // It failed for good (fails_for_good) when it was asked last. A switch to such a stand-in is
    // told once it answers, not at every round of a wait.
    [[nodiscard]] bool is_no_help(const Target& target) const;

private:
    Router(std::vector<Target> targets, RouterDeps deps)
        : targets_(std::move(targets)), deps_(std::move(deps)) {}

    // The wait before the next try: the ladder's step or a longer retry-after, spread by roll.
    [[nodiscard]] std::chrono::milliseconds
    backoff(std::chrono::milliseconds step, std::optional<std::chrono::milliseconds> told) const;
    // One try, and the same once more with the key that `new_key` has for one that was refused.
    [[nodiscard]] static boost::asio::awaitable<std::expected<Message, Error>>
    try_once(const Target& target, const Request& request, EventSink& sink, const NewKey& new_key);
    // The same for the first target, which may write a longer reply: refused for that, it is asked
    // for `usual` tokens at once, and from then on.
    [[nodiscard]] boost::asio::awaitable<std::expected<Message, Error>>
    try_long(const Target& target,
             Request& request,
             std::int64_t usual,
             EventSink& sink,
             const NewKey& new_key) const;
    // What a try cost, a failed one too: as the server says, or estimated from its bytes, which
    // then stand in the reply's usage as far as the server said nothing.
    void report(const Target& target,
                const Request& request,
                std::expected<Message, Error>& result) const;
    // `request` says whose call it was and whether it asked for the hour-long cache.
    void report_usage(const Target& target, const Request& request, const Usage& usage) const;
    void report_estimate(const Target& target, const Request& request, Estimate estimate) const;

    // `request` as `target` takes it; `wanted`: the reasoning it was made with.
    static void aim(Request& request, const Target& target, Reasoning wanted);
    [[nodiscard]] boost::asio::awaitable<std::expected<Message, Error>> keep_warm(Request request);
    // Only what the first target still has cached for this agent, for five minutes, can be kept.
    [[nodiscard]] bool can_warm(const Request& request) const;

    // The calls of one turn, without the gap bookkeeping.
    [[nodiscard]] boost::asio::awaitable<std::expected<Message, Error>>
    stream_targets(Request request, EventSink& sink, NewKey new_key, Answers answers);
    // Whether this agent (session secret + name) ever waited past kLongGap between two calls.
    [[nodiscard]] bool waits_long(std::string_view agent);
    // `reply`: what came of the call made at `started`, nullptr for an error.
    void call_ended(std::string_view agent, SystemTime started, const Message* reply);

    // It is left alone for now: its last reply was only keep-alives, or it was down.
    struct Rest {
        SystemTime until{};
        Error why{};
        // The rest is over and this call asks: it holds `over` for as long as it does, however it
        // ends, and the others see that in `asking`.
        std::shared_ptr<const bool> over{};
        std::weak_ptr<const bool> asking{};
        std::size_t asked = 0; // of one that is down: how often after a rest, in vain
        // Who stands in for one that is down, as far as the listener knows.
        std::set<std::string, std::less<>> told{};

        [[nodiscard]] bool silent() const { return why.silent.count() > 0; }
    };

    // After the rest of one that was down one call asks it (Rest::over), and until it is done the
    // others leave it alone.
    [[nodiscard]] std::optional<Rest> rest_of(const Target& target);
    void note_silence(const Target& target, const Error& error);
    // `since`: when this call began to ask it; `after_rest`: it did so as the rest was over.
    void note_down(const Target& target, const Error& error, SystemTime since, bool after_rest);
    void note_answer(const Target& target);
    void end_rest(const Target& target);
    // The listener has heard in this outage that `next` stands in for who failed so; if not, it is
    // about to.
    [[nodiscard]] bool is_told(const Error& down, const Target& next);
    // The pause of an outage wait before try `n` (from 0), or what the server says, if longer.
    [[nodiscard]] std::chrono::milliseconds
    down_rest(std::size_t n, std::optional<std::chrono::milliseconds> told = {}) const;
    // This conversation still holds what `target` refused: it would refuse again, and bill for it.
    [[nodiscard]] bool still_refuses(const Target& target, const Request& request) const;
    void note_refusal(const Target& target, const Request& request);
    // The part of an estimated prompt that was likely read from the cache: as much as this agent's
    // last request to the same model had, when that one used the cache.
    [[nodiscard]] std::int64_t likely_cached(const Target& target, const Request& request) const;

    // Past it, a five-minute cache mark has expired: the agent's marks last an hour from then. Not
    // sooner, or the change of mark itself writes again what was still cached. Counted as the
    // vendor does, from the start of one request to the start of the next.
    static constexpr std::chrono::minutes kLongGap{5};
    // Past it, an hour-long mark has expired too: what the router knew of the agent is moot.
    static constexpr std::chrono::hours kForgetAfter{1};

    // Who refused the content of a conversation, and the message that was its newest then.
    struct Refusal {
        std::string provider{};
        std::string model{};
        std::weak_ptr<const Message> newest{};
    };

    struct Gaps {
        struct Agent {
            SystemTime started{};    // its last call
            bool long_waits = false; // it once waited past kLongGap
            std::string provider{};  // who answered it last, with which model
            std::string model{};
            std::int64_t cached = 0; // the prompt of that reply, when it used the cache
            std::vector<Refusal> refusals{};
        };

        std::mutex mutex;
        std::map<std::string, Agent, std::less<>> by_agent; // per session and agent (agent_key)
        std::set<std::string, std::less<>> no_help;       // who fails_for_good(), by provider/model
        std::map<std::string, Rest, std::less<>> resting; // the same, of who was silent or down
        std::map<std::string, SystemTime, std::less<>> answered; // and when each did last
        bool short_only = false; // the first target refused Request::longest_reply, not max_tokens
    };

    std::vector<Target> targets_{};
    RouterDeps deps_;
    std::shared_ptr<Gaps> gaps_ = std::make_shared<Gaps>();
};

} // namespace lol::provider
