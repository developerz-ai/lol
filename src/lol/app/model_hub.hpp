#pragma once

#include "lol/agent/ports.hpp"
#include "lol/app/outages.hpp"
#include "lol/config/config.hpp"
#include "lol/config/keys.hpp"
#include "lol/config/refs.hpp"
#include "lol/provider/catalog.hpp"
#include "lol/provider/fuel.hpp"
#include "lol/provider/provider.hpp"
#include "lol/provider/router.hpp"
#include "lol/provider/seams.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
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

// The prompt size from which every token of a request to this model costs at least half as much
// again (Claude Haiku 5.5: five times, from 100k; GPT: twice, from 272k), as its price list says;
// 0 = none worth compacting for, or the key pays a flat plan.
[[nodiscard]] std::int64_t dear_from(const provider::ModelInfo& model);

// "glm 5.1, then openrouter/z-ai/glm-5.1 then kimi" → the names in order (decision 016): the
// first is the model, the rest stand in for it. Text without "then" is one name. Views into
// `text`.
[[nodiscard]] std::vector<std::string_view> split_chain(std::string_view text);

struct HubDeps {
    provider::Transport& transport;
    provider::KvCache& cache;
    provider::Clock& clock;
    provider::FuelGauge& gauge;
    provider::Catalog& catalog;
    // Where key commands run, one at a time: one that hangs holds no stream up
    // there, and all that hang one thread. Joined before the hub goes. Empty: on the call's thread.
    boost::asio::any_io_executor blocking{};
    provider::RouterListener* listener = nullptr;
    // --max-cost: a request to a model without a known price is refused before it is sent,
    // whoever picked the model (a command, /model, set_models), since the cap could not count it.
    bool priced_only = false;
    agent::Observer* observer = nullptr; // told when a provider is down and when it is back
    std::function<void()> on_new_key{};  // the resolver holds a value the scrubber must learn
    // The list used for this provider is too old, or what is left on its account (a credit, a
    // gateway's pool) was last read a while ago: the owner calls refresh() when it suits, and no
    // call waits for either.
    std::function<void(const std::string& provider)> on_stale{};
    std::vector<config::Fallback> fallbacks{}; // the config's [fallback] table
    // Uniform in [0, 1): spreads the retry waits of a hive that failed together. Empty: a fresh
    // random number each time; tests pass a constant.
    std::function<double()> roll{};
    // How long a call waits for a list it has no price from yet. Tests of what comes after pass
    // less.
    std::chrono::milliseconds list_wait{std::chrono::seconds{5}};
    // How long it waits for a key command, from its start, while a fallback can answer.
    std::chrono::milliseconds key_wait{std::chrono::seconds{5}};
};

// Every configured provider, connected on first use: key resolved, dialect probed (cached in
// lol.db), one provider::Provider per (provider, dialect) and one Router per model ref. It is
// the agent's Model: a request goes to the router of its `model` ref, so judge, compaction,
// workers and main share one seam and each still runs on its own model.
class ModelHub final : public agent::Model {
public:
    ModelHub(std::vector<config::Provider> providers, config::KeyResolver& keys, HubDeps deps);

    // `/effort`: how much main and the workers think from the next request on, in place of the
    // tier's default; nullopt: the default again. Any thread.
    void set_effort(std::optional<provider::Reasoning> level);
    [[nodiscard]] std::optional<provider::Reasoning> effort() const;
    // What lol itself gives `agent` on this model.
    [[nodiscard]] provider::Reasoning default_effort(std::string_view agent,
                                                     const ModelRef& ref) const;
    // What `agent` thinks with on this model when nobody chose for the request. Who judges (judge,
    // plan, review) never thinks less than its default: a cheap verdict costs a round. Nor over
    // `high`: those levels are for the work.
    [[nodiscard]] provider::Reasoning effort_of(std::string_view agent, const ModelRef& ref) const;
    // As its provider or the public catalog says; a level is sent only to one that does.
    [[nodiscard]] std::optional<bool> thinks(const ModelRef& ref) const;
    // The levels it takes, `off` aside; empty: nobody says.
    [[nodiscard]] std::vector<provider::Reasoning> efforts(const ModelRef& ref) const;

    // The configured providers now; reconfigure() replaces them. Any thread.
    [[nodiscard]] std::shared_ptr<const std::vector<config::Provider>> providers() const;

    // The config read again (08 § When a change takes effect): from here on a request goes to
    // these providers and fallbacks. A provider whose entry changed or went connects again; one in
    // use keeps its stream (its old connection lives as long as the hub). The [fallback] rows
    // replace every chain, also one /model set.
    void reconfigure(std::vector<config::Provider> providers,
                     std::vector<config::Fallback> fallbacks);

