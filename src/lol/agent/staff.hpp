#pragma once

#include "lol/agent/staffing.hpp"
#include "lol/agent/toolset.hpp"
#include "lol/agent/user_words.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Roles → models (docs/idea/04 § /model, contracts § 5).
namespace lol::agent {

// A role's models, as the user's words give them (docs/idea/04 § Dynamic): commas or "and" mix
// them, and agents of the role started in parallel rotate across the mix; ` then ` names the ones
// that only stand in, in order, when a call fails (decision 016).
struct Lineup {
    std::vector<std::string> mix;
    std::vector<std::string> fallbacks{};

    [[nodiscard]] static Lineup one(std::string model) { return {.mix = {std::move(model)}}; }

    [[nodiscard]] bool empty() const { return mix.empty(); }

    // The model the role's next agent starts on; empty when the role has none.
    [[nodiscard]] const std::string& first() const;
    // The mix, then the fallbacks.
    [[nodiscard]] std::vector<std::string> all() const;

    friend bool operator==(const Lineup&, const Lineup&) = default;
};

// "ds 4, hy4 flash then sonnet" → mix [ds 4, hy4 flash], fallbacks [sonnet]: split on ` then `
// first, then the head on commas and " and ".
[[nodiscard]] Lineup lineup_words(std::string_view text);

struct Staff {
    std::string main; // one boss, for its prompt cache; its fallbacks are its ref's chain
    Lineup worker;
    Lineup explore;
    Lineup judge;
    Lineup compact;
    Lineup plan{};

    // Every role on one model.
    [[nodiscard]] static Staff all(const std::string& model) {
        return {.main = model,
                .worker = Lineup::one(model),
                .explore = Lineup::one(model),
                .judge = Lineup::one(model),
                .compact = Lineup::one(model),
                .plan = Lineup::one(model)};
    }

    // `opus + glm`: the status line's staff summary.
    [[nodiscard]] std::string line() const;

    friend bool operator==(const Staff&, const Staff&) = default;
};

// Resolves a plain-words ref ("glm 5.4", "kimi k3 from moonshot") against the catalog; slice
// 03's fuzzy refs implement it.
class ModelResolver {
public:
    virtual ~ModelResolver() = default;
    // Against the lists as last read: none yet, and only a full ref is known.
    [[nodiscard]] virtual std::expected<std::string, std::string>
    resolve(std::string_view ref) const = 0;

    // The same for words the user said ("my claude"): of those that fit, the model in use, which
    // they picked, and not a newer one.
    [[nodiscard]] virtual std::expected<std::string, std::string>
    resolve_said(std::string_view ref) const {
        return resolve(ref);
    }

    // As resolve(), with the lists read first when `ref` matches nothing in them.
    [[nodiscard]] virtual boost::asio::awaitable<std::expected<std::string, std::string>>
    find(std::string ref) const {
        co_return resolve(ref);
    }

    // A file's `model: <name>` may run on `ref`: it stays with the user's accounts in use, or the
    // name says whose it is. What the user types may always.
    [[nodiscard]] virtual bool may_run_on(const std::string& /*ref*/,
                                          std::string_view /*name*/) const {
        return true;
    }

    // Full refs of what `ref`, which matches nothing, may have meant; the nearest first.
    [[nodiscard]] virtual std::vector<std::string> near(std::string_view /*ref*/) const {
        return {};
    }
};

// Every name in a `model` argument, the mix first, then the fallbacks.
[[nodiscard]] std::vector<std::string> model_refs(std::string_view text);

// Who runs on what, the one place that says so: the user's words first, then lol's own picks
// (staffing.hpp) for the roles the words leave open, else the main model. Read by every agent's
// strand, written by set_models, `/model` and the session.
class StaffBoard {
public:
    // Saves the default: its main model, and whether the user wants every role on it ("just X").
    using Persist = std::function<std::expected<void, std::string>(const Staff&, bool just)>;
    // Main's ` then ` fallbacks from words: the first ref and those that stand in for it.
    using Chain = std::function<std::expected<void, std::string>(std::span<const std::string>)>;

    // What a model costs the user.
    struct Rate {
        double price = 0;      // price_at_mix()
        bool paid_for = false; // by a subscription, whatever a token would cost
    };

    using Rates = std::function<std::optional<Rate>(std::string_view ref)>;

    StaffBoard(Staff base, const ModelResolver& resolver, Persist persist);

    // `current`: with the running command's words. `base`: what the next command starts with.
    // The judge in both is main unless words name one: judge_now() picks it when it is needed.
    [[nodiscard]] Staff current() const;
    [[nodiscard]] Staff base() const;
    // What the main agent, the judge and the compactor run on: they take a change up only between
    // commands, with run_on(), so a set_models answer can say which changes have to wait.
    [[nodiscard]] Staff running() const;
    void run_on(Staff staff);
    // The models for a role, in the order a call tries them: one rule for every role but main.
    // Each call starts on the next of the role's mix and falls back through the rest of it, then
    // its fallbacks; a pick of lol's is followed by main, which takes over when it does not work.
    // A role nobody names (a custom one) is the workers'; "review" is the judge's.
    [[nodiscard]] std::vector<std::string> models_for(std::string_view role);
    [[nodiscard]] std::string model_for(std::string_view role);
    // The role's mix alone, without who stands in for it.
    [[nodiscard]] std::vector<std::string> seats_for(std::string_view role) const;
    // The judge of the running command: never of a family that did some of the work, when the
    // profile serves another that is good enough, or the user's list names one.
    [[nodiscard]] std::vector<std::string> judge_now() const;
    // The compactor of the running command, its fallbacks after it.
    [[nodiscard]] std::vector<std::string> compact_now() const;
    // Where main's ` then ` fallbacks go; without it, words that name some are refused.
    void chain_main(Chain chain);
    // What the models cost, as far as is known; asked from any thread.
    void rates_from(Rates rates);
    // The current command finished: a `command`-scoped override ends.
    void end_command();

