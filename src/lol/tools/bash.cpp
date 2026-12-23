// bash (contracts § 3): no wall-clock kill. A foreground command dies only after silence_ms without
// new output and moves to the background when still running at the window; background commands
// (no silence kill unless asked) are checked for an instant failure, then report back through a
// reminder. `until` (decision 019) returns, or wakes the agent, at the first line that matches.

#include "lol/guards/guards.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/tools/listening.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/regex_guard.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/tasks.hpp"
#include "lol/tools/walk.hpp"
#include "lol/tools/workers.hpp"

#include <unistd.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/regex.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

namespace lol::tools {

namespace asio = boost::asio;
using std::chrono::milliseconds;

namespace {

using Words = std::vector<std::string>;

std::string_view base_of(std::string_view w) {
    const auto slash = w.rfind('/');
    return slash == std::string_view::npos ? w : w.substr(slash + 1);
}

bool one_of(std::string_view w, std::initializer_list<std::string_view> set) {
    return std::ranges::find(set, w) != set.end();
}

// Past the launchers in front of the program that runs: `timeout 5m`, `nice -n 5`,
// `heavy --label x`, `npx`, `uv run`, `bundle exec`, `python -m` and the like.
std::size_t program_index(const Words& w) {
    std::size_t i = 0;
    while (i < w.size()) {
        const auto b = base_of(w[i]);
        if (one_of(b,
                   {"timeout",
                    "nice",
                    "ionice",
                    "heavy",
                    "npx",
                    "bunx",
                    "pnpx",
                    "stdbuf",
                    "env",
                    "xargs",
                    "chronic"})) {
            for (++i; i < w.size() && w[i].starts_with('-'); ++i) {
                if (one_of(w[i],
                           {"-n",
                            "-s",
                            "-k",
                            "-c",
                            "-o",
                            "-e",
                            "-I",
                            "--label",
                            "--signal",
                            "--kill-after",
                            "--adjustment"})) {
                    ++i; // the option's value
                }
            }
            if (b == "timeout" && i < w.size()) {
                ++i; // the duration
            }
            continue;
        }
        if (i + 1 < w.size() &&
            ((one_of(b, {"uv", "poetry", "pipenv", "pdm", "hatch", "rye"}) && w[i + 1] == "run") ||
             (b == "bundle" && w[i + 1] == "exec") ||
             (b.starts_with("python") && w[i + 1] == "-m"))) {
            i += 2;
            continue;
        }
        break;
    }
    return i;
}

// The first word after `from` that is not an option.
std::string_view operand(const Words& w, std::size_t from) {
    for (auto i = from; i < w.size(); ++i) {
        if (!w[i].starts_with('-')) {
            return w[i];
        }
    }
    return {};
}

// A program or script named for a suite: bin/check, run_tests.sh, build.sh, `npm run typecheck`.
bool suite_name(std::string_view name) {
    static const boost::regex kWord(
        R"((^|[-_./:])(test|tests|spec|check|verify|build|typecheck|tsc)([-_./:]|$))");
    return boost::regex_search(name.begin(), name.end(), kWord);
}

bool names_tests(std::string_view name) {
    return name.find("test") != std::string_view::npos ||
           name.find("spec") != std::string_view::npos;
}

// A test run aimed at one file, one filter or one named test is small; the whole suite is heavy.
Weight test_run(const Words& w, std::size_t args_from) {
    std::size_t targets = 0;
    for (auto i = args_from; i < w.size(); ++i) {
        const std::string_view a = w[i];
        if (one_of(a,
                   {"-k",
                    "-R",
                    "-run",
                    "--run",
                    "-t",
                    "--filter",
                    "--testNamePattern",
                    "--test",
                    "--grep",
                    "-g"})) {
            return Weight::small;
        }
        // An option whose value is a place, a config or a count, or one that only excludes
        // (ctest -E, -LE): its value is no target, and alone it still runs the whole suite.
        if (one_of(
                a,
                {"--test-dir", "--preset",     "-C", "--build-config",  "-j",        "--parallel",
                 "-L",         "-LE",          "-E", "--exclude-regex", "-O",        "--output-log",
                 "--timeout",  "--repeat",     "-c", "--config",        "--rootdir", "-p",
                 "-n",         "--maxWorkers", "-w"})) {
            ++i;
            continue;
        }
        if (a.find_first_of("<>") != std::string_view::npos) {
            if (a.ends_with('>') || a.ends_with('<')) {
                ++i; // `> out.log`: the next word is where output goes, not a target
            }
            continue;
        }
        if (a.starts_with('-') ||
            std::ranges::all_of(a, [](char c) { return c >= '0' && c <= '9'; })) {
            continue; // an option, or what is left of `2>&1` once `&` split it
        }
        if (a.find("...") != std::string_view::npos || a == "." || a == "./") {
            return Weight::heavy; // every package below
        }
        ++targets;
    }
    return targets == 1 ? Weight::small : Weight::heavy;
}

Weight weigh_one(const Words& w) {
    const auto p = program_index(w);
    if (p >= w.size()) {
        return Weight::light;
    }
    const auto prog = base_of(w[p]);
    // The shell's own `test` (spelled bare: `bin/test` is a script) and the readers: their
    // arguments may say "test" or "build".
    if (one_of(w[p],
               {"test",
                "[",
                "[[",
                "echo",
                "printf",
                "cat",
                "grep",
                "rg",
                "ls",
                "find",
                "git",
                "sed",
                "awk",
                "head",
                "tail",
                "wc"})) {
        return Weight::light;
    }
    if (one_of(prog,
               {"pytest",
                "py.test",
                "jest",
                "vitest",
                "mocha",
                "rspec",
                "phpunit",
                "ava",
                "karma",
                "playwright",
                "cypress",
                "ctest"})) {
        return test_run(w, p + 1);
    }
    if (one_of(prog,
               {"make",
                "gmake",
                "ninja",
                "tsc",
                "mvn",
                "mvnw",
                "gradle",
                "gradlew",
                "bazel",
                "bazelisk",
                "sbt",
                "tox",
                "nox",
                "msbuild",
                "xcodebuild"})) {
        return Weight::heavy;
    }
    if (prog == "cmake") {
        return std::ranges::find(w, "--build") != w.end() ? Weight::heavy : Weight::light;
    }
    const auto sub = operand(w, p + 1);
    if (one_of(prog, {"cargo", "go", "dotnet", "swift", "mix", "zig", "deno", "flutter"})) {
        if (sub == "test") {
            return test_run(w, static_cast<std::size_t>(std::ranges::find(w, sub) - w.begin()) + 1);
        }
        return one_of(sub, {"build", "check", "bench", "clippy", "vet", "compile"}) ? Weight::heavy
                                                                                    : Weight::light;
    }
    if (one_of(prog, {"npm", "pnpm", "yarn", "bun"})) {
        if (sub == "test" || sub == "t") {
            return test_run(w, static_cast<std::size_t>(std::ranges::find(w, sub) - w.begin()) + 1);
        }
        // `npm run test:unit` runs a whole script: never known to be one file
        const auto at = static_cast<std::size_t>(std::ranges::find(w, sub) - w.begin());
        const auto script = sub == "run" ? operand(w, at + 1) : sub;
        return suite_name(script) ? Weight::heavy : Weight::light;
    }
    if (suite_name(prog)) {
        return names_tests(prog) ? test_run(w, p + 1) : Weight::heavy;
    }
    return Weight::light;
}

} // namespace

Weight weigh(std::string_view command, std::span<const std::string> gate_commands) {
    if (std::ranges::any_of(gate_commands, [command](const std::string& gate) {
            return !gate.empty() && command.find(gate) != std::string_view::npos;
        })) {
        return Weight::heavy;
    }
    auto worst = Weight::light;
    for (const auto& words : guards::command_words(command)) {
        worst = std::max(worst, weigh_one(words));
    }
    return worst;
}

namespace {

constexpr milliseconds kGitDeadline{30'000}; // a probe: answers at once or never
constexpr milliseconds kGitSilence{120'000}; // a diff of any size, as long as git writes
constexpr std::size_t kTailLines = 20;
constexpr std::size_t kTailBytes = 3000;
constexpr std::size_t kNameBytes = 80;

// What a background command is called when the model gave it no description: how it starts.
std::string name_of(std::string_view command) {
    command.remove_prefix(std::min(command.size(), command.find_first_not_of(" \t\n")));
    const auto line = command.substr(0, command.find('\n'));
    if (line.size() <= kNameBytes) {
        return std::string(line);
    }
    // After a whole word: half a key is one no redaction knows.
    const auto gap = line.find_last_of(" \t", kNameBytes);
    return std::string(line.substr(0, gap == std::string_view::npos ? 0 : gap)) + " …";
}

// Kills the foreground job when the call ends any way but "moved to the background" (cancel,
// exception): no command outlives the tool call that owned it.
class ForegroundLease {
public:
    explicit ForegroundLease(std::shared_ptr<Job> job) : job_(std::move(job)) {}

    ForegroundLease(const ForegroundLease&) = delete;
    ForegroundLease& operator=(const ForegroundLease&) = delete;
    ForegroundLease(ForegroundLease&&) = delete;
    ForegroundLease& operator=(ForegroundLease&&) = delete;

    ~ForegroundLease() {
        if (job_ && !job_->settled()) {
            job_->kill("cancelled");
        }
    }

    void release() noexcept { job_.reset(); }

private:
    std::shared_ptr<Job> job_;
};

// `pipe_codes`: a build or a test whose last pipe had more than one command also says how each of
// them ended, as the last line of the output. Its own exit code is the last command's alone:
// `make test | tail` ends with 0 however the tests went.
std::string wrap(std::string_view command, bool pipe_codes) {
    // fd 3 carries the final cwd back without touching the model-visible output. An EXIT trap,
    // so `cd sub; exit 0` reports it too; bash keeps the command's own exit status.
    constexpr std::string_view kCodes =
        R"(__lol=("${PIPESTATUS[@]}"); [ ${#__lol[@]} -gt 1 ] && IFS=" " && )"
        R"(echo "[exit codes of the pipe: ${__lol[*]}]"; )";
    return std::format("trap '{}pwd -P >&3 2>/dev/null' EXIT\n{}",
                       pipe_codes ? kCodes : std::string_view(),
                       command);
}

std::string first_word(std::string_view out) {
    return std::string(out.substr(0, out.find_first_of(" \n")));
}

// A git command's stdout (its first `max_out` bytes), or why it failed.
asio::awaitable<std::expected<std::string, std::string>>
git_out(const Ctx& ctx,
        const std::filesystem::path& root,
        const std::vector<std::string>& env,
        std::vector<std::string> argv,
        std::size_t max_out = 4096) {
    const auto what = std::format("git {}", argv.at(1));
    auto run = co_await run_command(
        SpawnSpec{.argv = std::move(argv),
                  .cwd = root,
                  .env = env,
                  .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit}},
        max_out,
        kGitDeadline);
    if (!run) {
        co_return std::unexpected(std::format("{}: {}", what, run.error()));
    }
    if (run->exit_code != 0) {
        co_return std::unexpected(std::format(
            "{}: exit {}: {}", what, run->exit_code, run->err.substr(0, run->err.find('\n'))));
    }
    co_return std::move(run->out);
}

// One `git diff -U0` of the commit candidate streamed through the secret scanner: no size limit
// and no deadline, only the silence window (a git that stops writing is stuck). A refusal when it
// cannot be read whole.
asio::awaitable<std::expected<std::vector<guards::SecretHit>, std::string>>
scan_diff_of(std::vector<std::string> argv,
             const std::filesystem::path& dir,
             const Ctx& ctx,
             std::vector<std::string> env) {
    SpawnSpec spec{
        .argv = std::move(argv),
        .cwd = dir,
        .env = std::move(env),
        .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit},
    };
    guards::SecretScanner scanner(ctx.services.scrubber ? ctx.services.scrubber() : nullptr);
    auto diff = co_await stream_command(
        std::move(spec),
        [&scanner](std::string_view chunk) { // the stream ends before this frame does
            scanner.feed(chunk);
            return true;
        },
        kGitSilence);
    if (!diff) {
        co_return std::unexpected(diff.error());
    }
    if (diff->exit_code != 0) {
        co_return std::unexpected(std::format("git exit {}: {}", diff->exit_code, diff->err));
    }
    co_return std::move(scanner).finish();
}

// A copy of git's index, for what runs ahead of the call: the call itself must find the index as
// it was (`! git diff --quiet && git add -A && git commit` has nothing to commit after its own
// `git add`), and so must whoever is told that it did not run. Deleted with its owner.
class IndexCopy {
public:
    explicit IndexCopy(const std::filesystem::path& index) {
        static std::atomic<unsigned> made{0};
        path_ = std::format("{}.lol-{}-{}", index.string(), ::getpid(), ++made);
        std::filesystem::copy_file(index, path_, failed_);
        if (failed_ == std::errc::no_such_file_or_directory) {
            failed_.clear(); // nothing was ever staged: git starts an empty one there
        }
    }

