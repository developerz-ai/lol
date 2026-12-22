#include "lol/agent/staffing.hpp"

#include "lol/agent/context.hpp"
#include "lol/agent/staff.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <functional>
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

void add_choice(std::vector<Pick>& choices, const Pick& pick, std::string_view main_ref) {
    const auto same = [&](const Pick& p) { return p.ref == pick.ref; };
    if (pick.ref != main_ref && choices.size() < kMaxChoices &&
        std::ranges::none_of(choices, same)) {
        choices.push_back(pick);
    }
}

// No score for main (no index, or one that does not list it): the price is the proxy for
// strength. The dearest fit model plans, when it is dearer than main; the cheapest fit one in the
// cheap tier works and explores, when it is cheaper than main. Judge and compactor stay on main.
// Main without a price, or nothing fit beside it: everything on main.
StaffPicks
by_price(StaffPicks picks, const ServedModel& main, std::span<const ServedModel> served) {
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
    const auto main = at != served.end() ? candidate(*at, scores) : std::nullopt;
    if (!main) {
        return at != served.end() ? by_price(std::move(picks), *at, served) : picks;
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

    // The short list: the two strongest of different families, two judges, two cheap ones.
    auto by_score = fit;
    std::ranges::stable_sort(
        by_score, std::ranges::greater{}, [](const auto& c) { return c.pick.score.value; });
    for (const auto& c : by_score) {
        const bool new_family = std::ranges::none_of(
            picks.choices, [&](const Pick& p) { return p.family == c.pick.family; });
        if (picks.choices.size() < 2 && new_family) {
            add_choice(picks.choices, c.pick, main_ref);
        }
    }
    for (const auto& judge : picks.judges | std::views::take(2)) {
        add_choice(picks.choices, judge, main_ref);
    }
    for (const auto& c : fit | std::views::filter([&](const Candidate& f) {
                             return f.pick.score.value >= top - kWorkerFloor;
                         }) | std::views::take(2)) {
        add_choice(picks.choices, c.pick, main_ref);
    }
    return picks;
}

std::string staff_brief(const Staff& staff, const StaffPicks& picks, bool judge_named) {
    const double main_price = picks.main ? picks.main->price : 0;
    const auto& plan = staff.plan.empty() ? staff.main : staff.plan.first();
    const bool plans_higher = plan != staff.main;
    const auto& worker = staff.worker.empty() ? staff.main : staff.worker.first();
    std::string out =
        std::format("main {}; lol picked by capability and price: plan {}, worker {}, "
                    "explore {}, judge and review {}",
                    staff.main,
                    plan,
                    worker,
                    staff.explore.first(),
                    judge_named ? staff.judge.first() : "of another family than the worker");
    if (plans_higher) {
        out += "\n  - A goal you would plan first: `task {role: \"plan\"}` plans it, from the goal "
               "in the "
               "user's words. Read the plan, land it, then hand out its slices.";
    }
    if (worker != staff.main) {
        out += "\n  - Workers are cheap: give each one slice with exact files, steps, checks and "
               "traps. A slice you cannot specify that far goes to the planner's model, or to you.";
    }
    // A review per slice doubles the cost of every one: only the slices where a miss is dear.
    out += "\n  - A risky slice (a contract, concurrency, security, data) can get a `task {role: "
           "\"review\"}`. Failed → `task {id, prompt}` with the findings, to the same worker; its "
           "third round runs on the planner's model.";
    if (!picks.choices.empty()) {
        out += std::format("\n  - `task {{model}}` sends one job elsewhere; say why in one line. "
                           "Price against main ({}):",
                           provider::ScoreIndex::kCredit);
        for (const auto& c : picks.choices) {
            out += std::format("\n    - {} ({}, capability {:.0f}, {:.2g}x)",
                               c.ref,
                               c.family,
                               c.score.value,
                               main_price > 0 ? c.price / main_price : 0);
        }
    }
    return out;
}

} // namespace lol::agent
