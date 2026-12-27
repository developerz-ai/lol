#include "lol/agent/staff.hpp"

#include "lol/agent/context.hpp"
#include "lol/config/host_order.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>

namespace lol::agent {

namespace {

// The roles a model can be named for, main apart.
constexpr std::array kRoles{std::string_view{"compact"},
                            std::string_view{"explore"},
                            std::string_view{"judge"},
                            std::string_view{"plan"},
                            std::string_view{"worker"}};

boost::json::object set_models_schema() {
    const auto one_of = [](boost::json::array values) {
        return boost::json::object{{"type", "string"}, {"enum", std::move(values)}};
    };
    auto until = one_of({"command", "exit", "always"});
    until["description"] = "default command; always: \"from now on\", \"always\"";
    return boost::json::object{
        {"type", "object"},
        {"properties",
         boost::json::object{
             {"role", one_of({"all", "main", "plan", "worker", "explore", "judge", "compact"})},
             {"model",
              boost::json::object{{"type", "string"},
                                  {"description", "several: a, b rotate, fall back; a then b"}}},
             {"until", std::move(until)},
         }},
        {"required", boost::json::array{"role", "model"}},
    };
}

std::string_view text_at(const boost::json::object& args, std::string_view key) {
    const auto* v = args.if_contains(key);
    return v != nullptr && v->is_string() ? std::string_view(v->get_string()) : std::string_view{};
}

std::string short_name(std::string_view id) {
    auto slash = id.rfind('/');
    return std::string(slash == std::string_view::npos ? id : id.substr(slash + 1));
}

// `glm-5.4 +2`: the first model and how many more stand behind it.
std::string shown(const Lineup& lineup) {
    const auto more = lineup.mix.size() + lineup.fallbacks.size();
    return more > 1 ? std::format("{} +{}", short_name(lineup.first()), more - 1)
                    : short_name(lineup.first());
}

// `a, b then c`: the lineup as the user would say it.
std::string listed(const Lineup& lineup) {
    std::string out;
    for (const auto& m : lineup.mix) {
        out += out.empty() ? m : ", " + m;
    }
    for (const auto& m : lineup.fallbacks) {
        out += " then " + m;
    }
    return out;
}

std::string_view trimmed(std::string_view text) {
    const auto first = text.find_first_not_of(" \t,");
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(" \t,") - first + 1);
}

// Calls `each` with every non-empty part of `text` between `seps`.
template <typename Each>
void split(std::string_view text, std::string_view sep, Each&& each) {
    while (true) {
        const auto at = text.find(sep);
        if (const auto part = trimmed(text.substr(0, at)); !part.empty()) {
            each(part);
        }
        if (at == std::string_view::npos) {
            return;
        }
        text.remove_prefix(at + sep.size());
    }
}

// The names in a mix: "a, b and c". "glm, fastest" is one: glm, and which of its hosts.
void names_in(std::string_view text, std::vector<std::string>& out) {
    split(text, ",", [&](std::string_view part) {
        split(part, " and ", [&](std::string_view name) {
            if (config::is_host_word(name) && !out.empty()) {
                out.back() += std::format(", {}", name);
            } else {
                out.emplace_back(name);
            }
        });
    });
}

constexpr std::string_view kThen = " then ";

// Who judges first: the first model of the mix of a family that did none of the work. Only the
// mix: a `then` fallback stands in after a failure, never before.
void prefer_other_family(std::span<std::string> order, std::span<const std::string> worked) {
    const auto other = std::ranges::find_if(order, [&](const std::string& ref) {
        return std::ranges::none_of(
            worked, [&](const auto& w) { return model_family(w) == model_family(ref); });
    });
    if (other != order.end()) {
        std::rotate(order.begin(), other, std::next(other));
    }
}

template <typename S>
auto& role_of(S& staff, std::string_view key) {
    if (key == "explore") {
        return staff.explore;
    }
    if (key == "judge") {
        return staff.judge;
    }
    if (key == "compact") {
        return staff.compact;
    }
    if (key == "plan") {
        return staff.plan;
    }
    return staff.worker;
}

// The first number in a model's name: 5 of "z-ai/glm-5.4", 0 without one.
int generation(std::string_view ref) {
    ref.remove_prefix(ref.rfind('/') + 1); // npos + 1 == 0
    const auto at = ref.find_first_of("0123456789");
    int number = 0;
    if (at != std::string_view::npos) {
        std::from_chars(ref.data() + at, ref.data() + ref.size(), number);
    }
    return number;
}

// The same model, whoever serves it.
bool same_model(std::string_view a, std::string_view b) {
    a.remove_prefix(a.rfind('/') + 1);
    b.remove_prefix(b.rfind('/') + 1);
    return a == b;
}

// What the answer must not claim: a running command keeps its main agent, its judge and its
// compactor, and only the main model is saved. Empty when the change is all in force.
std::string not_yet(const Staff& asked, const Staff& running, std::string_view until, bool just) {
    std::string kept;
    const auto keep = [&kept](std::string_view role, const std::string& to, const std::string& on) {
        if (to != on) {
            kept += std::format("{}{} stays on {}", kept.empty() ? "" : ", ", role, on);
        }
    };
    keep("the main agent", asked.main, running.main);
    keep("this command's judge", listed(asked.judge), listed(running.judge));
    keep("the compactor", listed(asked.compact), listed(running.compact));
    std::string out;
    if (!kept.empty()) {
        out = ". NOT switched while this command runs: " + kept;
        out += until == "command"
                   ? ". Tell the user; to move them: /model <ref> (every role, saved as the "
                     "default), or until exit, which applies from the user's next message"
                   : ". Tell the user: the change applies from their next message";
    }
    if (until == "always") {
        out += just ? ". Saved for later sessions: every role on the main model"
                    : ". Saved for later sessions: the main model only, not the other roles";
    }
    return out;
}

} // namespace