    IndexCopy(const IndexCopy&) = delete;
    IndexCopy& operator=(const IndexCopy&) = delete;
    IndexCopy(IndexCopy&&) = delete;
    IndexCopy& operator=(IndexCopy&&) = delete;

    ~IndexCopy() {
        std::error_code gone;
        std::filesystem::remove(path_, gone);
        std::filesystem::remove(path_.string() + ".lock", gone); // of a git that was cut
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

    // Without what is staged already, the scan would miss it.
    [[nodiscard]] const std::error_code& failed() const noexcept { return failed_; }

private:
    std::filesystem::path path_;
    std::error_code failed_;
};

// The call's own `git add` (plan.stage), run first on a copy of the index (in `env`), so that it
// holds what the call commits. One that failed or was cut leaves out files the line may still
// stage, which the scan then never sees: a refusal.
asio::awaitable<std::optional<std::string>>
stage_first(const guards::CommitPlan& plan, const Ctx& ctx, std::vector<std::string> env) {
    if (plan.stage.empty()) {
        co_return std::nullopt;
    }
    SpawnSpec stage{
        .argv = {"bash", "-c", plan.stage},
        .cwd = ctx.cwd,
        .env = std::move(env),
        .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit},
    };
    const auto ran =
        co_await run_command(std::move(stage), 4096, ctx.services.bash.default_silence);
    if (!ran) {
        co_return std::format(
            "not run: `{}` goes ahead of the commit, so that lol can check for secrets what it "
            "stages, and it did not end ({}). Nothing was committed. Run it in a bash call of its "
            "own, then `git commit …` in the next.",
            plan.stage,
            ran.error());
    }
    if (ran->exit_code != 0) {
        co_return std::format("not run: `{}` failed before the commit (exit {}), so nothing was "
                              "committed.\n{}{}",
                              plan.stage,
                              ran->exit_code,
                              ran->out,
                              ran->err);
    }
    co_return std::nullopt;
}

// The secret scan before a commit runs. Nothing in its call but the `git add` steps staged here
// can change what it takes (else guards::commit_plan says `after`), so the diff read now is what it
// commits. Fails closed: a candidate that cannot be read in full is refused.
asio::awaitable<std::optional<std::string>>
scan_commit(const guards::CommitPlan& plan, const Ctx& ctx, std::vector<std::string> env) {
    if (plan.scope == guards::CommitScope::none || plan.after) {
        co_return std::nullopt;
    }
    if (!plan.refusal.empty()) {
        co_return plan.refusal;
    }
    if (!std::filesystem::is_directory(plan.dir)) {
        // a `cd` that fails leaves the shell where it was, and the commit would run there
        co_return std::format(
            "not run: {} is not a directory, so the commit could not be checked for secrets "
            "first. cd to the repository in its own bash call, then run `git commit …` alone.",
            plan.dir.string());
    }
    env.emplace_back("LC_ALL=C");
    env.emplace_back("GIT_OPTIONAL_LOCKS=0");
    SpawnSpec probe{
        .argv = {"git", "rev-parse", "--is-inside-work-tree", "--git-path", "index"},
        .cwd = plan.dir,
        .env = env,
        .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit},
    };
    auto inside = co_await run_command(std::move(probe), 4096, kGitDeadline);
    if (!inside) {
        co_return std::format("not run: the commit could not be checked for secrets first ({})",
                              inside.error());
    }
    if (inside->exit_code != 0) {
        co_return std::nullopt; // not a repository: `git commit` fails on its own
    }
    std::optional<IndexCopy> copy;
    if (!plan.stage.empty()) {
        const auto index = inside->out.substr(inside->out.find('\n') + 1);
        copy.emplace(plan.dir / index.substr(0, index.find('\n')));
        if (copy->failed()) {
            co_return std::format("not run: the commit could not be checked for secrets first "
                                  "(git's index: {})",
                                  copy->failed().message());
        }
        env.push_back("GIT_INDEX_FILE=" + copy->path().string());
    }
    if (auto refusal = co_await stage_first(plan, ctx, env)) {
        co_return refusal;
    }
    // Every byte the commit can take, since nothing else in the call changes it. The index against
    // HEAD (an unborn branch: against nothing); for -a, --include, --only and pathspecs also the
    // working tree against the index: together, everything that differs from HEAD in either, a
    // superset of the candidate. -U0: added lines are all the scan reads.
    std::vector<std::vector<std::string>> diffs{
        {"git", "diff", "--no-color", "--no-ext-diff", "--no-textconv", "-U0", "--cached"}};
    if (plan.scope == guards::CommitScope::all) {
        diffs.push_back({"git", "diff", "--no-color", "--no-ext-diff", "--no-textconv", "-U0"});
    }
    std::vector<guards::SecretHit> hits;
    std::unordered_set<std::string> seen; // file, line, kind of each hit: the two diffs overlap
    for (auto& argv : diffs) {
        auto found = co_await scan_diff_of(std::move(argv), plan.dir, ctx, env);
        if (!found) {
            co_return std::format("not run: the commit could not be checked for secrets first ({})",
                                  found.error());
        }
        for (auto& h : *found) {
            if (seen.insert(std::format("{}\n{}\n{}", h.file, h.line, h.kind)).second) {
                hits.push_back(std::move(h));
            }
        }
    }
    const auto verdict = guards::secrets_verdict(hits);
    if (const auto* r = std::get_if<guards::Redirect>(&verdict)) {
        co_return r->message + (copy ? "\nNothing of the call ran, its `git add` included." : "");
    }
    co_return std::nullopt;
}

// Where a call commits what can only be scanned once it is made (guards::CommitPlan::after): HEAD
// before the call and when that was.
struct Unscanned {
    std::filesystem::path dir;
    std::vector<std::string> env; // git's
    std::string head;
    std::string since;  // as git's option
    bool dated = false; // every commit gets one given date (GIT_COMMITTER_DATE): `since` finds none
    // Looked at once: the commits no push may take along.
    std::optional<std::vector<std::string>> held{};
};

constexpr std::size_t kMostRead = 1UZ << 20U; // of what a git command says about them

std::vector<std::string> lines_of(std::string_view text) {
    std::vector<std::string> lines;
    while (!text.empty()) {
        const auto line = text.substr(0, text.find('\n'));
        lines.emplace_back(line);
        text.remove_prefix(std::min(line.size() + 1, text.size()));
    }
    return lines;
}

asio::awaitable<std::string> commit_at(const Ctx& ctx,
                                       const std::filesystem::path& dir,
                                       const std::vector<std::string>& env,
                                       std::string ref) {
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) {
        co_return std::string(); // made by the call itself, maybe
    }
    std::vector<std::string> argv{"git", "rev-parse", "-q", "--verify", std::move(ref)};
    const auto head = co_await git_out(ctx, dir, env, std::move(argv));
    co_return head ? first_word(*head) : std::string();
}

