#pragma once

#include "lol/agent/failover.hpp"
#include "lol/agent/ports.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/guards/user_work.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/value.hpp>

#include <chrono>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// "Is the goal met?" after every end_turn of a judged run (docs/idea/03 § Never stops early,
// contracts § 4). The judge sees only evidence this run produced: a claim is not evidence.
namespace lol::agent {

// What a verdict asked for and nobody owes: the done-when item it was about (empty: none) and the
// judge's words for what is open.
struct LeftOpen {
    std::string item{};
    std::string what{};
    bool operator==(const LeftOpen&) const = default;
};

struct Verdict {
    bool met = false;
    std::vector<std::string> gaps;
    bool progress = false;
    bool progress_said = false; // the judge wrote `progress`; else `progress` is a default
    // Not met, and the goal needs the result of something that still runs; unset: the judge did not
    // say.
    std::optional<bool> wait{};
    bool answer = false; // the goal asks for an answer only, says the judge

    // Which call proved which done-when item: `"proved": [{"item": 1, "call": 37}]`, the item by
    // its number in the list (or its text), the call by its `#n` in the evidence.
    struct Proof {
        std::size_t item = 0; // 1-based; 0: by text
        std::string text{};
        std::uint64_t call = 0;
        bool operator==(const Proof&) const = default;
    };

    std::vector<Proof> proved{};
    // The done-when items (from 1) that no words of the user ask for: the agent's own wishes.
    std::vector<std::size_t> wishes{};
    // Those that the user's words ask for and, says the judge, no call proves.
    std::vector<std::size_t> unproved{};

    // The words that ask for an item, as the judge copied them.
    struct Asked {
        std::size_t item = 0;
        std::string words{};
        bool operator==(const Asked&) const = default;
    };

    std::vector<Asked> asked{};
    std::vector<LeftOpen> dropped{}; // what without_wishes() took out
};

// The judge's JSON, tolerant of prose or a code fence around it.
[[nodiscard]] std::expected<Verdict, std::string> parse_verdict(std::string_view text);
// Every whole JSON object and array in an answer, in order. Prose around them may hold braces of
// its own; what is nested in one is no value of its own.
[[nodiscard]] std::vector<boost::json::value> json_in(std::string_view text);

// One call of one agent: another agent's may have the same id.
struct CallRef {
    std::string agent{};
    std::string id{};

    bool operator==(const CallRef&) const = default;
};

// One tool call of the run and what came back: a fact the judge can hold a claim against.
struct CommandRecord {
    std::string agent;
    std::string command;     // of bash; of any other tool its arguments. CommandLog cuts a long one
    int exit_code = 0;       // of bash; of any other tool 1 = it failed
    std::uint64_t epoch = 0; // the change epoch when it started
    bool of_tree = true;     // it looked at the tree or ran on it: an edit after it → stale
    std::string tool = "bash";
    std::string output{};     // bounded (excerpt())
    std::uint64_t result = 0; // hash of what came back, without how long it took: a new fact or not
    bool earlier = false;     // from before the current request
    std::uint64_t seq = 0;    // `#n` in the evidence, set by CommandLog; 0: not logged
    std::chrono::steady_clock::time_point at{}; // when it had ended, set by CommandLog
    std::string id{};                           // CallRef::id
};

// Does the tree a command ran on still stand, whoever changed it (by content)? It wins over the
// change epoch, which knows only `edit` and `write`.
struct CheckFact {
    enum class Tree : std::uint8_t { same, changed, unknown };

    std::string command{}; // as the agent sent it, whole; its newest run is meant
    Tree tree = Tree::unknown;
    std::string detail{}; // the files that changed, or why it is not known
    // Its checks that are red, and first so on files this run had changed: green before that, or
    // not run. Each as its own command, `make test` of `make test | tail`. Without those of which
    // that is not known.
    std::vector<std::string> broken{};
    std::filesystem::path top{}; // the checkout it ran in; empty: not known, or more than one
    CallRef call{};              // that newest run
};

inline constexpr std::size_t kExcerptMax = 1200;

// What the judge is shown of a result: the end of what a command or an agent printed, where the
// verdict is, and the start of anything else.
[[nodiscard]] std::string excerpt(std::string_view tool, std::string_view result);

// A done-when item and the call that proved it: kept for the whole run, whatever the evidence
// window shows (09 § 5), so a run of 20 PRs can still be shown to be met.
struct ProofRecord {
    std::string item{};
    CommandRecord call{};
};

// Every tool call of the session, from every agent. Keeps the newest kRecordsKept of them (a
// ring: a run of days stays bounded) and the proof records.
class CommandLog {
public:
    static constexpr std::size_t kRecordsKept = 400;

