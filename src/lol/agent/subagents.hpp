#pragma once

#include "lol/agent/brief.hpp"
#include "lol/agent/context.hpp"
#include "lol/agent/imports.hpp"
#include "lol/agent/loop.hpp"
#include "lol/agent/mailbox.hpp"
#include "lol/agent/ownership.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/agent/staff.hpp"
#include "lol/agent/toolset.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// The `task` tool: many agents, one checkout, the file set is the lock (docs/idea/05).
namespace lol::agent {

// `task {worktree}`: where a worker's PR branch lives (docs/idea/06, decision 015). The app runs
// git behind it; tests fake it.
class Worktrees {
public:
    virtual ~Worktrees() = default;

    // An open worktree: its path, and a hold that marks it live (pruning keeps it) until the last
    // owner lets go.
    struct Lease {
        std::filesystem::path path;
        std::shared_ptr<void> hold{};
    };

    // Creates or joins `<repo>/.claude/worktrees/<name>` on `lol/<name>`.
    virtual boost::asio::awaitable<std::expected<Lease, std::string>> open(std::string name) = 0;

    struct MergedPr {
        std::string head;                         // as it merged
        std::vector<std::string> landed_before{}; // heads of the run's PRs that merged earlier
    };

    // `merged` landed on `base`: when `tree`'s branch is stacked on it, on its head or an earlier
    // one, `base` is merged in. One line saying what it did.
    virtual boost::asio::awaitable<std::expected<std::string, std::string>>
    restack(std::filesystem::path tree, std::string base, MergedPr merged) = 0;
};

// 0: the machine decides (machine_width()); `--width N` caps it instead.
inline constexpr std::size_t kDefaultWidth = 0;
// A worker on a cheap pick that has failed its check this often (Hive::failed_last): the planner's
// model goes on from its findings, instead of more cheap attempts.
inline constexpr int kFailedChecks = 2;
// Finished members whose agent stays in memory; the others keep a short report and come back
// from their saved history on a follow-up.
inline constexpr std::size_t kWarmMembers = 4;
// Finished members kept by name (for a follow-up) past the warm ones; past it the oldest are
// forgotten, their saved histories removed, so a long run's hive stays bounded.
inline constexpr std::size_t kIdleMembers = 64;
// The short report an evicted member keeps.
inline constexpr std::size_t kSummaryBytes = 600;
// A report's "passed" claims are checked against this many of the session's latest commands.
inline constexpr std::size_t kClaimRecords = 512;
// Main may write this often to an agent it has heard nothing from; from the next one on its answer
// waits for news (a mail, the user's line), at most kNewsWait. The message itself never waits.
inline constexpr int kFreeMessages = 2;
inline constexpr std::chrono::seconds kNewsWait{60};
// Main's message to an agent that is at one step for longer than this says so.
inline constexpr std::chrono::minutes kStepShown{2};
// "Changed outside the set" names at most this many paths, then counts the rest.
inline constexpr std::size_t kAuditPaths = 20;

// Agents mostly wait on a model; what they run themselves is their own tests at concurrency 1,
// and heavy commands queue for a slot. So: one agent per two cores, two more per heavy slot,
// never fewer than 6 nor more than 32.
[[nodiscard]] std::size_t machine_width(unsigned cores, int heavy_slots);

// A worktree is the exception (decision 015): each costs a full build dir, disk and a cold build,
// so one per heavy slot, between 2 (two PRs in flight is the case for one) and 4.
[[nodiscard]] std::size_t max_worktrees(int heavy_slots);

struct HiveSetup {
    std::size_t width = kDefaultWidth;
    // prompts/subagent.md: a member's system prompt, with its role, file set, roster, worktree,
    // environment (its own model) and the project's instructions.
    std::string brief_template;
    std::string plan_brief; // prompts/plan.md, in front of a planner's task
    // prompts/advisor.md: an `advisor` member's whole system prompt. It gets no tools, no
    // environment, no project instructions: only this and main's brief.
    std::string advisor_brief;
    int max_tokens = 32000;
    std::int64_t window = 128'000;
    CompactPolicy compact;
    std::optional<imports::InstructionSet> instructions;
    std::string session{}; // the session's secret: members' prompt-cache keys are built from it
    std::string id{};      // the session's row id: names its scratch files, never the secret
    // The skills a member may load with `skill`: its brief lists them (`{{skills_index}}`).
    std::vector<imports::SkillDef> skills{};
    // The environment block; unset = probed once, at the first spawn, with the hive's shell.
    std::optional<Environment> environment{};
    // Worktrees live at once; 0 = max_worktrees(heavy slots). Each costs a full build dir.
    std::size_t max_worktrees = 0;
    // Asked at each spawn: the roles read again when their files changed, else nullopt (08 § When
    // a change takes effect). Empty = the roles the hive began with, for good.
    std::function<std::optional<imports::RoleCatalog>()> fresh_roles{};
    // What the run learned so far, asked on HiveDeps::blocking as a new worker starts: it reads the
    // plan's status.yml. Empty = nothing is ever told.
    std::function<Learned()> learned{};
    // An agent at one step (a reply, a command) for this long: main hears of it, and again each
    // time that doubled, so a run never waits without end for one that hangs.
    std::chrono::milliseconds long_step{std::chrono::minutes{15}};
    // The keys lol knows, as they are now: for what a member cuts (Services::scrubber), and masked
    // in its system prompt, as its instructions may name one. Unset: that is as rendered.
    std::function<const config::Scrubber*()> scrubber{};