const std::string& Lineup::first() const {
    static const std::string none;
    return mix.empty() ? none : mix.front();
}

std::vector<std::string> Lineup::all() const {
    auto out = mix;
    out.insert(out.end(), fallbacks.begin(), fallbacks.end());
    return out;
}

Lineup lineup_words(std::string_view text) {
    Lineup out;
    const auto at = text.find(kThen);
    names_in(text.substr(0, at), out.mix);
    if (at != std::string_view::npos) {
        split(text.substr(at + kThen.size()), kThen, [&](std::string_view part) {
            names_in(part, out.fallbacks);
        });
    }
    return out;
}

std::string Staff::line() const {
    std::vector<std::string> names{short_name(main)};
    for (const auto& w : worker.mix) {
        auto n = short_name(w);
        if (std::ranges::find(names, n) == names.end()) {
            names.push_back(n);
        }
    }
    std::string out;
    for (const auto& n : names) {
        out += out.empty() ? n : " + " + n;
    }
    return out;
}

std::vector<std::string> model_refs(std::string_view text) {
    return lineup_words(text).all();
}

StaffBoard::StaffBoard(Staff base, const ModelResolver& resolver, Persist persist)
    : resolver_(resolver)
    , persist_(std::move(persist))
    , base_{.staff = std::move(base), .said = {}}
    , running_(base_.staff) {
}

bool StaffBoard::picks_hold(const Words& words) const {
    return picks_.main && picks_.main->ref == words.staff.main;
}

Staff StaffBoard::filled(const Words& words) const {
    auto staff = words.staff;
    for (const auto role : kRoles) {
        if (auto& lineup = role_of(staff, role); lineup.empty()) {
            lineup = Lineup::one(staff.main);
        }
    }
    if (picks_hold(words)) {
        const auto fill = [&](std::string_view role, const std::string& pick) {
            if (!words.said.contains(role)) {
                role_of(staff, role) = Lineup::one(usable(pick) ? pick : staff.main);
            }
        };
        fill("plan", picks_.plan);
        fill("explore", picks_.explore);
        fill("compact", picks_.compact);
        fill("worker", picks_.worker);
    }
    return staff;
}