// One place to look in, or two: where a `cd` leads that fails, the commit runs where it started.
asio::awaitable<std::vector<Unscanned>>
before_commit(const guards::CommitPlan& plan, const Ctx& ctx, std::vector<std::string> env) {
    env.emplace_back("LC_ALL=C");
    env.emplace_back("GIT_OPTIONAL_LOCKS=0");
    // Git's clock may tick a moment behind this one.
    const auto since = std::chrono::duration_cast<std::chrono::seconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count() -
                       1;
    const bool dated = std::ranges::any_of(
        env, [](const std::string& e) { return e.starts_with("GIT_COMMITTER_DATE="); });
    std::vector<std::filesystem::path> dirs{plan.dir};
    std::error_code ec;
    if (!std::filesystem::is_directory(plan.dir, ec)) {
        dirs.push_back(ctx.cwd);
    }
    std::vector<Unscanned> out;
    for (auto& dir : dirs) {
        auto head = co_await commit_at(ctx, dir, env, "HEAD");
        out.push_back({.dir = std::move(dir),
                       .env = env,
                       .head = std::move(head),
                       .since = std::format("--since={}", since),
                       .dated = dated});
    }
    co_return out;
}

// The commits made since, from everywhere HEAD has been: the checkout may be on another branch by
// now. Of a branch without a commit, from HEAD alone: the reflog may be of commits taken back
// before. By date too: a pull or a switch in the call brings older ones along.
asio::awaitable<std::vector<std::string>> made_since(const Unscanned& before, const Ctx& ctx) {
    const auto at = [&](const char* ref) { return commit_at(ctx, before.dir, before.env, ref); };
    std::vector<std::string> tips;
    if (!before.dated && !before.head.empty()) {
        std::vector<std::string> argv{"git", "log", "-g", "--format=%H", before.since, "HEAD"};
        const auto moved =
            co_await git_out(ctx, before.dir, before.env, std::move(argv), kMostRead);
        tips = lines_of(moved ? *moved : std::string_view());
    }
    if (tips.empty()) { // git may keep no reflog
        tips.push_back(co_await at("HEAD"));
    }
    // A pull that rebases and stops at a conflict leaves the commit there.
    if (const auto stopped = co_await at("REBASE_HEAD"); !stopped.empty()) {
        tips.push_back(co_await at("ORIG_HEAD"));
    }
    std::erase_if(tips, [&before](const auto& tip) { return tip.empty() || tip == before.head; });
    if (tips.empty()) {
        co_return tips;
    }
    std::vector<std::string> argv{"git", "rev-list", "--first-parent"};
    argv.insert(argv.end(), tips.begin(), tips.end());
    if (!before.head.empty()) {
        argv.push_back("^" + before.head);
    }
    if (!before.dated) {
        argv.push_back(before.since);
    }
    const auto made = co_await git_out(ctx, before.dir, before.env, std::move(argv), kMostRead);
    co_return made ? lines_of(*made) : tips;
}

