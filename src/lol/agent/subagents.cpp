#include "lol/agent/subagents.hpp"

#include "lol/agent/ask.hpp"
#include "lol/agent/claims.hpp"
#include "lol/agent/files.hpp"
#include "lol/agent/glob.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/tree_audit.hpp"
#include "lol/prompt/render.hpp"
#include "lol/store/heavy.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/heavy.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <span>
#include <thread>
#include <type_traits>
#include <utility>

namespace lol::agent {

namespace asio = boost::asio;
namespace fs = std::filesystem;

namespace {

constexpr std::array kBuiltinRoles = {
    std::string_view{"worker"},
    std::string_view{"explore"},
    std::string_view{"review"},
    std::string_view{"plan"},
    std::string_view{"advisor"},
};

// What lol itself goes by, beside the built-in roles: a member called `main` would join main's
// mailbox.
constexpr std::array kOwnNames = {
    std::string_view{"main"},
    std::string_view{"user"},
    std::string_view{"lol"},
    std::string_view{"all"},
    std::string_view{"judge"},
    std::string_view{"pulse"},
};

constexpr std::string_view kPlanFiles = "docs/plans/**";

// The two words of a plan's `Model` cell, which `task {model}` takes as they are: the role's own
// model, the planner's (docs/idea/05 § Roles → models).
constexpr std::string_view kCheap = "cheap";
constexpr std::string_view kStrong = "strong";

bool read_only_role(std::string_view role) {
    return role == "explore" || role == "review" || role == "advisor";
}

// `id` first, whatever stands behind it.
void lead_with(std::vector<std::string>& models, const std::string& id) {
    std::erase(models, id);
    models.insert(models.begin(), id);
}

// An advisor's model named for the job is asked for its own view: nobody answers in its name.
void name_model(std::vector<std::string>& models, const std::string& id, bool advises) {
    if (advises) {
        models.clear();
    }
    lead_with(models, id);
}

// What an advisor is given in place of the tools: none. Its answer comes from the brief.
class NoTools final : public Toolbox {
public:
    [[nodiscard]] std::vector<provider::ToolDef> defs() const override { return {}; }

    [[nodiscard]] bool parallel_safe(const provider::ToolCall& /*call*/) const override {
        return true;
    }

    asio::awaitable<CallOutcome> call(const provider::ToolCall& call,
                                      const CallContext& /*ctx*/) override {
        co_return CallOutcome{provider::ToolResult{
            call.id, "an advisor has no tools: answer from the brief alone", true}};
    }
};

boost::json::object task_schema() {
    auto str = boost::json::object{{"type", "string"}};
    return boost::json::object{
        {"type", "object"},
        {"properties",
         boost::json::object{
             {"id",
              boost::json::object{{"type", "string"},
                                  {"description", "an agent you started, or \"all\""}}},
             {"role",
              boost::json::object{
                  {"type", "string"},
                  {"description",
                   "worker (default) | explore | review | plan | advisor (sees the brief alone) | "
                   "a repo role"}}},
             {"prompt",
              boost::json::object{{"type", "string"},
                                  {"description", "the brief; only stop goes without"}}},
             {"why",
              boost::json::object{{"type", "string"}, {"description", "what the answer feeds"}}},
             {"files_owned",
              boost::json::object{{"type", "array"},
                                  {"items", str},
                                  {"description", "globs only this agent may edit"}}},
             {"model", str},
             {"thinking",
              boost::json::object{
                  {"type", "string"},
                  {"enum", boost::json::array{"off", "low", "medium", "high"}},
                  {"description",
                   "low: mechanical work; high: hard decisions; a cheap model one level more"}}},
             {"topic",
              boost::json::object{{"type", "string"},
                                  {"description", "a read-only agent's name: explore:<topic>"}}},
             {"worktree",
              boost::json::object{
                  {"type", "string"},
                  {"description", "its own branch lol/<name>, for a second PR in flight"}}},
             {"stop",
              boost::json::object{{"type", "boolean"},
                                  {"description", "with id: end it now, it keeps its context"}}},
             {"background",
              boost::json::object{{"type", "boolean"}, {"description", "return at once"}}},
         }},
        // Nothing is `required`: `stop` takes no prompt, and task() asks for one otherwise.
    };
}

std::string arg_string(const boost::json::object& args, std::string_view key) {
    if (const auto* v = args.if_contains(key); v != nullptr && v->is_string()) {
        return std::string(v->get_string());
    }
    return {};
}

std::expected<std::vector<std::string>, std::string>
files_owned_of(const boost::json::object& args) {
    std::vector<std::string> out;
    const auto* f = args.if_contains("files_owned");
    if (f == nullptr) {
        return out;
    }
    const auto is_string = [](const boost::json::value& g) { return g.is_string(); };
    if (!f->is_array() || !std::ranges::all_of(f->get_array(), is_string)) {
        return std::unexpected(std::string{"files_owned must be a list of globs"});
    }
    for (const auto& g : f->get_array()) {
        out.emplace_back(g.get_string());
    }
    return out;
}

// `task {thinking}`: unset, or one of the four levels; anything else names them.
std::expected<std::optional<provider::Reasoning>, std::string>
thinking_of(const boost::json::object& args) {
    const auto* v = args.if_contains("thinking");
    if (v == nullptr) {
        return std::nullopt;
    }
    using R = provider::Reasoning;
    static constexpr std::array<std::pair<std::string_view, R>, 4> kLevels{
        {{"off", R::off}, {"low", R::low}, {"medium", R::medium}, {"high", R::high}}};
    if (v->is_string()) {
        for (const auto& [name, level] : kLevels) {
            if (v->get_string() == name) {
                return level;
            }
        }
    }
    return std::unexpected(std::string{"thinking must be one of: off, low, medium, high"});
}

std::string join(std::span<const std::string> items, std::string_view sep) {
    std::string out;
    for (const auto& i : items) {
        if (!out.empty()) {
            out += sep;
        }
        out += i;
    }
    return out;
}

// The first kAuditPaths of `items`, then how many more.
std::string some_of(const std::vector<std::string>& items) {
    const auto shown = std::min(items.size(), kAuditPaths);
    const auto more = items.size() - shown;
    return join(std::span(items).first(shown), ", ") +
           (more == 0 ? std::string{} : std::format(" and {} more", more));
}

CallOutcome error(const provider::ToolCall& call, std::string text) {
    return CallOutcome{provider::ToolResult{call.id, std::move(text), true}};
}

std::string format_duration(std::chrono::steady_clock::duration d) {
    auto s = std::chrono::duration_cast<std::chrono::seconds>(d).count();
    if (s < 60) {
        return std::format("{}s", s);
    }
    return std::format("{}m{:02}s", s / 60, s % 60);
}

} // namespace

namespace {

// The skills a member is offered: main's, less lol's own workflows that spawn agents, own git or
// talk to the user, which its prompt forbids. A repo's skill of such a name stays, and so does
// `planx` for a planner, whose brief loads it.
std::string member_skills(std::span<const imports::SkillDef> skills, bool plans) {
    static constexpr std::array<std::string_view, 6> kForMain{
        "deep-dive", "feature", "hive", "init", "planx", "status-report"};
    const auto index = imports::render_skill_index(skills);
    std::string out;
    for (std::string_view rest = index; !rest.empty();) {
        const auto line = next_piece(rest, '\n');
        const auto name = trim_chars(line.substr(0, line.find(':')), "- ");
        const bool of_repo = std::ranges::any_of(
            skills, [&](const imports::SkillDef& s) { return s.name == name && !s.builtin; });
        if (std::ranges::contains(kForMain, name) && !of_repo && !(plans && name == "planx")) {
            continue;
        }
        out += line;
        out += '\n';
    }
    return out;
}

// The literal directories of a glob: `src/net/**` → `src/net`.
std::string glob_label(std::string_view glob) {
    glob = glob.substr(0, glob.find_first_of("*?[{"));
    while (glob.ends_with('/')) {
        glob.remove_suffix(1);
    }
    return std::string(glob);
}

// What a worker holds, for its name: the first of `globs` that is there, since a guess at a
// directory says nothing; else the first. A few looks at the disk at most.
std::string owned_label(const fs::path& cwd, const std::vector<std::string>& globs) {
    for (const auto& g : std::span(globs).first(std::min(globs.size(), kRosterGlobs))) {
        std::error_code ec;
        if (const auto dir = literal_prefix(g); !dir.empty() && fs::exists(cwd / dir, ec)) {
            return glob_label(g);
        }
    }
    return glob_label(globs.front());
}

// Those of `globs` that look in a directory that does not exist, each of their alternatives: a new
// one, or a wrong guess. One look at the disk for each, less than claiming it takes.
std::vector<std::string> missing_paths(const fs::path& cwd, const std::vector<std::string>& globs) {
    const auto is_missing = [&cwd](const std::string& path) {
        const auto dir =
            has_wildcard(path) ? fs::path(literal_prefix(path)) : fs::path(path).parent_path();
        std::error_code ec;
        return !fs::exists(cwd / dir, ec) && !ec;
    };
    std::vector<std::string> out;
    std::ranges::copy_if(globs, std::back_inserter(out), [&](const std::string& g) {
        const auto alternatives = glob_alternatives(g);
        return alternatives && std::ranges::all_of(*alternatives, is_missing);
    });
    return out;
}

// What a read-only agent's brief is about, for its name (`explore:auth`): the first path it
// names, else its first word that names a thing rather than an action.
std::string topic_of(std::string_view prompt) {
    static constexpr auto kSkip = std::to_array<std::string_view>({
        "the",    "and",     "for",    "from",   "with",        "into",       "where",
        "what",   "which",   "how",    "why",    "who",         "all",        "every",
        "any",    "each",    "this",   "that",   "these",       "those",      "find",
        "look",   "check",   "read",   "list",   "search",      "see",        "audit",
        "review", "explore", "map",    "trace",  "investigate", "understand", "report",
        "tell",   "show",    "give",   "get",    "are",         "does",       "its",
        "our",    "you",     "your",   "please", "about",       "whether",    "then",
        "under",  "over",    "inside", "across", "code",        "repo",       "repository",
        "file",   "files",   "out",    "whole",  "current",     "existing",   "can",
        "should", "would",   "could",  "has",    "have",        "not",        "used",
    });
    auto words = prompt.substr(0, prompt.find('\n'));
    std::string word;
    while (!words.empty()) {
        auto t = trim_chars(next_piece(words, ' '), "`'\"()[]{},.:;!?\t");
        if (t.contains('/') && t.size() > 1) {
            auto label = glob_label(t);
            if (!label.empty()) {
                return label.substr(0, 40);
            }
        }
        std::string lower;
        for (const char c : t) {
            lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        const bool plain =
            lower.size() >= 3 && std::ranges::all_of(lower, [](char c) {
                return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_';
            });
        if (word.empty() && plain && std::ranges::find(kSkip, lower) == kSkip.end()) {
            word = lower.substr(0, 24);
        }
    }
    return word;
}

// A name as a file name: `worker:src/net` → `worker_src_net`.
std::string file_slug(std::string_view name) {
    std::string out;
    for (const char c : name) {
        out += std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '.' ? c : '_';
    }
    return out;
}

// What a review found (prompts/subagent.md); empty = nothing.
std::string_view findings_in(std::string_view report) {
    constexpr std::string_view kLabel = "Findings:";
    const auto at = report.find(kLabel);
    if (at == report.npos) {
        return {};
    }
    report.remove_prefix(at + kLabel.size());
    for (const std::string_view next :
         {"\nChanged:", "\nRan:", "\nAssumed:", "\nNot done:", "\nCollisions:"}) {
        report = report.substr(0, report.find(next));
    }
    report = trim_chars(report, " \t\r\n-*`");
    const bool none = std::ranges::equal(
        report.substr(0, 4), std::string_view{"none"}, {}, [](char c) { return c | 0x20; });
    return none ? std::string_view{} : report;
}

} // namespace

std::size_t max_worktrees(int heavy_slots) {
    return std::clamp<std::size_t>(static_cast<std::size_t>(std::max(heavy_slots, 0)), 2, 4);
}

std::size_t machine_width(unsigned cores, int heavy_slots) {
    const auto wanted = static_cast<std::size_t>(cores / 2) +
                        (2 * static_cast<std::size_t>(std::max(heavy_slots, 0)));
    return std::clamp<std::size_t>(wanted, 6, 32);
}

struct Hive::Member {
    std::string name;
    std::string role;
    std::vector<std::string> files; // as claimed: under its worktree's directory there
    std::string shared;             // what of `files` stayed with others when it last claimed them
    std::vector<std::string> models;
    std::size_t content_failover = 0; // leading models of `models` from a chain the user named
    std::string note;                 // what main has to know of its `task {model}`, a line
    std::optional<provider::Reasoning> thinking; // `task {thinking}`; unset = tier and role
    std::string brief;  // what it works on now: its own compactions keep it word for word
    std::string system; // prompts/subagent.md, rendered at its spawn
    fs::path cwd;
    std::string worktree;       // its PR's worktree; empty = it runs in the checkout
    std::shared_ptr<void> hold; // its worktree's live marker, for as long as the member exists
    std::shared_ptr<const imports::RoleDef> role_def; // null = a built-in role
    std::unique_ptr<ToolSet> tools;
    std::unique_ptr<Agent> agent; // null while evicted
    std::shared_ptr<Mailbox> inbox;
    std::string summary;      // its last report, short: what stays of an evicted member
    fs::path saved;           // its history while evicted
    std::uint64_t prefix = 0; // and what it was sent behind (Agent::prefix)
    std::shared_ptr<const provider::Messages> parked; // that history until its file is complete
    int failed = 0;             // rounds on its model that did not pass (failed_last)
    bool escalated = false;     // they brought it to the planner's model
    bool ended = false;         // its last run came to its own end,
    bool passed = false;        // and its report was no failure of its own
    std::uint64_t reported = 0; // the command log's newest entry by then
    std::set<int> landed;       // merged PRs that are no news: before its time, or told in a report
    int unanswered = 0;         // main's messages since it last said anything
    std::chrono::steady_clock::time_point started{}; // its run

