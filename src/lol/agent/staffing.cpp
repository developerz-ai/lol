#include "lol/agent/staffing.hpp"

#include "lol/agent/context.hpp"
#include "lol/agent/staff.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <functional>
#include <iterator>
#include <ranges>
#include <tuple>

namespace lol::agent {

namespace {

struct Candidate {
    Pick pick;
    const provider::ModelInfo* info = nullptr;
    provider::Pricing pricing;
};

// The words of "muse-spark-1.3-contributor" that name a kind of offer, not a model.
bool names_an_offer(std::string_view id) {
    constexpr std::array kOffers{std::string_view{"alpha"},
                                 std::string_view{"beta"},
                                 std::string_view{"contributor"},
                                 std::string_view{"exp"},
                                 std::string_view{"experimental"},
                                 std::string_view{"free"},
                                 std::string_view{"latest"},
                                 std::string_view{"preview"}};
    while (!id.empty()) {
        const auto end = id.find_first_of("-_/. ");
        if (std::ranges::contains(kOffers, id.substr(0, end))) {
            return true;
        }
        id.remove_prefix(end == std::string_view::npos ? id.size() : end + 1);
    }
    return false;
}

std::optional<Candidate> candidate(const ServedModel& m, const provider::ScoreIndex& scores) {
    const auto score = scores.find(m.info.id);
    if (!score || !m.info.pricing) {
        return std::nullopt;
    }
    return Candidate{.pick = {.ref = m.ref,
                              .family = model_family(m.info.id),
                              .score = *score,
                              .price = price_at_mix(*m.info.pricing)},
                     .info = &m.info,
                     .pricing = *m.info.pricing};
}

bool cheaper(const Candidate& a, const Candidate& b) {
    return std::tie(a.pick.price, b.pick.score.value, a.pick.ref) <
           std::tie(b.pick.price, a.pick.score.value, b.pick.ref);
}

bool clearly_better(const Pick& a, const Pick& b) {
    return a.score.value > b.score.value && !comparable(a.score, b.score);
}

// The short list by capability, from `fit`, the cheapest first: the first that is good enough,
// then only clear steps up, and none that is dearer than main and no better. It ends with the first
// step beyond kNearPrice: shown the strongest of all at 40 times its price, a cheap main took that
// for every hard job. What fails there comes to the planner's model by itself (escalation).
std::vector<Pick> ladder(std::span<const Candidate> fit, const Pick& main, double top) {
    // What the next step may cost for this one to be left out.
    constexpr double kSamePrice = 1.5;
    const bool main_scored = main.score.value > 0;
    std::vector<Pick> steps;
    for (const auto& c : fit) {
        const auto& p = c.pick;
        const bool good =
            p.score.value >= top - kChoiceFloor || (main_scored && !clearly_better(main, p));
        if ((steps.empty() ? !good : !clearly_better(p, steps.back())) ||
            (main_scored && p.price >= main.price && !clearly_better(p, main))) {
            continue;
        }
        if (!steps.empty() && p.price < steps.back().price * kSamePrice) {
            steps.pop_back();
        } else if (steps.size() == kMaxChoices - 1 ||
                   (!steps.empty() && steps.back().price > main.price * kNearPrice)) {
            break;
        }
        steps.push_back(p);
    }
    const auto near = [&](const Pick& p) {
        return p.price > main.price && p.price <= main.price * kNearPrice;
    };
    if (std::ranges::none_of(steps, near)) {
        const auto up = std::ranges::find_if(fit, [&](const Candidate& c) {
            return near(c.pick) && (main_scored ? clearly_better(c.pick, main)
                                                : c.pick.score.value >= top - kWorkerFloor);
        });
        if (up != fit.end()) {
            steps.insert(std::ranges::upper_bound(steps, up->pick.price, {}, &Pick::price),
                         up->pick);
        }
    }
    return steps;
}

// The same without a score for any of them: the cheapest, the one nearest to three times main's
// price and the dearest within kNearPrice. Beyond that a price alone is no reason to pay it.
std::vector<Pick> price_steps(std::span<const Candidate> fit, const Pick& main) {
    constexpr double kStep = 3;
    std::vector<Pick> steps;
    if (fit.front().pick.price < main.price) {
        steps.push_back(fit.front().pick);
    }
    const Pick* step = nullptr;
    const Pick* dearest = nullptr;
    const auto off = [&](const Pick& p) {
        return std::abs(std::log(p.price / main.price / kStep));
    };
    for (const auto& c : fit) {
        if (c.pick.price > main.price && c.pick.price <= main.price * kNearPrice) {
            step = step == nullptr || off(c.pick) < off(*step) ? &c.pick : step;
            dearest = &c.pick;
        }
    }
    if (step != nullptr) {
        steps.push_back(*step);
        if (dearest != step) {
            steps.push_back(*dearest);
        }
    }
    return steps;
}

// No score for main (no index, or one that does not list it): the price is the proxy for
// strength. The dearest fit model plans, when it is dearer than main; the cheapest fit one in the
// cheap tier works and explores, when it is cheaper than main. Judge and compactor stay on main.
// Main without a price, or nothing fit beside it: everything on main. The short list goes by the
// scores of those that have one.
StaffPicks by_price(StaffPicks picks,
                    const ServedModel& main,
                    std::span<const ServedModel> served,
                    const provider::ScoreIndex& scores) {
    if (!main.info.pricing || main.info.pricing->in <= 0) {
        return picks;
    }
    std::vector<Candidate> fit;
    for (const auto& m : served) {
        if (m.ref == main.ref || !unfit_reason(m.info).empty()) {
            continue;
        }
        // A fit model has a price (unfit_reason says so); the check keeps the access local.
        if (const auto& pricing = m.info.pricing) {
            const auto price = price_at_mix(*pricing);
            fit.push_back(Candidate{.pick = {.ref = m.ref,
                                             .family = model_family(m.info.id),
                                             .score = {},
                                             .price = price},
                                    .info = &m.info,
                                    .pricing = *pricing});
        }
    }
    if (fit.empty()) {
        return picks;
    }
    const Pick self{.ref = main.ref,
                    .family = model_family(main.info.id),
                    .score = {},
                    .price = price_at_mix(*main.info.pricing)};
    picks.main = self;
    picks.judges = {self};
    std::ranges::sort(
        fit, {}, [](const Candidate& c) { return std::tie(c.pick.price, c.pick.ref); });
    if (const auto& dearest = fit.back(); dearest.pick.price > self.price) {
        picks.plan = dearest.pick.ref;
        picks.plan_price = dearest.pick.price;
    }
    // The cheapest in the cheap tier: a cache-cheap model over the input ceiling can rank first
    // at the mix and must not hide one below it.
    if (const auto cheapest = std::ranges::find_if(fit,
                                                   [&](const Candidate& c) {
                                                       return c.pick.price < self.price &&
                                                              c.pricing.in < kCheapWorkerInput;
                                                   });
        cheapest != fit.end()) {
        picks.worker = cheapest->pick.ref;
        picks.explore = cheapest->pick.ref;
    }
    std::vector<Candidate> scored;
    for (auto c : fit) {
        if (const auto score = scores.find(c.info->id)) {
            c.pick.score = *score;
            scored.push_back(std::move(c));
        }
    }
    picks.choices = scored.empty() ? price_steps(fit, self) : ladder(scored, self, scores.top());
    return picks;
}

} // namespace

bool StaffPicks::any() const {
    return main &&
           (std::ranges::any_of(std::array{&plan, &worker, &explore, &compact},
                                [&](const auto* ref) { return *ref != main->ref; }) ||
            std::ranges::any_of(judges, [&](const Pick& p) { return p.family != main->family; }));
}

std::string StaffPicks::judge_of(std::span<const std::string> worked,
                                 std::string_view main_ref) const {
    const auto other = std::ranges::find_if(judges, [&](const Pick& judge) {
        return std::ranges::none_of(
            worked, [&](const auto& ref) { return model_family(ref) == judge.family; });
    });
    return std::string{other != judges.end() ? std::string_view{other->ref} : main_ref};
}

double price_at_mix(const provider::Pricing& pricing) {
    constexpr double kCached = 0.942;
    constexpr double kIn = 0.043;
    constexpr double kOut = 0.015;
    return pricing.cache_read.value_or(pricing.in) * kCached + pricing.in * kIn +
           pricing.out * kOut;
}

std::string_view unfit_reason(const provider::ModelInfo& info) {
    if (!info.unfit.empty()) {
        return info.unfit;
    }
    if (info.id.contains(':') || info.id.starts_with('~') || names_an_offer(info.id)) {
        return "a variant, an alias or a trial offer";
    }
    if (info.tools != true) {
        return "no tool calling known";
    }
    if (info.context < kStaffContext) {
        return "a small context window";
    }
    if (!info.pricing || info.pricing->in <= 0 || info.pricing->out <= 0) {
        return "no price, or free";
    }
    return {};
}

StaffPicks pick_staff(std::string_view main_ref,
                      std::span<const ServedModel> served,
                      const provider::ScoreIndex& scores) {
    StaffPicks picks{.main = {},
                     .plan = std::string{main_ref},
                     .worker = std::string{main_ref},
                     .explore = std::string{main_ref},
                     .compact = std::string{main_ref},
                     .judges = {},
                     .choices = {}};
    const auto at = std::ranges::find(served, main_ref, &ServedModel::ref);
    if (at != served.end() && at->info.billing == "subscription") {
        // Paid for already: only the user's own words leave it for one that is billed by the token.
        std::vector<ServedModel> paid;
        std::ranges::copy_if(served, std::back_inserter(paid), [](const ServedModel& m) {
            return m.info.billing != "metered";
        });
        if (paid.size() < served.size()) {
            return pick_staff(main_ref, paid, scores);
        }
    }
    const auto main = at != served.end() ? candidate(*at, scores) : std::nullopt;
    if (!main) {
        return at != served.end() ? by_price(std::move(picks), *at, served, scores) : picks;
    }
    picks.main = main->pick;

    std::vector<Candidate> fit;
    for (const auto& m : served) {
        if (m.ref != main_ref && unfit_reason(m.info).empty()) {
            if (auto c = candidate(m, scores)) {
                fit.push_back(std::move(*c));
            }
        }
    }
    std::ranges::sort(fit, cheaper);
    const double top = scores.top();

    // Plan: as good as the best; then main, its family, the price.
    const auto* best = &*main;
    for (const auto& c : fit) {
        if (c.pick.score.value > best->pick.score.value) {
            best = &c;
        }
    }
    if (!comparable(main->pick.score, best->pick.score)) {
        const auto as_good = [&](const Candidate& c) {
            return comparable(c.pick.score, best->pick.score);
        };
        auto plan = std::ranges::find_if(fit, [&](const Candidate& c) {
            return as_good(c) && c.pick.family == main->pick.family;
        });
        if (plan == fit.end()) {
            plan = std::ranges::find_if(fit, as_good); // `best` itself at the latest
        }
        if (plan != fit.end()) {
            picks.plan = plan->pick.ref;
            picks.plan_price = plan->pick.price;
        }
    }

    // Code, reading, summaries: the cheapest that is good enough, and worth leaving main for.
    const bool main_will_do = main->pick.score.value >= top - kWorkerFloor;
    const double limit = main->pick.price * (main_will_do ? kWorthSwitching : 1.0);
    const auto good_cheap = [&](const Candidate& c) {
        return c.pick.score.value >= top - kWorkerFloor && c.pick.price <= limit;
    };
    if (const auto c = std::ranges::find_if(fit, good_cheap); c != fit.end()) {
        picks.worker = c->pick.ref;
        picks.explore = c->pick.ref;
    }
    // A summary on main reads main's cache; another model pays the full input price for it all.
    const auto sums_up = [&](const Candidate& c) {
        return good_cheap(c) && c.info->context >= at->info.context &&
               c.pricing.in < main->pricing.cache_read.value_or(main->pricing.in);
    };
    if (const auto c = std::ranges::find_if(fit, sums_up); c != fit.end()) {
        picks.compact = c->pick.ref;
    }

    auto judges = fit;
    judges.push_back(*main);
    std::ranges::sort(judges, cheaper);
    for (const auto& c : judges) {
        if (c.pick.score.value >= top - kJudgeFloor) {
            picks.judges.push_back(c.pick);
        }
    }

    picks.choices = ladder(fit, main->pick, top);
    return picks;
}

std::string staff_brief(const Staff& staff, const StaffPicks& picks, bool judge_named) {
    std::string out;
    const double main_price = picks.main ? picks.main->price : 0; // 0: a coding plan
    // `40x` main's price, `$2.5` per million tokens beside a main that costs nothing.
    const auto against_main = [main_price](double price) {
        const auto shown = main_price > 0 ? price / main_price : price;
        const auto number =
            shown < 10 ? std::format("{:.2g}", shown) : std::format("{:.0f}", shown);
        return main_price > 0 ? number + "x" : "$" + number;
    };
    if (picks.any()) {
        const auto& plan = staff.plan.empty() ? staff.main : staff.plan.first();
        const auto& worker = staff.worker.empty() ? staff.main : staff.worker.first();
        out = std::format("main {}; lol picked by capability and price: plan {}{}, worker {}, "
                          "explore {}, judge and review {}",
                          staff.main,
                          plan,
                          plan == picks.plan && picks.plan_price > 0
                              ? std::format(" ({})", against_main(picks.plan_price))
                              : std::string{},
                          worker,
                          staff.explore.first(),
                          judge_named ? staff.judge.first() : "of another family than the worker");
        if (plan != staff.main) {
            out += "\n  - A goal you would plan first: `task {role: \"plan\"}` plans it, from the "
                   "goal in the user's words. Read the plan, land it, then hand out its slices.";
        }
        if (worker != staff.main) {
            out += "\n  - Workers are cheap: give each one slice with exact files, steps, checks "
                   "and traps. A slice you cannot specify that far goes a step up, or to you.";
        }
    } else {
        out = staff.line();
    }
    // A review per slice doubles the cost of every one: only the slices where a miss is dear.
    out += "\n  - A risky slice (a contract, concurrency, security, data) can get a `task {role: "
           "\"review\"}`. Failed → `task {id, prompt}` with the findings, to the same worker; its "
           "third round runs on the planner's model.";
    if (picks.choices.empty()) {
        return out;
    }
    const auto known = [](const Pick& p) { return p.score.value > 0; };
    const bool scored = std::ranges::any_of(picks.choices, known);
    out += std::format(
        "\n  - Staff each job by what it needs, `task {{model}}`: mechanical → the cheapest that "
        "will do; an everyday slice → the worker; a hard one (design, concurrency, a bug that "
        "survived a try) → a step up, the top only where a miss costs more than its price. {}rice "
        "{}{}:",
        scored ? "Capability, p" : "P",
        main_price > 0 ? "against main" : "per million tokens, main's is $0",
        scored ? std::format(" ({}{})",
                             picks.main && known(*picks.main)
                                 ? std::format("{:.0f}; ", picks.main->score.value)
                                 : std::string{},
                             provider::ScoreIndex::kCredit)
               : std::string{});
    for (const auto& c : picks.choices) {
        out += std::format("\n    - {}: ", c.ref);
        if (known(c)) {
            out += std::format("{:.0f}, ", c.score.value);
        }
        out += against_main(c.price);
    }
    return out;
}

} // namespace lol::agent