    [[nodiscard]] const config::Scrubber* known() const { return scrubber ? scrubber() : nullptr; }

    [[nodiscard]] std::string masked(std::string text) const;
};

// Everything a hive borrows; owned by the app (or a test) and outliving the hive.
struct HiveDeps {
    Model& model;
    Toolbox& tools; // the base tools (slice 06), shared by every member
    Observer& observer;
    Shell& shell;
    PostOffice& post;
    Ownership& ownership;
    StaffBoard& staff;
    const ModelResolver& resolver;
    imports::RoleCatalog roles; // as the hive starts: it keeps its own, renewed by fresh_roles
    std::filesystem::path cwd;
    std::filesystem::path scratch_dir;
    CommandLog* commands = nullptr;
    Compactor* compactor = nullptr;
    // The read-only tier (contracts § 3c), for explore and review; null = `tools` less the edits.
    Toolbox* read_only_tools = nullptr;
    Worktrees* worktrees = nullptr; // null = `task {worktree}` is refused
    PrLedger* ledger = nullptr;     // null = a worktree worker reports its final message
    // Where an evicted member's history is written and read back; empty = on the caller's
    // thread (tests). The app's blocking pool: never an agent's strand or the I/O thread.
    boost::asio::any_io_executor blocking{};
    std::filesystem::path scratchpad{}; // the session's: its members share it
};

class Hive : public std::enable_shared_from_this<Hive> {
public:
    [[nodiscard]] static std::shared_ptr<Hive>
    create(boost::asio::any_io_executor executor, HiveDeps deps, HiveSetup setup);

    Hive(const Hive&) = delete;
    Hive& operator=(const Hive&) = delete;
    Hive(Hive&&) = delete;
    Hive& operator=(Hive&&) = delete;
    ~Hive(); // removes the histories it saved for evicted members

    // For main only: members never spawn (decision 015); a member's `task` is refused.
    [[nodiscard]] LocalTool task_tool();
    // `send {to, text}` for the participant named `sender`.
    [[nodiscard]] LocalTool send_tool(std::string sender);

    // Members spawned from here on use these; `compactor` must outlive the hive.
    void use(Compactor& compactor);
    void use(CompactPolicy policy);
    void use(imports::InstructionSet instructions);
    void use(std::vector<imports::SkillDef> skills);

