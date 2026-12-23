// bash (contracts § 3): no wall-clock kill. A foreground command dies only after silence_ms without
// new output and moves to the background when still running at the window; background commands
// (no silence kill unless asked) are checked for an instant failure, then report back through a
// reminder. `until` (decision 019) returns, or wakes the agent, at the first line that matches.

#include "lol/guards/guards.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/git_stop.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/tools/listening.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/regex_guard.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/tasks.hpp"
#include "lol/tools/walk.hpp"
#include "lol/tools/workers.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/regex.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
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
    const auto sub = operand(w, p + 1);
    if (one_of(prog, {"playwright", "cypress", "vitest"})) {
        const bool runs = one_of(sub, {"test", "run"});
        if (!runs && prog != "vitest") {
            return Weight::light; // `playwright install` fetches a browser
        }
        const auto named = std::ranges::find(w, sub) - w.begin();
        return test_run(w, runs ? static_cast<std::size_t>(named) + 1 : p + 1);
    }
    if (one_of(
            prog,
            {"pytest", "py.test", "jest", "mocha", "rspec", "phpunit", "ava", "karma", "ctest"})) {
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
// `prelude`: what stops it before git commits or pushes (git_stop.hpp).
std::string wrap(std::string_view command, bool pipe_codes, std::string_view prelude) {
    // fd 3 carries the final cwd back without touching the model-visible output. An EXIT trap,
    // so `cd sub; exit 0` reports it too; bash keeps the command's own exit status.
    constexpr std::string_view kCodes =
        R"(__lol_p=("${PIPESTATUS[@]}"); IFS=" "; )"
        R"([ -n "${__lol+x}" ] && __lol_p=("${__lol[@]:1}"); )"
        R"([ ${#__lol_p[@]} -gt 1 ] && echo "[exit codes of the pipe: ${__lol_p[*]}]"; )";
    // The command runs in an `eval`, and once that has ended bash has forgotten the pipe: a last
    // line reads its codes and exits with the command's own. A here-document without its end, or a
    // last backslash, would take that line for its own.
    constexpr std::string_view kLast = "\n__lol=(\"$?\" \"${PIPESTATUS[@]}\"); exit \"$__lol\"";
    const bool last = pipe_codes && !guards::ends_in_heredoc(command) && !command.ends_with('\\');
    return std::format("trap '{}pwd -P >&3 2>/dev/null' EXIT; {}\n{}{}",
                       pipe_codes ? kCodes : std::string_view(),
                       prelude,
                       command,
                       last ? kLast : std::string_view());
}

std::string first_word(std::string_view out) {
    return std::string(out.substr(0, out.find_first_of(" \n")));
}

// A git command's stdout (its first 4 KiB), or why it failed.
asio::awaitable<std::expected<std::string, std::string>>
git_out(const Ctx& ctx,
        const std::filesystem::path& root,
        const std::vector<std::string>& env,
        std::vector<std::string> argv) {
    const auto what = std::format("git {}", argv.at(1));
    auto run = co_await run_command(
        SpawnSpec{.argv = std::move(argv),
                  .cwd = root,
                  .env = env,
                  .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit}},
        4096,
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

ToolResult finished(const Job& job, Ctx& ctx) {
    const auto& r = job.result();
    auto text = render_job(job);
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

asio::awaitable<ToolResult> run_bash(const Args& args, Ctx& ctx, std::int64_t started) {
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
    const auto stops = guards::git_stops(command, known);
    const auto* const redirect = std::get_if<guards::Redirect>(&verdict);
    if (const auto& why = redirect != nullptr ? redirect->message : stops.refusal; !why.empty()) {
        // Said last, too: after a refusal in the middle of a line an agent went to look which of
        // its steps had run.
        co_return fail(why + "\nNothing of this call ran.");
    }
    auto env = child_environment({.strip = svc.secret_env,
                                  .set = {std::format("LOL_SESSION_ID={}", ctx.session_id),
                                          std::format("LOL_TOOL_CALL_ID={}", ctx.call_id)}});
    // A loss of the user's files that may happen: a copy first, named in the result.
    std::string kept;
    if (const auto* a = std::get_if<guards::Allow>(&verdict)) {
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
    std::shared_ptr<GitStop> stop;
    if (!stops.programs.empty()) {
        auto made = GitStop::open(svc.executor,
                                  {.dir = ctx.scratchpad.empty() ? ctx.scratch_dir : ctx.scratchpad,
                                   .env = env,
                                   .hooks = {.on_spawn = svc.on_spawn, .on_exit = svc.on_exit},
                                   .scrubber = svc.scrubber,
                                   .since = started,
                                   .longest = svc.bash.git_stop});
        if (!made) {
            co_return fail(std::format("not run: lol could not make what stops the call before git "
                                       "commits or pushes, to check for secrets ({}).",
                                       made.error()));
        }
        stop = std::move(*made);
    }

    const auto weight = weigh(command, svc.bash.gate_commands);
    const bool heavy = weight != Weight::light;
    // Not in its own argv: `pkill -f <pattern>` matched the line it stood in, and ended the call.
    env.push_back("__LOL_RUN=" + wrap(command, heavy, stop ? stop->prelude(stops) : ""));
    std::vector<std::string> argv{"bash", "-c", R"(eval "unset __LOL_RUN; $__LOL_RUN")"};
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
        .command = std::string(command),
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
    const auto job = Job::start(svc.executor, std::move(spec));
    if (!job) {
        co_return fail(job.error());
    }
    if (stop) {
        stop->serve(**job);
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
    const auto ended = [&stop](ToolResult r) {
        if (const auto why = stop ? stop->refusal() : std::string(); !why.empty()) {
            r.content += "\n" + why;
            r.is_error = true;
        }
        return r;
    };
    ForegroundLease owner(*job);
    if (background) {
        // The fast-fail window only: a match in it is reported by the reminder below.
        const auto start = co_await (*job)->wait_for(svc.bash.fast_fail_window);
        if (start.settled) { // died at once: bad flag, port in use
            co_return with_kept(ended(finished(**job, ctx)));
        }
        if (auto adopted = svc.tasks.adopt(id, *job, description, ctx.agent.reminders); !adopted) {
            co_return fail(adopted.error());
        }
        owner.release();
        if (stop) {
            stop->remind(ctx.agent.reminders, id);
        }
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
        auto r = finished(**job, ctx);
        if (waits_for_line && !waited.matched) {
            r.content += "\n[until never matched]";
        }
        co_return with_kept(ended(std::move(r)));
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
    const auto tail = co_await tail_of(*job);
    if (stop) {
        stop->remind(ctx.agent.reminders, bg);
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
    // Git's clock may tick a moment behind this one.
    const auto started = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count() -
                         1;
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
        .run = [started](const Args& args, Ctx& ctx) { return run_bash(args, ctx, started); },
    };
}

} // namespace lol::tools
