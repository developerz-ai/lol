#pragma once

#include "lol/provider/catalog.hpp"
#include "lol/provider/scores.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Auto staff: which of a profile's models plans, codes, explores and checks (docs/idea/04 § Auto
// staff). Pure rules over facts; who runs on what is StaffBoard's.
namespace lol::agent {

// Distances from the best score in the index, so the floors move with the field.
inline constexpr double kJudgeFloor = 10;
// Good enough to work, and for the short list. Main and the judge check that work, and a worker
// that fails climbs; 15 points lost every cheap model to a rise of the top by 1.4.
inline constexpr double kChoiceFloor = 20;
// The most a planner that nobody named may cost, times main's price. What the best model costs of
// the cheap mains people run is below it (31 and 40 times), a second and third as dear is not.
inline constexpr double kPlanPrice = 50;
// What a worker's price may be of a main that is good enough itself.
inline constexpr double kWorthSwitching = 0.6;
inline constexpr std::int64_t kStaffContext = 128'000;
// Without a capability score, price stands for strength: a worker must cost under this per
// million input tokens (as in the catalog's cheap tier, app/model_hub.hpp kCheapInputUsdPerMtok).
inline constexpr double kCheapWorkerInput = 1.0;
inline constexpr std::size_t kMaxChoices = 6;
// The short list has a step up within this many times main's price, when there is one, and ends
// with the first beyond it. A planner picked by nothing but its price costs no more than that.
inline constexpr double kNearPrice = 10;

// A model of the profile in use.
struct ServedModel {
    std::string ref; // "openrouter/z-ai/glm-5.4"
    provider::ModelInfo info;
};

struct Pick {
    std::string ref;
    std::string family;
    provider::Score score;
    double price = 0; // price_at_mix()

    bool operator==(const Pick&) const = default;
};

struct StaffPicks {
    std::optional<Pick> main; // nullopt: nothing comparable is known of it, so nothing is picked
    // Refs; main's where nothing beats it.
    std::string plan;
    std::string worker;
    std::string explore;
    std::string compact;
    std::vector<Pick> judges;  // good enough to judge, cheapest first; main may be one
    std::vector<Pick> choices; // for `task {model}`: the short list, a ladder, cheapest first
    double plan_price = 0;     // price_at_mix() of `plan`, when it is not main; 0: not known

    bool operator==(const StaffPicks&) const = default;

    // Some role runs on another model than main.
    [[nodiscard]] bool any() const;

    // Main has something to know of: another model for a role, or for a job.
    [[nodiscard]] bool worth_telling() const { return any() || !choices.empty(); }

    // The cheapest judge of a family that did none of the work; main's ref when there is none.
    [[nodiscard]] std::string judge_of(std::span<const std::string> worked,
                                       std::string_view main_ref) const;
};

// $ per million tokens at the mix of lol's recorded runs
// (evals/results/2026-12-16-lol-live-glm-5.1): mostly cached reads. An unknown cache price counts
// as the input price.
[[nodiscard]] double price_at_mix(const provider::Pricing& pricing);

// Why lol must not pick it by itself; empty = it may.
[[nodiscard]] std::string_view unfit_reason(const provider::ModelInfo& info);

// The default staff (owner, 2026-12-20): main stays the user's pick, the plan goes to the
// strongest model the profile serves, workers and explorers to a cheap capable one, the judge
// as judge_of() says. Strength is the score index's; for a main it does not know, main's price
// stands beside the scores of the others, and where it knows none of them, prices alone: the
// dearest fit model within kNearPrice plans, the cheapest fit one under kCheapWorkerInput works.
// Unknown prices, or nothing fit beside main: everything stays on main (`main` unset). With main on
// a subscription nothing goes to a model that is billed by the token.
[[nodiscard]] StaffPicks pick_staff(std::string_view main_ref,
                                    std::span<const ServedModel> served,
                                    const provider::ScoreIndex& scores);

struct Staff;

// What the main agent is told of its staff: who does what, and the short list to staff each job
// from. Cheap in tokens, and fixed for the session, so the prompt stays cached.
[[nodiscard]] std::string
staff_brief(const Staff& staff, const StaffPicks& picks, bool judge_named);

} // namespace lol::agent