// Who has a commit: nobody (it was taken back), a branch, a tag or HEAD, or a remote as well.
enum class Kept : std::uint8_t { nowhere, here, remote };

asio::awaitable<Kept> kept_by(const Unscanned& place, const std::string& commit, const Ctx& ctx) {
    std::vector<std::string> refs{"git",
                                  "for-each-ref",
                                  "--format=%(refname)",
                                  "--contains=" + commit,
                                  "refs/heads",
                                  "refs/remotes",
                                  "refs/tags"};
    const auto named = co_await git_out(ctx, place.dir, place.env, std::move(refs), kMostRead);
    if (!named) { // purged, or git cannot say
        const auto there = co_await commit_at(ctx, place.dir, place.env, commit + "^{commit}");
        co_return there.empty() ? Kept::nowhere : Kept::here;
    }
    if (named->starts_with("refs/remotes/") || named->contains("\nrefs/remotes/")) {
        co_return Kept::remote;
    }
    std::vector<std::string> head{"git", "merge-base", "--is-ancestor", commit, "HEAD"};
    const bool here =
        !named->empty() || co_await git_out(ctx, place.dir, place.env, std::move(head));
    co_return here ? Kept::here : Kept::nowhere;
}

// How to get back at what a call committed, up to what to do then.
asio::awaitable<std::string> way_back(const Unscanned& before,
                                      const std::vector<std::string>& bad,
                                      const Ctx& ctx,
                                      std::string_view with_git,
                                      std::string_view by_hand) {
    const auto at = [&](const char* ref) { return commit_at(ctx, before.dir, before.env, ref); };
    // A session that is back in its own checkout by now would reset that one.
    std::error_code ec;
    const auto git = std::filesystem::equivalent(before.dir, ctx.cwd, ec)
                         ? std::string("git")
                         : std::format("git -C '{}'", before.dir.string());
    // One commit right on what HEAD was, and HEAD moved for it alone (no `git switch -c` since):
    // only then is it known how to undo it.
    bool alone = bad.size() == 1 && co_await at("HEAD") == bad.front();
    for (const auto* const was : {"HEAD^", "HEAD@{1}"}) {
        alone = alone && co_await at(was) == before.head;
    }
    if (alone) {
        co_return std::format("Before any push, {}",
                              std::vformat(with_git, std::make_format_args(git)));
    }
    const auto stopped = co_await at("REBASE_HEAD");
    const auto aside = co_await at("ORIG_HEAD");
    co_return (stopped.empty() || !std::ranges::contains(bad, aside)
                   ? std::string()
                   : std::format("A rebase stopped over the commit: it is on ORIG_HEAD, and `{} "
                                 "rebase --abort` brings the branch back to it. ",
                                 git)) +
        std::format("Before any push, {}", by_hand);
}