    // Since when it is at the step it is at: it looks at its mail between two.
    [[nodiscard]] std::chrono::steady_clock::time_point step_since() const {
        return inbox ? std::max(started, inbox->looked_at()) : started;
    }

    asio::cancellation_signal leave_line; // its wait for a slot; on its strand
    std::uint64_t finished = 0; // when its last run ended (Hive::finished_): the oldest go first
    bool beside = false;        // another worktree member ran while it did: its worktree was needed
    bool read_only = false;
    bool plans = false;
    bool advises = false; // `advisor`: no tools, no repo, no audit; its brief is all it has
    bool busy = false;
    bool waiting = true;           // taken for a run that has no slot yet
    bool cancel_requested = false; // before the agent existed, or while it waited for a slot
    bool restacking = false;       // idle, its base being merged in: no follow-up meanwhile
};

namespace {

HiveSetup by_machine(HiveSetup setup) {
    const auto slots =
        setup.width == 0 || setup.max_worktrees == 0 ? store::heavy::machine_slots() : 0;
    if (setup.width == 0) {
        setup.width = machine_width(std::thread::hardware_concurrency(), slots);
    }
    if (setup.max_worktrees == 0) {
        setup.max_worktrees = max_worktrees(slots);
    }
    return setup;
}

} // namespace

class Hive::Line {
public:
    explicit Line(std::size_t width) : free_(width) {}

private:
    friend class Turn;
    using Place = std::pair<int, std::uint64_t>; // its rank, and when it came

    std::mutex mu_;
    std::size_t free_; // more than none only while nobody waits
    std::uint64_t came_ = 0;
    std::map<Place, Turn*> waiting_; // the next one first; one that is stopped leaves the middle
};

class Hive::Turn {
public:
    // The lowest `rank` goes first, and of equals the one that came first.
    Turn(Line& line, const asio::any_io_executor& ex, int rank) : line_(line), called_(ex, 1) {
        const std::scoped_lock lock(line_.mu_);
        place_ = {rank, ++line_.came_};
        if (line_.free_ > 0) {
            --line_.free_;
            has_slot_ = true;
        } else {
            line_.waiting_.emplace(place_, this);
        }
    }

    Turn(const Turn&) = delete;
    Turn& operator=(const Turn&) = delete;
    Turn(Turn&&) = delete;
    Turn& operator=(Turn&&) = delete;

    ~Turn() {
        const std::scoped_lock lock(line_.mu_);
        if (!has_slot_) {
            line_.waiting_.erase(place_);
        } else if (line_.waiting_.empty()) {
            ++line_.free_;
        } else {
            auto& next = *line_.waiting_.begin()->second;
            line_.waiting_.erase(line_.waiting_.begin());
            next.has_slot_ = true;
            next.called_.try_send(boost::system::error_code{}); // posts: nothing of its runs here
        }
    }

    // Returns with the slot. False: `leave` ended the wait before.
    asio::awaitable<bool> comes(asio::cancellation_slot leave) {
        if (!has_slot()) {
            (void)co_await called_.async_receive(
                asio::bind_cancellation_slot(leave, asio::as_tuple(asio::use_awaitable)));
            // asio leaves its handler in there, and a stop may be on its way still: it would find
            // `called_` gone with this Turn.
            leave.clear();
        }
        co_return has_slot();
    }

private:
    [[nodiscard]] bool has_slot() const {
        const std::scoped_lock lock(line_.mu_);
        return has_slot_;
    }

