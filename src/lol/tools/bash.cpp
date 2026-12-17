// bash (contracts § 3): no wall-clock kill. A command dies only after silence_ms without new
// output; a foreground command still running at the window moves to the background; background
// commands are checked for an instant failure, then report back through a reminder.

#include "lol/guards/guards.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/tasks.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/regex.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <ranges>
#include <utility>

namespace lol::tools {

namespace asio = boost::asio;
using std::chrono::milliseconds;

bool is_heavy(std::string_view command, std::span<const std::string> gate_commands) {
    static const boost::regex kPattern(
        R"(\b(test|check|verify|build|tsc|typecheck|cargo (test|build)|ctest|pytest|rspec|jest|vitest|go test|make)\b)");
    if (boost::regex_search(command.begin(), command.end(), kPattern)) {
        return true;
    }
    return std::ranges::any_of(gate_commands, [command](const std::string& gate) {
        return !gate.empty() && command.find(gate) != std::string_view::npos;
    });
}

namespace {

constexpr std::size_t kDiffCap = 8UZ * 1024 * 1024;
constexpr milliseconds kGitDeadline{30'000};
constexpr std::size_t kGitOutput = 64UZ * 1024;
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

std::string wrap(std::string_view command) {
    // fd 3 carries the final cwd back without touching the model-visible output. An EXIT trap,
    // so `cd sub; exit 0` reports it too; bash keeps the command's own exit status.
    return std::format("trap 'pwd -P >&3 2>/dev/null' EXIT\n{}", command);
}

// One `git diff` of the commit candidate; a refusal when it cannot be read whole.
asio::awaitable<std::expected<std::string, std::string>> read_diff(std::vector<std::string> argv,
                                                                   const guards::CommitPlan& plan,
                                                                   const Ctx& ctx,
                                                                   std::vector<std::string> env) {
    SpawnSpec spec{
        .argv = std::move(argv),
        .cwd = plan.dir,
        .env = std::move(env),
        .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit},
    };
    auto diff = co_await run_command(std::move(spec), kDiffCap, kGitDeadline);
    if (!diff) {
        co_return std::unexpected(std::format(
            "not run: the commit could not be checked for secrets first ({})", diff.error()));
    }
    if (diff->exit_code != 0) {
        co_return std::unexpected(std::format(
            "not run: the commit could not be checked for secrets first (git diff exit {}: {})",
            diff->exit_code,
            diff->err));
    }
    if (diff->truncated) {
        co_return std::unexpected(std::format(
            "not run: the diff to commit is over {} MiB, too large to check for secrets in full. "
            "Commit it in smaller parts.",
            kDiffCap / (1024UZ * 1024UZ)));
    }
    co_return std::move(diff->out);
}

// A directory of its own under the system's temporary one, gone with the object.
class TempTree {
public:
    static std::expected<TempTree, std::string> create() {
        std::error_code ec;
        auto name = (std::filesystem::temp_directory_path(ec) / "lol-index-XXXXXX").string();
        if (ec || ::mkdtemp(name.data()) == nullptr) {
            return std::unexpected(std::string("no temporary directory"));
        }
        return TempTree(std::move(name));
    }

    TempTree(const TempTree&) = delete;
    TempTree& operator=(const TempTree&) = delete;

    TempTree(TempTree&& other) noexcept : path_(std::exchange(other.path_, {})) {}

    TempTree& operator=(TempTree&&) = delete;

    ~TempTree() {
        if (!path_.empty()) {
            std::error_code ec; // best effort: the system clears its temporary files too
            std::filesystem::remove_all(path_, ec);
        }
    }

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
    explicit TempTree(std::filesystem::path path) : path_(std::move(path)) {}