Lineup StaffBoard::judge_for(const Words& words) const {
    // Nobody but main worked: a small task, and it stays on main.
    if (words.said.contains("judge") || !picks_hold(words) || worked_.empty()) {
        return words.staff.judge.empty() ? Lineup::one(words.staff.main) : words.staff.judge;
    }
    auto fit = picks_;
    std::erase_if(fit.judges, [&](const Pick& p) { return !usable(p.ref); });
    return Lineup::one(fit.judge_of(worked_, words.staff.main));
}

Staff StaffBoard::current() const {
    const std::scoped_lock lock(mu_);
    return filled(command_.value_or(base_));
}

Staff StaffBoard::base() const {
    const std::scoped_lock lock(mu_);
    return filled(base_);
}

Staff StaffBoard::running() const {
    const std::scoped_lock lock(mu_);
    return running_;
}

void StaffBoard::run_on(Staff staff) {
    const std::scoped_lock lock(mu_);
    running_ = std::move(staff);
    running_said_ = base_.said;
}

bool StaffBoard::pick_compacts(const Words& words) const {
    return !words.said.contains("compact") && picks_hold(words) &&
           words.staff.compact == Lineup::one(picks_.compact);
}

StaffBoard::Words StaffBoard::in_force() const {
    Words words{.staff = running_, .said = running_said_};
    // Words said while a command runs cannot move what runs, but they end lol's own picks at once:
    // after "just opus" nothing more goes to a model the user did not name.
    const auto& latest = command_ ? *command_ : base_;
    if (latest.said.contains("judge")) {
        words.said.emplace("judge"); // judge_for() leaves the picks alone then
    }
    if (latest.said.contains("compact") && pick_compacts(words)) {
        words.staff.compact = Lineup::one(words.staff.main);
        words.said.emplace("compact");
    }
    return words;
}

std::vector<std::string> StaffBoard::judge_now() const {
    const std::scoped_lock lock(mu_);
    const auto lineup = judge_for(in_force());
    auto order = lineup.all();
    prefer_other_family(std::span(order).first(lineup.mix.size()), worked_);
    return order;
}

std::vector<std::string> StaffBoard::compact_now() const {
    const std::scoped_lock lock(mu_);
    auto order = in_force().staff.compact.all();
    std::erase_if(order, [&](const std::string& ref) { return !usable(ref); });
    if (order.empty()) {
        order.push_back(running_.main);
    }
    return order;
}

void StaffBoard::chain_main(Chain chain) {
    const std::scoped_lock lock(mu_);
    chain_ = std::move(chain);
}

void StaffBoard::rates_from(Rates rates) {
    const std::scoped_lock lock(mu_);
    rates_ = std::move(rates);
}

std::string StaffBoard::far_dearer(std::string_view ref) const {
    Rates rates;
    std::string main;
    {
        const std::scoped_lock lock(mu_);
        rates = rates_;
        main = running_.main;
    }
    const auto theirs = rates && ref != main ? rates(ref) : std::nullopt;
    const auto mine = theirs ? rates(main) : std::nullopt;
    if (!mine || theirs->price <= 0) {
        return {}; // not known, or free
    }
    if (mine->price <= 0 || (mine->paid_for && !theirs->paid_for)) {
        return std::format("${:.2g} per million tokens beside a main that costs nothing more",
                           theirs->price);
    }
    const auto times = theirs->price / mine->price;
    return times > kNearPrice ? std::format("{:.0f}x main's price", times) : std::string{};
}

std::vector<std::string> StaffBoard::strong() {
    const bool workers_named = [&] {
        const std::scoped_lock lock(mu_);
        const auto& said = (command_ ? *command_ : base_).said;
        return said.contains("worker") && !said.contains("plan");
    }();
    return models_for(workers_named ? "worker" : "plan");
}

std::string StaffBoard::model_for(std::string_view role) {
    return models_for(role).front();
}

namespace {

// Whose lineup `role` runs on.
std::string_view lineup_key(std::string_view role) {
    return role == "review"                      ? std::string_view{"judge"}
           : std::ranges::contains(kRoles, role) ? role
                                                 : "worker";
}

} // namespace

std::vector<std::string> StaffBoard::seats_for(std::string_view role) const {
    const std::scoped_lock lock(mu_);
    const auto& words = command_ ? *command_ : base_;
    const auto s = filled(words);
    const auto key = lineup_key(role);
    return key == "judge" ? judge_for(words).mix : role_of(s, key).mix;
}