    Line& line_;
    Line::Place place_;
    bool has_slot_ = false; // under line_.mu_
    Done called_;
};

Hive::Reservation::Reservation(Hive& hive, std::string worktree)
    : hive_(hive), worktree_(std::move(worktree)) {
}

Hive::Reservation::~Reservation() {
    std::scoped_lock lock(hive_.mu_);
    hive_.opening_.erase(worktree_);
}

Hive::Unstarted::Unstarted(Hive& hive, std::shared_ptr<Member> member, bool fresh)
    : hive_(&hive), member_(std::move(member)), fresh_(fresh) {
}

Hive::Unstarted::Unstarted(Unstarted&& other) noexcept
    : hive_(other.hive_), member_(std::move(other.member_)), fresh_(other.fresh_) {
}

Hive::Unstarted::~Unstarted() {
    if (!member_) {
        return; // handed over, or moved
    }
    if (!fresh_) {
        hive_->rest(member_);
        return;
    }
    if (!member_->files.empty()) {
        hive_->deps_.ownership.release(member_->name);
    }
    hive_->deps_.post.leave(member_->name);
    std::scoped_lock lock(hive_->mu_);
    if (auto it = hive_->members_.find(member_->name);
        it != hive_->members_.end() && it->second == member_) {
        hive_->members_.erase(it);
    }
}

void Hive::rest(const std::shared_ptr<Member>& member) {
    if (!member->files.empty()) {
        deps_.ownership.release(member->name);
    }
    deps_.post.leave(member->name); // it reads no more mail: a `send` from here on is refused
    const std::scoped_lock lock(mu_);
    member->busy = false;
    member->waiting = false;
    member->finished = ++finished_;
    if (member->agent && !std::ranges::contains(warm_, member)) {
        warm_.push_back(member); // evict_idle() frees it in its turn
    }
}

std::shared_ptr<Hive> Hive::create(asio::any_io_executor executor, HiveDeps deps, HiveSetup setup) {
    return std::shared_ptr<Hive>(new Hive(std::move(executor), std::move(deps), std::move(setup)));
}

Hive::Hive(asio::any_io_executor executor, HiveDeps deps, HiveSetup setup)
    : executor_(executor)
    , deps_(std::move(deps))
    , setup_(by_machine(std::move(setup)))
    , line_(std::make_unique<Line>(std::max<std::size_t>(1, setup_.width)))
    , done_(executor, 1)
    , roles_(std::make_shared<const imports::RoleCatalog>(std::move(deps_.roles))) {
}

Hive::~Hive() {
    for (const auto& [name, m] : members_) {
        if (!m->saved.empty()) {
            std::error_code ec;
            fs::remove(m->saved, ec);
        }
    }
}

std::size_t Hive::running() const {
    std::scoped_lock lock(mu_);
    return running_;
}

std::size_t Hive::known() const {
    std::scoped_lock lock(mu_);
    return members_.size();
}

std::size_t Hive::resident() const {
    std::scoped_lock lock(mu_);
    return static_cast<std::size_t>(std::ranges::count_if(
        members_, [](const auto& kv) { return kv.second->agent != nullptr; }));
}

void Hive::use(Compactor& compactor) {
    std::scoped_lock lock(mu_);
    deps_.compactor = &compactor;
}

void Hive::use(CompactPolicy policy) {
    std::scoped_lock lock(mu_);
    setup_.compact = policy;
}

void Hive::use(imports::InstructionSet instructions) {
    const std::scoped_lock lock(mu_);
    setup_.instructions = std::move(instructions);
}

void Hive::use(std::vector<imports::SkillDef> skills) {
    const std::scoped_lock lock(mu_);
    setup_.skills = std::move(skills);
}

std::shared_ptr<const imports::RoleCatalog> Hive::roles() {
    const std::scoped_lock lock(roles_mutex_);
    auto fresh = setup_.fresh_roles ? setup_.fresh_roles() : std::nullopt;
    if (fresh) {
        roles_ = std::make_shared<const imports::RoleCatalog>(std::move(*fresh));
    }
    return roles_;
}

void Hive::cancel_locked(const std::shared_ptr<Member>& member) {
    if (member->agent) {
        member->agent->cancel();
    }
    if (member->agent && !member->waiting) {
        return;
    }
    member->cancel_requested = true;
    if (!member->files.empty()) {
        deps_.ownership.release(member->name); // it has changed nothing: free now
    }
    if (member->agent) { // in line for a slot, which may be long in coming: it leaves the line
        asio::post(member->agent->strand(), [self = shared_from_this(), member] {
            member->leave_line.emit(asio::cancellation_type::terminal);
        });
    }
}

void Hive::cancel_all() {
    std::scoped_lock lock(mu_);
    for (const auto& [name, m] : members_) {
        if (m->busy) { // busy includes queued for a slot and mid-spawn
            cancel_locked(m);
        }
    }
}

asio::awaitable<void> Hive::shutdown() {
    {
        std::scoped_lock lock(mu_);
        closing_ = true; // a background task admitted from here on starts cancelled
    }
    cancel_all();
    const auto pending = [this] {
        const std::scoped_lock lock(mu_);
        return background_ > 0;
    };
    while (pending()) {
        if (auto [cancelled] = co_await done_.async_receive(asio::as_tuple(asio::use_awaitable));
            cancelled) {
            co_return;
        }
    }
}

LocalTool Hive::send_tool(std::string sender) {
    LocalTool t;
    t.def.name = "send";
    t.def.description =
        "Write to a running agent by name, to \"main\" or to \"all\": read at its next tool "
        "boundary, never an interruption. For collisions, contract changes, and where the real bug "
        "is.";
    t.def.schema = boost::json::object{
        {"type", "object"},
        {"properties",
         boost::json::object{{"to", boost::json::object{{"type", "string"}}},
                             {"text", boost::json::object{{"type", "string"}}}}},
        {"required", boost::json::array{"to", "text"}},
    };
    t.parallel_safe = true;
    // Weak: members' tool sets hold this tool and the hive holds the members.
    t.run = [weak = weak_from_this(), sender = std::move(sender)](const provider::ToolCall& call,
                                                                  const CallContext& /*ctx*/) {
        auto self = weak.lock();
        if (!self) {
            return ready(error(call, "send: the session's agents have shut down"));
        }
        auto to = arg_string(call.args, "to");
        auto text = arg_string(call.args, "text");
        if (to.empty()) {
            return ready(error(
                call, "send needs {\"to\": \"main\" | \"<agent>\" | \"all\", \"text\": \"…\"}"));
        }
        return tell(std::move(self), call.id, sender, std::move(to), std::move(text));
    };
    return t;
}

asio::awaitable<CallOutcome> Hive::tell(std::shared_ptr<Hive> self,
                                        std::string call,
                                        std::string from,
                                        std::string to,
                                        std::string text) {
    const auto box = self->deps_.post.box(from);
    auto sent = self->deps_.post.send(from, to, text);
    if (!sent) {
        co_return CallOutcome{provider::ToolResult{call, sent.error(), true}};
    }
    // How often main wrote to this one since it last said anything; a member that writes was heard.
    const auto in_vain = [&] {
        const std::scoped_lock lock(self->mu_);
        if (const auto at = self->members_.find(to);
            from == "main" && at != self->members_.end() && !at->second->waiting) {
            // "At its next tool boundary" may be long away: said, with the way out.
            if (const auto step = std::chrono::steady_clock::now() - at->second->step_since();
                step >= kStepShown) {
                *sent +=
                    std::format(". It is at one step (a reply or a command) for {}; task {{id: "
                                "\"{}\", stop: true}} ends it",
                                format_duration(step),
                                to);
            }
        }
        if (const auto me = self->members_.find(from); me != self->members_.end()) {
            me->second->unanswered = 0;
        }
        const auto it = self->members_.find(to);
        return from == "main" && it != self->members_.end() ? ++it->second->unanswered : 0;
    }();
    if (in_vain <= kFreeMessages || !box || !box->empty()) { // mail it has not read yet is news
        co_return CallOutcome{provider::ToolResult{call, *sent}};
    }
    // It has the message; main has nothing to go on before it hears something. Told in words that
    // the report comes by itself, a model asked eight times in a row, a turn of both each time.
    asio::steady_timer pause(co_await asio::this_coro::executor);
    const auto until = std::chrono::steady_clock::now() + kNewsWait;
    while (box->empty() && std::chrono::steady_clock::now() < until) {
        pause.expires_after(std::chrono::milliseconds{100});
        co_await pause.async_wait(asio::use_awaitable); // an Esc ends it
    }
    co_return CallOutcome{provider::ToolResult{
        call,
        std::format("{}. It is at work and reports by itself: this answer waited for news",
                    *sent)}};
}

LocalTool Hive::task_tool() {
    LocalTool t;
    t.def.name = "task";
    t.def.description =
        "Run an agent; its final report is the result. Two or more in one reply, or one while "
        "others run, go to the background: each report arrives as mail. id: a follow-up to an "
        "agent you started. A "
        "worker edits only files_owned or its worktree; explore and review read, and may own "
        "one report file.";
    t.def.schema = task_schema();
    t.parallel_safe = true; // agents own disjoint files, so siblings may run side by side
    t.own_bound = true;     // the gate holds them to the width: one step's tasks all start
    t.run = [weak = weak_from_this()](const provider::ToolCall& call, const CallContext& ctx) {
        auto self = weak.lock();
        if (!self) {
            return ready(error(call, "task: the session's agents have shut down"));
        }
        return task_holding(std::move(self), call, ctx);
    };
    return t;
}

asio::awaitable<CallOutcome> Hive::task_holding(std::shared_ptr<Hive> self,
                                                const provider::ToolCall& call,
                                                const CallContext& ctx) {
    co_return co_await self->task(call, ctx);
}

void Hive::background_ended() {
    {
        const std::scoped_lock lock(mu_);
        if (--background_ > 0 || !closing_) {
            return;
        }
    }
    done_.try_send(boost::system::error_code{}); // shutdown() waits for the last one
}

std::string Hive::still_at_work() const {
    const std::scoped_lock lock(mu_);
    std::string names;
    for (const auto& [name, m] : members_) {
        if (m->busy) {
            names += names.empty() ? name : ", " + name;
        }
    }
    return names.empty() ? std::string("nobody else at work") : "still at work: " + names;
}

struct Hive::Watch {
    asio::steady_timer timer;
    std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
    bool over = false;

    explicit Watch(const asio::any_io_executor& ex) : timer(ex) {}
};

asio::awaitable<void> Hive::watch(std::shared_ptr<Hive> self,
                                  std::shared_ptr<Member> member,
                                  std::string parent,
                                  std::shared_ptr<Watch> watching) {
    auto limit = self->setup_.long_step;
    for (auto step = watching->began; !watching->over;) {
        // Every long_step at least: one that went on after a warning may hang at its next step.
        watching->timer.expires_at(
            std::min(step + limit, std::chrono::steady_clock::now() + self->setup_.long_step));
        (void)co_await watching->timer.async_wait(asio::as_tuple(asio::use_awaitable));
        const auto now = std::chrono::steady_clock::now();
        const auto [waiting, since] = [&] {
            const std::scoped_lock lock(self->mu_);
            return std::pair{member->waiting, member->step_since()};
        }();
        if (watching->over) {
            co_return;
        }
        if (waiting) {
            step = now; // for a slot: no step of its own yet
            continue;
        }
        if (since > step) { // it went on: another step
            step = since;
            limit = self->setup_.long_step;
            continue;
        }
        if (now < step + limit) {
            continue; // the same step, told about already
        }
        if (!self->deps_.post.send(
                "lol",
                parent,
                std::format("{0} is at one step (a reply or a command) for {1}. A long build or a "
                            "queue is fine; if nothing it does should take that long, task {{id: "
                            "\"{0}\", stop: true}} ends it",
                            member->name,
                            format_duration(now - step)))) {
            co_return; // nobody to tell
        }
        limit *= 2;
    }
}

std::expected<std::string, std::string> Hive::stop(const std::string& id) {
    if (id == "all") {
        cancel_all();
        return "stopping every agent; each report says what it left";
    }
    const std::scoped_lock lock(mu_);
    const auto it = members_.find(id);
    if (it == members_.end() || !it->second->busy) {
        return std::unexpected(std::format("{} is not running: nothing to stop", id));
    }
    cancel_locked(it->second);
    return std::format(
        "stopping {0}; its report says what it left, and task {{id: \"{0}\", prompt}} "
        "goes on from there",
        id);
}

struct Hive::Awaited {
    Done news; // one waiting signal is enough: who receives it looks at everything
    std::optional<Report> report; // under mu_, as `left`: the report goes one way or the other
    bool left = false;            // the call went on without it

    explicit Awaited(const asio::any_io_executor& ex) : news(ex, 1) {}