// What a call committed, read for secrets before the model gets to push it, or, looked at before,
// what of that still stands (`held`). Empty: nothing, or nothing found.
asio::awaitable<std::string> look_at(Unscanned& place, const Ctx& ctx) {
    std::error_code ec;
    if (place.held && !std::filesystem::is_directory(place.dir, ec)) {
        place.dir = ctx.repo_root; // a worktree that is gone leaves its branch
    }
    const bool again = place.held.has_value();
    auto commits = place.held.value_or(std::vector<std::string>());
    if (!again) {
        commits = co_await made_since(place, ctx);
    }
    std::vector<guards::SecretHit> hits;
    std::vector<std::string> bad;
    std::vector<std::string> held;
    std::string said;
    std::string unread;
    // One by one: a key that a later commit takes out again is in the history all the same.
    for (const auto& commit : commits) {
        const auto kept = co_await kept_by(place, commit, ctx);
        if (kept == Kept::nowhere || (kept == Kept::remote && again)) {
            continue;
        }
        std::vector<std::string> diff{"git",
                                      "log",
                                      "-1",
                                      "-p",
                                      "-m",
                                      "--first-parent",
                                      "--root",
                                      "-U0",
                                      "--no-color",
                                      "--no-ext-diff",
                                      "--no-textconv",
                                      "--format=",
                                      commit};
        const auto found = co_await scan_diff_of(std::move(diff), place.dir, ctx, place.env);
        // The message as it was recorded: the call may have written the file `-F` names.
        std::vector<std::string> body{"git", "log", "-1", "--format=%B", commit};
        const auto message =
            co_await git_out(ctx, place.dir, place.env, std::move(body), kMostRead);
        const bool cut = message && message->size() >= kMostRead; // the rest was dropped
        const auto wrong =
            message ? guards::scan_public_text(
                          *message, ctx.services.scrubber ? ctx.services.scrubber() : nullptr)
                    : std::nullopt;
        if (found && found->empty() && message && !cut && !wrong) {
            continue;
        }
        bad.push_back(commit);
        if (kept == Kept::here) {
            held.push_back(commit);
        }
        if (found) {
            hits.insert(hits.end(), found->begin(), found->end());
        }
        said = wrong.value_or(said);
        unread = !found     ? found.error()
                 : !message ? "its message: " + message.error()
                 : cut      ? "its message: it is longer than 1 MiB"
                            : unread;
    }
    place.held = std::move(held);
    if (!hits.empty()) {
        const auto* const undo = place.head.empty()
                                     ? "take it back with `{} update-ref -d HEAD`, then "
                                     : "take it back with `{} reset --soft HEAD~1`, then ";
        co_return guards::secrets_committed(
            hits, co_await way_back(place, bad, ctx, undo, "take that commit back, then "));
    }
    if (!said.empty()) {
        const auto anew = co_await way_back(
            place, bad, ctx, "write it anew with `{} commit --amend -m '…'`", "write it anew");
        co_return std::format(
            "the message of a commit this call made is public text; {}. {}", said, anew);
    }
    co_return unread.empty()
        ? std::string()
        : std::format("lol could not check what this call committed ({}). `git push` waits until "
                      "it can, or until the commit is taken back",
                      unread);
}

// A call whose commits no push may take along yet: lol has not looked at them, or did and found
// something.
struct Owed {
    std::uint64_t id = 0;
    std::string task;
    std::weak_ptr<Job> job{};
    std::vector<Unscanned> places;
    std::vector<std::filesystem::path> in; // the repositories of these (guards::repo_of)
    bool over = false; // the call itself does not look any more: whoever calls bash next does
    bool told = false; // what was found
};

// The session's, any agent's. A call is in it from before its command starts until a look found
// nothing, or nothing that is left.
struct OwedList {
    std::mutex mutex;
    std::vector<Owed> calls;
    std::uint64_t last = 0;

    struct Push {
        std::string task;
        std::weak_ptr<Job> job;
        std::vector<std::filesystem::path> from; // guards::pushed_from
    };

    std::vector<Push> pushes; // that may still run

    // Why a call must not start now, with the mutex held: in one repository, whichever worktree
    // each is in, a push could take along what the other call commits before lol has read it.
    // Empty: it may.
    std::string in_the_way(const std::vector<std::filesystem::path>& pushes_from,
                           const std::vector<std::filesystem::path>& commits_in) {
        const auto meets = [](const auto& from, const auto& in) {
            return !in.empty() && (std::ranges::contains(from, std::filesystem::path()) ||
                                   std::ranges::find_first_of(from, in) != from.end());
        };
        for (const auto& call : calls) {
            if (meets(pushes_from, call.in)) {
                return std::format(
                    "not run: {} commits in this repository meanwhile, and lol reads "
                    "that first. Push again.",
                    call.task);
            }
        }
        std::erase_if(pushes, [](const Push& p) {
            const auto job = p.job.lock();
            return !job || job->settled();
        });
        for (const auto& push : pushes) {
            if (meets(push.from, commits_in)) {
                return std::format("not run: {} still runs with a `git push` in it, which "
                                   "could take along what this call commits before lol has read "
                                   "it. Commit in a call of its own (`git add … && git commit …`: "
                                   "lol reads that first), or once it has ended.",
                                   push.task);
            }
        }
        return {};
    }

    // Holds the mutex while `change` runs; not at all when the call is gone.
    template <typename Change>
    void update(std::uint64_t id, Change change) {
        const std::scoped_lock lock(mutex);
        if (const auto at = std::ranges::find(calls, id, &Owed::id); at != calls.end()) {
            change(*at);
        }
    }
};

// Marks its call as over, however it ends: moved to the background, cancelled.
class OwedLease {
public:
    OwedLease(OwedList& list, std::uint64_t id) : list_(list), id_(id) {}

    OwedLease(const OwedLease&) = delete;
    OwedLease& operator=(const OwedLease&) = delete;
    OwedLease(OwedLease&&) = delete;
    OwedLease& operator=(OwedLease&&) = delete;

    ~OwedLease() {
        list_.update(id_, [](Owed& call) { call.over = true; });
    }

private:
    OwedList& list_;
    std::uint64_t id_;
};

asio::awaitable<std::string> settle(OwedList& list, Owed call, const Ctx& ctx) {
    std::string found;
    for (auto& place : call.places) {
        const auto one = co_await look_at(place, ctx);
        found += (found.empty() || one.empty() ? "" : "\n") + one;
    }
    const std::vector<std::string> none;
    if (std::ranges::all_of(call.places, [&none](const auto& p) { return p.held == none; })) {
        const std::scoped_lock lock(list.mutex);
        std::erase_if(list.calls, [&call](const Owed& o) { return o.id == call.id; });
    } else {
        list.update(call.id, [&call](Owed& kept) {
            kept.places = call.places;
            kept.told = true;
        });
    }
    co_return found;
}

// Before a call: what earlier ones committed. A push waits for a call beside it, which is over soon
// or moves to the background; for one in the background it is refused.
asio::awaitable<std::optional<std::string>>
owed_first(OwedList& list, std::string_view command, const Ctx& ctx) {
    std::vector<Owed> calls;
    {
        const std::scoped_lock lock(list.mutex);
        calls = list.calls;
    }
    const bool push = !guards::pushed_from(command, ctx.cwd).empty();
    for (const auto& call : calls) {
        const auto job = call.job.lock();
        if (push && job && !call.over) {
            co_await job->wait_for(ctx.services.bash.foreground_window);
        }
        if (job && !job->settled()) {
            if (push) {
                co_return std::format("not run: {} still runs and may commit, and lol can check "
                                      "that for secrets only once it has ended. Push after that.",
                                      call.task);
            }
            continue;
        }
        if (!push && (call.told || !call.over)) {
            continue;
        }
        if (const auto found = co_await settle(list, call, ctx); !found.empty()) {
            co_return std::format("not run, for what {} did before: {}", call.task, found);
        }
    }
    co_return std::nullopt;
}

