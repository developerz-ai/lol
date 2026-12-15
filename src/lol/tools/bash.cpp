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
#include <format>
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
constexpr std::size_t kTailLines = 20;
constexpr std::size_t kTailBytes = 3000;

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
    // fd 3 carries the final cwd back without touching the model-visible output.
    return std::format("{}\n__lol_rc=$?; pwd -P >&3 2>/dev/null; exit $__lol_rc", command);
}

asio::awaitable<std::optional<std::string>>
scan_commit(std::string_view command, const Ctx& ctx, std::vector<std::string> env) {
    const auto scope = guards::commit_scope(command);
    if (scope == guards::CommitScope::none) {
        co_return std::nullopt;
    }
    env.emplace_back("LC_ALL=C");
    env.emplace_back("GIT_OPTIONAL_LOCKS=0");
    SpawnSpec spec{
        .argv = scope == guards::CommitScope::all
                    ? std::vector<std::string>{"git", "diff", "HEAD", "--no-color", "--no-ext-diff"}
                    : std::vector<std::string>{"git",
                                               "diff",
                                               "--cached",
                                               "--no-color",
                                               "--no-ext-diff"},
        .cwd = ctx.cwd,
        .env = std::move(env),
        .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit},
    };
    auto diff = co_await run_command(std::move(spec), kDiffCap, kGitDeadline);
    if (!diff || diff->exit_code != 0) {
        co_return std::nullopt; // not a repo / no HEAD yet: git itself reports it when it runs
    }
    const auto verdict = guards::check_commit_diff(diff->out);
    if (const auto* r = std::get_if<guards::Redirect>(&verdict)) {
        co_return r->message;
    }
    co_return std::nullopt;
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
    const auto verdict =
        guards::inspect_command(command, {.repo_root = ctx.repo_root, .cwd = ctx.cwd});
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
        .log = ctx.scratch_dir / "bash" / std::format("{}.log", id),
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
    const std::string description = args.contains("description")
                                        ? std::string(args.at("description").as_string())
                                        : std::string();

    ForegroundLease owner(*job);
    if (background) {
        if (co_await (*job)->wait_for(svc.bash.fast_fail_window)) {
            co_return finished(**job, ctx); // died at once: bad flag, port in use
        }
        if (auto adopted = svc.tasks.adopt(id, *job, description, ctx.agent.reminders); !adopted) {
            co_return fail(adopted.error());
        }
        owner.release();
        co_return ok(std::format("task {} started (pgid {}); a reminder arrives when it exits\n"
                                 "output: {}\nstop it: kill -TERM -{}",
                                 id,
                                 (*job)->pgid(),
                                 (*job)->log_path().string(),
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
            "Run a shell command (bash -c) in the session cwd; cd persists. stdin is /dev/null, so "
            "prompting commands fail fast. Never killed by a wall clock: only after silence_ms "
            "without new output (default 120000). Still running at 10 min → moved to the "
            "background, not killed. background:true for servers and watchers: returns a task id "
            "after a 1 s crash check, and a reminder arrives when it exits — never poll with "
            "sleep loops. Output: exit code, duration, the tail (full log path when cut). Heavy "
            "commands (builds, tests) wait for a machine-wide slot.",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "command": {"type": "string", "description": "the command line"},
                "silence_ms": {"type": "integer", "description": "kill after this long without new output (default 120000)"},
                "background": {"type": "boolean", "description": "run as a background task; returns a task id"},
                "description": {"type": "string", "description": "a few words on what it does"}
            },
            "required": ["command"]
})json"),
        .run = run_bash,
    };
}

} // namespace lol::tools