    void ring() { news.try_send(boost::system::error_code{}); }
};

asio::awaitable<std::optional<Hive::Report>>
Hive::await_report(std::shared_ptr<Member> member, std::shared_ptr<Awaited> awaited, Mailbox* box) {
    const auto listening = box != nullptr ? box->listen([awaited] { awaited->ring(); }) : nullptr;
    for (bool stopped = false;;) {
        if ((co_await asio::this_coro::cancellation_state).cancelled() !=
            asio::cancellation_type::none) {
            // An Esc: the agent stops too, and the call still says what it left.
            co_await asio::this_coro::reset_cancellation_state(asio::disable_cancellation());
            stopped = true;
            const std::scoped_lock lock(mu_);
            if (member->busy) {
                cancel_locked(member);
            }
        }
        {
            const std::scoped_lock lock(mu_);
            if (awaited->report) {
                co_return std::move(awaited->report);
            }
            // Not for what agents say to main: that would be a turn of main's for each word.
            if (!stopped && box != nullptr && (box->user_waits() || box->count("lol") > 0)) {
                awaited->left = true;
                ++unreported_;
                co_return std::nullopt;
            }
        }
        (void)co_await awaited->news.async_receive(asio::as_tuple(asio::use_awaitable));
    }
}

asio::awaitable<void> Hive::run_beside(std::shared_ptr<Hive> self,
                                       std::shared_ptr<Member> member,
                                       std::unique_ptr<Turn> turn,
                                       std::string brief,
                                       std::string parent,
                                       std::shared_ptr<void> held,
                                       std::shared_ptr<Awaited> awaits) {
    // Both on the member's strand: `over` is set and the timer cancelled where it waits.
    const auto watching = std::make_shared<Watch>(member->agent->strand());
    asio::co_spawn(member->agent->strand(), watch(self, member, parent, watching), asio::detached);
    Report report;
    try {
        report = co_await self->run_member(member, std::move(turn), std::move(brief));
    } catch (const std::exception& e) { // a fault of lol's own: this agent's end, not lol's
        report.text = std::format("agent {} failed inside lol: {}", member->name, e.what());
        self->rest(member);
        self->deps_.observer.on_agent(
            member->name, member->role, AgentPhase::failed, member->models.front(), member->files);
    }
    watching->over = true;
    watching->timer.cancel();
    const bool answers = [&] {
        const std::scoped_lock lock(self->mu_);
        if (!awaits || awaits->left) {
            return false;
        }
        awaits->report = std::move(report);
        return true;
    }();
    if (answers) {
        held.reset(); // before main goes on: it expects nothing more
        awaits->ring();
        self->background_ended();
        co_return;
    }
    // Who is still out, so main knows without asking what it can give the next slice to, or that
    // every report is in.
    const auto text = std::format("{} ({}):\n{}",
                                  report.ok ? "finished" : "stopped early",
                                  self->still_at_work(),
                                  report.text);
    if (!self->deps_.post.send(member->name, parent, text)) {
        // The parent left (its run ended): the report still reaches the session log.
        self->deps_.observer.on_mail(member->name, parent, "undelivered: " + text);
    }
    {
        const std::scoped_lock lock(self->mu_);
        --self->unreported_;
    }
    held.reset(); // the report is in the parent's box: nothing more to wait for
    self->background_ended();
}

std::optional<std::string> Hive::worktree_refusal_locked(std::string_view worktree,
                                                         const Member* self) const {
    std::set<std::string_view> live(opening_.begin(), opening_.end());
    for (const auto& [n, m] : members_) {
        // A restack holds the worktree too: git merges into it meanwhile.
        if (m.get() != self && (m->busy || m->restacking) && !m->worktree.empty()) {
            live.insert(m->worktree);
        }
    }
    if (live.contains(worktree)) {
        return std::format("worktree {} is in use by another worker: one worker per worktree; give "
                           "this one another name, or a follow-up to that worker",
                           worktree);
    }
    if (live.size() >= setup_.max_worktrees) {
        std::string names;
        for (auto w : live) {
            names += names.empty() ? std::string(w) : ", " + std::string(w);
        }
        return std::format("{} worktrees are live ({}), the cap: each costs a full build dir and a "
                           "cold build. Run this one in the checkout, or after one of them lands",
                           live.size(),
                           names);
    }
    return std::nullopt;
}

std::expected<void, std::string> Hive::take_files(Member& member) {
    if (member.files.empty()) {
        return {};
    }
    auto shared = deps_.ownership.claim(member.name, member.files);
    if (!shared) {
        return std::unexpected(std::move(shared.error()));
    }
    member.shared = std::move(*shared);
    return {};
}

std::string
Hive::unique_name_locked(std::string_view role, std::string_view label, bool of_repo) const {
    // A name is one word: `send {to}` and `@name` in the REPL end it at a space.
    const auto one_word = [](std::string_view text) {
        std::string out(text);
        std::ranges::replace_if(
            out, [](unsigned char c) { return std::isspace(c) != 0 || std::iscntrl(c) != 0; }, '-');
        return out;
    };
    const auto own = one_word(role);
    // A role somebody wrote is known by its name; many workers run at once, and say what they hold.
    if (of_repo && !std::ranges::contains(kOwnNames, own) &&
        !std::ranges::contains(kBuiltinRoles, own) && !members_.contains(own)) {
        return own;
    }
    const auto base = label.empty() ? own : std::format("{}:{}", own, one_word(label));
    if (!members_.contains(base) && !label.empty()) {
        return base;
    }
    for (int n = 1;; ++n) {
        auto name = std::format("{}:{}", base, n);
        if (!members_.contains(name)) {
            return name;
        }
    }
}

asio::awaitable<Environment> Hive::environment() {
    {
        std::scoped_lock lock(mu_);
        if (!env_ && setup_.environment) {
            env_ = setup_.environment;
        }
        if (env_) {
            co_return *env_;
        }
    }
    auto probed = co_await probe_environment(deps_.shell, deps_.cwd, {}, {});
    std::scoped_lock lock(mu_);
    if (!env_) {
        env_ = std::move(probed);
    }
    co_return *env_;
}

void Hive::build(const std::shared_ptr<Member>& member) {
    if (member->advises) {
        static NoTools none;
        member->tools = std::make_unique<ToolSet>(none, std::vector<LocalTool>{});
    }
    std::vector<LocalTool> local{send_tool(member->name)};
    // A read-only agent that owns a report file writes that one file: the edit tier, bounded by
    // its claim.
    const bool reports = member->read_only && !member->files.empty();
    auto& base = member->read_only && !reports && deps_.read_only_tools != nullptr
                     ? *deps_.read_only_tools
                     : deps_.tools;
    if (!member->advises) {
        member->tools = std::make_unique<ToolSet>(base, std::move(local));
    }
    member->tools->deny({"set_models", "done_when"});
    member->tools->refuse("ask", std::string{kWorkerAsk}); // main talks to the user (017)
    // Only main spawns (decision 015): one place sees every agent, and the width holds.
    member->tools->refuse("task",
                          "only main spawns agents: ask main for one with send {\"to\": \"main\", "
                          "\"text\": \"need an agent for <what, which files>\"}");
    if (member->read_only && !reports) {
        member->tools->deny({"edit", "write", "pr_write"});
    }
    if (reports) {
        member->tools->deny({"pr_write"});
    }
    // A worker with no files and no worktree can write nowhere: what it cannot use is not offered.
    if (!member->read_only && !member->plans && member->files.empty()) {
        member->tools->deny({"edit", "write", "pr_write"});
    }
    if (member->plans) {
        member->tools->deny({"pr_write"}); // a plan lands through the coordinator, as files
    }
    if (member->role_def != nullptr && !member->role_def->tools.empty()) {
        std::set<std::string, std::less<>> allowed(member->role_def->tools.begin(),
                                                   member->role_def->tools.end());
        allowed.insert("send");
        allowed.insert("batch"); // holds only calls the role may make: each is checked
        member->tools->allow_only(std::move(allowed));
    }
    AgentSpec spec;
    spec.name = member->name;
    spec.role = member->role;
    spec.models = member->models;
    spec.content_failover = member->content_failover;
    auto system = split_volatile(member->system); // what one of a role wrote to the cache, all read
    spec.system = std::move(system.stable);
    spec.system_tail = std::move(system.tail);
    spec.max_tokens = setup_.max_tokens;
    spec.window = setup_.window;
    spec.compact = setup_.compact;
    spec.reported = [](std::string_view text) { return text.contains("Status:"); };
    if (member->advises) {
        spec.reported = [](std::string_view text) { return !text.empty(); };
    } else {
        spec.instructions = setup_.instructions;
    }
    spec.session = setup_.session;
    spec.thinking = member->thinking;
    Services services{deps_.model,
                      *member->tools,
                      deps_.observer,
                      member->cwd,
                      deps_.scratch_dir,
                      member->inbox,
                      deps_.commands,
                      deps_.compactor,
                      [m = member.get()] { return Pins{.goal = m->brief}; }};
    member->agent = std::make_unique<Agent>(executor_, std::move(spec), std::move(services));
}

namespace {

// A history saved as JSON lines (one provider message each), back as messages.
std::expected<std::vector<provider::Message>, std::string> parse_history(std::string_view text) {
    std::vector<provider::Message> history;
    while (!text.empty()) {
        const auto line = next_piece(text, '\n');
        if (line.empty()) {
            continue;
        }
        auto m = provider::parse_message(line);
        if (!m) {
            return std::unexpected(m.error().message);
        }
        history.push_back(std::move(*m));
    }
    return history;
}

std::expected<std::string, std::string> read_all(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::unexpected(std::format("{} is gone", path.string()));
    }
    return std::string(std::istreambuf_iterator<char>(in), {});
}

std::expected<provider::Messages, std::string> load_history(const fs::path& saved) {
    const auto text = read_all(saved);
    if (!text) {
        return std::unexpected(text.error());
    }
    auto history = parse_history(*text);
    if (!history) {
        return std::unexpected("it does not parse: " + history.error());
    }
    return std::move(*history);
}

// A saved history holds the user's prompts and tool output: 0600, in a directory only its owner
// may list.
bool save_history(const fs::path& path, const provider::Messages& history) {
    std::string text;
    for (const auto& message : history) {
        text += boost::json::serialize(provider::to_json(message));
        text += '\n';
    }
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) {
        return false;
    }
    fs::permissions(path.parent_path(), fs::perms::owner_all, fs::perm_options::replace, ec);
    return !ec && tools::write_private(path, text).has_value();
}

void remove_file(const fs::path& path) {
    std::error_code ec;
    fs::remove(path, ec); // gone already is as good
}

template <typename F>
asio::awaitable<std::invoke_result_t<F>> call_now(F f) {
    co_return f();
}

// `f()` on the blocking pool, never on an agent's strand or the I/O thread; inline without one.
// The caller resumes on its own executor.
template <typename F>
asio::awaitable<std::invoke_result_t<F>> on_blocking(const asio::any_io_executor& blocking, F f) {
    if (!blocking) {
        co_return f();
    }
    co_return co_await asio::co_spawn(
        asio::make_strand(blocking), call_now(std::move(f)), asio::use_awaitable);
}

} // namespace

asio::awaitable<std::expected<void, std::string>> Hive::reload(std::shared_ptr<Member> member) {
    // Busy (the caller took it), so no eviction touches it; mu_ only for the fields a spill's
    // writer still checks. Reading and parsing run on the blocking pool.
    std::shared_ptr<const provider::Messages> parked;
    fs::path saved;
    {
        std::scoped_lock lock(mu_);
        if (member->agent) {
            co_return std::expected<void, std::string>{};
        }
        parked = member->parked;
        saved = member->saved;
    }
    std::expected<provider::Messages, std::string> history;
    if (parked) { // its file is still being written
        history = *parked;
    } else {
        history = co_await on_blocking(deps_.blocking, [saved] { return load_history(saved); });
    }
    if (!history) {
        co_return std::unexpected(std::format(
            "agent {}: its saved history {}: {}", member->name, saved.string(), history.error()));
    }
    {
        std::scoped_lock lock(mu_); // build reads the compactor and policy use() may change
        build(member);
        if (auto ok = member->agent->restore(std::move(*history), member->prefix); !ok) {
            co_return std::unexpected(ok.error());
        }
        member->parked.reset();
        saved = std::exchange(member->saved, {});
    }
    if (!saved.empty()) {
        // A spill still being written removes its own file when it sees this.
        co_await on_blocking(deps_.blocking, [saved] { remove_file(saved); });
    }
    co_return std::expected<void, std::string>{};
}