// The tracked files' staged and unstaged state as one commit (`git stash create`: the stash stack
// is not touched), under a ref of lol's own so no gc takes it. kept/ holds the working files only:
// a staged version that differs from its working file would be lost to a reset. Empty: nothing
// tracked differs from HEAD (on an unborn branch: nothing staged), or no git here.
asio::awaitable<std::expected<std::string, std::string>>
keep_index(const Ctx& ctx, const std::filesystem::path& root, std::vector<std::string> env) {
    std::error_code ec;
    if (!std::filesystem::exists(root / ".git", ec)) {
        co_return std::string();
    }
    // The commit is lol's backup, never published: any identity does, the user's may be unset.
    for (const auto* e : {"LC_ALL=C",
                          "GIT_OPTIONAL_LOCKS=0",
                          "GIT_AUTHOR_NAME=lol",
                          "GIT_AUTHOR_EMAIL=lol@localhost",
                          "GIT_COMMITTER_NAME=lol",
                          "GIT_COMMITTER_EMAIL=lol@localhost"}) {
        env.emplace_back(e);
    }
    const auto cannot = [](std::string_view why) {
        return std::format("not run: the user's staged changes could not be kept first ({}). "
                           "Move the files out of the way by name instead.",
                           why);
    };
    const auto git = [&ctx, &root, &env](std::vector<std::string> argv) {
        return git_out(ctx, root, env, std::move(argv));
    };
    // With HEAD: the index and the working files as one stash commit. Without (an unborn
    // branch): `stash create` refuses, and the index alone is kept, as a root commit of its tree;
    // the working files are in kept/.
    bool unborn = false;
    // (each argv named first: GCC 16 crashes on a braced list inside a co_await's call)
    std::vector<std::string> stash{
        "git", "stash", "create", "lol: kept before a loss the user asked for"};
    auto made = co_await git(std::move(stash));
    if (!made && made.error().contains("initial commit")) {
        unborn = true;
        std::vector<std::string> ls{"git", "ls-files", "--cached"};
        auto listed = co_await git(std::move(ls));
        if (!listed) {
            co_return std::unexpected(cannot(listed.error()));
        }
        if (listed->empty()) {
            co_return std::string(); // nothing staged, nothing tracked: nothing to keep
        }
        std::vector<std::string> write{"git", "write-tree"};
        auto tree = co_await git(std::move(write));
        if (!tree) {
            co_return std::unexpected(cannot(tree.error()));
        }
        std::vector<std::string> commit{"git",
                                        "commit-tree",
                                        first_word(*tree),
                                        "-m",
                                        "lol: index kept before a loss the user asked for"};
        made = co_await git(std::move(commit));
    }
    if (!made) {
        co_return std::unexpected(cannot(made.error()));
    }
    auto sha = first_word(*made);
    if (sha.empty()) {
        co_return std::string();
    }
    const auto ref = std::format("refs/lol/kept/{}",
                                 std::chrono::system_clock::now().time_since_epoch() /
                                     std::chrono::nanoseconds(1));
    std::vector<std::string> pin{"git", "update-ref", ref, sha};
    if (auto pinned = co_await git(std::move(pin)); !pinned) {
        co_return std::unexpected(cannot(pinned.error()));
    }
    if (unborn) {
        co_return std::format("kept the user's staged files in commit {} ({}) first: `git "
                              "read-tree {}` brings the index back",
                              sha,
                              ref,
                              sha);
    }
    co_return std::format("kept the user's tracked files as staged and as edited in commit {} "
                          "({}) first: `git stash apply --index {}` brings both back",
                          sha,
                          ref,
                          sha);
}

asio::awaitable<std::string> log_note_of(const std::shared_ptr<Job>& job) {
    co_return co_await asio::co_spawn(
        job->strand(),
        [](std::shared_ptr<Job> j) -> asio::awaitable<std::string> {
            co_return j->output().log_note();
        }(job),
        asio::use_awaitable);
}

asio::awaitable<std::string> tail_of(const std::shared_ptr<Job>& job) {
    co_return co_await asio::co_spawn(
        job->strand(),
        // parameters, not captures: the coroutine frame owns them (the lambda dies first)
        [](std::shared_ptr<Job> j) -> asio::awaitable<std::string> {
            co_return j->output().tail_text(kTailLines, kTailBytes);
        }(job),
        asio::use_awaitable);
}

asio::awaitable<std::uint64_t> bytes_of(const std::shared_ptr<Job>& job) {
    co_return co_await asio::co_spawn(
        job->strand(),
        [](std::shared_ptr<Job> j) -> asio::awaitable<std::uint64_t> {
            co_return j->output().raw_bytes();
        }(job),
        asio::use_awaitable);
}

// The foreground wait: the command settled, `until` matched, or the window passed. With `watch`,
// also once the command says nothing for a whole server_check and listens on a port: `serving` then
// names the addresses. Such a command ends only when someone stops it; it was waited for until the
// silence killed it, two minutes for a server that had been ready since the first second.
asio::awaitable<Job::Waited> wait_unless_server(const std::shared_ptr<Job>& job,
                                                const Services& svc,
                                                bool watch,
                                                std::string& serving) {
    auto left = svc.bash.foreground_window;
    if (!watch) {
        co_return co_await job->wait_for(left);
    }
    std::uint64_t before = 0;
    for (;;) {
        const auto step = std::min(left, svc.bash.server_check);
        auto waited = co_await job->wait_for(step);
        left -= step;
        if (waited.settled || waited.matched || left.count() <= 0) {
            co_return waited;
        }
        const auto now = co_await bytes_of(job);
        if (std::exchange(before, now) != now) {
            continue;
        }
        const auto addresses =
            co_await offload(svc.blocking, [pgid = job->pgid()](const std::stop_token&) {
                return listening_on(pgid);
            });
        for (const auto& each : addresses) {
            serving += (serving.empty() ? "" : ", ") + each;
        }
        if (!serving.empty()) {
            co_return waited;
        }
    }
}

// `until` as a line matcher, or why the pattern cannot be one (a broken or runaway regex).
std::expected<std::function<bool(std::string_view)>, std::string>
until_matcher(std::string_view pattern) {
    if (pattern.empty()) {
        return std::unexpected(std::string("until is empty: give a regex for the ready line, as "
                                           "until: \"Listening on\""));
    }
    if (auto safe = search::check_regex(pattern); !safe) {
        return std::unexpected(std::format("until: {}", safe.error()));
    }
    try {
        auto re = std::make_shared<const boost::regex>(pattern.begin(), pattern.end());
        return [re](std::string_view line) {
            return boost::regex_search(line.begin(), line.end(), *re);
        };
    } catch (const boost::regex_error& e) {
        return std::unexpected(std::format("until is not a valid regex: {}", e.what()));
    }
}

