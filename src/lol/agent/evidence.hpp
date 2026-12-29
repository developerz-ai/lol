#pragma once

#include "lol/agent/command_log.hpp"
#include "lol/agent/ports.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/guards/user_work.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What the judge is shown of a run: its calls, its change, its PRs, gathered by lol itself. A claim
// is not evidence (docs/idea/03 § Never stops early).
namespace lol::agent {

// Does the tree a command ran on still stand, whoever changed it (by content)? It wins over the
// change epoch, which knows only `edit` and `write`.
struct CheckFact {
    enum class Tree : std::uint8_t { same, changed, unknown };

    std::string command{}; // the line as the agent sent it, whole
    Tree tree = Tree::unknown;
    std::string detail{}; // the files that changed, or why it is not known
    // Its checks that are red, and first so on files this run had changed: green before that, or
    // not run. Each as its own command, `make test` of `make test | tail`. Without those of which
    // that is not known.
    std::vector<std::string> broken{};
    std::filesystem::path top{}; // the checkout it ran in; empty: not known, or more than one
    CallRef call{};              // the run it is about: the same line may have run elsewhere too
};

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

// What the user and the agent said so far, the newest of it, without tool calls: a question about
// the conversation can only be judged by it. Of an earlier `/goal x` it is `/goal x`, whose words
// hold in this request too, and not the prompt they came in.
[[nodiscard]] std::string said_before(const provider::Messages& history);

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
// that git would not read there as it is written (a line break in it, a `"` in front) gets a
// `git hash-object -- '<path>'` of its own. Run on the shell's blocking pool, never the agent's
// strand.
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

} // namespace lol::agent