asio::awaitable<void> Hive::evict_idle() {
    // A spill: the history (its messages shared, not copied), taken under the lock, then written
    // on the blocking pool. Until its file is complete it stays on the member, so a follow-up
    // meanwhile goes on from memory, never from half a file.
    struct Spill {
        std::shared_ptr<Member> member;
        std::shared_ptr<const provider::Messages> history;
        fs::path path;
    };

    std::vector<Spill> spills;
    {
        std::scoped_lock lock(mu_);
        while (warm_.size() > kWarmMembers) {
            auto m = std::move(warm_.front());
            warm_.pop_front();
            if (m->busy || !m->agent) {
                continue;
            }
            auto parked = std::make_shared<const provider::Messages>(m->agent->history());
            // A path of its own per spill: a late writer never touches a newer spill's file.
            m->saved = deps_.scratch_dir / "agents" /
                       (setup_.id.empty() ? std::string("session") : file_slug(setup_.id)) /
                       std::format("{}-{}.jsonl", file_slug(m->name), ++spills_);
            m->parked = parked;
            m->prefix = m->agent->prefix();
            m->agent.reset();
            m->tools.reset();
            spills.push_back(Spill{std::move(m), std::move(parked), {}});
            spills.back().path = spills.back().member->saved;
        }
    }
    for (auto& s : spills) {
        const bool written =
            co_await on_blocking(deps_.blocking, [path = s.path, history = s.history] {
                return save_history(path, *history);
            });
        bool stale = false;
        {
            std::scoped_lock lock(mu_);
            if (s.member->parked != s.history) {
                stale = true; // reloaded meanwhile: this file is nobody's
            } else if (written) {
                s.member->parked.reset(); // on disk now: the memory goes
            } else {
                s.member->saved.clear(); // it stays in memory rather than lose its context
            }
        }
        if (stale || !written) {
            co_await on_blocking(deps_.blocking, [path = s.path] { remove_file(path); });
        }
    }
    // Past kIdleMembers evicted ones, the oldest are forgotten: a follow-up by name then names
    // the live ones. A spill still being written is let go (its writer removes the file).
    std::vector<fs::path> forgotten;
    {
        std::scoped_lock lock(mu_);
        std::vector<std::shared_ptr<Member>> idle;
        for (const auto& [name, m] : members_) {
            if (!m->busy && !m->restacking && !m->agent && !m->hold) {
                idle.push_back(m);
            }
        }
        if (idle.size() > kIdleMembers) {
            std::ranges::sort(idle, {}, &Member::finished);
            idle.resize(idle.size() - kIdleMembers);
            for (const auto& m : idle) {
                if (!m->parked && !m->saved.empty()) {
                    forgotten.push_back(m->saved);
                }
                m->parked.reset();
                members_.erase(m->name);
            }
        }
    }
    for (const auto& path : forgotten) {
        co_await on_blocking(deps_.blocking, [path] { remove_file(path); });
    }
}

asio::awaitable<void> Hive::use_role_model(const imports::RoleDef& role,
                                           std::vector<std::string>& models) {
    // `inherit` is Claude Code's word for none of its own.
    if (role.model.empty() || role.model == "inherit") {
        co_return;
    }
    const auto asked = std::format("{}: model \"{}\"", role.path, role.model);
    bool missed = false;
    {
        const std::scoped_lock lock(mu_);
        missed = unmatched_.contains(asked);
    }
    // Missed before: matched against the lists as they are now, not read again for each spawn.
    const auto id =
        missed ? deps_.resolver.resolve(role.model) : co_await deps_.resolver.find(role.model);
    if (id && deps_.resolver.may_run_on(*id, role.model)) {
        lead_with(models, *id);
        co_return;
    }
    {
        const std::scoped_lock lock(mu_);
        if (!unmatched_.insert(asked).second) {
            co_return;
        }
    }
    deps_.observer.on_notice(
        id ? std::format(
                 "{} is only in another profile, {}: {} runs it", asked, *id, models.front())
           : std::format("{} matches nothing served here: {} runs it", asked, models.front()));
}

asio::awaitable<std::expected<Hive::Unstarted, std::string>>
Hive::spawn(const boost::json::object& args) {
    auto role = arg_string(args, "role");
    if (role.empty()) {
        role = "worker";
    }
    const auto catalog = roles();
    // Shares the catalog's life: a role file edited later changes no member spawned before.
    const auto* found = catalog->find(role);
    const auto role_def = found == nullptr
                              ? std::shared_ptr<const imports::RoleDef>{}
                              : std::shared_ptr<const imports::RoleDef>(catalog, found);
    if (role_def == nullptr && std::ranges::find(kBuiltinRoles, role) == kBuiltinRoles.end()) {
        std::string known = "worker, explore, review, plan, advisor";
        for (const auto& r : catalog->roles) {
            known += ", " + r.name;
        }
        co_return std::unexpected(std::format("unknown role {}; roles: {}", role, known));
    }
    const bool plans = role == "plan" && role_def == nullptr;
    const bool advises = role == "advisor" && role_def == nullptr;
    auto thinking = thinking_of(args);
    if (!thinking) {
        co_return std::unexpected(std::move(thinking.error()));
    }
    auto asked = files_owned_of(args);
    if (!asked) {
        co_return std::unexpected(std::move(asked.error()));
    }
    auto files = std::move(*asked);
    const bool read_only = read_only_role(role);
    if (advises && !files.empty()) {
        co_return std::unexpected("role advisor touches nothing: give it no files_owned");
    }
    if (read_only && (files.size() > 1 || std::ranges::any_of(files, [](const std::string& f) {
                          return f.find_first_of("*?[{") != std::string::npos || f.ends_with('/');
                      }))) {
        co_return std::unexpected(std::format(
            "role {} is read-only: files_owned may name one report file it writes its findings "
            "to (a path, no glob), nothing else",
            role));
    }
    if (plans && std::ranges::any_of(files, [](const std::string& g) {
            return !g.starts_with("docs/plans/") || g.contains("..");
        })) {
        co_return std::unexpected(
            "role plan writes plans only: files_owned must be under docs/plans/");
    }
    if (plans && files.empty()) {
        files.emplace_back(kPlanFiles);
    }
    if (std::ranges::any_of(files, [](const std::string& g) { return g.contains(".."); })) {
        co_return std::unexpected("files_owned never leaves the checkout: no `..`");
    }

    // Where it runs: a worktree of its own (its PR's branch), or the checkout.
    auto worktree = arg_string(args, "worktree");
    fs::path cwd = deps_.cwd;
    std::shared_ptr<void> hold;          // tells pruning a live agent works in the worktree
    std::optional<Reservation> reserved; // the worktree's place under the cap, until spawned
    if (!worktree.empty()) {
        if (read_only) {
            co_return std::unexpected(std::format(
                "role {} is read-only: a worktree is for a worker that lands its PR there", role));
        }
        if (plans) {
            co_return std::unexpected("role plan writes in the main checkout: no worktree");
        }
        if (deps_.worktrees == nullptr) {
            co_return std::unexpected("worktrees are not available in this session");
        }
        if (setup_.scrub && setup_.scrub(worktree) != worktree) {
            co_return std::unexpected("the worktree name holds a key: it would be published as the "
                                      "name of its branch; pick another");
        }
        // Checked and reserved under one lock: parallel spawns never pass the cap together, nor
        // open one worktree twice. The reservation ends with this spawn; by then the member is
        // live (busy) itself, or the spawn failed.
        {
            std::scoped_lock lock(mu_);
            if (auto refused = worktree_refusal_locked(worktree, nullptr)) {
                co_return std::unexpected(std::move(*refused));
            }
            opening_.insert(worktree);
        }
        reserved.emplace(*this, worktree);
        auto opened = co_await deps_.worktrees->open(worktree);
        if (!opened) {
            co_return std::unexpected(std::format("worktree {}: {}", worktree, opened.error()));
        }
        cwd = opened->path;
        hold = std::move(opened->hold);
    }
    // Claims are kept relative to the repo root: one in a worktree is under its directory, so it
    // never meets a claim in the checkout or in another worktree.
    std::string prefix;
    if (cwd != deps_.cwd) {
        prefix = deps_.ownership.relative(cwd);
    }
    std::vector<std::string> claimed;
    for (const auto& g : files) {
        claimed.push_back(prefix.empty() ? g : std::format("{}/{}", prefix, g));
    }
    if (!worktree.empty() && claimed.empty()) {
        claimed.push_back(prefix); // its PR is the whole worktree
    }

    auto member = std::make_shared<Member>();
    member->role = role;
    member->files = claimed;
    for (const auto& e :
         deps_.ledger != nullptr ? deps_.ledger->entries() : std::vector<PrEntry>{}) {
        if (e.state == "merged") {
            member->landed.insert(e.number); // a namesake's, before a resume
        }
    }
    member->cwd = cwd;
    member->worktree = worktree;
    member->hold = std::move(hold);
    member->read_only = read_only;
    member->plans = plans;
    member->advises = advises;
    member->role_def = role_def;
    member->thinking = *thinking;

    // Named by role and what it holds: its worktree (its PR), its files, or what it looks into.
    std::string label;
    if (!worktree.empty()) {
        label = worktree;
    } else if (!files.empty() && !read_only) {
        label = owned_label(cwd, files);
    } else if (read_only || role_def != nullptr) {
        label = arg_string(args, "topic");
        label = label.empty() ? topic_of(arg_string(args, "prompt")) : glob_label(label);
    }

    // Name and entry in one step, so two concurrent spawns never pick the same name; busy until
    // its first run ends, so no follow-up slips in meanwhile.
    {
        std::scoped_lock lock(mu_);
        member->name = unique_name_locked(role, label, role_def != nullptr);
        member->busy = true;
        members_[member->name] = member;
    }
    // Until run_member takes it: any way out of here, an Esc too, lets it go.
    Unstarted held(*this, member, true);
    // Before anything below waits: tasks of one reply claim in the order main wrote them.
    if (auto ok = take_files(*member); !ok) {
        co_return std::unexpected(std::move(ok.error()));
    }

    // Models: an explicit `model`, then the role file's, then the staff's list for the role.
    const auto kind = job_of(*member);
    const auto pick = arg_string(args, "model");
    member->content_failover =
        pick == kStrong ? deps_.staff.strong_user_chain() : deps_.staff.user_chain_length(kind);
    member->models = pick == kStrong ? deps_.staff.strong() : deps_.staff.models_for(kind);
    if (!pick.empty() && pick != kStrong && pick != kCheap) {
        co_await deps_.staff.read_lists_for(pick);
        auto job = deps_.staff.for_job(pick, kind);
        if (!job) {
            co_return std::unexpected(std::format("model {}: {}", pick, job.error()));
        }
        name_model(member->models, job->ref, advises);
        member->content_failover = 1; // the one model named for this task
        member->note = std::move(job->note);
    } else if (role_def != nullptr) {
        const auto before = member->models.size();
        co_await use_role_model(*role_def, member->models);
        if (member->models.size() > before) {
            member->content_failover = 1; // the one model named by the role file
        }
    }

    // An advisor's whole context is prompts/advisor.md and main's brief: no repo, no environment.
    if (advises) {
        member->system = setup_.advisor_brief;
        member->inbox = deps_.post.join(member->name);
        const std::scoped_lock lock(mu_);
        build(member);
        if (member->cancel_requested) {
            member->agent->cancel();
        }
        co_return held;
    }
    // Its system prompt: prompts/subagent.md with its own facts and its own model.
    auto env = co_await environment();
    env.model = member->models.front();
    env.cwd = member->cwd.string();
    env.staff = role;
    env.scratchpad = deps_.scratchpad.string();
    auto why = arg_string(args, "why");
    if (why.empty()) {
        why = "not stated by the coordinator: infer it from the task, and say so in your report";
    }
    // Without files_owned it writes nowhere (every write is refused), but in its own worktree.
    // What it owns, less what stays with others: the roster may only sum those paths up.
    const auto less =
        member->shared.empty() ? std::string{} : std::format(" (but {})", member->shared);
    auto shown = read_only && !files.empty()
                     ? std::format("{} only: your report file. Write your findings there; your "
                                   "final message is a few lines that point to it",
                                   files.front())
                 : !files.empty()    ? join(files, ", ") + less
                 : !worktree.empty() ? std::string("every file of your worktree")
                                     : std::string("none: you are read-only, report what you find");
    auto roster = deps_.ownership.roster(member->name);
    auto where = worktree.empty()
                     ? std::string("none")
                     : std::format("{} (branch lol/{}), at {}", prefix, worktree, cwd.string());
    std::string instructions;
    std::string skills;
    {
        const std::scoped_lock lock(mu_); // use() may change them meanwhile
        instructions = setup_.instructions ? setup_.instructions->render() : std::string{};
        skills = member_skills(setup_.skills, plans);
    }
    if (instructions.empty()) {
        instructions = "(none found)";
    }
    if (skills.empty()) {
        skills = "(none)";
    }
    const auto environment_text = env.render();
    std::array vars{prompt::Var{"role", member->role},
                    prompt::Var{"why", why},
                    prompt::Var{"files_owned", shown},
                    prompt::Var{"roster", roster},
                    prompt::Var{"worktree", where},
                    prompt::Var{"environment", environment_text},
                    prompt::Var{"project_instructions", instructions},
                    prompt::Var{"skills_index", skills}};
    auto rendered = prompt::render(setup_.brief_template, vars);
    if (!rendered) {
        co_return std::unexpected("subagent prompt: " + rendered.error().message);
    }
    member->system = setup_.scrub ? setup_.scrub(*rendered) : std::move(*rendered);
    member->inbox = deps_.post.join(member->name);
    {
        std::scoped_lock lock(mu_); // use() may change the compactor and policy meanwhile
        build(member);
        if (member->cancel_requested) {
            member->agent->cancel(); // Esc arrived while it was being built: it never starts
        }
    }
    if (!read_only && !plans) {
        deps_.staff.worked(member->models.front()); // whoever judges is of another family
    }
    if (!plans) { // who plans, and for how much at most, is told as it begins
        say_price(*member);
    }
    co_return held;
}