std::vector<std::string> StaffBoard::models_for(std::string_view role) {
    const std::scoped_lock lock(mu_);
    const auto& words = command_ ? *command_ : base_;
    const auto s = filled(words);
    if (role == "main") {
        return {s.main};
    }
    const auto key = lineup_key(role);
    const auto lineup = key == "judge" ? judge_for(words) : role_of(s, key);
    // Agents started in parallel take the mix's seats in turn; each call falls back through
    // the rest of the mix, then the fallbacks.
    auto order = lineup.all();
    if (lineup.mix.size() > 1) {
        auto seat = next_.find(key);
        if (seat == next_.end()) {
            seat = next_.emplace(std::string{key}, 0).first;
        }
        const auto first = static_cast<std::ptrdiff_t>(seat->second++ % lineup.mix.size());
        std::rotate(order.begin(),
                    order.begin() + first,
                    order.begin() + static_cast<std::ptrdiff_t>(lineup.mix.size()));
    }
    if (key == "judge") {
        prefer_other_family(std::span(order).first(lineup.mix.size()), worked_);
    }
    if (!words.said.contains(key) && order.front() != s.main && picks_hold(words)) {
        order.push_back(s.main);
    }
    return order;
}

std::size_t StaffBoard::user_chain_length_locked(std::string_view role) const {
    const auto& words = command_ ? *command_ : base_;
    const auto key = lineup_key(role);
    const auto s = filled(words);
    const auto lineup = key == "judge" ? judge_for(words) : role_of(s, key);
    const bool user_named = key == "judge"
                                ? words.said.contains("judge") || !words.staff.judge.empty()
                                : words.said.contains(key);
    return user_named ? lineup.all().size() : 0;
}

std::size_t StaffBoard::user_chain_length(std::string_view role) const {
    const std::scoped_lock lock(mu_);
    return user_chain_length_locked(role);
}

std::size_t StaffBoard::strong_user_chain() const {
    const std::scoped_lock lock(mu_);
    const auto& said = (command_ ? *command_ : base_).said;
    return user_chain_length_locked(said.contains("worker") && !said.contains("plan") ? "worker"
                                                                                      : "plan");
}

void StaffBoard::end_command() {
    const std::scoped_lock lock(mu_);
    command_.reset();
}

void StaffBoard::main_is(const std::string& ref) {
    const std::scoped_lock lock(mu_);
    base_ = {.staff = Staff::all(ref), .said = {}};
    command_.reset();
}

void StaffBoard::keep_all_on_main() {
    const std::scoped_lock lock(mu_);
    base_.said = {kRoles.begin(), kRoles.end()};
    running_said_ = base_.said;
}

bool StaffBoard::wants_picks() const {
    const std::scoped_lock lock(mu_);
    return base_.said.size() < kRoles.size() && picked_for_ != base_.staff.main;
}

void StaffBoard::offer(StaffPicks picks) {
    const std::scoped_lock lock(mu_);
    picked_for_ = base_.staff.main;
    picks_ = std::move(picks);
}

StaffPicks StaffBoard::picks() const {
    const std::scoped_lock lock(mu_);
    return picks_;
}

bool StaffBoard::picked(std::string_view ref) const {
    const std::scoped_lock lock(mu_);
    if (!picks_.main || ref == picks_.main->ref) {
        return false;
    }
    const auto is = [&](const Pick& p) { return p.ref == ref; };
    return ref == picks_.plan || ref == picks_.worker || ref == picks_.explore ||
           ref == picks_.compact || std::ranges::any_of(picks_.judges, is) ||
           std::ranges::any_of(picks_.choices, is);
}

bool StaffBoard::bar(const std::string& ref) {
    const std::scoped_lock lock(mu_);
    return barred_.insert(ref).second;
}

bool StaffBoard::barred(std::string_view ref) const {
    const std::scoped_lock lock(mu_);
    return barred_.contains(ref);
}

void StaffBoard::begin_run() {
    const std::scoped_lock lock(mu_);
    worked_.clear();
}