    // The endpoint of a configured provider, connected (key + dialect for `model`).
    [[nodiscard]] boost::asio::awaitable<std::expected<provider::Endpoint, provider::Error>>
    endpoint(std::string_view provider_name, std::string_view model);

    // The provider's models, from the catalog's cache after the first time. `alone`: as for
    // fetch_key(), here and below.
    [[nodiscard]] boost::asio::awaitable<
        std::expected<std::vector<provider::ModelInfo>, provider::Error>>
    models(std::string_view provider_name, bool alone = true);
    // The same, for a caller that goes on without after HubDeps::list_wait: a list that is late
    // comes in the background (on_stale), and answers the next one who asks.
    [[nodiscard]] boost::asio::awaitable<
        std::expected<std::vector<provider::ModelInfo>, provider::Error>>
    models_in_time(std::string provider_name);

    // As provider::Catalog::models, with how old the list is.
    [[nodiscard]] boost::asio::awaitable<std::expected<provider::CatalogResult, provider::Error>>
    listing(std::string_view provider_name, bool alone = true);
    // Asks the provider again when its list is too old, and what is left on its account when that
    // was read minutes ago.
    [[nodiscard]] boost::asio::awaitable<std::expected<void, provider::Error>>
    refresh(std::string_view provider_name);
    // For a screen about to show it: what is left on the account of a listed provider that tells
    // it, asked now unless it was in the last minutes, whatever came of it then. True when it is
    // known. Given up on, it is left to refresh().
    [[nodiscard]] boost::asio::awaitable<bool> account(std::string provider_name);
    // It tells that, and was last asked minutes ago, or has not answered yet.
    [[nodiscard]] bool account_due(std::string_view provider_name) const;

    // A provider that is down, or cuts a reply off, does not end the call: it waits and asks again
    // (docs/idea/15-contracts.md § 2). Only what waiting can't cure comes back as an error, a
    // request that its provider breaks on each time among it (Error::only_this).
    boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
    stream(const provider::Request& request, provider::EventSink& sink) override;

    // The provider of a resumed run has worked before, so a call to it waits from the first one
    // on. Not any other: a new model or a later goal may name a host that never answered.
    void wait_from_start(std::string provider) {
        const std::scoped_lock lock(mutex_);
        resumed_providers_.insert(std::move(provider));
    }

    // The resumed run ended or gave way to another goal: its providers must answer again first.
    void stop_waiting_from_start() {
        const std::scoped_lock lock(mutex_);
        resumed_providers_.clear();
    }

    // A run starts: that a model out of quota is passed over is told once more.
    void begin_run() { relay_.begin_run(); }

    // `then` stands in for `ref`, in order, when its provider is down or refuses it; empty
    // clears. Refused when a ref is no full ref of a configured provider, or crosses profiles.
    [[nodiscard]] std::expected<void, provider::Error> set_fallbacks(std::string_view ref,
                                                                     std::vector<std::string> then);
    // `ref`, then its fallbacks.
    [[nodiscard]] std::vector<std::string> chain(std::string_view ref) const;

    // A line for each row of HubDeps::fallbacks that cannot be used. Whoever makes the hub says
    // them: nobody hears its observer yet. Of a later config the observer hears.
    [[nodiscard]] const std::vector<std::string>& left_out() const { return left_out_; }

    // From the catalog, which is read once per provider when it is not loaded yet, for at most a
    // few seconds: an endpoint that lists nothing must not hold a turn.
    boost::asio::awaitable<agent::ModelLimits> limits(std::string model) override;
    // The same without asking anyone.
    [[nodiscard]] agent::ModelLimits known_limits(std::string_view model) const;

private:
    using Done = boost::asio::experimental::concurrent_channel<void(boost::system::error_code)>;

    boost::asio::awaitable<std::expected<std::vector<provider::ModelInfo>, provider::Error>>
    models_within(std::chrono::milliseconds limit, std::string provider_name, bool alone);

    // The one question whether a provider that is waited for answers at all (docs/idea/15 § 2). All
    // calls that wait for it share it, under mutex_: gone with the last of them, or once the
    // provider has answered one.
    struct Question {
        std::string model{};
        std::optional<provider::SystemTime> asked{};
        bool answered = false; // else it is under way, or came to nothing: the provider is down
                               // as far as anyone knows, for kQuestionHolds
    };