asio::awaitable<std::string> Hive::head_of(fs::path tree) {
    const auto head = co_await deps_.shell.run("git rev-parse --verify -q HEAD", std::move(tree));
    co_return head && head->exit_code == 0 ? std::string(trim_chars(head->output, " \r\n"))
                                           : std::string{};
}

asio::awaitable<std::string> Hive::pr_report(std::shared_ptr<Member> member, std::string body) {
    if (deps_.ledger == nullptr) {
        co_return body;
    }
    const auto sha = co_await head_of(member->cwd);
    auto own = deps_.ledger->entries();
    const auto here = [&](const PrEntry& e) { return same_commit(sha, e.head_sha); };
    const auto told = [&](const PrEntry& e) {
        return e.state == "merged" && member->landed.contains(e.number);
    };
    const bool at_head = std::ranges::any_of(own, here);
    // The forge moves a head itself (its update button, `pr_write merge`), and the worktree has no
    // such commit: then the last PR it opened.
    std::erase_if(own, [&](const PrEntry& e) {
        return at_head ? !here(e) : e.by != member->name || told(e);
    });
    if (!at_head && own.size() > 1) {
        own.erase(own.begin(), own.end() - 1);
    }
    std::string prs;
    for (const auto& e : own) {
        if (e.state == "merged") {
            const std::scoped_lock lock(mu_);
            member->hold.reset();
        }
        if (told(e)) {
            continue; // the work of this round is not in it
        }
        prs += std::format("{}PR {}", prs.empty() ? "" : "\n", ledger_line(e));
        if (e.state == "merged") {
            member->landed.insert(e.number);
        }
    }
    if (prs.empty()) {
        co_return body; // no PR of its head: what it says is all there is
    }
    // Work left over (partial, blocked): the cause and what collided stay whole beside the PR.
    const auto status = status_line(body);
    if (!at_head || outcome(body) != "done") { // or work that is in no PR yet
        co_return std::format("{}\n\n{}", prs, body);
    }
    // Done: its status line, and what lol itself noted (an audit, an unbacked claim), stay.
    const auto notes = body.find("\n\nlol: ");
    co_return std::format(
        "{}\n{}{}", prs, status, notes == std::string::npos ? std::string{} : body.substr(notes));
}

std::string Hive::unbacked(const Member& member, std::string_view report) const {
    if (deps_.commands == nullptr) {
        return {};
    }
    const auto unbacked = unbacked_claims(report, member.name, deps_.commands->last(kClaimRecords));
    if (unbacked.empty()) {
        return {};
    }
    return std::format("\n\nlol: {} reports these passed, but no run of them by {} exited 0 in "
                       "this session, so they are not accepted: {}",
                       member.name,
                       member.name,
                       join(unbacked, ", "));
}

std::uint64_t Hive::last_call() const {
    const auto last =
        deps_.commands != nullptr ? deps_.commands->last(1) : std::vector<CommandRecord>{};
    return last.empty() ? 0 : last.back().seq;
}

bool Hive::ran_commands(std::string_view agent, std::uint64_t since) const {
    if (deps_.commands == nullptr) {
        return true;
    }
    // Tools that write nowhere, or only where the agent's claim lets them.
    static constexpr std::array<std::string_view, 11> kNoCommand{
        "read", "grep", "glob", "edit", "write", "todo", "send", "skill", "web", "ask", "pr"};
    const auto records = deps_.commands->last(CommandLog::kRecordsKept);
    if (!records.empty() && records.front().seq > since + 1) {
        return true; // its first calls are off the log: not known
    }
    return std::ranges::any_of(records, [&](const CommandRecord& r) {
        return r.seq > since && r.agent == agent && !std::ranges::contains(kNoCommand, r.tool);
    });
}

bool Hive::first_told(const std::string& path, std::uint64_t bytes) {
    const std::scoped_lock lock(mu_);
    auto [it, fresh] = told_.try_emplace(path, bytes);
    return fresh || std::exchange(it->second, bytes) != bytes;
}

std::string Hive::close_mail(const Member& member) {
    deps_.post.leave(member.name);
    std::string out;
    for (const auto& m : member.inbox ? member.inbox->drain() : std::vector<Mail>{}) {
        out += out.empty() ? std::format("\n\nlol: mail {} never read:", member.name) : "";
        out += std::format("\n- from {}: {}", m.from, m.text);
    }
    return out;
}

asio::awaitable<Hive::Report>
Hive::run_member(std::shared_ptr<Member> member, std::unique_ptr<Turn> turn, std::string brief) {
    const auto not_started = [&](const std::string& why) {
        auto text = std::format("agent {} {}{}", member->name, why, close_mail(*member));
        rest(member);
        return Report{std::move(text), false};
    };
    const std::string kDropped = "cancelled before it started";
    const auto dropped = [&] {
        const std::scoped_lock lock(mu_);
        return member->cancel_requested;
    };
    if (dropped()) {
        co_return not_started(kDropped);
    }
    // A stop ends its wait; one just as its turn came counts too: its files may be another's by
    // now.
    if (!co_await turn->comes(member->leave_line.slot()) || dropped()) {
        co_return not_started(kDropped);
    }

    struct Running {
        Hive& hive;

        explicit Running(Hive& h) : hive(h) {
            const std::scoped_lock lock(hive.mu_);
            ++hive.running_;
        }

        Running(const Running&) = delete;
        Running& operator=(const Running&) = delete;
        Running(Running&&) = delete;
        Running& operator=(Running&&) = delete;

        ~Running() {
            const std::scoped_lock lock(hive.mu_);
            --hive.running_;
        }
    };

    std::optional<Running> counted{std::in_place, *this};
    {
        std::scoped_lock lock(mu_);
        member->busy = true;
        member->waiting = false;
        member->started = std::chrono::steady_clock::now();
        // Two branches live at once: what a worktree is for. Marked on both.
        if (!member->worktree.empty()) {
            for (const auto& [n, m] : members_) {
                if (m != member && m->busy && !m->worktree.empty()) {
                    m->beside = true;
                    member->beside = true;
                }
            }
        }
    }
    deps_.observer.on_agent(
        member->name, member->role, AgentPhase::start, member->agent->model(), member->files);
    // `bash` can write anywhere (read-only roles too): snapshot the tree to audit after.
    std::optional<TreeState> before;
    const auto t0 = std::chrono::steady_clock::now();
    const auto usage_before = member->agent->usage();
    const auto writes_before = deps_.ownership.writes();
    const auto calls_before = last_call();

    std::optional<TurnEnd> finished;
    std::string internal_error;
    member->brief = brief;
    try {
        if (!member->advises) { // it can touch nothing: no audit
            before = co_await tree_state(deps_.shell, member->cwd);
        }
        finished = co_await asio::co_spawn(
            member->agent->strand(), member->agent->run(std::move(brief)), asio::use_awaitable);
    } catch (const std::exception& e) {
        internal_error = e.what();
    }
    // An Esc reached this coroutine too: every await below would throw, and the member would keep
    // its files and its place on the roster. It has stopped; what is left is its cleanup.
    const bool cancelled =
        (co_await asio::this_coro::cancellation_state).cancelled() != asio::cancellation_type::none;
    co_await asio::this_coro::reset_cancellation_state(asio::disable_cancellation());
    // It reads no more mail: a `send` from here on is refused, not "delivered" into a box nobody
    // reads, and what came after its last tool call goes into its report.
    const auto unread = close_mail(*member);
    std::string body;
    const bool stopped = finished ? finished->status == TurnEnd::Status::cancelled : cancelled;
    if (stopped) {
        body = "cancelled before it finished";
    } else if (!finished) {
        body = std::format("failed: internal error: {}", internal_error);
    } else if (finished->status == TurnEnd::Status::failed) {
        body = "failed: " + finished->text;
        if (!finished->reported.empty()) {
            body += "\n\nReported before that:\n" + finished->reported;
        }
    } else {
        body = finished->text.empty() ? "(the agent ended without a report)" : finished->text;
    }
    // One that lol had to stop did not finish: main would take its slice for done.
    const bool ended =
        finished && finished->status == TurnEnd::Status::end_turn && !finished->stopped;
    // `blocked` names a cause outside of it: a key, a collision.
    bool passed = ended && (outcome(body) == "done" || outcome(body) == "blocked");
    if (ended && !member->read_only) {
        const auto rejected = unbacked(*member, body);
        passed = passed && rejected.empty();
        body += rejected;
    }
    body += unread;

    // Diff the tree against the set and report, not block (05 § Limits).
    const auto after =
        member->advises ? TreeState{} : co_await tree_state(deps_.shell, member->cwd);
    if (!before) {
        before = after; // stopped before it ran (or advised): nothing to blame it for
    }
    auto changes = co_await changes_between(deps_.shell,
                                            deps_.ownership,
                                            member->name,
                                            !member->files.empty(),
                                            *before,
                                            after,
                                            writes_before);
    if (!ran_commands(member->name, calls_before)) {
        changes.outside.clear(); // its edits were held to its set, and it ran nothing else
    }
    if (!changes.outside.empty()) {
        // One in another live agent's set says whose it is, and that agent hears of it at once:
        // it would edit on from what it read before.
        std::vector<std::string> named;
        std::map<std::string, std::vector<std::string>, std::less<>> theirs;
        for (const auto& [path, owner] : changes.outside) {
            named.push_back(owner ? std::format("{} (in {}'s set)", path, *owner) : path);
            if (owner && first_told(path, entry_fingerprint(after.top / path))) {
                theirs[*owner].push_back(path);
            }
        }
        body += std::format("\n\nlol: files changed outside {}'s set while it ran, not by "
                            "another agent's edit: {}",
                            member->name,
                            some_of(named));
        for (const auto& [owner, paths] : theirs) {
            const auto text =
                std::format("a command changed files in your set while {} ran: {}. If "
                            "it was none of yours, read them again before you go on",
                            member->name,
                            some_of(paths));
            if (!deps_.post.send("lol", owner, text)) {
                // It has just stopped: the report above names the files all the same.
                deps_.observer.on_mail("lol", owner, "undelivered: " + text);
            }
        }
    }
    if (!ended && !(stopped && changes.inside.empty())) {
        // It died in the middle of its slice: what it left is there, and nobody is on it.
        body += "\n\nlol: ";
        if (!member->files.empty()) {
            body += changes.inside.empty()
                        ? std::string("it changed nothing in its files; they are free again. ")
                        : std::format("it left changes, maybe half done, in {}; its files are free "
                                      "again. ",
                                      some_of(changes.inside));
        }
        body += std::format("task {{id: \"{}\", prompt}} goes on with all it knows, or give the "
                            "slice to another",
                            member->name);
    }
    if (ended && !member->worktree.empty()) {
        body = co_await pr_report(member, std::move(body));
        bool alone = false;
        {
            std::scoped_lock lock(mu_);
            alone = !member->beside;
        }
        if (alone) {
            body += std::format("\n\nlol: no other branch was in flight while {} ran, so its "
                                "worktree was not needed: one PR runs in the checkout, without a "
                                "second build dir and a cold build",
                                member->name);
        }
    }
    const auto& u = member->agent->usage();
    auto tokens = (u.in - usage_before.in) + (u.out - usage_before.out) +
                  (u.cache_read - usage_before.cache_read);
    deps_.observer.on_agent(member->name,
                            member->role,
                            ended ? AgentPhase::done : AgentPhase::failed,
                            member->agent->model(),
                            member->files);
    auto report = std::format("agent {} · {} tok · {}\n{}",
                              member->name,
                              tokens,
                              format_duration(std::chrono::steady_clock::now() - t0),
                              body);
    {
        const std::scoped_lock lock(mu_);
        member->summary = std::string(utf8_prefix(report, kSummaryBytes));
        member->ended = ended;
        member->passed = passed;
        member->reported = last_call();
    }
    rest(member);
    counted.reset(); // after it rests: a hive that runs nothing has nobody busy
    co_await evict_idle();
    co_return Report{std::move(report), ended};
}