    // Esc on main: every member stops its model stream and tools.
    void cancel_all();
    // Cancels everything still running and waits for it to finish.
    [[nodiscard]] boost::asio::awaitable<void> shutdown();

    [[nodiscard]] std::size_t running() const;
    // Members whose agent is in memory (the rest are evicted: a short report and a saved history).
    [[nodiscard]] std::size_t resident() const;
    // Members known by name: running, warm, or evicted with a saved history.
    [[nodiscard]] std::size_t known() const;

    // A PR of the run merged (PrLedger's on_merged): every worktree stacked on its head gets the
    // base merged in, and its worker (else main) is told to push.
    void merged(PrEntry entry);

private:
    struct Member;
    using Done = boost::asio::experimental::concurrent_channel<void(boost::system::error_code)>;

    Hive(boost::asio::any_io_executor executor, HiveDeps deps, HiveSetup setup);

    boost::asio::awaitable<CallOutcome> task(const provider::ToolCall& call,
                                             const CallContext& ctx);
    // `self` keeps the hive alive for the whole call: the tools only hold it weakly.
    static boost::asio::awaitable<CallOutcome> task_holding(std::shared_ptr<Hive> self,
                                                            const provider::ToolCall& call,
                                                            const CallContext& ctx);
    static boost::asio::awaitable<void>
    restack_all(std::shared_ptr<Hive> self, PrEntry entry, Worktrees::MergedPr merged);
    // A worktree nobody is at work in gets the merged base merged in; else its worker is told to
    // do it.
    boost::asio::awaitable<void> restack_each(const PrEntry& entry,
                                              const Worktrees::MergedPr& merged);

    // Who runs, `width` at once, and who waits for a slot. A Turn is one agent's place in it, then
    // its slot; its destructor leaves the line, or hands the slot to the next.
    class Line;
    class Turn;

    // A worktree's place under the cap while its spawn runs; given back in the destructor.
    class Reservation {
    public:
        Reservation(Hive& hive, std::string worktree);
        Reservation(const Reservation&) = delete;
        Reservation& operator=(const Reservation&) = delete;
        Reservation(Reservation&&) = delete;
        Reservation& operator=(Reservation&&) = delete;
        ~Reservation();

    private:
        Hive& hive_;
        std::string worktree_;
    };

    // A member taken for a run (a spawn, or a follow-up marked busy) until run_member takes it
    // over: an Esc or an error in between (a role or model lookup, the worktree, `limits()`) lets
    // it go in the destructor. A fresh one leaves no ghost holding its name, files and inbox; a
    // follow-up is not left busy.
    class Unstarted {
    public:
        Unstarted(Hive& hive, std::shared_ptr<Member> member, bool fresh);
        Unstarted(Unstarted&& other) noexcept;
        Unstarted(const Unstarted&) = delete;
        Unstarted& operator=(const Unstarted&) = delete;
        Unstarted& operator=(Unstarted&&) = delete;
        ~Unstarted();

        [[nodiscard]] const std::shared_ptr<Member>& member() const { return member_; }

        // run_member owns it from here on.
        void hand_over() { member_.reset(); }

    private:
        Hive* hive_;
        std::shared_ptr<Member> member_;
        bool fresh_;
    };