    // What a call that waits holds from try to try.
    struct Waits {
        provider::SystemTime since{}; // the round before this one began
        std::size_t broken = 0; // the rounds in a row before this one that all broke on the request
        // The provider answers others: the request is asked on till then, without a question.
        std::optional<provider::SystemTime> until{};
        bool broke = false; // this round ended as Answers says: all broke on the request
        std::map<std::string, std::shared_ptr<Question>, std::less<>> questions{}; // provider →
    };

    // The question that is open for `provider_name`, or a new one; `waits` holds it from now on.
    std::shared_ptr<Question> question(const std::string& provider_name, Waits& waits);
    // provider::Answers for a round of a call that `waits`: no in the first ones, then asks through
    // `router`, unless another call has lately. Stopped meanwhile, it has not asked.
    boost::asio::awaitable<bool> answers(const provider::Target& target,
                                         const provider::Request& request,
                                         const provider::Router& router,
                                         provider::NewKey new_key,
                                         Waits& waits);
    // A model that fails_for_good(), and what to do about it: `spare/glm-5.4: key refused (401),
    // fix: lol connect https://spare.example/v1`.
    [[nodiscard]] std::string no_help(const provider::Error& error) const;
    // `provider_name` has answered a call: whoever still waits for it does so anew.
    void note_answer(std::string_view provider_name);
    // One try, with the router's quick retries.
    boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
    ask(const ModelRef& ref,
        const provider::Request& request,
        provider::EventSink& sink,
        Waits& waits);
    // Request::longest_reply for a request to `ref` that is ready but for that.
    [[nodiscard]] std::int64_t longest_reply(const ModelRef& ref,
                                             const provider::Request& request) const;
    // Is an error of it an outage? A provider nothing is known of may as well be a wrong URL.
    [[nodiscard]] bool known_to_work(const ModelRef& ref) const;
    // Loads the list that has the model's price and limits. Once per provider, whatever the answer;
    // who asks while it loads waits for it too.
    boost::asio::awaitable<void> list_once(const ModelRef& ref);
    // What a call needs to know of `ref` first, asked of its provider when nobody has: its price
    // and limits, for a few seconds at most. Under --max-cost, whether the price is known now;
    // that its list cannot be read is then an error, and with nobody else to ask (`alone`) it is
    // waited for. True without a cap.
    boost::asio::awaitable<std::expected<bool, provider::Error>> look_up(const ModelRef& ref,
                                                                         bool alone);
    // What is left on the provider's account into the fuel gauge (provider::read_account); a
    // failure is logged, never fatal. Who asks while it is read waits for that answer. When a
    // reload changes the entry meanwhile, that answer is dropped and the new key's account read.
    boost::asio::awaitable<void> read_account(std::string provider_name);
    boost::asio::awaitable<std::expected<std::optional<provider::FuelReading>, provider::Error>>
    ask_account(std::string_view provider_name);
    // It was asked in the last minutes, and answered or failed.
    [[nodiscard]] bool account_read(std::string_view provider_name) const;

    // The providers, the chains over them and their generation, published as one: a request
    // reads one snapshot, never providers of one config and chains of another.
    struct HubConfig {
        std::vector<config::Provider> providers;
        std::map<std::string, std::vector<std::string>, std::less<>> fallbacks; // ref → then
        std::uint64_t generation = 0; // reconfigure() calls

        // What stands in for `ref`; for "…/glm-5.4:nitro", which has no list of its own, what
        // stands in for the model.
        [[nodiscard]] std::span<const std::string> then(std::string_view ref) const;
    };

    // The [fallback] rows that fit `providers`; one that does not adds a line to `left_out`.
    [[nodiscard]] static std::map<std::string, std::vector<std::string>, std::less<>>
    checked_fallbacks(const std::vector<config::Provider>& providers,
                      std::vector<config::Fallback> rows,
                      std::vector<std::string>& left_out);
    [[nodiscard]] std::shared_ptr<const HubConfig> snapshot() const;
    [[nodiscard]] std::optional<config::Provider> find(std::string_view name) const;
    // As endpoint(), for the entry of one snapshot: a key resolved for it is kept only while that
    // snapshot is the one in use.
    [[nodiscard]] boost::asio::awaitable<std::expected<provider::Endpoint, provider::Error>>
    connect(const HubConfig& snap,
            const config::Provider& entry,
            std::string_view model,
            bool alone);

    // A router and the providers its targets point at, kept alive by whoever streams through it:
    // one reconfigure() dropped goes with its last stream.
    struct Route {
        std::vector<std::shared_ptr<provider::Provider>> providers; // declared first: outlive it
        std::unique_ptr<provider::Router> router;
        std::uint64_t generation = 0; // of the config it was made from; under mutex_
    };