    void record(CommandRecord record);
    // A file edit succeeded: commands recorded before it checked an older tree.
    void note_change();
    [[nodiscard]] std::uint64_t epoch() const;
    [[nodiscard]] std::vector<CommandRecord> last(std::size_t n) const;
    // At most `n`, in order. This request's go before earlier ones, and what proves work (commands,
    // edits, agents, PRs) before what only looked, except for this request's newest looks: an
    // answer rests on them. Of each kind the newest.
    [[nodiscard]] std::vector<CommandRecord> shown(std::size_t n) const;
    [[nodiscard]] std::size_t size() const;
    // The last `web look` found no browser that runs.
    [[nodiscard]] bool no_browser() const;
    // Did a command ever go to the forge (`gh …`, `git -C dir push`)? Then there may be a PR no
    // tool knows of.
    [[nodiscard]] bool reached_forge() const;
    // Hash of what this request's calls came to, shown or not.
    [[nodiscard]] std::uint64_t facts() const;
    // What was recorded so far belongs to earlier requests of the session.
    void begin_request();
    // The change epoch when the current request began: a read of it with a later one came after a
    // change.
    [[nodiscard]] std::uint64_t began() const;
    // How many of the records are from before the current request.
    [[nodiscard]] std::size_t earlier() const;
    // The call `#seq` proved `item`: kept until another call proves it. `not_kept` when that call
    // has left the ring, or never was.
    enum class Proved : std::uint8_t { not_kept, again, first };
    Proved prove(const std::string& item, std::uint64_t seq);
    // In the order the items were proved.
    [[nodiscard]] std::vector<ProofRecord> proofs() const;
    // A new done-when list: proofs of items no longer on it go.
    void keep_proofs_of(const std::vector<std::string>& items);

private:
    mutable std::mutex mu_;
    std::deque<CommandRecord> records_; // the newest kRecordsKept
    std::size_t dropped_ = 0;           // records that left the ring
    std::set<std::uint64_t> facts_;     // of this request's records
    std::size_t earlier_ = 0;           // absolute: records before the current request
    std::uint64_t epoch_ = 0;
    std::uint64_t began_ = 0; // epoch_ at begin_request()
    bool forge_ = false;
    std::vector<ProofRecord> proofs_;
};

// `exit=<n> (…)` → n, the bash tool's result head (contracts § 3); nullopt for anything else
// (a background task id, an error before the command ran).
[[nodiscard]] std::optional<int> bash_exit_code(std::string_view result);

inline constexpr std::size_t kEvidenceCommands = 80;
inline constexpr std::size_t kEvidenceOutput = std::size_t{24} * 1024; // of all of them together

struct Evidence {
    std::string final_text;
    std::vector<CommandRecord> commands;  // CommandLog::shown()
    std::size_t earlier = 0;              // how many of them are from earlier requests
    std::size_t left_out = 0;             // calls that are not shown
    std::optional<std::uint64_t> facts{}; // CommandLog::facts(); unset: those of `commands`
    std::string conversation;             // what was said before this request, bounded
    std::string diff_stat;                // what changed since the request started, or since the
                                          // start commit when nobody knows what was there before
    std::string user_work;                // what was uncommitted before it, and what became of it
    std::string pr_states;                // `gh pr list --author @me …`, or why it is missing
    std::string status_yml;               // of a plan named in the goal
    std::vector<std::string> running;  // background commands and agents, at work or ended; what one
                                       // printed from its second line on
    std::uint64_t epoch = 0;           // the log's change epoch at collection
    std::uint64_t began = 0;           // and when the request began (CommandLog::began)
    std::uint64_t diff_hash = 0;       // of the full diff: a new attempt the stat cannot show
    std::vector<ProofRecord> proofs{}; // CommandLog::proofs()
    std::vector<std::string> sent_back{}; // the gaps of the rounds before, for the judge alone
    std::string loosened{};               // rows of what the change did to the checks that grade it
    std::string hosts{};                  // `New hosts in the code: …`, or empty
    std::string data{};                   // rows: data files that changed, ignored ones too
    std::string unpushed{};               // `Committed, not pushed: …`, or empty
    std::string change{};                 // change_shown(): what it did to the files themselves
    std::vector<CheckFact> checks{};      // of the checks it ran
    std::string size{};      // files, lines, test share, and the rest by directory past the top
    std::string ledger{};    // this run's PRs as its own tools saw them (ledger_line)
    bool no_browser = false; // CommandLog::no_browser()

