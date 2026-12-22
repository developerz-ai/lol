#include "lol/app/gate_baseline.hpp"

#include "lol/agent/commands.hpp"
#include "lol/tools/fs.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace lol::app {

namespace fs = std::filesystem;
namespace asio = boost::asio;

namespace {

template <typename T>
using Answer = std::expected<T, std::string>;

constexpr std::size_t kOwnCommits = 2000; // of the reflog, the newest
constexpr std::size_t kMerges = 200;      // files put together one by one; past it: unknown

// A file at some commit: its mode and blob as git writes them, all zeros where it is not there.
struct Version {
    std::string mode = "000000";
    std::string blob{};

    bool operator==(const Version& other) const {
        return blob == other.blob || (!exists() && !other.exists());
    }

    [[nodiscard]] bool exists() const { return mode != "000000"; }

    [[nodiscard]] bool regular() const { return mode.starts_with("100"); }
};

struct Commit {
    std::string hash{};
    std::int64_t at = 0; // when it was written (a rebase keeps that)
    std::string author{};
    std::string committer{};
    bool merge = false; // with the change at hand: that one it has from no parent
};

bool is_hash(std::string_view s) {
    return s.size() >= 7 && s.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

std::vector<std::string_view> words(std::string_view s) {
    std::vector<std::string_view> out;
    for (const auto part : std::views::split(s, ' ')) {
        out.emplace_back(part);
    }
    return out;
}

// Splits what git writes into its NUL-ended fields as it comes.
class Fields {
public:
    explicit Fields(std::function<void(std::string_view)> on_field)
        : on_field_(std::move(on_field)) {}

    void feed(std::string_view chunk) {
        for (auto nul = chunk.find('\0'); nul != chunk.npos; nul = chunk.find('\0')) {
            partial_ += chunk.substr(0, nul);
            on_field_(partial_);
            partial_.clear();
            chunk.remove_prefix(nul + 1);
        }
        partial_ += chunk;
    }

private:
    std::function<void(std::string_view)> on_field_;
    std::string partial_;
};

using OnChange =
    std::function<void(const Commit&, std::string_view, const Version&, const Version&)>;

// Reads `git diff-tree --stdin -c --raw -z` with a header per commit (kChangesOf): each file a
// commit changed, against its first parent; of a merge, those it has from no parent.
class Changes {
public:
    explicit Changes(OnChange on_change) : on_change_(std::move(on_change)) {}

    void field(std::string_view text) {
        if (text.starts_with('\n')) {
            text.remove_prefix(1);
        }
        if (now_.exists() || was_.exists()) {
            on_change_(commit_, text, was_, now_);
            was_ = now_ = {};
        } else if (text.starts_with('\x02')) {
            header(text.substr(1));
        } else if (const auto parents = text.find_first_not_of(':');
                   parents != 0 && parents != text.npos) {
            change(text.substr(parents), parents);
        }
    }

private:
    void header(std::string_view text) { // <hash> <time> <author>\t<committer>
        const auto tab = text.rfind('\t');
        const auto w = words(text.substr(0, tab));
        commit_ = {};
        if (w.size() >= 3 && tab != text.npos) {
            commit_ = {.hash = std::string(w[0]),
                       .author = std::string(text.substr(w[0].size() + w[1].size() + 2,
                                                         tab - w[0].size() - w[1].size() - 2)),
                       .committer = std::string(text.substr(tab + 1))};
            std::from_chars(w[1].data(), w[1].data() + w[1].size(), commit_.at);
        }
    }

    // <mode>… <mode> <blob>… <blob> <status>: one of each per parent, then the commit's own.
    void change(std::string_view text, std::size_t parents) {
        const auto w = words(text);
        if (w.size() < (2 * parents) + 2) {
            return;
        }
        commit_.merge = parents > 1;
        was_ = {.mode = std::string(w[0]), .blob = std::string(w[parents + 1])};
        now_ = {.mode = std::string(w[parents]), .blob = std::string(w[(2 * parents) + 1])};
    }

    OnChange on_change_;
    Commit commit_{};
    Version was_{}; // of the change whose path comes next
    Version now_{};
};

constexpr std::string_view kChangesOf =
    " | git diff-tree --stdin -r -c --root --raw -z --no-abbrev --no-renames "
    "--format='%x02%H %at %ae%x09%ce'";

// A directory of our own outside the checkout, gone with the object.
class ScratchDir {
public:
    static Answer<ScratchDir> make() {
        std::error_code ec;
        auto pattern = (fs::temp_directory_path(ec) / "lol-gate-XXXXXX").string();
        if (ec || ::mkdtemp(pattern.data()) == nullptr) {
            return std::unexpected(std::format(
                "{}: {}", pattern, ec ? ec.message() : std::generic_category().message(errno)));
        }
        return ScratchDir(pattern);
    }

    ScratchDir(ScratchDir&& other) noexcept : path_(std::exchange(other.path_, {})) {}

    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;
    ScratchDir& operator=(ScratchDir&&) = delete;

    ~ScratchDir() {
        if (!path_.empty()) {
            std::error_code ec; // our own temp files; what stays is the system's to clean
            fs::remove_all(path_, ec);
        }
    }

    [[nodiscard]] const fs::path& path() const { return path_; }

private:
    explicit ScratchDir(fs::path path) : path_(std::move(path)) {}

    fs::path path_;
};

// The entries of HEAD's reflog that made a commit here, not those that moved to one.
bool made_here(std::string_view how) {
    if (how.contains("Fast-forward")) {
        return false;
    }
    static constexpr std::array<std::string_view, 5> kMakes{
        "commit", "revert", "cherry-pick", "merge ", "pull"};
    static constexpr std::array<std::string_view, 6> kRebase{
        "(pick)", "(reword)", "(edit)", "(squash)", "(fixup)", "(continue)"};
    return std::ranges::any_of(kMakes, [how](std::string_view m) { return how.starts_with(m); }) ||
           (how.starts_with("rebase") &&
            std::ranges::any_of(kRebase, [how](std::string_view m) { return how.contains(m); }));
}

// One reading of the repository.
class Replay {
public:
    Replay(ProcessShell& shell, fs::path cwd, RunStart start)
        : shell_(shell)
        , cwd_(std::move(cwd))
        , start_(std::move(start))
        , since_(std::chrono::duration_cast<std::chrono::seconds>(start_.at.time_since_epoch())
                     .count()) {}

    asio::awaitable<Answer<GateBaseline>> baseline() {
        const auto fork = co_await line("git merge-base " + start_.commit + " HEAD");
        if (!fork) { // no commit then or now, or none in common: nothing was taken in
            co_return GateBaseline{.tree = start_.commit};
        }
        // A merge that is still open has its files in the tree, too.
        const auto merging = co_await line("git rev-parse -q --verify MERGE_HEAD");
        const auto range = std::format("HEAD {} ^{}", merging.value_or(""), *fork);
        const auto theirs = co_await lines("git rev-list -n 1 " + range);
        if (!theirs) {
            co_return std::unexpected(theirs.error());
        }
        if (theirs->empty()) {
            co_return GateBaseline{.tree = *fork};
        }
        if (auto own = co_await learn_own(*fork); !own) {
            co_return std::unexpected(own.error());
        }
        const auto local = co_await lines("git rev-list " + range + " --not --remotes");
        if (!local) {
            co_return std::unexpected(local.error());
        }
        local_.insert(local->begin(), local->end());
        if (auto read =
                co_await changes_of("git rev-list --reverse --topo-order " + range,
                                    [this](const Commit& c,
                                           std::string_view path,
                                           const Version& was,
                                           const Version& now) { take(c, path, was, now); });
            !read) {
            co_return std::unexpected(read.error());
        }
        if (auto read = co_await read_fork(*fork); !read) {
            co_return std::unexpected(read.error());
        }
        co_return co_await replay(*fork);
    }

private:
    using Path = std::string;

    // A change to replay; the run's own ones stand for what it built on (origins_).
    struct Step {
        Version was;
        Version now;
        bool own = false;
        bool may_have_landed = false; // since the start, in a file the run changed: see landed()
    };

    struct File {
        Version fork{};
        std::vector<Step> steps{};
    };

    asio::awaitable<Answer<std::vector<std::string>>> lines(std::string command) {
        const auto r = co_await shell_.run(std::move(command), cwd_);
        if (!r || r->exit_code != 0) {
            co_return std::unexpected(r ? r->output : r.error());
        }
        std::vector<std::string> out;
        for (const auto part : std::views::split(r->output, '\n')) {
            if (const std::string_view l(part); !l.empty()) {
                out.emplace_back(l);
            }
        }
        co_return out;
    }

    // The hash a command answers with.
    asio::awaitable<Answer<std::string>> line(std::string command) {
        auto all = co_await lines(std::move(command));
        if (!all) {
            co_return std::unexpected(all.error());
        }
        const auto hash = std::ranges::find_if(*all, is_hash); // past a warning of git's
        co_return hash != all->end() ? Answer<std::string>(*hash)
                                     : std::unexpected(std::string("git answered with no hash"));
    }

    asio::awaitable<Answer<void>> changes_of(std::string commits, OnChange on_change) {
        Changes changes(std::move(on_change));
        Fields fields([&changes](std::string_view f) { changes.field(f); });
        // Named first: GCC 14 cannot compile a braced list with temporaries inside a co_await.
        std::vector<std::string> argv{"sh", "-c", std::move(commits) + std::string(kChangesOf)};
        co_return co_await shell_.stream(
            std::move(argv), cwd_, [&fields](std::string_view chunk) { fields.feed(chunk); });
    }

    [[nodiscard]] bool written_by_the_run(const Commit& c) const {
        if (c.at == since_ && !before_.empty() && remade_.contains(c.hash)) {
            return false; // `git commit && lol`: by its date it is as well one of before the start
        }
        return c.at >= since_ && !before_.contains(c.hash) && c.author == c.committer &&
               (made_.contains(c.hash) || (c.committer == me_ && local_.contains(c.hash)));
    }

    // What the run committed since the start, also what no branch holds any more: the entries of
    // this checkout's reflog, then its PRs. Oldest first, or a file's origin would be wrong.
    asio::awaitable<Answer<void>> learn_own(const std::string& fork) {
        if (const auto ident = co_await lines("git var GIT_COMMITTER_IDENT"); ident) {
            for (const auto& l : *ident) {
                if (const auto from = l.rfind('<'), to = l.rfind('>'); from < to && to != l.npos) {
                    me_ = l.substr(from + 1, to - from - 1);
                }
            }
        }
        // Made in the very second the run started, but before it.
        const auto before =
            co_await lines(std::format("git rev-list --since={} {}", since_, start_.commit));
        if (!before) {
            co_return std::unexpected(before.error());
        }
        before_.insert(before->begin(), before->end());
        const auto entries = co_await lines(
            std::format("git log -g --format='%H %gs' --since={} HEAD 2>/dev/null", since_));
        std::vector<std::string> made; // none where the reflog is off
        std::unordered_set<std::string> amended;
        const auto moves = entries.value_or(std::vector<std::string>{});
        for (std::size_t i = 0; i < moves.size(); ++i) {
            const auto hash = moves[i].substr(0, moves[i].find(' '));
            const auto how =
                std::string_view(moves[i]).substr(std::min(hash.size() + 1, moves[i].size()));
            if (!is_hash(hash) || made.size() == kOwnCommits || !made_here(how) ||
                !made_.insert(hash).second) {
                continue;
            }
            const bool amends = how.starts_with("commit (amend)");
            if (amends || how.starts_with("rebase") || how.starts_with("cherry-pick")) {
                remade_.insert(hash);
            }
            // An amended commit keeps its first date, so it can pass for one from before the
            // start. The run's is what it adds to the one it replaced: that one stands for its
            // parent below.
            const auto replaced = i + 1 < moves.size()
                                      ? moves[i + 1].substr(0, moves[i + 1].find(' '))
                                      : start_.commit;
            if (amends && is_hash(replaced)) {
                amended.insert(hash);
                made.push_back(std::format("'{} {}'", hash, replaced));
            } else {
                made.push_back(hash);
            }
        }
        const OnChange learn = [this, &amended](const Commit& c,
                                                std::string_view path,
                                                const Version& was,
                                                const Version& now) {
            if (written_by_the_run(c) || amended.contains(c.hash)) {
                remember(c, path, was, now);
            }
        };
        if (!made.empty()) {
            std::string list = "printf '%s\\n'";
            for (const auto& hash : made | std::views::reverse) {
                list += " " + hash;
            }
            if (auto read = co_await changes_of(std::move(list), learn); !read) {
                co_return std::unexpected(read.error());
            }
        }
        std::string heads;
        for (const auto& head : start_.landed) {
            if (is_hash(head)) {
                heads += " " + head;
            }
        }
        if (heads.empty()) {
            co_return Answer<void>{};
        }
        const auto ours = co_await lines(
            std::format("git rev-list --reverse --topo-order --ignore-missing{} ^{} --not "
                        "--remotes='*/HEAD' --remotes='*/main' --remotes='*/master'",
                        heads,
                        fork));
        if (!ours || ours->empty()) {
            co_return Answer<void>{}; // an object git no longer has: those changes stay unknown
        }
        std::string list = "printf '%s\\n'";
        for (const auto& hash : *ours | std::views::take(kOwnCommits)) {
            local_.insert(hash);
            list += " " + hash;
        }
        co_return co_await changes_of(std::move(list), learn);
    }

    // `now` is what the run made of a file; it traces back to the version it first laid hands on.
    void remember(const Commit& c, std::string_view path, const Version& was, const Version& now) {
        if (c.merge) {
            merged_.insert(now.blob);
        }
        auto& of_file = origins_[Path(path)];
        const auto before = of_file.find(was.blob);
        of_file.insert_or_assign(now.blob, before == of_file.end() ? was : Version(before->second));
    }

    [[nodiscard]] const Version* origin(std::string_view path, const Version& now) const {
        const auto of_file = origins_.find(path);
        if (of_file == origins_.end()) {
            return nullptr;
        }
        const auto at = of_file->second.find(now.blob);
        return at == of_file->second.end() ? nullptr : &at->second;
    }

    void take(const Commit& c, std::string_view path, const Version& was, const Version& now) {
        if (written_by_the_run(c)) {
            remember(c, path, was, now);
        }
        const auto* from = origin(path, now);
        const bool may_have_landed = c.at >= since_ && origins_.contains(path);
        auto& steps = files_[Path(path)].steps;
        if (from != nullptr) {
            steps.push_back({.was = {}, .now = *from, .own = true});
        } else if (!may_have_landed && !steps.empty() && !steps.back().own &&
                   !steps.back().may_have_landed && steps.back().now == was) {
            steps.back().now = now; // the usual case: a line of commits on top of each other
        } else {
            steps.push_back({.was = was, .now = now, .may_have_landed = may_have_landed});
        }
    }

    // The versions the replay starts from.
    asio::awaitable<Answer<void>> read_fork(const std::string& fork) {
        Fields fields([this](std::string_view entry) { // <mode> <type> <hash>\t<path>
            const auto tab = entry.find('\t');
            const auto w = words(entry.substr(0, tab));
            if (tab == entry.npos || w.size() != 3) {
                return;
            }
            if (const auto file = files_.find(entry.substr(tab + 1)); file != files_.end()) {
                file->second.fork = {.mode = std::string(w[0]), .blob = std::string(w[2])};
            }
        });
        std::vector<std::string> argv{"git", "ls-tree", "-r", "-z", "--full-tree", fork};
        co_return co_await shell_.stream(
            std::move(argv), cwd_, [&fields](std::string_view chunk) { fields.feed(chunk); });
    }

    asio::awaitable<Answer<GateBaseline>> replay(std::string fork) {
        auto scratch = ScratchDir::make();
        if (!scratch) {
            co_return std::unexpected(scratch.error());
        }
        GateBaseline out{.commits = true};
        std::string gone;
        std::string there;
        for (const auto& [path, file] : files_) {
            std::optional<Version> now = file.fork;
            for (const auto& step : file.steps) {
                const auto& was = step.own ? file.fork : step.was;
                if (was == step.now || *now == step.now ||
                    (step.may_have_landed && co_await landed(path, step, *scratch))) {
                    continue;
                }
                if (*now == was) {
                    now = step.now;
                    continue;
                }
                now = co_await put_together(*now, was, step.now, *scratch);
                if (!now) {
                    break;
                }
            }
            if (!now) {
                out.unknown.insert(path);
            } else if (*now != file.fork) {
                auto& entries = now->exists() ? there : gone;
                entries +=
                    now->exists()
                        ? std::format("{} {}\t{}", now->mode, now->blob, path)
                        : std::format("0 {}\t{}", std::string(file.fork.blob.size(), '0'), path);
                entries.push_back('\0');
            }
        }
        if (gone.empty() && there.empty()) {
            out.tree = std::move(fork);
            co_return out;
        }
        // What is gone first: its name may be a directory now.
        const auto list = scratch->path() / "entries";
        if (auto written = tools::write_private(list, gone + there); !written) {
            co_return std::unexpected(written.error());
        }
        auto tree = co_await line(
            std::format("export GIT_INDEX_FILE={}; git read-tree {} && git update-index -z "
                        "--index-info < {} && git write-tree --missing-ok",
                        agent::shell_quote((scratch->path() / "index").string()),
                        fork,
                        agent::shell_quote(list.string())));
        if (!tree) {
            co_return std::unexpected(tree.error());
        }
        out.tree = std::move(*tree);
        co_return out;
    }

    // Did GitHub make `step` of the run's PR, on top of what others changed in that file meanwhile?
    // Then it is a version the run committed once the others' part is taken out again. One merge
    // for each version the run built on (mostly one), however many it made of it.
    asio::awaitable<bool> landed(std::string_view path, Step step, const ScratchDir& scratch) {
        const auto of_file = origins_.find(path);
        if (of_file == origins_.end()) {
            co_return false;
        }
        std::unordered_set<std::string> tried;
        for (const auto& from : of_file->second | std::views::values) {
            if (!tried.insert(from.blob).second) {
                continue;
            }
            std::optional<Version> own = step.now;
            if (from != step.was) {
                own = co_await put_together(step.now, step.was, from, scratch);
            }
            // What a merge of the run's changes is what it took in.
            if (!own || *own == from || merged_.contains(own->blob)) {
                continue;
            }
            if (const auto* const built_on = origin(path, *own);
                built_on != nullptr && *built_on == from) {
                co_return true;
            }
        }
        co_return false;
    }

    // `was` → `theirs` on top of `ours`, a three-way merge. Where they conflict both stand between
    // conflict markers, and guards::LooseningScanner holds nothing there against the run.
    asio::awaitable<std::optional<Version>>
    put_together(Version ours, Version was, Version theirs, const ScratchDir& scratch) {
        if (!ours.regular() || !theirs.regular() || ++merges_ > kMerges) {
            co_return std::nullopt; // one side deleted it, or it is no file
        }
        const auto dir = agent::shell_quote(scratch.path().string());
        auto blob = co_await line(std::format(
            "cat() {{ git cat-file blob \"$1\"; }}; cat {1} > {0}/ours && {2} > {0}/was && cat {3} "
            "> {0}/theirs && {{ git merge-file -q {0}/ours {0}/was {0}/theirs; [ $? -lt 128 ]; }} "
            "&& git hash-object -w --no-filters {0}/ours",
            dir,
            ours.blob,
            was.regular() ? "cat " + was.blob : ":",
            theirs.blob));
        if (!blob) {
            co_return std::nullopt; // a binary file
        }
        co_return Version{.mode = std::move(theirs.mode), .blob = std::move(*blob)};
    }

    ProcessShell& shell_;
    fs::path cwd_;
    RunStart start_;
    std::int64_t since_;
    std::string me_;                         // the committer's address in this checkout
    std::unordered_set<std::string> made_;   // commits made in this checkout since the start
    std::unordered_set<std::string> local_;  // commits no remote has
    std::unordered_set<std::string> before_; // commits the start holds, of its own second
    std::unordered_set<std::string> remade_; // of made_, those that keep another commit's date
    // Per file, each version the run committed → the one it had when the run first touched it.
    std::map<Path, std::map<std::string, Version, std::less<>>, std::less<>> origins_;
    std::unordered_set<std::string> merged_;  // of those versions, the ones a merge made
    std::map<Path, File, std::less<>> files_; // that a commit since the fork changed
    std::size_t merges_ = 0;
};

} // namespace

asio::awaitable<Answer<GateBaseline>>
gate_baseline(ProcessShell& shell, fs::path cwd, RunStart start) {
    Replay replay(shell, std::move(cwd), std::move(start));
    co_return co_await replay.baseline();
}

} // namespace lol::app
