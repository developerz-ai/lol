#include "lol/app/gate_baseline.hpp"

#include "lol/agent/commands.hpp"

#include <algorithm>
#include <format>
#include <ranges>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace lol::app {

namespace fs = std::filesystem;
namespace asio = boost::asio;

namespace {

template <typename T>
using Answer = std::expected<T, std::string>;

using Hashes = std::vector<std::string>;

std::vector<std::string> split(std::string_view text, char by) {
    std::vector<std::string> out;
    for (const auto part : std::views::split(text, by)) {
        out.emplace_back(std::string_view(part));
    }
    return out;
}

std::string spaced(const Hashes& hashes) {
    std::string out;
    for (const auto& hash : hashes) {
        out += " " + hash;
    }
    return out;
}

// A commit the start does not hold.
struct Commit {
    Hashes parents{};
    std::string author{}; // name, address and date: a rebase and a cherry-pick keep them
    bool own = false;     // the run made it
    // What the run made it from when that is not its parents: the commit an amend replaced, the
    // branch and its new base of a rebase, the base and the head of a squashed PR.
    Hashes sides{};
    std::string unclear{}; // why git did not record whose lines are whose
};

// One reading of the repository.
class History {
public:
    History(ProcessShell& shell, fs::path cwd, RunStart start)
        : shell_(shell), cwd_(std::move(cwd)), start_(std::move(start)) {
        std::erase_if(start_.landed, [](const std::string& head) { // they go into commands
            return head.empty() || head.find_first_not_of("0123456789abcdef") != head.npos;
        });
    }

    asio::awaitable<Answer<GateBaseline>> baseline() {
        // A merge that is still open has its files in the tree, too: with a head for each branch.
        auto tips = co_await lines(std::format(
            "git rev-parse -q --verify {}^{{commit}} && git rev-parse -q --verify HEAD && "
            "cat \"$(git rev-parse --git-path MERGE_HEAD)\" 2>/dev/null; true",
            start_.commit));
        if (!tips) {
            co_return std::unexpected(tips.error());
        }
        if (tips->size() < 2) { // no commit then or now: nothing was taken in
            co_return GateBaseline{.tree = start_.commit};
        }
        start_.commit = tips->front();
        tips->erase(tips->begin());
        head_ = tips->front();
        if (head_ == start_.commit && tips->size() == 1) {
            co_return GateBaseline{.tree = head_};
        }
        if (auto read = co_await read_commits(*tips); !read) {
            co_return std::unexpected(read.error());
        }
        auto tree = co_await joined(*tips);
        if (!tree) {
            co_return std::unexpected(tree.error());
        }
        co_return GateBaseline{.tree = std::move(*tree),
                               .commits = head_ != start_.commit,
                               .unknown = std::move(unknown_)};
    }

private:
    asio::awaitable<Answer<std::string>> output(std::string command) {
        std::string out;
        // Named first: GCC 14 cannot compile a braced list with temporaries inside a co_await.
        std::vector<std::string> argv{"sh", "-c", std::move(command)};
        const auto ran = co_await shell_.stream(
            std::move(argv), cwd_, [&out](std::string_view chunk) { out += chunk; });
        if (!ran) {
            co_return std::unexpected(ran.error());
        }
        co_return out;
    }

    asio::awaitable<Answer<std::vector<std::string>>> lines(std::string command) {
        auto text = co_await output(std::move(command));
        if (!text) {
            co_return std::unexpected(text.error());
        }
        auto out = split(*text, '\n');
        std::erase(out, "");
        co_return out;
    }

    // The moves of a reflog since the start, the oldest first: a hash and how it came to be there.
    asio::awaitable<Answer<std::vector<std::string>>> moves(std::string_view of) {
        auto out = co_await lines(entries("%H %gs", of));
        if (out) {
            std::ranges::reverse(*out);
        }
        co_return out;
    }

    [[nodiscard]] std::string entries(std::string_view format, std::string_view of) const {
        const auto since =
            std::chrono::duration_cast<std::chrono::seconds>(start_.at.time_since_epoch());
        return std::format("git log -g --no-show-signature --format='{}' --since=@{} {}",
                           format,
                           since.count(),
                           of);
    }