    // Did the request change a file, a data file that git ignores included? Not its PRs: they are
    // the session's, so a question after a run that opened one has some.
    [[nodiscard]] bool changed() const;
    [[nodiscard]] std::string render() const;
    // Over everything but the final text, what was said before and what was sent back: a new fact,
    // or none.
    [[nodiscard]] std::uint64_t fingerprint() const;
    // Over the work alone: the change (its content included) and the proofs. What only ran or
    // printed (a server's new output, a check run again) leaves it as it was.
    [[nodiscard]] std::uint64_t work() const;
};

// Without the gaps that cost the user a round for nothing they asked for (contracts § 4, "Whose
// words"): a wish of the agent's own, as the judge says; a look with a browser this machine does
// not have; and what was sent back once and no words of the user ask for. With no gap left the goal
// is met, unless there is something to wait for, or an item the user asked for has no proof: then
// that is the gap. A data file of the user's that changed is always one.
[[nodiscard]] Verdict without_wishes(Verdict verdict,
                                     std::string_view goal,
                                     const std::vector<std::string>& done_when,
                                     const Evidence& evidence);
// Adds what `verdict` dropped to `open`, one thing once, and takes out what it says is proved by
// now: `done_when` is the list it was asked about.
void keep_open(std::vector<LeftOpen>& open,
               const Verdict& verdict,
               const std::vector<std::string>& done_when);
// What a `met` leaves open, for the end of the report; empty when nothing was dropped.
[[nodiscard]] std::string left_open(const std::vector<LeftOpen>& open);

// `git diff --raw -z --no-abbrev` vs the start commit (09 § 2): blob ids stand for the content, so
// a 10 MB diff costs a few bytes per file. `hash` covers every record; `unhashed` lists the paths
// with no blob id yet (changed in the work tree, not staged), whose content must be hashed too. A
// deletion (`D`) is not among them: its record says it all, and a missing path is never hashed.
struct RawDiff {
    std::uint64_t hash = 0;
    std::vector<std::string_view> unhashed{}; // root-relative, views into the raw text
    // Symlinks (mode 120000) with no blob id yet: their content is the target's name, read with
    // readlink; git hash-object would follow them, or fail on a dangling one.
    std::vector<std::string_view> links{};
};

[[nodiscard]] RawDiff read_raw_diff(std::string_view raw);
// The result views into raw: a temporary string would dangle, so it does not compile.
RawDiff read_raw_diff(std::string&& raw) = delete;

// Shell commands that print the blob id of each path, in order, run from the checkout's top:
// `printf '%s\n' … | git hash-object --stdin-paths`, each at most kHashBatch bytes long; a path
// with a line break in it gets a `git hash-object -- '<path>'` of its own. Run on the shell's
// blocking pool, never the agent's strand.
inline constexpr std::size_t kHashBatch = std::size_t{128} * 1024;

struct HashBatch {
    std::string command;
    std::span<const std::string_view> paths; // what it hashes, in order: views into the caller's
};

[[nodiscard]] std::vector<HashBatch> hash_object_batches(std::span<const std::string_view> paths);

// The size of a change from `git diff --numstat -z` (09 § 6): files, lines, the share of test
// files, the top `top` files by churn and the rest rolled up per directory. Empty for no change.
struct ChangeSize {
    std::size_t files = 0;
    std::size_t added = 0;
    std::size_t removed = 0;
    std::size_t tests = 0;
    std::string text{}; // the evidence section
};

[[nodiscard]] ChangeSize change_size(std::string_view numstat, std::size_t top);

// One path that differs from the start commit, and its row in the evidence.
struct Change {
    std::string path{};
    std::string line{};
    std::size_t added = 0;
    std::size_t removed = 0;
    bool untracked = false; // git has no version of it: no diff shows it
};

// Gathers the non-transcript evidence with the harness's own shell. A failing probe is
// reported inside the evidence ("unavailable: <why>"), never dropped.
class EvidenceCollector {
public:
    // `user_work`: what was uncommitted when the request started. It is set apart from what the run
    // did.
    EvidenceCollector(Shell& shell,
                      std::filesystem::path cwd,
                      std::string start_commit,
                      guards::UserWork user_work = {})
        : shell_(shell)
        , cwd_(std::move(cwd))
        , start_commit_(std::move(start_commit))
        , user_work_(std::move(user_work)) {}