// Whether `dir` (as `pwd -P` gives it) lies in the repo; outside one, everywhere is as good.
bool in_repo(const std::filesystem::path& dir, const std::filesystem::path& repo_root) {
    std::error_code ec;
    return repo_root.empty() ||
           search::within(dir.lexically_normal(), std::filesystem::weakly_canonical(repo_root, ec));
}

ToolResult finished(const Job& job, std::string_view command, Ctx& ctx) {
    const auto& r = job.result();
    auto text = render_job(job);
    if (r.term_signal != 0 && !r.killed_by_lol && command.contains("pkill -f")) {
        text += "\n[`pkill -f` matches the command line it stands in, and ended this very command: "
                "stop a task by its group (kill -TERM -<pgid>), or break the pattern (`[n]ame`)]";
    }
    if (r.cwd && std::filesystem::is_directory(*r.cwd)) {
        if (in_repo(*r.cwd, ctx.repo_root)) {
            ctx.cwd = *r.cwd;
        } else {
            // A relative path in any later call means the repo: a `write README.md` after a `cd
            // /tmp` five calls ago left the repo's README as it was, and nothing said so.
            text += std::format("\n[cwd is back at {}: a cd out of the repo lasts one command]",
                                ctx.cwd.string());
        }
    }
    return r.exit_code == 0 ? ok(std::move(text)) : fail(std::move(text));
}

// A background task's `until` match, pushed as a reminder: the agent wakes on readiness.
void remind_on_match(Job& job, const std::string& id, const Ctx& ctx) {
    job.on_matched([id, notify = ctx.agent.reminders](std::string_view line) {
        notify->push(std::format("task {} matched: {}", id, line));
    });
}