bool Hive::names_file_of(const Member& member, std::string_view text) const {
    const auto root = deps_.ownership.root().generic_string() + "/";
    while (!text.empty()) {
        const auto end = std::min(text.find_first_of(" \t\r\n"), text.size());
        auto word = trim_chars(text.substr(0, end), "`'\"()[]{}<>,;*");
        text.remove_prefix(std::min(text.size(), end + 1));
        word.remove_prefix(word.starts_with(root) ? root.size() : word.starts_with("./") ? 2 : 0);
        word = trim_chars(word.substr(0, word.find(':')), "/"); // `src/a.cpp:3`
        if (word.find_first_of("./") != std::string_view::npos &&
            deps_.ownership.covers(member.files, word)) {
            return true;
        }
    }
    return false;
}

bool Hive::failed_last(const Member& member) const {
    if (deps_.commands == nullptr) {
        return true; // not known counts
    }
    if (!member.ended) {
        return false; // an Esc, or its model was gone: that says nothing of what it can do
    }
    if (!member.passed) {
        return true;
    }
    // A test or a build of main's came out red since, or a reviewer found something, in a file of
    // its own: not what another worker broke. In a worktree of its own files are named from there.
    const bool apart = !member.worktree.empty();
    if (std::ranges::any_of(
            deps_.commands->last(CommandLog::kRecordsKept), [&](const CommandRecord& r) {
                return r.seq > member.reported && r.agent == "main" && r.tool == "bash" &&
                       r.exit_code != 0 && tools::is_heavy(r.command, {}) &&
                       (names_file_of(member, r.output) ||
                        (apart && names_file_of(member, r.command)));
            })) {
        return true;
    }
    const std::scoped_lock lock(mu_);
    return std::ranges::any_of(members_, [&](const auto& kv) {
        const auto& m = *kv.second;
        if (m.role != "review" || m.busy || m.finished < member.finished) {
            return false;
        }
        const auto found = findings_in(m.summary);
        return !found.empty() &&
               (names_file_of(member, found) || (apart && names_file_of(member, m.brief)));
    });
}

std::string_view Hive::job_of(const Member& member) {
    // An advisor answers a hard question: the planner's (strongest) model.
    return member.advises                     ? std::string_view{"plan"}
           : member.read_only || member.plans ? std::string_view{member.role}
                                              : std::string_view{"worker"};
}

void Hive::escalate(Member& member) {
    const std::string from{member.agent->model()};
    const auto models = deps_.staff.models_for("plan");
    if (!deps_.staff.picked(from) || models.front() == from) {
        return; // the user's choice, or nothing above it
    }
    member.escalated = true;
    member.note.clear(); // of the model that main named: another one runs
    member.models = models;
    member.agent->use_models(models);
    deps_.staff.worked(models.front());
    const auto price = deps_.staff.far_dearer(models.front());
    deps_.observer.on_notice(std::format("{} failed its check {} times on {}: {} takes over{}",
                                         member.name,
                                         kFailedChecks,
                                         from,
                                         models.front(),
                                         price.empty() ? price : std::format(" ({})", price)));
}

asio::awaitable<std::expected<void, std::string>> Hive::restaff(std::shared_ptr<Member> member,
                                                                std::string pick) {
    // Without a word it stays where it is; where failed checks have brought it, also on `cheap`,
    // which a plan's cell says in each call.
    if (pick.empty() || (pick == kCheap && member->escalated)) {
        co_return std::expected<void, std::string>{};
    }
    auto models = member->models;
    std::size_t user_chain = 0;
    if (pick == kCheap) {
        const auto job = job_of(*member);
        const auto mix = deps_.staff.seats_for(job);
        auto seats = mix;
        if (member->role_def != nullptr) {
            co_await use_role_model(*member->role_def, seats);
        }
        if (seats != mix) {
            seats.resize(1); // its file's model, and no other
        }
        if (std::ranges::contains(seats, member->agent->model())) {
            co_return std::expected<void, std::string>{};
        }
        user_chain = deps_.staff.user_chain_length(job);
        models = deps_.staff.models_for(job); // takes a seat: asked for only when it moves
        if (member->role_def != nullptr) {
            const auto before = models.size();
            co_await use_role_model(*member->role_def, models);
            if (models.size() > before) {
                user_chain = 1; // its file's model, and no other
            }
        }
    } else if (pick == kStrong) {
        models = deps_.staff.strong();
        user_chain = deps_.staff.strong_user_chain();
    } else {
        co_await deps_.staff.read_lists_for(pick);
        if (const auto meant = deps_.staff.named(pick);
            meant && meant->ref == member->agent->model()) {
            co_return std::expected<void, std::string>{};
        }
        auto job =
            deps_.staff.for_job(pick, member->advises || member->plans ? "plan" : member->role);
        if (!job) {
            co_return std::unexpected(std::format("model {}: {}", pick, job.error()));
        }
        name_model(models, job->ref, member->advises);
        user_chain = 1; // the one model named for this task
        member->note = std::move(job->note);
    }
    if (models.front() == member->agent->model()) {
        co_return std::expected<void, std::string>{};
    }
    member->content_failover = user_chain;
    member->models = models;
    if (!member->read_only && !member->plans) {
        deps_.staff.worked(models.front());
    }
    member->agent->use_models(std::move(models));
    say_price(*member);
    co_return std::expected<void, std::string>{};
}

void Hive::say_price(const Member& member) {
    const auto& model = member.models.front();
    const auto price = deps_.staff.far_dearer(model);
    if (price.empty()) {
        return;
    }
    {
        const std::scoped_lock lock(mu_);
        if (!priced_.insert(model).second) {
            return;
        }
    }
    deps_.observer.on_notice(std::format("{} runs on {}: {}", member.name, model, price));
}

void Hive::merged(PrEntry entry) {
    {
        std::scoped_lock lock(mu_);
        if (closing_ || deps_.worktrees == nullptr || entry.head_sha.empty()) {
            return;
        }
        ++background_; // shutdown waits for it
    }
    // As of this merge: two branches built on a PR that landed before share its commits, and that
    // makes no stack. One that lands while this job waits for its turn landed after.
    Worktrees::MergedPr pr{.head = entry.head_sha, .landed_before = {}};
    for (const auto& e :
         deps_.ledger != nullptr ? deps_.ledger->entries() : std::vector<PrEntry>{}) {
        if (e.number != entry.number && e.state == "merged" && !e.head_sha.empty()) {
            pr.landed_before.push_back(e.head_sha);
        }
    }
    asio::co_spawn(executor_,
                   restack_all(shared_from_this(), std::move(entry), std::move(pr)),
                   asio::detached);
}

asio::awaitable<void>
Hive::restack_all(std::shared_ptr<Hive> self, PrEntry entry, Worktrees::MergedPr merged) {
    // Whatever happens below, shutdown() is told this job is over: it waits for exactly as many.
    try {
        co_await self->restack_each(entry, merged);
    } catch (const std::exception& e) {
        self->deps_.observer.on_notice(std::format(
            "#{} merged; following it in the worktrees failed: {}", entry.number, e.what()));
    }
    self->background_ended();
}