    // Ends what `member` does, as an Esc does; one that still waits for a slot leaves the line and
    // lets its files go. Under mu_.
    void cancel_locked(const std::shared_ptr<Member>& member);
    // `task {id, stop}`: ends what it does now, as an Esc does; its report says what it left.
    [[nodiscard]] std::expected<std::string, std::string> stop(const std::string& id);
    // Mails `parent` while `member` is at one step for longer than HiveSetup::long_step, until
    // `over`, which ends it. On the member's strand, as what sets `over` and cancels it.
    struct Watch;
    static boost::asio::awaitable<void> watch(std::shared_ptr<Hive> self,
                                              std::shared_ptr<Member> member,
                                              std::string parent,
                                              std::shared_ptr<Watch> watching);
    // `from`'s message to `to`, and what `from` hears of it: `call`'s answer. `self` keeps the hive
    // alive meanwhile.
    static boost::asio::awaitable<CallOutcome> tell(std::shared_ptr<Hive> self,
                                                    std::string call,
                                                    std::string from,
                                                    std::string to,
                                                    std::string text);
    // What goes behind the first message of `member`: for one that builds, what those before it
    // learned; empty for a reader, who is to find out for itself (a review told what others hold
    // for true looks past it).
    boost::asio::awaitable<std::string> learned_for(const Member& member);
    // Refuses more mail for `member`; what it never read, as lines for its report.
    [[nodiscard]] std::string close_mail(const Member& member);
    // A member that stops, however it got there: its files are free, its mail is refused, and its
    // agent is freed in its turn.
    void rest(const std::shared_ptr<Member>& member);
    // One job beside main is over; the last one lets shutdown() go on.
    void background_ended();
    // "still at work: a, b", for the head of a report.
    [[nodiscard]] std::string still_at_work() const;

    // One run of `member`, on its strand, beside main. The report answers the call that `awaits` it
    // (a lone agent in the foreground); null, or that call went on: it goes to `parent` as mail.
    struct Awaited;
    static boost::asio::awaitable<void> run_beside(std::shared_ptr<Hive> self,
                                                   std::shared_ptr<Member> member,
                                                   std::unique_ptr<Turn> turn,
                                                   std::string brief,
                                                   std::string parent,
                                                   std::shared_ptr<void> held,
                                                   std::shared_ptr<Awaited> awaits);
    boost::asio::awaitable<std::expected<Unstarted, std::string>>
    spawn(const boost::json::object& args);
    // The member's tools and agent, from its role and saved fields (a spawn, or a reload).
    void build(const std::shared_ptr<Member>& member);
    // An evicted member's agent again, with its saved history; the caller has marked it busy.
    [[nodiscard]] boost::asio::awaitable<std::expected<void, std::string>>
    reload(std::shared_ptr<Member> member);
    // Keeps kWarmMembers finished agents in memory; the others save their history and go.
    boost::asio::awaitable<void> evict_idle();
    [[nodiscard]] boost::asio::awaitable<Environment> environment();
    // What main gets from a worktree worker: its PR's ledger line, not its story. Once that PR has
    // landed its worktree is let go: a run of many PRs does not keep every build dir to its end.
    boost::asio::awaitable<std::string> pr_report(std::shared_ptr<Member> member, std::string body);
    // The commit checked out in `tree`; empty when there is none.
    boost::asio::awaitable<std::string> head_of(std::filesystem::path tree);
    // A worker's "Ran: … → pass" that no run of its own backs.
    [[nodiscard]] std::string unbacked(const Member& member, std::string_view report) const;
    // The command log's newest entry, and whether `agent` ran anything since that can write past
    // its claim (a command; not known counts).
    [[nodiscard]] std::uint64_t last_call() const;
    [[nodiscard]] bool ran_commands(std::string_view agent, std::uint64_t since) const;
    // A change in someone's set is told to its owner once, however many agents' audits see it.
    bool first_told(const std::string& path, std::uint64_t bytes);

    // The report, and whether the agent completed its turn (a refusal to start, a failure or a
    // cancellation is a tool error to the caller).
    struct Report {
        std::string text;
        bool ok = false;
    };