    // One of a chain, ready to be asked.
    struct Member {
        provider::Endpoint endpoint;
        std::string model{};
        bool reasons = false;
        std::optional<provider::ThinkingForm> thinking_form{};
        std::string stands_for{};
        std::vector<provider::Reasoning> efforts{};
        std::int64_t max_output = 0;
    };

    // `ref` looked up, then connected as `snap` has it; the error names it.
    boost::asio::awaitable<std::expected<Member, provider::Error>>
    member(std::shared_ptr<const HubConfig> snap, ModelRef ref, bool alone);
    // As a target of `route`, which keeps its provider alive; under mutex_.
    provider::Target target_locked(Route& route, Member member);
    // The fallback `name` of `route`, looked up when a call needs it (provider::RouterDeps); none
    // when it cannot be used now, or a reload retired the route: ask() then takes the new chain.
    boost::asio::awaitable<std::optional<provider::Target>>
    stand_in(Route& route, std::string name, bool alone);

    // A request's snapshot, taken once: `ref`'s chain as of one config generation, and the route
    // over it, from the first member that can be connected on. `missed` gets why `ref` itself
    // could not be; set by the caller, it is not tried again. A reconfigure meanwhile makes it
    // take both again.
    boost::asio::awaitable<std::expected<std::shared_ptr<Route>, provider::Error>>
    router(const ModelRef& ref, std::optional<provider::Error>& missed);
    // Still of the config in use: never retired by reconfigure().
    [[nodiscard]] bool current(const Route& route) const;
    // Each is out of quota, so nobody of them can answer now. True of none.
    [[nodiscard]] bool all_spent(std::span<const std::string> refs) const;
    // provider::NewKey for a try of `asked`: whether the provider of `target` has another key than
    // `refused` now. One new key a try for each entry (`renewed`), and only while `route` is
    // current and the target still in the chain.
    boost::asio::awaitable<bool> renew_key(const ModelRef& asked,
                                           const provider::Target& target,
                                           const std::string& refused,
                                           const Route& route,
                                           std::vector<config::Provider>& renewed);

    // A key command under way, for all who wait for it.
    struct KeyRun {
        explicit KeyRun(const boost::asio::any_io_executor& executor) : over(executor) {}

        Done over; // closed when it is
        std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
        std::optional<config::Error> error{}; // why no key came; under mutex_
    };

    // The key the command of `entry` has given, another than `refused` (empty: a first one), once
    // on_new_key has told of it and it is in resolved_keys_ and every connection. It runs once for
    // all who ask. One that gives none, or takes longer than HubDeps::key_wait, is left alone for a
    // minute, and what it prints late is used from then on; for a call with nobody else to ask
    // (`alone`) it runs again, and is waited for until it ends.
    boost::asio::awaitable<std::expected<std::string, config::Error>>
    fetch_key(config::Provider entry, std::string refused, bool alone);
    // What `send` gives over `ep`, a connection of `entry`: refused with a 401, it is sent once
    // more with the key fetch_key() has then.
    template <class Send>
    std::invoke_result_t<Send&, const provider::Endpoint&>
    renewing(const config::Provider& entry, provider::Endpoint& ep, bool alone, Send send);
    // Runs it, then closes KeyRun::over.
    void run_key_command(const config::Provider& entry, const std::string& refused, KeyRun& run);
    // A context-overflow error states the real window: remembered for the model, unless a reload
    // retired `route` meanwhile: then the answer was to the old key or URL.
    void learn(const ModelRef& ref, const provider::Error& error, const Route& route);
    // A reply came: a window learned for its model is forgotten once the prompt was longer.
    void note_prompt(const provider::Message& reply, const Route& route);
    // One provider::Provider per (provider, dialect), under mutex_, each with the key of
    // resolved_keys_.
    std::shared_ptr<provider::Provider> live(provider::Endpoint endpoint);

    // Between the routers and HubDeps::listener: every switch is also told on the screen.
    class Relay final : public provider::RouterListener {
    public:
        Relay(const HubDeps& deps, ModelHub& hub)
            : hub_(hub)
            , next_(deps.listener)
            , observer_(deps.observer)
            , clock_(deps.clock)
            , gauge_(deps.gauge) {}

        void on_usage(const provider::UsageRecord& record) override;
        void on_park(const provider::Park& park) override;
        void on_failover(const provider::Error& error, const provider::Target& next) override;
        // Told once a run, until the model that is passed over should be back.
        void on_skip(const provider::Target& spent,
                     provider::SystemTime until,
                     const provider::Target& next,
                     const provider::Error* silent) override;
        void on_ask_again(const provider::Error& error) override;
        // `next` stands in for a model that cannot even be connected, which every call finds out
        // anew. Told once, until reached(): as the router tells of one that is down.
        void on_unreached(const provider::Error& error, const provider::Target& next);
        void reached(const ModelRef& ref);
        // It is up as its reply begins: the reply may go on for minutes.
        void on_answer(const provider::Target& target) override;
        void begin_run();