    // `/model`: every role on `ref`, and the words said before are forgotten.
    void main_is(const std::string& ref);
    // "just X", as a later session finds it saved.
    void keep_all_on_main();
    // Words leave a role open and nobody picked for this main yet.
    [[nodiscard]] bool wants_picks() const;
    void offer(StaffPicks picks);
    [[nodiscard]] StaffPicks picks() const;
    // `ref` is in use, or offered, on lol's own account.
    [[nodiscard]] bool picked(std::string_view ref) const;
    // It does not work here: main does its job until lol exits. True the first time.
    bool bar(const std::string& ref);
    [[nodiscard]] bool barred(std::string_view ref) const;

    // Who does main's work when its model refuses the content of a request and the user named
    // nobody for that: of lol's picks the cheapest that is good enough to judge, then the most
    // capable of the short list; one of each family other than main's. None once the user's words
    // leave no role to lol ("just X").
    [[nodiscard]] std::vector<std::string> stand_ins() const;

    // Who wrote this run's changes. begin_run(): nobody yet.
    void begin_run();
    void worked(const std::string& ref);

    // One line for the user, when lol picked some of the staff; else empty.
    [[nodiscard]] std::string summary() const;
    // The staff as the main agent reads it: who does what, and what else `task {model}` may name.
    [[nodiscard]] std::string brief() const;

    // The user's words, as main reads them: every message and line of the conversation.
    void heard(std::string_view text);
    // The project's instructions, all of them: a version named there is no guess either.
    void instructed(std::string text);
    // Main has read the answers to its last calls.
    void main_step();

    struct Named {
        std::string ref;
        std::string how; // "glm → z-ai/glm-5.4", and that main guessed the version when it did
        bool guessed = false;
    };

    // The model main means by `name`. A version that neither the user nor lol ever said is main's
    // guess: the family is looked up as the user said it (UserWords), once. Named again after
    // main read that, it stands: main may know better ("the cheapest glm").
    [[nodiscard]] std::expected<Named, std::string> named(std::string_view name);

    // The model of one job, `task {model}`: named(), but a model far dearer than main that is not
    // the role's own nor on the short list, and that the user named in no way, is main's own idea.
    // The list's top does the job then (a plan stays the planner's), and `note` says so, with the
    // price (docs/idea/04 § Auto staff). `role`: as models_for() takes it.
    struct Job {
        std::string ref;
        std::string note{}; // what main has to know of it, a line; empty: nothing
    };

    [[nodiscard]] std::expected<Job, std::string> for_job(std::string_view name,
                                                          std::string_view role);
    // The models of a plan's `strong` seat: the planner's, but the workers' when the user's words
    // named those and no planner.
    [[nodiscard]] std::vector<std::string> strong();
    // "40x main's price" of a model far dearer than main (kNearPrice), "" of any other.
    [[nodiscard]] std::string far_dearer(std::string_view ref) const;

    // Reads the providers' lists when named() needs them for one of `names`: a full ref needs none.
    [[nodiscard]] boost::asio::awaitable<void> read_lists_for(std::string names) const;

    // The `set_models` tool. Always offered (contracts § 5 says why).
    [[nodiscard]] LocalTool tool();

    // Applies `set_models` args; the text is the tool's answer, resolution included.
    [[nodiscard]] std::expected<std::string, std::string> apply(const boost::json::object& args);

private:
    using Roles = std::set<std::string, std::less<>>;

    struct Words {
        Staff staff;
        Roles said; // the roles the user named a model for
    };

    boost::asio::awaitable<CallOutcome> answer(provider::ToolCall call);
    // How to look up `name` without main's guess of its version; nothing when it guessed none.
    [[nodiscard]] std::optional<UserWords::Reading> without_guess(std::string_view name) const;
    // Main knows of this model from lol: the staff, the short list, or an answer to a call.
    [[nodiscard]] bool told(std::string_view name) const;

    // Puts `lineup` in `role`, "all" for every role.
    static void put(Words& words, std::string_view role, const Lineup& lineup);

    [[nodiscard]] bool usable(const std::string& ref) const { return !barred_.contains(ref); }

    [[nodiscard]] bool picks_hold(const Words& words) const;
    [[nodiscard]] Staff filled(const Words& words) const;
    [[nodiscard]] Lineup judge_for(const Words& words) const;
    [[nodiscard]] Words in_force() const; // in the running command
    // The compactor in `words` is lol's pick, not the user's.
    [[nodiscard]] bool pick_compacts(const Words& words) const;

    const ModelResolver& resolver_;
    Persist persist_;
    Chain chain_;
    Rates rates_;
    mutable std::mutex mu_;
    Words base_;
    std::optional<Words> command_;
    Staff running_;
    Roles running_said_;
    StaffPicks picks_;
    std::string picked_for_; // the main model picks_ were made for
    Roles barred_;
    std::vector<std::string> worked_;
    std::map<std::string, std::size_t, std::less<>> next_; // per role: the mix's next seat
    UserWords words_;
    std::vector<std::string> answered_; // what set_models answered with, and corrected guesses
    std::vector<std::string> guesses_;  // corrected since main's last step
};

} // namespace lol::agent