    // Does `text`, of a review or of a command, name a file of the member's set or worktree?
    [[nodiscard]] bool names_file_of(const Member& member, std::string_view text) const;
    // Did the last round of an idle member fail, as far as lol can tell? New work for one that did
    // its last slice is no failure, and no reason for a dearer model.
    [[nodiscard]] bool failed_last(const Member& member) const;
    // The planner's model takes over a worker that lol picked and that keeps failing; it is not at
    // work.
    void escalate(Member& member);
    // The staff's name for what it does: whose models it runs on, unless told otherwise.
    [[nodiscard]] static std::string_view job_of(const Member& member);
    // `task {model}` in a follow-up: the member goes on with that model, and main is told what
    // StaffBoard::for_job() has to say of it.
    boost::asio::awaitable<std::expected<void, std::string>> restaff(std::shared_ptr<Member> member,
                                                                     std::string pick);
    // The user hears of a model far dearer than main as the first agent runs on it.
    void say_price(const Member& member);

    boost::asio::awaitable<Report>
    run_member(std::shared_ptr<Member> member, std::unique_ptr<Turn> turn, std::string brief);
    // The report of a lone agent. Unset: main is wanted (the user wrote, or lol has word of an
    // agent that hangs) and goes on; the agent works on in the background.
    boost::asio::awaitable<std::optional<Report>>
    await_report(std::shared_ptr<Member> member, std::shared_ptr<Awaited> awaited, Mailbox* box);

    // The roles now: fresh_roles asked first, and its answer published, under roles_mutex_: two
    // spawns at once both see an edit only one of them read.
    [[nodiscard]] std::shared_ptr<const imports::RoleCatalog> roles();
    // A role file's own `model:`, matched as /model matches one, put before `models`; one that
    // matches nothing is said once, in one line, and the staff's stay.
    boost::asio::awaitable<void> use_role_model(const imports::RoleDef& role,
                                                std::vector<std::string>& models);
    // Why a worker may not make `worktree` live now (one worker per worktree, the cap); nullopt =
    // it may. `self`: the member asking again (a follow-up), not counted. Under mu_.
    [[nodiscard]] std::optional<std::string> worktree_refusal_locked(std::string_view worktree,
                                                                     const Member* self) const;
    // Claims the member's files; what others keep of them is in Member::shared.
    [[nodiscard]] std::expected<void, std::string> take_files(Member& member);
    // A name no member holds: a repo's role is its own name, `ui-terminal`; the next one of it, and
    // every built-in role, says what it holds too (`label`). The caller holds mu_ and inserts the
    // member under the same lock.
    [[nodiscard]] std::string
    unique_name_locked(std::string_view role, std::string_view label, bool of_repo) const;

    boost::asio::any_io_executor executor_;
    HiveDeps deps_;
    HiveSetup setup_;
    std::unique_ptr<Line> line_; // outlives every Turn: they are held by runs that hold the hive
    Done done_;
    mutable std::mutex mu_;
    std::map<std::string, std::shared_ptr<Member>, std::less<>> members_;
    std::size_t background_ = 0; // jobs beside main not over yet: agents' runs, restacks
    std::size_t unreported_ = 0; // runs whose report goes out as mail, and is not posted yet
    bool closing_ = false;       // shutdown began: no new background work runs uncancelled
    std::size_t running_ = 0;
    // Finished members whose agent is in memory, oldest first: past kWarmMembers the oldest go.
    std::deque<std::shared_ptr<Member>> warm_;
    std::uint64_t spills_ = 0;                     // names each saved history's file
    std::uint64_t finished_ = 0;                   // orders members by when their last run ended
    std::set<std::string, std::less<>> opening_;   // worktrees whose spawn is under way
    std::set<std::string, std::less<>> unmatched_; // role files' models nothing matched: said once
    std::set<std::string, std::less<>> priced_;    // models whose price the user heard of
    std::map<std::string, std::uint64_t, std::less<>> told_; // changed path → its bytes when told
    std::optional<Environment> env_;
    std::mutex roles_mutex_;
    std::shared_ptr<const imports::RoleCatalog> roles_; // under roles_mutex_; a member holds its
                                                        // role's
};

} // namespace lol::agent