    private:
        // It is told that `next` stands in for `spent`, which is not asked until `until`: true when
        // it was before.
        bool
        knows(const std::string& spent, const provider::Target& next, provider::SystemTime until);
        void tell(const provider::Error& error, const provider::Target& next);
        // A Router::rest_after(): the error that says until when.
        [[nodiscard]] provider::Error left_alone(provider::Error silent,
                                                 provider::SystemTime until) const;

        ModelHub& hub_;
        provider::RouterListener* next_;
        agent::Observer* observer_;
        const provider::Clock& clock_;
        const provider::FuelGauge& gauge_;
        std::mutex mutex_;
        std::map<std::pair<std::string, std::string>, provider::SystemTime> told_; // {spent, next}
        std::map<std::string, std::set<std::string>, std::less<>> unreached_; // ref → next, as told
    };

    std::shared_ptr<const HubConfig> config_; // under mutex_; replaced whole, never changed
    std::vector<std::string> left_out_;       // left_out(), never changed after the constructor
    config::KeyResolver& keys_;
    HubDeps deps_;
    mutable std::mutex mutex_;
    std::optional<provider::Reasoning> effort_;                            // under mutex_
    std::map<std::string, std::string, std::less<>> resolved_keys_;        // provider →
    std::map<std::string, std::shared_ptr<KeyRun>, std::less<>> key_runs_; // provider →
    // Providers whose key command gave none in time, and when that was.
    std::map<std::string, provider::SystemTime, std::less<>> no_new_key_;
    std::map<std::string, std::shared_ptr<provider::Provider>, std::less<>> live_; // name|dialect
    // "a/x|b/y" (a chain, from its first live member on) →
    std::map<std::string, std::shared_ptr<Route>, std::less<>> routers_;
    // Providers asked for their list by a call, and when that was last.
    std::map<std::string, provider::SystemTime, std::less<>> listed_;
    std::map<std::string, std::shared_ptr<Done>, std::less<>> listing_; // closed when it is there

    struct Account {
        provider::SystemTime asked{};    // last, and it answered or failed
        std::shared_ptr<Done> reading{}; // while it is asked; closed when that ends

        [[nodiscard]] bool due(provider::SystemTime now) const {
            return now - asked >= std::chrono::minutes{5};
        }
    };

    std::map<std::string, Account, std::less<>> accounts_; // providers that say what is left

    struct Learned {
        provider::LearnedWindow window{};
        bool of_key = false; // what the key may send in a minute: no window, and for this run
    };

    std::map<std::string, Learned, std::less<>> learned_; // by ref, listed or not
    Outages outages_;
    std::map<std::string, std::weak_ptr<Question>, std::less<>> questions_; // provider →
    Relay relay_;
    std::set<std::string, std::less<>> resumed_providers_; // under mutex_
};

// Reasoning is asked of every model the catalog says can reason, each target of a chain decided
// on its own (provider::Target::reasons) (plan 2026/12/18/101 § Decisions).
// False turns it off everywhere: the one switch if the eval A/B says it does not pay.
inline constexpr bool kReasonByDefault = true;

// Under both prices (USD per million tokens, the catalog's Pricing) a model is cheap (02 §
// Reasoning): good value at more thinking, which is billed as output. Frontier models cost more; an
// unknown price is taken as smart.
inline constexpr double kCheapInputUsdPerMtok = 1.0;
inline constexpr double kCheapOutputUsdPerMtok = 5.0;

enum class Tier : std::uint8_t { smart, cheap };

[[nodiscard]] Tier tier_of(const std::optional<provider::Pricing>& pricing);

// The effort an agent asks for by default: a smart model thinks little (low; medium where a
// judgment is the work: judge, plan, review), a cheap one a level more (medium; high for those).
// Agents are named by role: "plan", "review:src/net", "worker:2".
[[nodiscard]] provider::Reasoning effort_for(std::string_view agent, Tier tier);

// "▶ failover: zai/glm-5.1 → openrouter/z-ai/glm-5.1 (503)": the line a switch shows.
[[nodiscard]] std::string failover_line(const provider::Error& error, const provider::Target& next);

// "anthropic/claude-x: …" style config error for a provider name that is not configured.
[[nodiscard]] provider::Error unknown_provider(std::string_view name);

} // namespace lol::app