asio::awaitable<ToolResult> run_bash(const Args& args, Ctx& ctx, std::shared_ptr<OwedList> owed) {
    const std::string command(args.at("command").as_string());
    if (command.find_first_not_of(" \t\n") == std::string::npos) {
        co_return fail("command is empty");
    }
    std::function<bool(std::string_view)> until;
    if (args.contains("until")) {
        auto matcher = until_matcher(args.at("until").as_string());
        if (!matcher) {
            co_return fail(std::move(matcher.error()));
        }
        until = std::move(*matcher);
    }
    auto& svc = ctx.services;
    const auto user_work = svc.user_work ? svc.user_work() : nullptr;
    const bool background = args.contains("background") && args.at("background").as_bool();
    const auto* const known = svc.scrubber ? svc.scrubber() : nullptr;
    // A readiness loop is allowed where it cannot block the agent: in the background, or behind
    // `until`.
    const guards::Where where{.repo_root = ctx.repo_root,
                              .cwd = ctx.cwd,
                              .scratch = ctx.scratch_dir,
                              .user_work = user_work.get(),
                              .background = background || static_cast<bool>(until),
                              .known = known};
    const auto verdict = guards::inspect_command(command, where);
    if (const auto* r = std::get_if<guards::Redirect>(&verdict)) {
        co_return fail(r->message);
    }
    if (auto refused = co_await owed_first(*owed, command, ctx)) {
        co_return fail(std::move(*refused));
    }
    auto env = child_environment({.strip = svc.secret_env,
                                  .set = {std::format("LOL_SESSION_ID={}", ctx.session_id),
                                          std::format("LOL_TOOL_CALL_ID={}", ctx.call_id)}});
    // A loss of the user's files their own words asked for: a copy first, named in the result.
    std::string kept;
    if (const auto* a = std::get_if<guards::Allow>(&verdict); a != nullptr && !a->keep.empty()) {
        auto copied = guards::keep_copies(*a, where);
        if (!copied) {
            co_return fail(std::move(copied.error()));
        }
        kept = std::move(*copied);
        if (std::ranges::any_of(a->keep, [&user_work](const std::string& file) {
                const auto* entry = user_work->find(file);
                return entry == nullptr || !entry->untracked;
            })) {
            auto index = co_await keep_index(ctx, user_work->root, env);
            if (!index) {
                co_return fail(std::move(index.error()));
            }
            if (!index->empty()) {
                kept += (kept.empty() ? "" : "; ") + *index;
            }
        }
    }
    const auto plan = guards::commit_plan(command, ctx.cwd, known);
    if (auto refused = co_await scan_commit(plan, ctx, env)) {
        co_return fail(std::move(*refused));
    }
    std::vector<Unscanned> unscanned;
    if (plan.after) {
        if (background || until) {
            co_return fail("not run: what this `git commit` takes is known only once the call ran, "
                           "and lol would not see that in the background. Run it in a foreground "
                           "bash call.");
        }
        unscanned = co_await before_commit(plan, ctx, env);
    }

    const auto weight = weigh(command, svc.bash.gate_commands);
    const bool heavy = weight != Weight::light;
    std::vector<std::string> argv{"bash", "-c", wrap(command, heavy)};
    std::unique_ptr<HeavyLease> lease;
    std::chrono::steady_clock::duration waited_in_queue{};
    if (weight == Weight::heavy && svc.bash.external_heavy) {
        argv.insert(argv.begin(), {"heavy", "--label", "lol"});
    } else if (heavy && svc.heavy != nullptr && !svc.bash.external_heavy) {
        auto pending =
            weight == Weight::small ? svc.heavy->acquire_small("lol") : svc.heavy->acquire("lol");
        const auto queued = std::chrono::steady_clock::now();
        auto got = co_await std::move(pending);
        waited_in_queue = std::chrono::steady_clock::now() - queued;
        if (!got) {
            co_return fail(std::format("heavy queue: {}", got.error()));
        }
        lease = std::move(*got);
    }

    // A background command is a server or a watcher: quiet is fine unless the call says otherwise.
    auto silence = background ? milliseconds(0) : svc.bash.default_silence;
    std::string raised;
    const auto asked = args.contains("silence_ms") ? args.at("silence_ms").as_int64() : 0;
    const bool own_silence = asked > 0; // 0: none given
    if (own_silence) {
        silence = std::max(milliseconds(asked), svc.bash.min_silence);
        if (silence.count() != asked) {
            raised =
                std::format("\n[silence_ms {} raised to {}: it is no poll interval, it kills a "
                            "command that is silent and idle for so long]",
                            asked,
                            silence.count());
        }
    }
    const auto id = background ? svc.tasks.next_id()
                               : (ctx.call_id.empty() ? svc.tasks.next_id() : ctx.call_id);
    JobSpec spec{
        .spawn = SpawnSpec{.argv = std::move(argv),
                           .cwd = ctx.cwd,
                           .env = std::move(env),
                           .nice = heavy ? 10 : 5,
                           .report_cwd = true,
                           .hooks = {.on_spawn = svc.on_spawn, .on_exit = svc.on_exit}},
        .log = ctx.scratch_dir / "bash" /
               safe_stem(ctx.session_id.empty() ? "run" : ctx.session_id) /
               std::format("{}.log", safe_stem(id)),
        .log_always = background,
        .silence_after_match = own_silence,
        .silence = silence,
        .clock = svc.bash.clock,
        .until = std::move(until),
        .grace = svc.bash.kill_grace,
        .pipe_drain = svc.bash.pipe_drain,
        .heavy = std::move(lease),
    };
    Owed made{.task = id, .places = std::move(unscanned), .in = {}};
    for (const auto& place : made.places) {
        made.in.push_back(guards::repo_of(place.dir));
    }
    auto from = guards::pushed_from(command, ctx.cwd);
    // Nobody sees the list while the command runs and is not in it.
    const auto job = [&]() -> std::expected<std::shared_ptr<Job>, std::string> {
        const std::scoped_lock lock(owed->mutex);
        if (auto why = owed->in_the_way(from, made.in); !why.empty()) {
            return std::unexpected(std::move(why));
        }
        auto started = Job::start(svc.executor, std::move(spec));
        if (started && !from.empty()) {
            owed->pushes.push_back({.task = id, .job = *started, .from = std::move(from)});
        }
        if (started && !made.places.empty()) {
            made.id = ++owed->last;
            made.job = *started;
            owed->calls.push_back(made);
        }
        return started;
    }();
    if (!job) {
        co_return fail(job.error());
    }
    std::string description = args.contains("description")
                                  ? std::string(args.at("description").as_string())
                                  : std::string();
    if (description.empty()) {
        description = name_of(command);
    }

    const bool waits_for_line = args.contains("until");
    const auto with_kept = [&kept, &raised, waited_in_queue](ToolResult r) {
        r.content += raised;
        if (!kept.empty()) {
            r.content = kept + "\n" + r.content;
        }
        r.waited = waited_in_queue;
        return r;
    };
    const OwedLease over(*owed, made.id);
    ForegroundLease owner(*job);
    if (background) {
        // The fast-fail window only: a match in it is reported by the reminder below.
        const auto start = co_await (*job)->wait_for(svc.bash.fast_fail_window);
        if (start.settled) {
            co_return with_kept(
                finished(**job, command, ctx)); // died at once: bad flag, port in use
        }
        if (auto adopted = svc.tasks.adopt(id, *job, description, ctx.agent.reminders); !adopted) {
            co_return fail(adopted.error());
        }
        owner.release();
        if (waits_for_line) {
            remind_on_match(**job, id, ctx);
        }
        const auto log = co_await log_note_of(*job);
        co_return with_kept(
            ok(std::format("task {} started (pgid {}); a reminder arrives {}when it exits\n"
                           "{}\nstop it: kill -TERM -{}",
                           id,
                           (*job)->pgid(),
                           waits_for_line ? "when a line matches `until`, and " : "",
                           log,
                           (*job)->pgid())));
    }
    std::string serving; // the addresses a quiet command listens on: a server
    const auto waited = co_await wait_unless_server(*job, svc, weight == Weight::light, serving);
    if (waited.settled) {
        auto r = finished(**job, command, ctx);
        if (waits_for_line && !waited.matched) {
            r.content += "\n[until never matched]";
        }
        std::string found;
        if (!made.places.empty()) {
            found = co_await settle(*owed, made, ctx);
        }
        if (!found.empty()) {
            r.content += "\n" + found;
            r.is_error = true;
        }
        co_return with_kept(std::move(r));
    }
    const auto bg = svc.tasks.next_id();
    if (auto adopted =
            svc.tasks.adopt(bg, *job, description, ctx.agent.reminders, TaskTable::Origin::moved);
        !adopted) {
        co_return fail(adopted.error()); // the lease kills it: nothing runs unowned
    }
    owner.release();
    if (waits_for_line && !waited.matched) {
        remind_on_match(**job, bg, ctx); // the ready line may still come
    }
    auto tail = co_await tail_of(*job);
    if (!made.places.empty()) {
        owed->update(made.id, [&bg](Owed& call) { call.task = bg; });
        tail += "\n[it may still commit: lol checks that for secrets at your next bash call after "
                "it has ended, and a `git push` waits for it]";
    }
    if (!serving.empty()) {
        if (!own_silence) {
            (*job)->allow_silence();
        }
        co_return with_kept(
            ok(std::format("listening on {} and quiet: a server, left running as {} (pgid {}). A "
                           "reminder arrives {}when it exits. stop it: kill -TERM -{}\noutput so "
                           "far:\n{}",
                           serving,
                           bg,
                           (*job)->pgid(),
                           waits_for_line ? "when a line matches `until`, and " : "",
                           (*job)->pgid(),
                           tail)));
    }
    if (waited.matched) {
        co_return with_kept(
            ok(std::format("matched: {}\nstill running as {} (pgid {}); a reminder arrives "
                           "when it exits. stop it: kill -TERM -{}\noutput so far:\n{}",
                           *waited.matched,
                           bg,
                           (*job)->pgid(),
                           (*job)->pgid(),
                           tail)));
    }
    co_return with_kept(
        ok(std::format("still running after {} s; moved to the background as {} (pgid {}), "
                       "not killed. A reminder arrives {}when it exits.\noutput so far:\n{}",
                       svc.bash.foreground_window.count() / 1000,
                       bg,
                       (*job)->pgid(),
                       waits_for_line ? "when a line matches `until`, and " : "",
                       tail)));
}

} // namespace

Tool bash_tool() {
    return Tool{
        .name = "bash",
        .description =
            "Run a shell command in the session cwd: builds, tests, git, any program. Not for "
            "files (read, grep, glob, edit, write), GitHub (pr, pr_write) or the web (web). cd "
            "persists in the repo; stdin is /dev/null. No time limit: killed only when silent and "
            "idle for silence_ms, moved to the background after 10 min. background: for servers "
            "and watchers; returns a task id, and a reminder comes when it ends: never poll with "
            "sleep. until: a regex; the call returns at the first output line that matches, the "
            "command keeps running (a server's ready line). Long output keeps its tail and the "
            "log's path.",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "command": {"type": "string"},
                "silence_ms": {"type": "integer", "description": "a kill limit; default 120000, background: none"},
                "background": {"type": "boolean"},
                "until": {"type": "string"},
                "description": {"type": "string", "description": "a few words: what it does"}
            },
            "required": ["command"]
})json"),
        .run = [owed = std::make_shared<OwedList>()](
                   const Args& args, Ctx& ctx) { return run_bash(args, ctx, owed); },
    };
}

} // namespace lol::tools