    asio::awaitable<Answer<void>> read_commits(const Hashes& tips) {
        const auto here = co_await moves("HEAD");
        const auto elsewhere = co_await moves("--branches");
        if (!here || !elsewhere) {
            co_return std::unexpected(here ? elsewhere.error() : here.error());
        }
        if (head_ != start_.commit && (here->empty() || !here->back().starts_with(head_))) {
            co_return std::unexpected(std::string("the reflog of HEAD does not end at HEAD"));
        }
        const auto log = co_await lines(
            std::format("{{ {}; }} | git log --stdin --no-show-signature --ignore-missing "
                        "--format='%H%x09%P%x09%an <%ae> %at'{}{} ^{}",
                        entries("%H", "HEAD"),
                        spaced(tips),
                        spaced(start_.landed),
                        start_.commit));
        if (!log) {
            co_return std::unexpected(log.error());
        }
        for (const auto& line : *log) {
            const auto field = split(line, '\t');
            auto parents = split(field.at(1), ' ');
            std::erase(parents, "");
            commits_.emplace(field.at(0),
                             Commit{.parents = std::move(parents), .author = field.back()});
        }
        const auto finished = co_await made_here(*here);
        if (!finished) {
            co_return std::unexpected(finished.error());
        }
        if (!*finished) {
            co_return std::unexpected(std::string("a rebase is not finished"));
        }
        if (auto read = co_await made_elsewhere(*elsewhere); !read) {
            co_return read;
        }
        for (const auto& head : start_.landed) {
            if (auto read = co_await landed(head); !read) {
                co_return read;
            }
        }
        std::unordered_set<std::string> authors;
        for (const auto& commit : commits_ | std::views::values) {
            if (commit.own && commit.sides.empty() && commit.unclear.empty()) {
                authors.insert(commit.author);
            }
        }
        for (auto& commit : commits_ | std::views::values) {
            if ((!commit.own || !commit.unclear.empty()) && commit.parents.size() == 1 &&
                authors.contains(commit.author)) {
                commit.own = true;
                commit.unclear.clear();
            }
        }
        co_return Answer<void>{};
    }

    void own(const std::string& hash, Hashes sides = {}, std::string unclear = {}) {
        if (const auto at = commits_.find(hash); at != commits_.end() && !at->second.own) {
            at->second.own = true;
            at->second.sides = std::move(sides);
            at->second.unclear = std::move(unclear);
        }
    }

    // Where the branch that `finish` (`rebase (finish): returning to refs/heads/x`) names stood
    // before: `git rebase <base> x` is asked for from another branch. Empty: it has no record.
    asio::awaitable<Answer<std::string>> stood_at(std::string finish, std::string hash) {
        constexpr std::string_view kBranch = "refs/heads/";
        const auto name = finish.find(kBranch);
        if (name == std::string::npos) {
            co_return std::string();
        }
        const auto all = co_await lines(
            std::format("git log -g --no-show-signature --format='%H %gs' {} -- 2>/dev/null",
                        agent::shell_quote(finish.substr(name))));
        if (!all) {
            co_return std::unexpected(all.error());
        }
        const auto end = std::ranges::find_if(*all, [&hash](std::string_view move) {
            return move.starts_with(hash) && move.contains("(finish)");
        });
        if (end == all->end() || std::next(end) == all->end()) {
            co_return std::string();
        }
        co_return std::next(end)->substr(0, std::next(end)->find(' '));
    }

    // False when a rebase is still under way.
    asio::awaitable<Answer<bool>> made_here(const std::vector<std::string>& moves) {
        std::string before = start_.commit;
        std::string tip; // of the branch being rebased
        std::string onto;
        for (const auto& move : moves) {
            const auto hash = move.substr(0, move.find(' '));
            const auto how = std::string_view(move).substr(std::min(hash.size() + 1, move.size()));
            const auto step = how.substr(0, how.find(": ")); // `rebase (pick)`, `commit`, …
            if (step.ends_with("(start)")) {
                tip = before;
                onto = hash;
            } else if (step.ends_with("(finish)") || step.ends_with("(abort)")) {
                if (step.ends_with("(finish)") && !tip.empty()) {
                    auto stood = co_await stood_at(std::string(how), hash);
                    if (!stood) {
                        co_return std::unexpected(stood.error());
                    }
                    if (!stood->empty()) {
                        tip = std::move(*stood);
                    }
                }
                if (tip.empty()) {
                    own(hash, {}, "a rebase was under way when it started");
                } else if (hash != tip && hash != onto) {
                    own(hash, {tip, onto});
                }
                tip.clear();
            } else if (!tip.empty()) {
                // A step of the rebase: its end says what became of the branch.
            } else if (how.starts_with("commit (amend)")) {
                if (hash != before) {
                    own(hash, {before});
                }
            } else if (how.starts_with("commit (cherry-pick)")) {
                own(hash, {}, "a conflict in a cherry-pick was settled by hand");
            } else if (how.starts_with("commit") || how.starts_with("revert") ||
                       ((how.starts_with("merge ") || how.starts_with("pull")) &&
                        !how.contains("Fast-forward"))) {
                own(hash);
            }
            before = hash;
        }
        const bool over = tip.empty();
        co_return over;
    }