void StaffBoard::worked(const std::string& ref) {
    const std::scoped_lock lock(mu_);
    if (!std::ranges::contains(worked_, ref)) {
        worked_.push_back(ref);
    }
}

std::string StaffBoard::summary() const {
    const std::scoped_lock lock(mu_);
    if (!picks_hold(base_) || !picks_.any() || base_.said.size() == kRoles.size()) {
        return {};
    }
    const auto s = filled(base_);
    return std::format("staff: plan {} · worker {} · explore {} · judge {} ({})",
                       shown(s.plan),
                       shown(s.worker),
                       shown(s.explore),
                       base_.said.contains("judge") ? shown(s.judge)
                                                    : "of another family than the worker",
                       provider::ScoreIndex::kCredit);
}

std::string StaffBoard::brief() const {
    const std::scoped_lock lock(mu_);
    const auto s = filled(base_);
    if (!picks_hold(base_) || !picks_.worth_telling() || base_.said.size() == kRoles.size()) {
        return s.line();
    }
    return staff_brief(s, picks_, base_.said.contains("judge"));
}

void StaffBoard::heard(std::string_view text) {
    const std::scoped_lock lock(mu_);
    words_.heard(text);
}

void StaffBoard::instructed(std::string text) {
    const std::scoped_lock lock(mu_);
    words_.instructed(std::move(text));
}

void StaffBoard::main_step() {
    const std::scoped_lock lock(mu_);
    std::ranges::move(guesses_, std::back_inserter(answered_));
    guesses_.clear();
}

bool StaffBoard::told(std::string_view name) const {
    const auto is = [&](std::string_view ref) { return same_model(ref, name); };
    const auto on = [&](const Staff& staff) {
        return is(staff.main) || std::ranges::any_of(kRoles, [&](std::string_view role) {
                   return std::ranges::any_of(role_of(staff, role).all(), is);
               });
    };
    return on(filled(base_)) || on(running_) || (command_ && on(command_->staff)) ||
           std::ranges::any_of(answered_, is) ||
           std::ranges::any_of(picks_.choices, is, &Pick::ref);
}

std::optional<UserWords::Reading> StaffBoard::without_guess(std::string_view name) const {
    const std::scoped_lock lock(mu_);
    return told(name) ? std::nullopt : words_.without_guess(name);
}

std::expected<StaffBoard::Named, std::string> StaffBoard::named(std::string_view name) {
    if (const auto reading = without_guess(name)) {
        const auto look_up = [&](const std::string& words) {
            auto id =
                resolver_.resolve(reading->from.empty() ? words : words + " from " + reading->from);
            return id || reading->from.empty() ? id : resolver_.resolve(words);
        };
        const auto family = look_up(reading->family);
        const auto kind = look_up(reading->kind);
        // "glm air" may be served, a generation ago: the family is what the user asked for.
        const bool as_main_chose = kind && (!family || generation(*kind) >= generation(*family));
        if (const auto& found = as_main_chose ? kind : family; found && !same_model(*found, name)) {
            const std::scoped_lock lock(mu_);
            guesses_.emplace_back(name);
            return Named{.ref = *found,
                         .how = std::format("{} is no version the user named: {} → {} (name it "
                                            "again to keep it)",
                                            name,
                                            as_main_chose ? reading->kind : reading->family,
                                            *found),
                         .guessed = true};
        }
    }
    auto found = resolver_.resolve_said(name);
    if (found) {
        return Named{.ref = *found, .how = std::format("{} → {}", name, *found)};
    }
    // "hy4 flash or something like that": main takes one of these, and none is its guess then.
    auto near = resolver_.near(name);
    if (!near.empty()) {
        found.error() += "; near it:";
        const std::scoped_lock lock(mu_);
        for (auto& ref : near) {
            found.error() += " " + ref;
            guesses_.push_back(std::move(ref));
        }
    }
    return std::unexpected(std::move(found.error()));
}

