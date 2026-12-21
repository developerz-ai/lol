#include "lol/agent/staff.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <array>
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
                                  {"description", "several workers: comma-separated"}}},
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
    keep("this command's judge", asked.judge, running.judge);
    keep("the compactor", asked.compact, running.compact);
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

std::string Staff::line() const {
    std::vector<std::string> names{short_name(main)};
    for (const auto& w : worker) {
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
    std::vector<std::string> refs;
    while (!text.empty()) {
        const auto comma = std::min(text.find(','), text.size());
        auto ref = text.substr(0, comma);
        text.remove_prefix(std::min(comma + 1, text.size()));
        const auto first = ref.find_first_not_of(' ');
        if (first != std::string_view::npos) {
            refs.emplace_back(ref.substr(first, ref.find_last_not_of(' ') - first + 1));
        }
    }
    return refs;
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
    if (staff.plan.empty()) {
        staff.plan = staff.main;
    }
    if (picks_hold(words)) {
        const auto fill = [&](std::string_view role, std::string& to, const std::string& pick) {
            if (!words.said.contains(role)) {
                to = usable(pick) ? pick : staff.main;
            }
        };
        fill("plan", staff.plan, picks_.plan);
        fill("explore", staff.explore, picks_.explore);
        fill("compact", staff.compact, picks_.compact);
        if (!words.said.contains("worker")) {
            staff.worker = {usable(picks_.worker) ? picks_.worker : staff.main};
        }
    }
    return staff;
}

std::string StaffBoard::judge_for(const Words& words) const {
    // Nobody but main worked: a small task, and it stays on main.
    if (words.said.contains("judge") || !picks_hold(words) || worked_.empty()) {
        return words.staff.judge;
    }
    auto fit = picks_;
    std::erase_if(fit.judges, [&](const Pick& p) { return !usable(p.ref); });
    return fit.judge_of(worked_, words.staff.main);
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
           words.staff.compact == picks_.compact;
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
        words.staff.compact = words.staff.main;
        words.said.emplace("compact");
    }
    return words;
}

std::string StaffBoard::judge_now() const {
    const std::scoped_lock lock(mu_);
    return judge_for(in_force());
}

std::string StaffBoard::compact_now() const {
    const std::scoped_lock lock(mu_);
    const auto model = in_force().staff.compact;
    return usable(model) ? model : running_.main;
}

std::string StaffBoard::model_for(std::string_view role) {
    return models_for(role).front();
}

std::vector<std::string> StaffBoard::models_for(std::string_view role) {
    const std::scoped_lock lock(mu_);
    const auto& words = command_ ? *command_ : base_;
    const auto s = filled(words);
    const auto with_main = [&](std::string_view key, std::string model) {
        std::vector<std::string> out{std::move(model)};
        if (!words.said.contains(key) && out.front() != s.main && picks_hold(words)) {
            out.push_back(s.main);
        }
        return out;
    };
    if (role == "main") {
        return {s.main};
    }
    if (role == "explore") {
        return with_main(role, s.explore);
    }
    if (role == "plan") {
        return with_main(role, s.plan);
    }
    if (role == "judge" || role == "review") {
        return with_main("judge", judge_for(words));
    }
    if (role == "compact") {
        return {s.compact};
    }
    // worker and custom roles: rotate, then fall back through the rest of the list.
    if (s.worker.empty()) {
        return {s.main};
    }
    if (s.worker.size() == 1) {
        return with_main("worker", s.worker.front());
    }
    auto first = next_worker_++ % s.worker.size();
    std::vector<std::string> out;
    for (std::size_t i = 0; i < s.worker.size(); ++i) {
        out.push_back(s.worker[(first + i) % s.worker.size()]);
    }
    return out;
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
                       short_name(s.plan),
                       short_name(s.worker.empty() ? s.main : s.worker.front()),
                       short_name(s.explore),
                       base_.said.contains("judge") ? short_name(s.judge)
                                                    : "of another family than the worker",
                       provider::ScoreIndex::kCredit);
}

std::string StaffBoard::brief() const {
    const std::scoped_lock lock(mu_);
    const auto s = filled(base_);
    if (!picks_hold(base_) || !picks_.any() || base_.said.size() == kRoles.size()) {
        return s.line();
    }
    return staff_brief(s, picks_, base_.said.contains("judge"));
}

void StaffBoard::put(Words& words, std::string_view role, const std::vector<std::string>& refs) {
    auto& staff = words.staff;
    const auto& ref = refs.front();
    if (role == "all") {
        staff = Staff::all(ref);
        words.said = {kRoles.begin(), kRoles.end()};
        return;
    }
    if (role == "main") {
        staff.main = ref;
        return;
    }
    if (role == "worker") {
        staff.worker = refs;
    } else if (role == "explore") {
        staff.explore = ref;
    } else if (role == "judge") {
        staff.judge = ref;
    } else if (role == "compact") {
        staff.compact = ref;
    } else {
        staff.plan = ref;
    }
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
    const auto names = model_refs(text_at(args, "model"));
    if (names.empty()) {
        return std::unexpected("model must name a model");
    }
    if (names.size() > 1 && role != "worker") {
        return std::unexpected("only the worker role takes several models");
    }
    // Workers named in plain words ("deepseek, hy4, gpt"): a word the catalog does not hold is
    // said once, and its seats go to main, so the rest of the request still runs as asked.
    std::vector<std::string> refs;
    std::string resolved;
    std::string unmatched;
    for (const auto& name : names) {
        auto id = resolver_.resolve(name);
        if (!id && role != "worker") {
            return std::unexpected(std::move(id.error()));
        }
        if (!id) {
            unmatched += std::format("{}{}", unmatched.empty() ? "" : "; ", id.error());
            refs.emplace_back(); // main's, filled below
            continue;
        }
        resolved += std::format("{}{} → {}", resolved.empty() ? "" : "; ", name, *id);
        refs.push_back(std::move(*id));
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
            std::ranges::replace(refs, std::string{}, main);
            unmatched =
                std::format(". Not found, so main ({}) takes their seats: {}", main, unmatched);
        }
        words = passing && command_ ? *command_ : base_;
        put(words, role, refs);
        running = running_;
        if (words.said.contains("compact") &&
            pick_compacts({.staff = running_, .said = running_said_})) {
            running.compact = running.main; // in_force()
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
    std::string workers;
    for (const auto& w : now.worker) {
        workers += workers.empty() ? w : ", " + w;
    }
    return std::format(
        "staff (until {}): main {}, worker {}, explore {}, judge {}, compact {}, plan {}. "
        "Resolved: {}{}{}",
        until == "command" ? "this command ends"
        : until == "exit"  ? "exit"
                           : "changed",
        now.main,
        workers,
        now.explore,
        now.judge,
        now.compact,
        now.plan,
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
        auto r = apply(call.args);
        return ready(r ? CallOutcome{provider::ToolResult{call.id, *r}}
                       : CallOutcome{provider::ToolResult{call.id, r.error(), true}});
    };
    return t;
}

} // namespace lol::agent