    std::filesystem::path path_;
};

// The index as the call's own `git add` and the like will leave it, in a copy: nothing is staged
// and no object is stored for real. Points `env` at the copy, which lives as long as the result.
asio::awaitable<std::expected<TempTree, std::string>>
staged_copy(const guards::CommitPlan& plan, const Ctx& ctx, std::vector<std::string>& env) {
    const auto git = [&](std::vector<std::string> argv, const std::filesystem::path& dir) {
        argv.insert(argv.begin(), "git");
        return run_command(
            {.argv = std::move(argv),
             .cwd = dir,
             .env = env,
             .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit}},
            kGitOutput,
            kGitDeadline);
    };
    auto paths =
        co_await git({"rev-parse", "--git-path", "index", "--git-path", "objects"}, plan.dir);
    const auto end = paths ? paths->out.find('\n') : std::string::npos;
    if (end == std::string::npos || paths->exit_code != 0) {
        co_return std::unexpected(paths ? "git rev-parse: " + paths->err : paths.error());
    }
    const auto index = plan.dir / paths->out.substr(0, end);
    const auto objects = plan.dir / paths->out.substr(end + 1, paths->out.rfind('\n') - end - 1);
    auto copy = TempTree::create();
    if (!copy) {
        co_return std::unexpected(std::move(copy.error()));
    }
    std::error_code ec;
    if (std::filesystem::exists(index, ec)) { // none before the first `git add` of a repository
        std::filesystem::copy_file(index, copy->path() / "index", ec);
    }
    if (!ec) {
        std::filesystem::create_directory(copy->path() / "objects", ec);
    }
    if (ec) {
        co_return std::unexpected("copying the index: " + ec.message());
    }
    env.push_back("GIT_INDEX_FILE=" + (copy->path() / "index").string());
    env.push_back("GIT_OBJECT_DIRECTORY=" + (copy->path() / "objects").string());
    env.push_back("GIT_ALTERNATE_OBJECT_DIRECTORIES=" + objects.string());
    for (const auto& step : plan.staging) {
        // Never past a failure: in the call, what comes after it may not run.
        const auto done = co_await git(step.args, step.dir);
        if (!done || done->exit_code != 0) {
            co_return std::unexpected(
                std::format("git {}: {}", step.args.front(), done ? done->err : done.error()));
        }
    }
    co_return std::move(*copy);
}

// The secret scan before a commit runs, over what it will hold (guards::commit_plan). Fails closed:
// a candidate that cannot be read in full is refused.
asio::awaitable<std::optional<std::string>>
scan_commit(std::string_view command, const Ctx& ctx, std::vector<std::string> env) {
    const auto plan = guards::commit_plan(command, ctx.cwd);
    if (plan.scope == guards::CommitScope::none) {
        co_return std::nullopt;
    }
    if (!plan.refusal.empty()) {
        co_return plan.refusal;
    }
    auto dirs = std::views::transform(plan.staging, &guards::IndexCommand::dir);
    std::vector<std::filesystem::path> places(dirs.begin(), dirs.end());
    places.push_back(plan.dir);
    for (const auto& dir : places) {
        if (!std::filesystem::is_directory(dir)) {
            // a `cd` that fails leaves the shell where it was, and the commit would run there
            co_return std::format(
                "not run: {} is not a directory, so the commit could not be checked for secrets "
                "first. cd to the repository in its own bash call, then commit.",
                dir.string());
        }
    }
    env.emplace_back("LC_ALL=C");
    env.emplace_back("GIT_OPTIONAL_LOCKS=0");
    SpawnSpec probe{
        .argv = {"git", "rev-parse", "--is-inside-work-tree"},
        .cwd = plan.dir,
        .env = env,
        .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit},
    };
    auto inside = co_await run_command(std::move(probe), 4096, kGitDeadline);
    if (inside && inside->exit_code != 0) {
        co_return std::nullopt; // not a repository: `git commit` fails on its own
    }
    std::optional<TempTree> copy;
    if (!plan.staging.empty()) {
        auto staged = co_await staged_copy(plan, ctx, env);
        if (!staged) {
            co_return std::format("not run: the commit could not be checked for secrets first ({})",
                                  staged.error());
        }
        copy.emplace(std::move(*staged));
    }
    // Every byte the commit can take. The index against HEAD
    // (an unborn branch: against nothing); for -a, --include, --only and pathspecs also the
    // working tree against the index: together, everything that differs from HEAD in either, a
    // superset of the candidate.
    std::vector<std::vector<std::string>> diffs{
        {"git", "diff", "--no-color", "--no-ext-diff", "--cached"}};
    if (plan.scope == guards::CommitScope::all) {
        diffs.push_back({"git", "diff", "--no-color", "--no-ext-diff"});
    }
    std::string candidate;
    for (auto& argv : diffs) {
        auto diff = co_await read_diff(std::move(argv), plan, ctx, env);
        if (!diff) {
            co_return std::move(diff.error());
        }
        candidate += *diff;
    }
    const auto verdict = guards::check_commit_diff(candidate);
    if (const auto* r = std::get_if<guards::Redirect>(&verdict)) {
        co_return r->message;
    }
    co_return std::nullopt;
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

ToolResult finished(const Job& job, Ctx& ctx) {
    const auto& r = job.result();
    if (r.cwd && std::filesystem::is_directory(*r.cwd)) {
        ctx.cwd = *r.cwd;
    }
    auto text = render_job(job);
    return r.exit_code == 0 ? ok(std::move(text)) : fail(std::move(text));
}

asio::awaitable<ToolResult> run_bash(const Args& args, Ctx& ctx) {
    const std::string command(args.at("command").as_string());
    if (command.find_first_not_of(" \t\n") == std::string::npos) {
        co_return fail("command is empty");
    }
    auto& svc = ctx.services;
    const auto user_work = svc.user_work ? svc.user_work() : nullptr;
    const auto verdict = guards::inspect_command(command,
                                                 {.repo_root = ctx.repo_root,
                                                  .cwd = ctx.cwd,
                                                  .scratch = ctx.scratch_dir,
                                                  .user_work = user_work.get()});
    if (const auto* r = std::get_if<guards::Redirect>(&verdict)) {
        co_return fail(r->message);
    }
    auto env = child_environment({.strip = svc.secret_env,
                                  .set = {std::format("LOL_SESSION_ID={}", ctx.session_id),
                                          std::format("LOL_TOOL_CALL_ID={}", ctx.call_id)}});
    if (auto refused = co_await scan_commit(command, ctx, env)) {
        co_return fail(std::move(*refused));
    }

    const bool heavy = is_heavy(command, svc.bash.gate_commands);
    std::vector<std::string> argv{"bash", "-c", wrap(command)};
    std::unique_ptr<HeavyLease> lease;
    if (heavy && svc.bash.external_heavy) {
        argv.insert(argv.begin(), {"heavy", "--label", "lol"});
    } else if (heavy && svc.heavy != nullptr) {
        auto got = co_await svc.heavy->acquire("lol");
        if (!got) {
            co_return fail(std::format("heavy queue: {}", got.error()));
        }
        lease = std::move(*got);
    }

    const bool background = args.contains("background") && args.at("background").as_bool();
    const auto silence =
        args.contains("silence_ms")
            ? milliseconds(std::max<std::int64_t>(args.at("silence_ms").as_int64(), 1))
            : svc.bash.default_silence;
    const auto id = background ? svc.tasks.next_id()
                               : (ctx.call_id.empty() ? svc.tasks.next_id() : ctx.call_id);
    JobSpec spec{
        .spawn = SpawnSpec{.argv = std::move(argv),
                           .cwd = ctx.cwd,
                           .env = std::move(env),
                           .nice = heavy ? 10 : 5,
                           .report_cwd = true,
                           .hooks = {.on_spawn = svc.on_spawn, .on_exit = svc.on_exit}},
        .log = ctx.scratch_dir / "bash" / std::format("{}.log", safe_stem(id)),
        .log_always = background,
        .silence = silence,
        .grace = svc.bash.kill_grace,
        .pipe_drain = svc.bash.pipe_drain,
        .heavy = std::move(lease),
    };
    auto job = Job::start(svc.executor, std::move(spec));
    if (!job) {
        co_return fail(job.error());
    }
    std::string description = args.contains("description")
                                  ? std::string(args.at("description").as_string())
                                  : std::string();
    if (description.empty()) {
        description = name_of(command);
    }

    ForegroundLease owner(*job);
    if (background) {
        if (co_await (*job)->wait_for(svc.bash.fast_fail_window)) {
            co_return finished(**job, ctx); // died at once: bad flag, port in use
        }
        if (auto adopted = svc.tasks.adopt(id, *job, description, ctx.agent.reminders); !adopted) {
            co_return fail(adopted.error());
        }
        owner.release();
        const auto log = co_await log_note_of(*job);
        co_return ok(std::format("task {} started (pgid {}); a reminder arrives when it exits\n"
                                 "{}\nstop it: kill -TERM -{}",
                                 id,
                                 (*job)->pgid(),
                                 log,
                                 (*job)->pgid()));
    }
    if (co_await (*job)->wait_for(svc.bash.foreground_window)) {
        co_return finished(**job, ctx);
    }
    const auto bg = svc.tasks.next_id();
    if (auto adopted = svc.tasks.adopt(bg, *job, description, ctx.agent.reminders); !adopted) {
        co_return fail(adopted.error()); // the lease kills it: nothing runs unowned
    }
    owner.release();
    const auto tail = co_await tail_of(*job);
    co_return ok(std::format("still running after {} s; moved to the background as {} (pgid {}), "
                             "not killed. A reminder arrives when it exits.\noutput so far:\n{}",
                             svc.bash.foreground_window.count() / 1000,
                             bg,
                             (*job)->pgid(),
                             tail));
}

} // namespace

Tool bash_tool() {
    return Tool{
        .name = "bash",
        .description =
            "Run a shell command in the session cwd: builds, tests, git, any program. Not for "
            "files (read, grep, glob, edit, write), GitHub (pr, pr_write) or the web (web). cd "
            "persists; stdin is /dev/null. No time limit: killed only after silence_ms without "
            "output, moved to the background after 10 min. background: for servers and "
            "watchers; returns a task id, and a reminder arrives when it ends, so never poll "
            "with sleep. Long output keeps its tail and the path of the full log.",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "command": {"type": "string"},
                "silence_ms": {"type": "integer", "description": "default 120000"},
                "background": {"type": "boolean"},
                "description": {"type": "string", "description": "a few words: what it does"}
            },
            "required": ["command"]
})json"),
        .run = run_bash,
    };
}

} // namespace lol::tools