std::expected<StaffBoard::Job, std::string> StaffBoard::for_job(std::string_view name,
                                                                std::string_view role) {
    auto meant = named(name);
    if (!meant) {
        return std::unexpected(std::move(meant.error()));
    }
    Job job{.ref = std::move(meant->ref),
            .note = meant->guessed ? std::move(meant->how) : std::string{}};
    const auto price = far_dearer(job.ref);
    if (price.empty()) {
        return job;
    }
    const std::scoped_lock lock(mu_);
    const auto& words = command_ ? *command_ : base_;
    const bool said = std::ranges::any_of(words.said, [&](std::string_view by) {
        return std::ranges::contains(role_of(words.staff, by).all(), job.ref);
    });
    if (said || words_.named(job.ref)) {
        return job;
    }
    auto instead = role == "plan" ? filled(words).plan.first() : words.staff.main;
    if (const auto& main = picks_.main; main && picks_hold(words)) {
        if (std::ranges::contains(picks_.judges, job.ref, &Pick::ref)) {
            return job;
        }
        double top = main->price;
        for (const auto& step : picks_.choices) {
            if (step.ref == job.ref) {
                return job; // main was shown it, with its price
            }
            if (role != "plan" && step.price > top && usable(step.ref)) {
                top = step.price;
                instead = step.ref;
            }
        }
    }
    if (instead == job.ref) {
        return job;
    }
    job.note = std::format("{} costs {}, and the user did not ask for it: {} does this job. What "
                           "fails its check twice goes to the planner's model by itself; a plan's "
                           "`strong` seat, or the user's word for the strongest: model \"strong\"",
                           job.ref,
                           price,
                           instead);
    job.ref = std::move(instead);
    return job;
}

boost::asio::awaitable<void> StaffBoard::read_lists_for(std::string names) const {
    for (const auto& name : model_refs(names)) {
        if (const auto reading = without_guess(name)) {
            (void)co_await resolver_.find(reading->family); // it reads them on a miss
        }
    }
}

void StaffBoard::put(Words& words, std::string_view role, const Lineup& lineup) {
    auto& staff = words.staff;
    if (role == "all") {
        staff = Staff::all(lineup.first());
        for (const auto r : kRoles) {
            role_of(staff, r) = lineup;
        }
        words.said = {kRoles.begin(), kRoles.end()};
        return;
    }
    if (role == "main") {
        staff.main = lineup.first();
        return;
    }
    role_of(staff, role) = lineup;
    words.said.emplace(role);
}

