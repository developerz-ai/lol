#include "lol/agent/subagents.hpp"

#include "lol/agent/ask.hpp"
#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/prompt/render.hpp"
#include "lol/store/heavy.hpp"
#include "lol/tools/fs.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/strand.hpp>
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

constexpr std::string_view kPlanFiles = "docs/plans/**";

bool read_only_role(std::string_view role) {
    return role == "explore" || role == "review" || role == "advisor";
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
                   "worker (default) | explore | review | plan | advisor (no tools, no repo: "
                   "advice from the brief alone) | a repo role"}}},
             {"prompt", str},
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
             {"background",
              boost::json::object{{"type", "boolean"},
                                  {"description", "return at once; the report comes as mail"}}},
         }},
        {"required", boost::json::array{"prompt"}},
    };
}

std::string arg_string(const boost::json::object& args, std::string_view key) {
    if (const auto* v = args.if_contains(key); v != nullptr && v->is_string()) {
        return std::string(v->get_string());
    }
    return {};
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

std::string join(const std::vector<std::string>& items, std::string_view sep) {
    std::string out;
    for (const auto& i : items) {
        if (!out.empty()) {
            out += sep;
        }
        out += i;
    }
    return out;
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

std::string_view trim_chars(std::string_view s, std::string_view chars) {
    while (!s.empty() && chars.contains(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && chars.contains(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

// The next `sep`-separated piece of `rest`, which moves past it; views into the caller's text.
std::string_view next_piece(std::string_view& rest, char sep) {
    const auto end = rest.find(sep);
    const auto piece = rest.substr(0, end);
    rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1);
    return piece;
}

// The literal directories of a glob: `src/net/**` → `src/net`.
std::string glob_label(std::string_view glob) {
    glob = glob.substr(0, glob.find_first_of("*?[{"));
    while (glob.ends_with('/')) {
        glob.remove_suffix(1);
    }
    return std::string(glob);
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

// One line of a final report, trimmed.
std::string_view status_line(std::string_view report) {
    while (!report.empty()) {
        if (auto line = trim_chars(next_piece(report, '\n'), " \t\r");
            line.starts_with("Status:")) {
            return line;
        }
    }
    return {};
}

// The `Ran:` entries of a report: `<command> → <result>`, one per line or `;`-separated.
std::vector<std::pair<std::string, std::string>> ran_claims(std::string_view report) {
    std::vector<std::pair<std::string, std::string>> out;
    bool in_ran = false;
    for (auto rest = report; !rest.empty();) {
        auto line = trim_chars(next_piece(rest, '\n'), " \t\r");
        if (line.starts_with("Ran:")) {
            in_ran = true;
            line.remove_prefix(4);
        } else if (in_ran) {
            // The report's next field: `Assumed:`, `Not done:`, `Collisions:`.
            const auto colon = line.find(':');
            const bool field = colon != std::string_view::npos && colon > 0 && colon < 12 &&
                               std::isupper(static_cast<unsigned char>(line.front())) != 0;
            if (line.empty() || line.starts_with("```") || field) {
                in_ran = false;
                continue;
            }
        } else {
            continue;
        }
        for (auto items = line; !items.empty();) {
            auto item = next_piece(items, ';');
            auto arrow = item.find("→");
            auto width = std::string_view{"→"}.size();
            if (arrow == std::string_view::npos) {
                arrow = item.find("->");
                width = 2;
            }
            if (arrow == std::string_view::npos) {
                continue;
            }
            auto cmd = trim_chars(item.substr(0, arrow), " \t`-*");
            std::string result;
            for (const char c : item.substr(arrow + width)) {
                result += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            if (!cmd.empty()) {
                out.emplace_back(std::string(cmd), std::move(result));
            }
        }
    }
    return out;
}

// Does a `Ran:` result say the command passed? A zero count of failures (`12 passed, 0 failed`,
// `0 errors`) says so; any other mention of a failure or an error does not.
bool claims_pass(std::string_view result) {
    std::string rest(result);
    bool zero_failures = false;
    for (const std::string_view zero :
         {"0 failed", "0 failures", "0 failure", "0 errors", "0 error"}) {
        for (auto at = rest.find(zero); at != std::string::npos; at = rest.find(zero, at + 1)) {
            if (at == 0 || std::isdigit(static_cast<unsigned char>(rest[at - 1])) == 0) {
                rest.replace(at, zero.size(), " ");
                zero_failures = true;
            }
        }
    }
    if (rest.contains("fail") || rest.contains("error")) {
        return false;
    }
    return zero_failures || std::ranges::any_of(
                                std::array<std::string_view, 6>{
                                    "pass", "ok", "exit 0", "exit=0", "green", "succeed"},
                                [&](std::string_view w) { return rest.contains(w); });
}

// The words of a plain command (no quotes, see ran_exactly), without the wrappers that do not
// change what it runs (`heavy`, `time`, `nice`, `env`, `VAR=value`).
std::vector<std::string_view> command_words(std::string_view command) {
    std::vector<std::string_view> words;
    for (auto rest = command; !rest.empty();) {
        if (auto word = next_piece(rest, ' '); !word.empty()) {
            words.push_back(word);
        }
    }
    auto first = words.begin();
    while (first != words.end() && (*first == "heavy" || *first == "time" || *first == "nice" ||
                                    *first == "env" || *first == "command" || *first == "exec" ||
                                    (first->contains('=') && !first->starts_with('-')))) {
        ++first;
    }
    return {first, words.end()};
}

// Is a bash call's recorded line, and so its exit, the claimed command's own? The shell is not
// parsed: only a plain line counts, the claimed command word for word, optionally after `cd <dir>
// &&` steps and wrappers (heavy, env), optionally ending in `2>&1`. A quote, `#`, `;`, `|`, `<`,
// `>`, a lone `&`, `$` or a backtick anywhere makes it no evidence: the worker can run the
// command plainly.
bool ran_exactly(std::string_view recorded, std::string_view claimed) {
    const auto want = command_words(claimed);
    auto line = trim_chars(recorded, " \t");
    if (constexpr std::string_view kMerged = " 2>&1"; line.ends_with(kMerged)) {
        line = trim_chars(line.substr(0, line.size() - kMerged.size()), " \t");
    }
    if (want.empty() || line.find_first_of("'\"`#;|<>$\\\n\r") != std::string_view::npos) {
        return false;
    }
    std::vector<std::string_view> steps;
    for (auto rest = line;;) {
        const auto at = rest.find('&');
        if (at == std::string_view::npos) {
            steps.push_back(rest);
            break;
        }
        if (rest.substr(at, 2) != "&&") {
            return false; // a background `&`: its exit is not waited for
        }
        steps.push_back(rest.substr(0, at));
        rest.remove_prefix(at + 2);
    }
    for (std::size_t i = 0; i + 1 < steps.size(); ++i) {
        const auto words = command_words(steps[i]);
        if (words.size() != 2 || words[0] != "cd") {
            return false; // only `cd <dir>` may come first
        }
    }
    return std::ranges::equal(command_words(steps.back()), want);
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
    std::vector<std::string> models;
    std::optional<provider::Reasoning> thinking; // `task {thinking}`; unset = tier and role
    std::string brief;  // what it works on now: its own compactions keep it word for word
    std::string system; // prompts/subagent.md, rendered at its spawn
    fs::path cwd;
    std::string worktree;       // its PR's worktree; empty = it runs in the checkout
    bool beside = false;        // another worktree member ran while it did: its worktree was needed
    std::shared_ptr<void> hold; // its worktree's live marker, for as long as the member exists
    std::string note;           // what opening its worktree left to say: in its next report
    bool read_only = false;
    bool plans = false;
    bool advises = false; // `advisor`: no tools, no repo, no audit; its brief is all it has
    std::shared_ptr<const imports::RoleDef> role_def; // null = a built-in role
    std::unique_ptr<ToolSet> tools;
    std::unique_ptr<Agent> agent; // null while evicted
    std::shared_ptr<Mailbox> inbox;
    std::string summary; // its last report, short: what stays of an evicted member
    fs::path saved;      // its history while evicted
    std::shared_ptr<const std::string> parked; // that history until its file is complete
    bool busy = false;
    int sent_back = 0;             // follow-ups: how often its work did not pass
    bool cancel_requested = false; // Esc before the agent existed: honoured once it does
    bool restacking = false;       // idle, its base being merged in: no follow-up meanwhile
    std::uint64_t finished = 0;    // when its last run ended (Hive::finished_): the oldest go first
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
        std::scoped_lock lock(hive_->mu_);
        member_->busy = false;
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

std::shared_ptr<Hive> Hive::create(asio::any_io_executor executor, HiveDeps deps, HiveSetup setup) {
    return std::shared_ptr<Hive>(new Hive(std::move(executor), std::move(deps), std::move(setup)));
}

Hive::Hive(asio::any_io_executor executor, HiveDeps deps, HiveSetup setup)
    : executor_(executor)
    , deps_(std::move(deps))
    , setup_(by_machine(std::move(setup)))
    , gate_(executor, std::max<std::size_t>(1, setup_.width))
    , done_(executor, 64)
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

void Hive::cancel_all() {
    std::scoped_lock lock(mu_);
    for (const auto& [name, m] : members_) {
        if (!m->busy) { // busy includes queued for a slot and mid-spawn
            continue;
        }
        if (m->agent) {
            m->agent->cancel();
        } else {
            m->cancel_requested = true;
        }
    }
}

asio::awaitable<void> Hive::shutdown() {
    {
        std::scoped_lock lock(mu_);
        closing_ = true; // a background task admitted from here on starts cancelled
    }
    cancel_all();
    std::size_t pending = 0;
    {
        std::scoped_lock lock(mu_);
        pending = background_started_;
        background_started_ = 0;
    }
    for (std::size_t i = 0; i < pending; ++i) {
        co_await done_.async_receive(asio::as_tuple(asio::use_awaitable));
    }
    co_await discard_unused_worktrees();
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
        auto sent = self->deps_.post.send(sender, to, text);
        return ready(sent ? CallOutcome{provider::ToolResult{call.id, *sent}}
                          : error(call, sent.error()));
    };
    return t;
}

LocalTool Hive::task_tool() {
    LocalTool t;
    t.def.name = "task";
    t.def.description =
        "Run an agent; its final report is the result. Two or more in one reply run in the "
        "background, each report arriving as mail. id: a follow-up to an agent you started. A "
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

asio::awaitable<void> Hive::run_background(std::shared_ptr<Hive> self,
                                           std::shared_ptr<Member> member,
                                           std::string brief,
                                           std::string parent,
                                           std::shared_ptr<void> held) {
    auto report = co_await self->run_member(member, std::move(brief));
    auto sent = self->deps_.post.send(member->name, parent, "finished:\n" + report.text);
    if (!sent) {
        // The parent left (its run ended): the report still reaches the session log.
        self->deps_.observer.on_mail(member->name, parent, "undelivered: " + report.text);
    }
    held.reset(); // the report is in the parent's box: nothing more to wait for
    co_await self->done_.async_send(boost::system::error_code{},
                                    asio::as_tuple(asio::use_awaitable));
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

std::string Hive::unique_name_locked(std::string_view role, std::string label) {
    // A name is one word: `send {to}` and `@name` in the REPL end it at a space.
    for (auto& c : label) {
        if (std::isspace(static_cast<unsigned char>(c)) != 0 ||
            std::iscntrl(static_cast<unsigned char>(c)) != 0) {
            c = '-';
        }
    }
    auto base = label.empty() ? std::string(role) : std::format("{}:{}", role, label);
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

namespace {

// A one-line command output without its trailing newline.
std::string_view trim_line(std::string_view s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.remove_suffix(1);
    }
    return s;
}

// Splits NUL-terminated fields (git -z output).
std::vector<std::string_view> nul_fields(std::string_view text) {
    std::vector<std::string_view> out;
    while (!text.empty()) {
        auto field = text.substr(0, text.find('\0'));
        text.remove_prefix(std::min(text.size(), field.size() + 1));
        out.push_back(field);
    }
    return out;
}

} // namespace

asio::awaitable<Hive::TreeState> Hive::tree_state(fs::path cwd) {
    TreeState out;
    // Porcelain paths are relative to the checkout's root, wherever the member runs from.
    auto top = co_await deps_.shell.run("git rev-parse --show-toplevel", cwd);
    out.top = top && top->exit_code == 0 ? fs::path(std::string(trim_line(top->output))) : cwd;
    auto head = co_await deps_.shell.run("git rev-parse --verify -q HEAD", out.top);
    out.head = head && head->exit_code == 0 ? std::string(trim_line(head->output)) : std::string{};
    // -z: raw pathnames (no quoting of tabs or non-ASCII); a rename or copy, flagged in either
    // column, is `XY to\0from\0`, and both sides count.
    auto r = co_await deps_.shell.run("git status --porcelain -z --untracked-files=all", out.top);
    if (!r || r->exit_code != 0) {
        co_return out;
    }
    const auto fields = nul_fields(r->output);
    for (std::size_t i = 0; i < fields.size(); ++i) {
        const auto record = fields[i];
        if (record.size() < 4) {
            continue;
        }
        std::vector<std::string_view> paths{record.substr(3)};
        const bool moved =
            record[0] == 'R' || record[0] == 'C' || record[1] == 'R' || record[1] == 'C';
        if (moved && i + 1 < fields.size()) {
            paths.push_back(fields[++i]);
        }
        for (auto path : paths) {
            out.files.emplace(path, entry_fingerprint(out.top / path));
        }
    }
    co_return out;
}

asio::awaitable<std::vector<std::string>> Hive::committed_between(const TreeState& before,
                                                                  const TreeState& after) {
    std::vector<std::string> out;
    if (after.head.empty() || before.head == after.head) {
        co_return out;
    }
    auto from = before.head;
    if (from.empty()) {
        // The worker made the repo's first commit: everything in it is new. The empty tree's id
        // depends on the object format, so git names it.
        auto empty = co_await deps_.shell.run("git hash-object -t tree /dev/null", after.top);
        if (!empty || empty->exit_code != 0) {
            co_return out;
        }
        from = std::string(trim_line(empty->output));
    }
    // --no-renames: a rename out of an unowned path shows both its sides.
    auto r = co_await deps_.shell.run(
        std::format("git diff --no-renames --name-only -z {} {}", from, after.head), after.top);
    if (r && r->exit_code == 0) {
        for (auto f : nul_fields(r->output)) {
            if (!f.empty()) {
                out.emplace_back(f);
            }
        }
    }
    co_return out;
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
    spec.system = member->system;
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

// A saved history back as messages: from memory while its file is still being written, else
// from the file.
std::expected<std::vector<provider::Message>, std::string>
load_history(const std::shared_ptr<const std::string>& parked, const fs::path& saved) {
    auto text = parked ? std::expected<std::string, std::string>(*parked) : read_all(saved);
    if (!text) {
        return std::unexpected(text.error());
    }
    auto history = parse_history(*text);
    if (!history) {
        return std::unexpected("it does not parse: " + history.error());
    }
    return history;
}

// A saved history holds the user's prompts and tool output: 0600, in a directory only its owner
// may list.
bool write_all(const fs::path& path, const std::string& text) {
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
    std::shared_ptr<const std::string> parked;
    fs::path saved;
    {
        std::scoped_lock lock(mu_);
        if (member->agent) {
            co_return std::expected<void, std::string>{};
        }
        parked = member->parked;
        saved = member->saved;
    }
    auto history = co_await on_blocking(deps_.blocking,
                                        [parked, saved] { return load_history(parked, saved); });
    if (!history) {
        co_return std::unexpected(std::format(
            "agent {}: its saved history {}: {}", member->name, saved.string(), history.error()));
    }
    {
        std::scoped_lock lock(mu_); // build reads the compactor and policy use() may change
        build(member);
        if (auto ok = member->agent->restore(std::move(*history)); !ok) {
            co_return std::unexpected(ok.error());
        }
        member->parked.reset();
        saved = std::exchange(member->saved, {});
        if (member->cancel_requested) { // Esc while it was being read back: its turn starts stopped
            member->agent->cancel();
            member->cancel_requested = false;
        }
    }
    if (!saved.empty()) {
        // A spill still being written removes its own file when it sees this.
        co_await on_blocking(deps_.blocking, [saved] { remove_file(saved); });
    }
    co_return std::expected<void, std::string>{};
}

asio::awaitable<void> Hive::evict_idle() {
    // A spill: the history as text, taken under the lock (no I/O there), then written on the
    // blocking pool. Until its file is complete the text stays on the member, so a follow-up
    // meanwhile reloads from memory, never from half a file.
    struct Spill {
        std::shared_ptr<Member> member;
        std::shared_ptr<const std::string> text;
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
            std::string text;
            for (const auto& msg : m->agent->history()) {
                text += boost::json::serialize(provider::to_json(msg));
                text += '\n';
            }
            auto parked = std::make_shared<const std::string>(std::move(text));
            // A path of its own per spill: a late writer never touches a newer spill's file.
            m->saved = deps_.scratch_dir / "agents" /
                       (setup_.id.empty() ? std::string("session") : file_slug(setup_.id)) /
                       std::format("{}-{}.jsonl", file_slug(m->name), ++spills_);
            m->parked = parked;
            m->agent.reset();
            m->tools.reset();
            spills.push_back(Spill{std::move(m), std::move(parked), {}});
            spills.back().path = spills.back().member->saved;
        }
    }
    for (auto& s : spills) {
        const bool written = co_await on_blocking(
            deps_.blocking, [path = s.path, text = s.text] { return write_all(path, *text); });
        bool stale = false;
        {
            std::scoped_lock lock(mu_);
            if (s.member->parked != s.text) {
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
    std::vector<std::string> files;
    if (const auto* f = args.if_contains("files_owned"); f != nullptr) {
        if (!f->is_array()) {
            co_return std::unexpected("files_owned must be a list of globs");
        }
        for (const auto& g : f->get_array()) {
            if (!g.is_string()) {
                co_return std::unexpected("files_owned must be a list of globs");
            }
            files.emplace_back(g.get_string());
        }
    }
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
    std::string note;                    // what opening it left to say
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
        note = std::move(opened->note);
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
    member->cwd = cwd;
    member->worktree = worktree;
    member->hold = std::move(hold);
    member->note = std::move(note);
    member->read_only = read_only;
    member->plans = plans;
    member->advises = advises;
    member->role_def = role_def;
    member->thinking = *thinking;

    // Models: an explicit `model`, then the role file's, then the staff's list for the role.
    // An advisor answers a hard question: the planner's (strongest) model.
    member->models = deps_.staff.models_for(advises              ? std::string_view("plan")
                                            : read_only || plans ? std::string_view(role)
                                                                 : "worker");
    auto pick = arg_string(args, "model");
    if (pick.empty() && role_def != nullptr) {
        pick = role_def->model;
    }
    if (!pick.empty()) {
        auto id = deps_.resolver.resolve(pick);
        if (id) {
            std::erase(member->models, *id);
            member->models.insert(member->models.begin(), *id);
        } else if (!arg_string(args, "model").empty()) {
            co_return std::unexpected(std::format("model {}: {}", pick, id.error()));
        }
        // An unknown vendor id in a repo role file falls back to the staff (docs/idea/08).
    }

    // Named by role and what it holds: its worktree (its PR), its files, or what it looks into.
    std::string label;
    if (!worktree.empty()) {
        label = worktree;
    } else if (!files.empty() && !read_only) {
        label = glob_label(files.front());
    } else if (read_only || role_def != nullptr) {
        label = arg_string(args, "topic");
        label = label.empty() ? topic_of(arg_string(args, "prompt")) : glob_label(label);
    }

    // Name and entry in one step, so two concurrent spawns never pick the same name; busy until
    // its first run ends, so no follow-up slips in meanwhile.
    {
        std::scoped_lock lock(mu_);
        member->name = unique_name_locked(role, label);
        member->busy = true;
        members_[member->name] = member;
    }
    // Until run_member takes it: any way out of here, an Esc too, lets it go.
    Unstarted held(*this, member, true);
    if (!claimed.empty()) {
        if (auto ok = deps_.ownership.claim(member->name, claimed); !ok) {
            co_return std::unexpected(ok.error());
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
    auto shown = read_only && !files.empty()
                     ? std::format("{} only: your report file. Write your findings there; your "
                                   "final message is a few lines that point to it",
                                   files.front())
                 : !files.empty()    ? join(files, ", ")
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
        skills = imports::render_skill_index(setup_.skills);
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
    co_return held;
}

asio::awaitable<std::string> Hive::pr_report(const Member& member, std::string body) {
    if (deps_.ledger == nullptr) {
        co_return body;
    }
    auto head = co_await deps_.shell.run("git rev-parse --verify -q HEAD", member.cwd);
    if (!head || head->exit_code != 0) {
        co_return body;
    }
    const auto sha = std::string(trim_line(head->output));
    std::string prs;
    for (const auto& e : deps_.ledger->entries()) {
        if (e.head_sha.size() >= 7 && sha.size() >= 7 &&
            (sha.starts_with(e.head_sha) || e.head_sha.starts_with(sha))) {
            prs += std::format("{}PR {}", prs.empty() ? "" : "\n", ledger_line(e));
        }
    }
    if (prs.empty()) {
        co_return body; // no PR of its head: what it says is all there is
    }
    // Work left over (partial, blocked): the cause and what collided stay whole beside the PR.
    const auto status = status_line(body);
    if (!status.starts_with("Status: done")) {
        co_return std::format("{}\n\n{}", prs, body);
    }
    // Done: its status line, and what lol itself noted (an audit, an unbacked claim), stay.
    const auto notes = body.find("\n\nlol: ");
    co_return std::format("{}{}{}",
                          prs,
                          status.empty() ? "" : "\n" + std::string(status),
                          notes == std::string::npos ? std::string{} : body.substr(notes));
}

std::string Hive::unbacked_claims(const Member& member, std::string_view report) const {
    if (deps_.commands == nullptr) {
        return {};
    }
    const auto records = deps_.commands->last(kClaimRecords);
    std::vector<std::string> unbacked;
    for (const auto& [cmd, result] : ran_claims(report)) {
        if (!claims_pass(result)) {
            continue;
        }
        const bool backed = std::ranges::any_of(records, [&](const CommandRecord& r) {
            return r.agent == member.name && r.tool == "bash" && r.exit_code == 0 &&
                   ran_exactly(r.command, cmd);
        });
        if (!backed) {
            unbacked.push_back(std::format("`{}`", cmd));
        }
    }
    if (unbacked.empty()) {
        return {};
    }
    return std::format("\n\nlol: {} reports these passed, but no run of them by {} exited 0 in "
                       "this session, so they are not accepted: {}",
                       member.name,
                       member.name,
                       join(unbacked, ", "));
}

asio::awaitable<Hive::Report> Hive::run_member(std::shared_ptr<Member> member, std::string brief) {
    auto& gate = gate_;
    auto [queued] =
        co_await gate.async_send(boost::system::error_code{}, asio::as_tuple(asio::use_awaitable));
    if (queued) {
        // Esc while it waited for a slot: it holds none, so it must not give one back.
        if (!member->files.empty()) {
            deps_.ownership.release(member->name);
        }
        std::scoped_lock lock(mu_);
        member->busy = false;
        co_return Report{std::format("agent {} cancelled before it started", member->name), false};
    }

    struct Slot {
        Gate& gate;

        explicit Slot(Gate& g) : gate(g) {}

        Slot(const Slot&) = delete;
        Slot& operator=(const Slot&) = delete;
        Slot(Slot&&) = delete;
        Slot& operator=(Slot&&) = delete;

        ~Slot() {
            gate.try_receive([](boost::system::error_code) {});
        }
    } slot{gate};

    {
        std::scoped_lock lock(mu_);
        member->busy = true;
        ++running_;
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
    if (!member->files.empty()) {
        // Re-claim on a follow-up; a fresh spawn already holds it.
        if (auto claimed = deps_.ownership.claim(member->name, member->files); !claimed) {
            std::scoped_lock lock(mu_);
            member->busy = false;
            --running_;
            co_return Report{
                std::format("agent {} could not start: {}", member->name, claimed.error()), false};
        }
    }
    deps_.post.attach(member->name, member->inbox);
    deps_.observer.on_agent(
        member->name, member->role, AgentPhase::start, member->agent->model(), member->files);
    // `bash` can write anywhere (read-only roles too): snapshot the tree to audit after.
    std::optional<TreeState> before;
    const auto t0 = std::chrono::steady_clock::now();
    const auto usage_before = member->agent->usage();
    const auto writes_before = deps_.ownership.writes();

    std::optional<TurnEnd> finished;
    std::string internal_error;
    member->brief = brief;
    try {
        if (!member->advises) { // it can touch nothing: no audit
            before = co_await tree_state(member->cwd);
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
    deps_.post.leave(member->name);
    const auto unread = member->inbox ? member->inbox->drain() : std::vector<Mail>{};
    std::string body;
    if (finished ? finished->status == TurnEnd::Status::cancelled : cancelled) {
        body = "cancelled before it finished";
    } else if (!finished) {
        body = std::format("failed: internal error: {}", internal_error);
    } else if (finished->status == TurnEnd::Status::failed) {
        body = "failed: " + finished->text;
    } else {
        body = finished->text.empty() ? "(the agent ended without a report)" : finished->text;
    }
    const bool ended = finished && finished->status == TurnEnd::Status::end_turn;
    if (ended && !member->read_only) {
        body += unbacked_claims(*member, body);
    }
    if (!unread.empty()) {
        body += std::format("\n\nlol: mail {} never read:", member->name);
        for (const auto& m : unread) {
            body += std::format("\n- from {}: {}", m.from, m.text);
        }
    }

    // Diff the tree against the set and report, not block (05 § Limits). A path dirty before
    // counts when its content changed; one that became clean counts too, and so do commits.
    const auto after = member->advises ? TreeState{} : co_await tree_state(member->cwd);
    if (!before) {
        before = after; // stopped before it ran (or advised): nothing to blame it for
    }
    auto blamed = [&](std::string_view p) {
        const auto abs = after.top / std::string(p);
        // The live claim decides, as it did for each write: aliases resolve the same way.
        if (!member->files.empty() && deps_.ownership.check_write(member->name, abs)) {
            return false;
        }
        // Another agent's edit tool wrote it during this run and it still holds the bytes that
        // edit left: theirs. Changed since (a formatter, a generator), or written by a command:
        // whoever ran it, this one.
        const auto w = deps_.ownership.last_write(abs, writes_before);
        return !w || w->agent == member->name || w->landed != entry_fingerprint(abs);
    };
    // A path dirty before that still holds the same bytes changed nothing: main committed it (it
    // owns git), whatever HEAD did meanwhile.
    const auto same_bytes = [&](std::string_view p) {
        const auto was = before->files.find(p);
        return was != before->files.end() &&
               was->second == entry_fingerprint(after.top / std::string(p));
    };
    std::set<std::string, std::less<>> outside;
    for (const auto& [p, hash] : after.files) {
        auto was = before->files.find(p);
        if ((was == before->files.end() || was->second != hash) && blamed(p)) {
            outside.insert(p);
        }
    }
    for (const auto& [p, hash] : before->files) {
        if (!after.files.contains(p) && !same_bytes(p) && blamed(p)) {
            outside.insert(p);
        }
    }
    for (const auto& p : co_await committed_between(*before, after)) {
        if (!same_bytes(p) && blamed(p)) {
            outside.insert(p);
        }
    }
    if (!outside.empty()) {
        // One in another live agent's set says whose it is: theirs to check, not this one's.
        std::vector<std::string> named;
        for (const auto& p : outside) {
            if (named.size() == kAuditPaths) {
                break;
            }
            const auto owner = deps_.ownership.owner_of(after.top / p);
            named.push_back(
                owner && *owner != member->name ? std::format("{} (in {}'s set)", p, *owner) : p);
        }
        auto more = outside.size() > kAuditPaths
                        ? std::format(" and {} more", outside.size() - kAuditPaths)
                        : std::string{};
        body += std::format("\n\nlol: files changed outside {}'s set while it ran, not by "
                            "another agent's edit: {}{}",
                            member->name,
                            join(named, ", "),
                            more);
    }
    if (!member->note.empty()) {
        body += std::format("\n\nlol: worktree {}: {}", member->worktree, member->note);
        member->note.clear();
    }
    if (ended && !member->worktree.empty()) {
        body = co_await pr_report(*member, std::move(body));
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
    if (!member->files.empty()) {
        deps_.ownership.release(member->name);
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
        std::scoped_lock lock(mu_);
        member->summary = std::string(utf8_prefix(report, kSummaryBytes));
        member->busy = false;
        member->finished = ++finished_;
        warm_.push_back(member);
        --running_;
    }
    co_await evict_idle();
    co_return Report{std::move(report), ended};
}

void Hive::escalate(Member& member) {
    const std::string from{member.agent->model()};
    const auto models = deps_.staff.models_for("plan");
    if (!deps_.staff.picked(from) || models.front() == from) {
        return; // the user's choice, or nothing above it
    }
    member.models = models;
    member.agent->use_models(models);
    deps_.staff.worked(models.front());
    deps_.observer.on_notice(std::format("{} failed its check {} times on {}: {} takes over",
                                         member.name,
                                         kFailedChecks,
                                         from,
                                         models.front()));
}

void Hive::merged(PrEntry entry) {
    {
        std::scoped_lock lock(mu_);
        if (closing_ || deps_.worktrees == nullptr || entry.head_sha.empty()) {
            return;
        }
        ++background_started_; // shutdown waits for it
    }
    asio::co_spawn(executor_, restack_all(shared_from_this(), std::move(entry)), asio::detached);
}

asio::awaitable<void> Hive::restack_all(std::shared_ptr<Hive> self, PrEntry entry) {
    // Whatever happens below, shutdown() is told this job is over: it waits for exactly as many.
    try {
        co_await self->restack_each(entry);
    } catch (const std::exception& e) {
        self->deps_.observer.on_notice(std::format(
            "#{} merged; following it in the worktrees failed: {}", entry.number, e.what()));
    }
    co_await self->done_.async_send(boost::system::error_code{},
                                    asio::as_tuple(asio::use_awaitable));
}

asio::awaitable<void> Hive::restack_each(const PrEntry& entry) {
    struct Tree {
        std::shared_ptr<Member> member;
        std::string name;
        fs::path path;
        bool busy = false;
    };

    // An idle one is held (restacking) from the snapshot until its merge is done: no follow-up
    // starts editing the branch while git merges into it.
    std::vector<Tree> trees;
    {
        std::scoped_lock lock(mu_);
        for (const auto& [name, m] : members_) {
            if (!m->worktree.empty()) {
                const bool held = m->busy || m->restacking; // another merge's restack has it
                trees.push_back(Tree{m, name, m->cwd, held});
                m->restacking = m->restacking || !held;
            }
        }
    }

    struct Release {
        Hive& hive;
        std::vector<Tree>& trees;

        Release(Hive& h, std::vector<Tree>& t) : hive(h), trees(t) {}

        Release(const Release&) = delete;
        Release& operator=(const Release&) = delete;
        Release(Release&&) = delete;
        Release& operator=(Release&&) = delete;

        ~Release() {
            std::scoped_lock lock(hive.mu_);
            for (auto& t : trees) {
                if (!t.busy) {
                    t.member->restacking = false;
                }
            }
        }
    } release{*this, trees};

    for (const auto& t : trees) {
        std::string text;
        if (t.busy) {
            // Never merged under a worker mid-edit: it merges at a point of its own choosing.
            text = std::format("#{} merged into {}: if your branch is built on it, merge "
                               "origin/{} into it at a clean point (all committed), then push",
                               entry.number,
                               entry.base,
                               entry.base);
        } else {
            auto done = co_await deps_.worktrees->restack(t.path, entry.base, entry.head_sha);
            if (done && done->starts_with("not stacked")) {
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
        if (!deps_.post.send("lol", t.name, text) &&
            !deps_.post.send("lol", "main", std::format("{}: {}", t.name, text))) {
            deps_.observer.on_notice(std::format("{}: {}", t.name, text));
        }
    }
}

asio::awaitable<void> Hive::discard_unused_worktrees() {
    if (deps_.worktrees == nullptr) {
        co_return;
    }
    // A worker that committed nothing left its worktree as it found it: it goes with its branch,
    // or such worktrees pile up and count toward the cap. Its hold is let go first: the removal
    // checks that nobody else holds it.
    std::vector<std::pair<std::string, fs::path>> idle;
    {
        std::scoped_lock lock(mu_);
        for (const auto& [name, m] : members_) {
            if (!m->busy && !m->restacking && m->hold) {
                m->hold.reset();
                idle.emplace_back(name, m->cwd);
            }
        }
    }
    for (auto& [name, path] : idle) {
        if (auto gone = co_await deps_.worktrees->discard(path); !gone) {
            continue; // it holds work, or someone is in it: kept, as pruning would
        }
        std::scoped_lock lock(mu_);
        if (auto it = members_.find(name); it != members_.end()) {
            if (!it->second->saved.empty()) {
                remove_file(it->second->saved);
            }
            std::erase(warm_, it->second);
            members_.erase(it);
        }
    }
}

asio::awaitable<CallOutcome> Hive::task(const provider::ToolCall& call, const CallContext& ctx) {
    auto prompt = arg_string(call.args, "prompt");
    if (prompt.empty()) {
        co_return error(call, "task needs a prompt: the brief for the agent");
    }
    // Two or more in one reply go to the background whatever they ask: main stays reachable,
    // and each report wakes it as it lands instead of the fast one waiting for the slowest.
    const bool several = ctx.same_tool >= 2;
    bool background = several;
    if (const auto* b = call.args.if_contains("background"); b != nullptr && b->is_bool()) {
        background = background || b->get_bool();
    }
    const auto thinking = thinking_of(call.args);
    if (!thinking) {
        co_return error(call, thinking.error());
    }

    std::shared_ptr<Member> member;
    std::optional<Unstarted> taken; // until run_member has it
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
                taken.emplace(*this, member, false);
                std::erase(warm_, member); // at most kWarmMembers + 1 long
                // A new turn: the last one's Esc is spent. One arriving from here on counts.
                member->cancel_requested = false;
                if (member->agent) {
                    member->agent->clear_cancel();
                }
            }
        }
        if (member) {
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
            auto sent = deps_.post.send(ctx.agent, id, prompt);
            co_return sent ? CallOutcome{provider::ToolResult{call.id, *sent}}
                           : error(call, sent.error());
        }
        brief = prompt; // it keeps its context; the follow-up is just the next user turn
        // Per call: a follow-up without `thinking` is back on the tier and role default.
        member->thinking = *thinking;
        member->agent->use_thinking(*thinking); // between its runs: it is not busy
        if (++member->sent_back == kFailedChecks && !member->read_only) {
            escalate(*member);
        }
    } else {
        auto spawned = co_await spawn(call.args);
        if (!spawned) {
            co_return error(call, spawned.error());
        }
        taken.emplace(std::move(*spawned));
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
    std::string ignored;
    if (thinking->value_or(provider::Reasoning::off) != provider::Reasoning::off) {
        const auto& model = member->models.front();
        if (const auto limits = co_await deps_.model.limits(model); limits.reasons != true) {
            ignored = std::format("thinking ignored: {} does not reason\n", model);
        }
    }
    taken->hand_over();
    if (!background) {
        // Its own coroutine: an Esc reaches it, and it can still clean up after one.
        auto report = co_await asio::co_spawn(
            executor_, run_member(member, std::move(brief)), asio::use_awaitable);
        co_return CallOutcome{
            provider::ToolResult{call.id, ignored + std::move(report.text), !report.ok}};
    }
    {
        std::scoped_lock lock(mu_);
        ++background_started_;
        member->busy = true; // no follow-up may slip in before the background run starts
        if (closing_) {
            member->agent->cancel(); // admitted after shutdown's sweep: never left running
        }
    }
    auto parent = std::string(ctx.agent);
    auto box = deps_.post.box(parent);
    auto held = box ? Mailbox::expect(std::move(box)) : nullptr;
    asio::co_spawn(
        member->agent->strand(),
        run_background(shared_from_this(), member, std::move(brief), parent, std::move(held)),
        asio::detached);
    co_return CallOutcome{provider::ToolResult{
        call.id,
        std::format("{}started agent {} in the background; its report arrives as mail. Write to "
                    "it with task {{id: \"{}\", prompt}}.",
                    ignored,
                    member->name,
                    member->name)}};
}

} // namespace lol::agent