asio::awaitable<void> Hive::restack_each(const PrEntry& entry, const Worktrees::MergedPr& merged) {
    // Each worktree once, with who hears of it: the worker at work in it, else the last one there.
    struct Tree {
        std::shared_ptr<Member> member;
        bool busy = false;
    };

    // An idle one is held (restacking) from the snapshot until its merge is done: nobody starts
    // editing the branch while git merges into it.
    std::map<std::string, Tree, std::less<>> trees;
    {
        std::scoped_lock lock(mu_);
        for (const auto& [name, m] : members_) {
            if (m->worktree.empty()) {
                continue;
            }
            const bool held = m->busy || m->restacking; // another merge's restack has it
            if (auto& t = trees[m->worktree];
                !t.member || std::pair{held, m->finished} > std::pair{t.busy, t.member->finished}) {
                t = Tree{m, held};
            }
        }
        for (auto& [worktree, t] : trees) {
            t.busy = t.busy || opening_.contains(worktree); // a worker is on its way there
            t.member->restacking = t.member->restacking || !t.busy;
        }
    }

    struct Release {
        Hive& hive;
        std::map<std::string, Tree, std::less<>>& trees;

        Release(Hive& h, std::map<std::string, Tree, std::less<>>& t) : hive(h), trees(t) {}

        Release(const Release&) = delete;
        Release& operator=(const Release&) = delete;
        Release(Release&&) = delete;
        Release& operator=(Release&&) = delete;

        ~Release() {
            std::scoped_lock lock(hive.mu_);
            for (auto& [worktree, t] : trees) {
                if (!t.busy) {
                    t.member->restacking = false;
                }
            }
        }
    } release{*this, trees};

    for (const auto& [worktree, t] : trees) {
        const auto& name = t.member->name;
        std::string text;
        if (t.busy) {
            // Never merged under a worker mid-edit: it merges at a point of its own choosing.
            text = std::format("#{} merged into {}: if your branch is built on it, merge first "
                               "its last head {} (yours may have an earlier one), then origin/{}, "
                               "at a clean point (all committed), then push",
                               entry.number,
                               entry.base,
                               entry.head_sha,
                               entry.base);
        } else {
            auto done = co_await deps_.worktrees->restack(t.member->cwd, entry.base, merged);
            if (done && done->starts_with("not stacked")) {
                // By its head, or by who opened it: the forge may have moved the head.
                bool landed = same_commit(co_await head_of(t.member->cwd), entry.head_sha);
                std::vector<Member*> there;
                const std::scoped_lock lock(mu_);
                for (const auto& [n, m] : members_) {
                    if (m->worktree == worktree) {
                        landed = landed || n == entry.by;
                        there.push_back(m.get());
                    }
                }
                for (auto* m : there) {
                    if (landed) {
                        m->hold.reset(); // its own PR landed: pruning may have the worktree
                    }
                }
                continue;
            }
            text = done ? std::format("#{} merged into {}: your branch has {}; push it",
                                      entry.number,
                                      entry.base,
                                      *done)
                        : std::format("#{} merged into {}, but your branch could not follow it: {}",
                                      entry.number,
                                      entry.base,
                                      done.error());
        }
        if (!deps_.post.send("lol", name, text) &&
            !deps_.post.send("lol", "main", std::format("{}: {}", name, text))) {
            deps_.observer.on_notice(std::format("{}: {}", name, text));
        }
    }
}

asio::awaitable<CallOutcome> Hive::task(const provider::ToolCall& call, const CallContext& ctx) {
    auto prompt = arg_string(call.args, "prompt");
    if (const auto* s = call.args.if_contains("stop");
        s != nullptr && s->is_bool() && s->get_bool()) {
        const auto id = arg_string(call.args, "id");
        if (id.empty()) {
            co_return error(call, "task {stop: true} needs the id of the agent to end, or \"all\"");
        }
        const auto stopped = stop(id);
        co_return stopped ? CallOutcome{provider::ToolResult{call.id, *stopped}}
                          : error(call, stopped.error());
    }
    if (prompt.empty()) {
        co_return error(call, "task needs a prompt: the brief for the agent");
    }
    // Two or more in one reply, or one while others are out, go to the background whatever they
    // ask: main stays reachable, and each report wakes it as it lands instead of waiting for the
    // slowest.
    bool background = ctx.same_tool >= 2;
    if (const auto* b = call.args.if_contains("background"); b != nullptr && b->is_bool()) {
        background = background || b->get_bool();
    }
    {
        const std::scoped_lock lock(mu_);
        background = background || unreported_ > 0;
    }
    const auto thinking = thinking_of(call.args);
    if (!thinking) {
        co_return error(call, thinking.error());
    }

    std::shared_ptr<Member> member;
    std::optional<Unstarted> taken; // until run_member has it
    bool spawned = false;           // not a follow-up
    std::string brief;
    if (auto id = arg_string(call.args, "id"); !id.empty()) {
        bool running = id == "all";
        if (!running) {
            std::scoped_lock lock(mu_);
            auto it = members_.find(id);
            if (it == members_.end()) {
                std::string names;
                for (const auto& [n, m] : members_) {
                    names += names.empty() ? n : ", " + n;
                }
                co_return error(
                    call,
                    std::format("no agent {}; known: {}", id, names.empty() ? "none" : names));
            }
            if (it->second->restacking) {
                co_return error(call,
                                std::format("{} is having its base merged into its branch after a "
                                            "merged PR; its report of that arrives as mail: send "
                                            "the follow-up after it",
                                            id));
            }
            running = it->second->busy;
            if (running && deps_.post.box(id) == nullptr) { // it reads no more mail
                co_return error(call,
                                std::format("{} has just ended, and its work is being looked over: "
                                            "its report comes at once. Send the follow-up after it",
                                            id));
            }
            if (!running) {
                // A follow-up in a worktree makes that worktree live again: the cap holds here too.
                if (!it->second->worktree.empty()) {
                    if (auto refused =
                            worktree_refusal_locked(it->second->worktree, it->second.get())) {
                        co_return error(call, std::move(*refused));
                    }
                }
                member = it->second;
                member->busy = true; // taken under the lookup lock: the next call is mail
                member->waiting = true;
                member->unanswered = 0; // here, not as its run begins: main may write before that
                taken.emplace(*this, member, false);
                deps_.post.attach(member->name, member->inbox); // read once its run begins
                std::erase(warm_, member);                      // at most kWarmMembers + 1 long
                // A new turn: the last one's Esc is spent. One arriving from here on counts.
                member->cancel_requested = false;
                if (member->agent) {
                    member->agent->clear_cancel();
                }
            }
        }
        if (member) {
            if (auto ok = take_files(*member); !ok) { // another agent has them by now
                co_return error(call, std::format("agent {} could not start: {}", id, ok.error()));
            }
            // An Esc during the reload ends this call: the member is let go, never left busy.
            std::expected<void, std::string> back;
            try {
                back = co_await reload(member);
            } catch (const std::exception& e) {
                back = std::unexpected(std::format("agent {}: not reloaded: {}", id, e.what()));
            }
            if (!back) {
                co_return error(call, back.error());
            }
        }
        if (running) { // read at its next tool boundary
            co_return co_await tell(
                shared_from_this(), call.id, std::string(ctx.agent), id, prompt);
        }
        brief = prompt; // it keeps its context; the follow-up is just the next user turn
        if (!member->worktree.empty() && !member->hold) {
            // Its PR landed and its worktree was let go: joined again, or made fresh if it is gone.
            auto opened = co_await deps_.worktrees->open(member->worktree);
            if (!opened) {
                co_return error(call,
                                std::format("worktree {}: {}", member->worktree, opened.error()));
            }
            {
                const std::scoped_lock lock(mu_);
                member->hold = std::move(opened->hold);
            }
            brief = std::format("lol: your PR landed, so your worktree was let go; it is open "
                                "again on lol/{}, maybe a fresh branch: look at it first.\n\n{}",
                                member->worktree,
                                prompt);
        }
        if (!member->shared.empty()) { // its system prompt says who held what when it was spawned
            brief = std::format("lol: {}: not yours to edit.\n\n{}", member->shared, brief);
        }
        // Per call: a follow-up without `thinking` is back on the tier and role default.
        member->thinking = *thinking;
        member->agent->use_thinking(*thinking); // between its runs: it is not busy
        const std::string ran_on{member->agent->model()};
        if (auto ok = co_await restaff(member, arg_string(call.args, "model")); !ok) {
            co_return error(call, ok.error());
        }
        // Another model than before is main's own answer to a failure: that one starts anew.
        if (member->agent->model() != ran_on) {
            member->failed = 0;
            member->escalated = false;
        } else if (!member->read_only && failed_last(*member) &&
                   ++member->failed == kFailedChecks) {
            escalate(*member);
        }
    } else {
        auto fresh = co_await spawn(call.args);
        if (!fresh) {
            co_return error(call, fresh.error());
        }
        spawned = true;
        taken.emplace(std::move(*fresh));
        member = taken->member();
        brief = prompt;
        if (member->plans) { // a repo's own `plan` role brings its own brief
            brief = setup_.plan_brief + "\n\n" + prompt;
        }
        if (member->role_def != nullptr && !member->role_def->body.empty()) {
            brief = member->role_def->body + "\n\n" + prompt;
        }
    }

    // Asked for, but the model will not get it (the router sends reasoning only to one that
    // reasons): said once, here.
    auto notes = std::exchange(member->note, {});
    notes += notes.empty() ? "" : "\n";
    if (thinking->value_or(provider::Reasoning::off) != provider::Reasoning::off) {
        const auto& model = member->models.front();
        if (const auto limits = co_await deps_.model.limits(model); limits.reasons != true) {
            notes += std::format("thinking ignored: {} does not reason\n", model);
        }
    }
    // What main has to know of the files it named, a line each. Read before the agent runs: from
    // then on the member is its own. One in the foreground shares with nobody, as it runs alone,
    // and its report says what was not there.
    std::string about_files;
    if (background && !member->shared.empty()) {
        about_files = "\n" + member->shared;
    }
    if (const auto asked = files_owned_of(call.args);
        background && spawned && asked && !member->read_only && !member->plans) {
        if (const auto missing = missing_paths(member->cwd, *asked); !missing.empty()) {
            about_files += "\nno such path yet: " + some_of(missing);
        }
    }
    taken->hand_over();
    {
        std::scoped_lock lock(mu_);
        ++background_;
        unreported_ += background ? 1U : 0U;
        member->busy = true; // no follow-up may slip in before its run starts
        if (closing_) {
            member->agent->cancel(); // admitted after shutdown's sweep: never left running
        }
    }
    auto parent = std::string(ctx.agent);
    const auto box = deps_.post.box(parent);
    auto held = box ? Mailbox::expect(box) : nullptr;
    const auto awaited = background ? nullptr : std::make_shared<Awaited>(executor_);
    // It takes its place in the line here, in main's order. A slice under way goes first: what is
    // left of it waits longest, and its prompt cache goes cold. Then what others' slices hang on, a
    // reader's findings or a plan; then the rest as main wrote them.
    const int rank = !spawned ? 0 : member->read_only || member->plans ? 1 : 2;
    asio::co_spawn(member->agent->strand(),
                   run_beside(shared_from_this(),
                              member,
                              std::make_unique<Turn>(*line_, member->agent->strand(), rank),
                              std::move(brief),
                              parent,
                              std::move(held),
                              awaited),
                   asio::detached);
    if (awaited) {
        if (auto report = co_await await_report(member, awaited, box.get())) {
            co_return CallOutcome{
                provider::ToolResult{call.id, notes + std::move(report->text), !report->ok}};
        }
    }
    co_return CallOutcome{provider::ToolResult{
        call.id,
        // Read right when main decides what to do next: a model that is not told so here watches
        // its workers, a turn a look.
        std::format(
            "{}started agent {} in the background. Its report wakes you: never poll it, ask "
            "for it or read its files meanwhile. With nothing else of yours to do, end your "
            "turn: the run goes on. New facts for it: task {{id: \"{}\", prompt}}.{}{}",
            notes,
            member->name,
            member->name,
            awaited ? " You waited for it until now, but there is word for you: see to that first."
                    : "",
            about_files)}};
}

} // namespace lol::agent