    // What the run started from, when that may not be known before the first collect().
    struct Start {
        std::string commit;
        guards::UserWork user_work;
    };

    EvidenceCollector(Shell& shell,
                      std::filesystem::path cwd,
                      std::function<boost::asio::awaitable<Start>()> start)
        : shell_(shell), cwd_(std::move(cwd)), start_(std::move(start)) {}

    // HEAD at run start; git's empty tree in a repo with no commit yet; empty outside a repo.
    [[nodiscard]] static boost::asio::awaitable<std::string>
    start_commit(Shell& shell, std::filesystem::path cwd);

    [[nodiscard]] boost::asio::awaitable<Evidence>
    collect(std::string final_text, const CommandLog& log, std::string_view goal);

    // Those of these files (from the checkout's top) that were there when the run started, in its
    // start commit or uncommitted. All of them when git does not say.
    [[nodiscard]] boost::asio::awaitable<std::vector<std::string>>
    there_before(std::vector<std::string> files);

    // Has `checkout` all these commits in its history now? False too when git cannot say.
    [[nodiscard]] boost::asio::awaitable<bool> has_commits(std::filesystem::path checkout,
                                                           const std::vector<std::string>& commits);

    // What the run changed in these files (from the checkout's top), a few KB of it at most.
    [[nodiscard]] boost::asio::awaitable<std::string> diff_of(std::vector<std::string> files);

    // The run's own PRs: the judge asks about exactly these.
    // Without one (or while it is empty) it lists the user's newest PRs.
    void use_ledger(const PrLedger* ledger) { ledger_ = ledger; }

    [[nodiscard]] std::vector<PrEntry> own_prs() const {
        return ledger_ != nullptr ? ledger_->entries() : std::vector<PrEntry>{};
    }

private:
    // change_shown() of the files that are the run's alone; `top`: the checkout's.
    [[nodiscard]] boost::asio::awaitable<std::string> change_of(const std::vector<Change>& changes,
                                                                std::filesystem::path top);
    [[nodiscard]] boost::asio::awaitable<std::string> pr_states(const std::vector<PrEntry>& prs,
                                                                const CommandLog& log);
    // `hash` with the blob id of each path (root-relative, under `top`), by `git hash-object`
    // through the shell: the content is read on its pool, never on the agent's strand.
    [[nodiscard]] boost::asio::awaitable<std::uint64_t> blob_hash(
        std::span<const std::string_view> paths, std::filesystem::path top, std::uint64_t hash);

    Shell& shell_;
    std::filesystem::path cwd_;
    std::function<boost::asio::awaitable<Start>()> start_{}; // empty once the next two are known
    std::string start_commit_{};
    guards::UserWork user_work_{};
    const PrLedger* ledger_ = nullptr;
};

// `gh api graphql` asking for exactly these PRs (at most kPrsPerQuery), and its answer projected
// to one line each: `#12 MERGED merged=… head=abc1234 failing: none`, at most kPrStatesMax bytes.
inline constexpr std::size_t kPrsPerQuery = 50;
inline constexpr std::size_t kPrStatesMax = std::size_t{16} * 1024;
[[nodiscard]] std::string pr_query(std::span<const int> numbers);
[[nodiscard]] std::expected<std::vector<std::string>, std::string>
pr_state_lines(std::string_view graphql_answer);

// A plan dir named in the goal (`docs/plans/…/101-x/` or a file inside it) → its status.yml.
[[nodiscard]] std::optional<std::filesystem::path> plan_status_in(std::string_view goal,
                                                                  const std::filesystem::path& cwd);

// What one verdict may take at first, thinking included. A reply that is cut costs the whole
// question once more; room that is not used costs nothing. evals/judge.py has the same limit.
inline constexpr std::int64_t kJudgeReply = 16384;

class Judge {
public:
    // `prompt` = prompts/judge.md; `model` = the judge role's model.
    // `redact`: what the goal, its items and the evidence go through: any of them may hold a key,
    // and the judge may be another provider than the one that saw it.
    using Redact = std::function<std::string(std::string_view)>;