std::expected<std::string, std::string> StaffBoard::apply(const boost::json::object& args) {
    const auto role = text_at(args, "role");
    if (role != "all" && role != "main" && !std::ranges::contains(kRoles, role)) {
        return std::unexpected(std::format(
            "unknown role \"{}\"; roles: all, main, plan, worker, explore, judge, compact", role));
    }
    auto until = text_at(args, "until");
    if (until.empty()) {
        until = role == "main" ? "exit" : "command"; // main cannot change within a command
    }
    if (until != "command" && until != "exit" && until != "always") {
        return std::unexpected("until must be command, exit or always");
    }
    const auto names = lineup_words(text_at(args, "model"));
    if (names.empty()) {
        return std::unexpected("model must name a model");
    }
    // One boss: main keeps its prompt cache on one model, and others stand in only on failover.
    const bool boss = role == "main" || role == "all";
    if (boss && names.mix.size() > 1) {
        return std::unexpected(std::format("{} takes one model; for fallbacks say \"{} then {}\"",
                                           role,
                                           names.mix[0],
                                           names.mix[1]));
    }
    // Named in plain words ("deepseek, hy4, gpt"): a word the catalog does not hold is said once,
    // and its seat goes to main, so the rest of the request still runs as asked. Main's own
    // models, and a list of which nothing resolves, must all be found.
    Lineup refs;
    std::string resolved;
    std::string unmatched;
    std::optional<std::string> refused;
    const auto resolve = [&](const std::vector<std::string>& from, std::vector<std::string>& to) {
        for (const auto& name : from) {
            auto found = named(name);
            if (!found) {
                refused = refused.value_or(found.error());
                unmatched += std::format("{}{}", unmatched.empty() ? "" : "; ", found.error());
                to.emplace_back(); // main's, filled below
                continue;
            }
            resolved += std::format("{}{}", resolved.empty() ? "" : "; ", found->how);
            // Two guesses of one family are one model, not two seats for it.
            if (!found->guessed || !std::ranges::contains(refs.all(), found->ref)) {
                to.push_back(std::move(found->ref));
            }
        }
    };
    resolve(names.mix, refs.mix);
    resolve(names.fallbacks, refs.fallbacks);
    if (refused && (boss || resolved.empty())) {
        return std::unexpected(std::move(*refused));
    }
    if (boss && !refs.fallbacks.empty()) {
        Chain chain;
        {
            const std::scoped_lock lock(mu_);
            chain = chain_;
        }
        if (!chain) {
            return std::unexpected("main's fallbacks: name them with /model");
        }
        if (auto set = chain(refs.all()); !set) {
            return std::unexpected("main's fallbacks: " + set.error());
        }
    }
    // A change for this command edits what is in force now; a longer one edits the base, so a
    // temporary override never leaks into it (or into the saved config).
    const bool passing = until == "command";
    Words words;
    Staff running;
    Staff asked;
    {
        const std::scoped_lock lock(mu_);
        if (!unmatched.empty()) {
            // The main of the same span: the one running for this command, else the base's
            // (a main asked for until exit runs only from the next command on).
            const auto main = passing ? running_.main : filled(base_).main;
            std::ranges::replace(refs.mix, std::string{}, main);
            std::ranges::replace(refs.fallbacks, std::string{}, main);
            unmatched =
                std::format(". Not found, so main ({}) takes their seats: {}", main, unmatched);
        }
        words = passing && command_ ? *command_ : base_;
        put(words, role, refs);
        std::ranges::copy(refs.all(), std::back_inserter(answered_));
        running = running_;
        if (words.said.contains("compact") &&
            pick_compacts({.staff = running_, .said = running_said_})) {
            running.compact = Lineup::one(running.main); // in_force()
        }
        asked = filled(words);
    }
    // Every role is spoken for, and stays so in later sessions.
    const bool just = role != "main" && words.said.size() == kRoles.size();
    const auto later = not_yet(asked, running, until, just);
    if (passing) {
        words.staff.main = running.main; // what runs, not what was asked for
        words.staff.compact = running.compact;
    }
    if (until == "always") {
        if (auto saved = persist_(words.staff, just); !saved) {
            return std::unexpected("could not persist the staff: " + saved.error());
        }
    }
    {
        const std::scoped_lock lock(mu_);
        if (passing) {
            command_ = words;
        } else {
            base_ = words;
            if (role == "all") {
                command_.reset();
            } else if (command_ && role != "main") {
                put(*command_, role, refs); // the command's other words still hold
            }
        }
    }
    const auto now = passing ? current() : base();
    return std::format(
        "staff (until {}): main {}, worker {}, explore {}, judge {}, compact {}, plan {}. "
        "Resolved: {}{}{}",
        until == "command" ? "this command ends"
        : until == "exit"  ? "exit"
                           : "changed",
        now.main,
        listed(now.worker),
        listed(now.explore),
        listed(now.judge),
        listed(now.compact),
        listed(now.plan),
        resolved.empty() ? "none" : resolved,
        unmatched,
        later);
}

LocalTool StaffBoard::tool() {
    LocalTool t;
    t.def.name = "set_models";
    // Without "first" a model starts on the work and the choice comes too late, or never.
    t.def.description =
        "Change which model does a role. Call it first when the user's message names a model or "
        "provider for the work, never otherwise. \"using X\": worker; \"just X\": all; \"X "
        "plans\": plan; \"X judges\": judge; \"X orchestrates\": main. The user's words as "
        "written; tell the user what was not found.";
    t.def.schema = set_models_schema();
    t.run = [this](const provider::ToolCall& call, const CallContext& /*ctx*/) {
        return answer(call);
    };
    return t;
}

boost::asio::awaitable<CallOutcome> StaffBoard::answer(provider::ToolCall call) {
    co_await read_lists_for(std::string{text_at(call.args, "model")});
    auto r = apply(call.args);
    co_return r ? CallOutcome{provider::ToolResult{call.id, *r}}
                : CallOutcome{provider::ToolResult{call.id, r.error(), true}};
}

} // namespace lol::agent
