#pragma once

#include "lol/agent/ports.hpp"
#include "lol/agent/staff.hpp"
#include "lol/provider/error.hpp"
#include "lol/provider/message.hpp"
#include "lol/provider/messages.hpp"
#include "lol/provider/router.hpp"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// What keeps lol's own model picks safe to make (docs/idea/04 § Auto staff): a pick that does not
// work gives its job to main, and what picks dearer than main may spend in a run is bounded.
// Models the user named pass through untouched, but for one case: when main's refuses the content
// of a request, another family's model goes on in its place (docs/idea/15 § 2).
namespace lol::app {

struct StaffLimits {
    double plan = 1.00;  // USD, for the planner
    double above = 2.00; // USD, for everything dearer than main in one run, the planner included

    // Under a --max-cost: a quarter of it for the plan, half for all of it.
    [[nodiscard]] static StaffLimits under(std::optional<double> max_cost);
};

class StaffedModel final : public agent::Model {
public:
    struct Deps {
        agent::Model& model; // the hub
        agent::StaffBoard& staff;
        // Any thread: what a model costs in this run, as the cap counts it; nullopt = unknown.
        std::function<std::optional<provider::Pricing>(std::string_view ref)> price;
        std::function<void(const std::string& notice)> notice;
    };

    StaffedModel(Deps deps, StaffLimits limits) : deps_(std::move(deps)), limits_(limits) {}

    boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
    stream(const provider::Request& request, provider::EventSink& sink) override;
    boost::asio::awaitable<agent::ModelLimits> limits(std::string ref) override;
    [[nodiscard]] std::string acting(std::string_view ref, std::string_view agent) override;
    void give_up(std::string_view ref, std::string_view why) override;

    // A run starts: nothing spent above main yet.
    void begin_run();
    // Each bill of the router's, as --max-cost counts it: also of a reply that was cut off,
    // stopped, or asked for again. Any thread.
    void on_usage(const provider::UsageRecord& record);
    [[nodiscard]] double spent_above() const;

private:
    struct Refusal {
        provider::Error why{};
        // The last message of each request it refused: what was refused is sent again while one
        // of them is. A conversation and its summary are two.
        std::vector<std::weak_ptr<const provider::Message>> newest{};

        [[nodiscard]] bool in(const provider::Messages& messages) const;
    };

    struct Refusals {
        std::map<std::string, Refusal, std::less<>> by; // the model
        bool main_too = false;        // main refused what the agent's last request held
        std::string in_mains_place{}; // who answers what the agent asks of main; empty: main
        bool rewound = false;         // a reword was already tried for the newest refused message
    };

    // acting(), for a request that holds `messages`; null = for the agent's last one.
    [[nodiscard]] std::string
    acting_for(std::string_view ref, std::string_view agent, const provider::Messages* messages);
    // A request to main's own model: main answers, or who stands in once it refused the content.
    boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
    stream_main(const provider::Request& request, provider::EventSink& sink);
    // `request` as `ref` gets it in main's place.
    boost::asio::awaitable<provider::Request>
    in_mains_place(const provider::Request& request, std::string ref, bool wait);
    // Who can still be asked in main's place; those whose window holds the request first.
    boost::asio::awaitable<std::vector<std::string>> stand_ins(const provider::Request& request,
                                                               const provider::Error& why);
    // Have another family's model restate what main refused plainly, and ask main once more with
    // that wording. nullopt = no reword was tried; else main's answer to the reworded request.
    boost::asio::awaitable<std::optional<std::expected<provider::Message, provider::Error>>>
    reword_and_retry(const provider::Request& request,
                     const provider::Error& why,
                     provider::EventSink& sink);
    void goes_on_with(const std::string& ref,
                      const provider::Request& request,
                      const provider::Error& why);
    [[nodiscard]] bool over_limit(std::string_view agent) const; // under mutex_
    [[nodiscard]] bool dearer(std::string_view ref) const;
    [[nodiscard]] bool affordable(std::string_view ref, std::string_view agent) const;
    void say_who_plans(std::string_view ref);
    void say_stands_in(const std::string& ref, const provider::Error& why);
    // The model of `request` refused what it holds. True the first time for its agent.
    bool note_refusal(const provider::Request& request, const provider::Error& why);
    // What `ref` said when it refused what `request` holds; nullopt = it did not.
    [[nodiscard]] std::optional<provider::Error> refusal(std::string_view ref,
                                                         const provider::Request& request) const;

    Deps deps_;
    const StaffLimits limits_;
    mutable std::mutex mutex_;
    double plan_spent_ = 0;
    double above_spent_ = 0;
    bool told_ = false;             // the notice that a limit is reached
    bool planning_ = false;         // the one that says who plans
    std::set<std::string> refused_; // whose account was refused in this run, each told once
    std::map<std::string, Refusals, std::less<>> refusals_; // by agent
    int rewords_ = 0;                                       // rewords tried in this run
};

} // namespace lol::app