    Judge(Model& provider, std::string model, std::string prompt, Redact redact = {})
        : Judge(
              provider,
              [m = std::move(model)] { return std::vector<std::string>{m}; },
              std::move(prompt),
              std::move(redact)) {}

    // `models` is asked before each verdict: who judges depends on who did the work. The first
    // judges; the rest stand in, in order, when it fails (stream_through).
    Judge(Model& provider,
          std::function<std::vector<std::string>()> model,
          std::string prompt,
          Redact redact = {})
        : provider_(provider)
        , model_(std::move(model))
        , prompt_(std::move(prompt))
        , redact_(std::move(redact)) {}

    // `on_switch`: told when another model of the list stands in (failover_notice).
    [[nodiscard]] boost::asio::awaitable<std::expected<Verdict, Failure>>
    judge(std::string_view goal,
          const std::vector<std::string>& done_when,
          const Evidence& evidence,
          OnSwitch on_switch = {});

    // One question of its own, answered in text.
    [[nodiscard]] boost::asio::awaitable<std::expected<std::string, Failure>>
    ask(std::string question, OnSwitch on_switch = {});

    // How many replies in a row were cut at their limit. A model that reasons can spend all of it
    // before the first word: from the first cut on it is asked not to, with twice the room each
    // time, for the rest of the run. The same request again would only be paid twice.
    [[nodiscard]] int cuts() const { return cuts_; }

    // Who is asked first.
    [[nodiscard]] std::string model() const {
        const auto models = model_();
        return models.empty() ? std::string{} : models.front();
    }

    // The session's secret (Sessions::secret): the judge's requests carry it as agent `judge`.
    void set_session(std::string secret) { session_ = std::move(secret); }

private:
    boost::asio::awaitable<std::expected<std::string, Failure>> answer(std::string text,
                                                                       OnSwitch on_switch);

    Model& provider_;
    std::function<std::vector<std::string>()> model_;
    std::string prompt_;
    Redact redact_;
    std::string session_;
    int cuts_ = 0;
    bool plain_ = false;              // no reasoning any more
    std::int64_t room_ = kJudgeReply; // of a reply
};

// `Not done yet. Gaps:\n- …\nContinue.` (contracts § 4)
inline constexpr std::string_view kGapsHead = "Not done yet. Gaps:\n";
[[nodiscard]] std::string gaps_turn(const std::vector<std::string>& gaps);

// What a run ends with when a verdict's gaps brought no new fact: asking again would cost a round
// and bring the same.
[[nodiscard]] std::string not_proven(const std::vector<std::string>& gaps);

// What the user and the agent said so far, the newest of it, without tool calls: a question about
// the conversation can only be judged by it. Of an earlier `/goal x` it is `/goal x`, whose words
// hold in this request too, and not the prompt they came in.
[[nodiscard]] std::string said_before(const provider::Messages& history);

// The escalation ladder: each judge round without progress climbs one rung; progress resets
// it; no progress after rung 4 stops the thread with what was tried.
class Ladder {
public:
    static constexpr int kRungs = 4;

    struct Climb {
        std::string turn; // the next user turn: the gaps plus the rung's instruction
        int rung = 0;     // 0 = no escalation
        bool exhausted = false;
        std::string deferred; // set when exhausted: `Deferred: …`
    };

    // `progress` = the judge said so and the evidence fingerprint changed.
    [[nodiscard]] Climb next(const Verdict& verdict, bool progress, std::string_view last_text);

    [[nodiscard]] int rung() const { return rung_; }

    [[nodiscard]] static std::string_view rung_text(int rung);

private:
    struct Attempt {
        int rung = 0;
        std::vector<std::string> gaps;
        std::string outcome; // the agent's last words at that rung
    };

    int rung_ = 0;
    std::vector<Attempt> attempts_;
};

} // namespace lol::agent