    // A worker commits in a checkout of its own; its branch keeps the record. Another session's may
    // stand there as well, and comes back through the remote.
    asio::awaitable<Answer<void>> made_elsewhere(const std::vector<std::string>& moves) {
        std::unordered_set<std::string> made;
        for (const auto& move : moves) {
            const auto hash = move.substr(0, move.find(' '));
            if (const auto at = commits_.find(hash);
                at != commits_.end() && !at->second.own &&
                move.substr(hash.size()).starts_with(" commit")) {
                made.insert(hash);
            }
        }
        if (made.empty()) {
            co_return Answer<void>{};
        }
        const auto local = co_await lines(
            std::format("{{ {}; }} | git rev-list --stdin ^{} --not --remotes='*/HEAD' "
                        "--remotes='*/main' --remotes='*/master'",
                        entries("%H", "--branches"),
                        start_.commit));
        if (!local) {
            co_return std::unexpected(local.error());
        }
        for (const auto& hash : *local) {
            if (made.contains(hash)) {
                own(hash);
            }
        }
        co_return Answer<void>{};
    }

    // The commits `from` leads to, up to the start and to those of the run's when `past_own` is
    // off.
    [[nodiscard]] std::unordered_set<std::string> reach(const std::string& from,
                                                        bool past_own = true) const {
        std::unordered_set<std::string> seen;
        for (Hashes next{from}; !next.empty();) {
            const auto hash = std::move(next.back());
            next.pop_back();
            const auto at = commits_.find(hash);
            if (at == commits_.end() || !seen.insert(hash).second ||
                (at->second.own && !past_own)) {
                continue;
            }
            next.insert(next.end(), at->second.parents.begin(), at->second.parents.end());
        }
        return seen;
    }

    // A PR of the run's that came back: as a merge, or as the one commit whose files are what git
    // makes of its parent and the PR. A rebased one is copies of its commits.
    asio::awaitable<Answer<void>> landed(std::string head) {
        const auto pr = commits_.find(head);
        if (pr == commits_.end()) {
            co_return Answer<void>{};
        }
        const auto merge = std::ranges::find_if(commits_, [&head](const auto& c) {
            return std::ranges::contains(c.second.parents | std::views::drop(1), head);
        });
        if (!pr->second.own) { // made in a checkout whose record is gone
            const auto others =
                reach(merge == commits_.end() ? head_ : merge->second.parents.front());
            for (const auto& hash : reach(head)) {
                if (!others.contains(hash)) {
                    own(hash);
                }
            }
        }
        if (merge != commits_.end() || reach(head_).contains(head)) {
            co_return Answer<void>{};
        }
        const auto squashed = co_await lines(std::format(
            "f=$(git diff --name-only --no-renames -z $(git merge-base {0} {1}) {0} | tr '\\0' "
            "'\\n' | head -n 1); git rev-list --no-merges -n 50 {1} ^{2} -- \":(top,literal)$f\" | "
            "while read c; do if [ \"$(git merge-tree --write-tree $c^ {0} 2>/dev/null)\" = "
            "\"$(git rev-parse $c^{{tree}})\" ]; then echo $c; break; fi; done",
            head,
            head_,
            start_.commit));
        if (!squashed) {
            co_return std::unexpected(squashed.error());
        }
        if (!squashed->empty()) {
            const auto& hash = squashed->front();
            own(hash, {commits_.at(hash).parents.front(), head});
        }
        co_return Answer<void>{};
    }

    // The files of `hash` as they would be without the run: a commit or a tree.
    asio::awaitable<Answer<std::string>> without_run(std::string hash) {
        const auto at = commits_.find(hash);
        if (at == commits_.end()) {
            co_return hash; // the start holds it
        }
        const auto [known, first] = without_.try_emplace(
            hash, std::unexpected(std::string("its commits are made of each other")));
        auto& out = known->second;
        if (!first) {
            co_return out;
        }
        const auto& commit = at->second;
        if (!commit.unclear.empty()) {
            out = std::unexpected(commit.unclear);
        } else if (commit.own) {
            out = co_await joined(commit.sides.empty() ? commit.parents : commit.sides);
        } else {
            out = hash;
            for (const auto& own : reach(hash, false)) { // taken back out, the last ones of the run
                if (!out || !commits_.at(own).own) {
                    continue;
                }
                const auto clean = co_await without_run(own);
                if (clean) {
                    out = co_await merged(own, *out, *clean);
                } else {
                    out = clean;
                }
            }
        }
        co_return out;
    }

    // The same for what the run put together from `sides`.
    asio::awaitable<Answer<std::string>> joined(Hashes sides) {
        if (sides.empty()) {
            co_return co_await tree_of("git hash-object -t tree /dev/null");
        }
        auto out = co_await without_run(sides.front());
        for (const auto& side : sides | std::views::drop(1)) {
            const auto theirs = co_await without_run(side);
            const auto fork = co_await tree_of(std::format(
                "git merge-base {} {} || git hash-object -t tree /dev/null", sides.front(), side));
            const auto base = fork ? co_await without_run(*fork) : fork;
            if (!out || !theirs || !base) {
                co_return !out ? out : !theirs ? theirs : base;
            }
            out = co_await merged(*base, *out, *theirs);
        }
        co_return out;
    }

    asio::awaitable<Answer<std::string>> tree_of(std::string command) {
        const auto said = co_await lines(std::move(command));
        if (!said || said->empty()) {
            co_return std::unexpected(said ? std::string("git named no tree") : said.error());
        }
        co_return said->front();
    }

    // `base` → `theirs` on top of `ours`. Where they conflict both stand between conflict markers,
    // which guards::LooseningScanner reads.
    asio::awaitable<Answer<std::string>>
    merged(std::string base, std::string ours, std::string theirs) {
        if (base == theirs || ours == theirs) {
            co_return ours;
        }
        if (base == ours) {
            co_return theirs;
        }
        const auto said = co_await output(std::format(
            "export GIT_AUTHOR_NAME=lol GIT_AUTHOR_EMAIL=lol GIT_COMMITTER_NAME=lol "
            "GIT_COMMITTER_EMAIL=lol; c() {{ git commit-tree -m lol \"$@\"; }}; b=$(c {}^{{tree}}) "
            "&& o=$(c {}^{{tree}} -p $b) && t=$(c {}^{{tree}} -p $b) && {{ git -c "
            "merge.conflictStyle=merge merge-tree --write-tree -z $o $t; [ $? -le 1 ]; }}",
            base,
            ours,
            theirs));
        if (!said) {
            co_return std::unexpected(said.error());
        }
        const auto fields = split(*said, '\0'); // the tree, then `<mode> <hash> <stage>\t<path>`…
        std::unordered_map<std::string, int> sides;
        for (const auto& field : fields | std::views::drop(1)) {
            const auto tab = field.find('\t');
            if (tab == field.npos || tab == 0) {
                break;
            }
            sides[field.substr(tab + 1)] += field[tab - 1] == '1' ? 0 : 1;
        }
        for (const auto& [path, have] : sides) {
            if (have < 2) {
                unknown_.insert(path);
            }
        }
        co_return fields.front();
    }

    ProcessShell& shell_;
    fs::path cwd_;
    RunStart start_;
    std::string head_;
    std::unordered_map<std::string, Commit> commits_; // that the start does not hold
    std::unordered_map<std::string, Answer<std::string>> without_;
    std::set<std::string, std::less<>> unknown_;
};

} // namespace

asio::awaitable<Answer<GateBaseline>>
gate_baseline(ProcessShell& shell, fs::path cwd, RunStart start) {
    History history(shell, std::move(cwd), std::move(start));
    co_return co_await history.baseline();
}

} // namespace lol::app
