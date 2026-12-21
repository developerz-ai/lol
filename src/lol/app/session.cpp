#include "lol/app/session.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/user_work.hpp"
#include "lol/app/bug_report.hpp"
#include "lol/app/init.hpp"
#include "lol/app/log.hpp"
#include "lol/app/plan_handover.hpp"
#include "lol/app/plan_status.hpp"
#include "lol/app/reaper.hpp"
#include "lol/app/record_gate.hpp"
#include "lol/app/redact.hpp"
#include "lol/app/worktree.hpp"
#include "lol/config/env.hpp"
#include "lol/config/env_profile.hpp"
#include "lol/config/private_dir.hpp"
#include "lol/config/project.hpp"
#include "lol/guards/guards.hpp"
#include "lol/net/proxy.hpp"
#include "lol/store/heavy.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/maintenance.hpp"
#include "lol/store/process.hpp"
#include "lol/store/procs.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/usage.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/gh.hpp"
#include "lol/tools/mcp/config.hpp"
#include "lol/tools/mcp/gateway.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/todo_list.hpp"

#include <signal.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <format>
#include <functional>
#include <future>
#include <iterator>
#include <ranges>
#include <unordered_map>
#include <utility>

namespace lol::app {

namespace fs = std::filesystem;
namespace asio = boost::asio;

namespace {

constexpr std::string_view kDefaultModelKey = "default_model";
constexpr std::string_view kAutocompactKey = "autocompact";
constexpr std::string_view kAllOnMainKey = "all_on_main"; // "from now on just X"
constexpr auto kMcpShutdown = std::chrono::seconds{1};

Error setup_error(std::string message, std::string fix = {}) {
    return Error{.exit = Exit::config, .message = std::move(message), .fix = std::move(fix)};
}

std::string home_dir() {
    const char* home = std::getenv("HOME"); // NOLINT(concurrency-mt-unsafe): read before threads
    return home == nullptr ? std::string{} : std::string{home};
}

// Env var names that hold provider keys: never passed to a tool's child.
std::vector<std::string> secret_env_names(const std::vector<config::Provider>& providers,
                                          const std::optional<config::Search>& search) {
    std::vector<std::string> names;
    if (search && search->brave.starts_with('$') && search->brave.size() > 1) {
        names.emplace_back(search->brave.substr(1));
    }
    for (const auto& p : providers) {
        if (p.key.starts_with('$') && p.key.size() > 1) {
            names.emplace_back(p.key.substr(1));
        }
    }
    std::ranges::sort(names);
    const auto dup = std::ranges::unique(names);
    names.erase(dup.begin(), dup.end());
    return names;
}

store::Tokens tokens_of(const provider::Usage& u) {
    return store::Tokens{.in = u.in, .out = u.out, .cached = u.cache_read};
}

// A kill -9 cannot unlink its session lock file; the flock went with the process. Files no
// live lol holds are removed so ~/.lol/locks only lists live sessions. The removal takes the
// lock first and unlinks under it (SessionLock's own release), so a resume that locks the file
// meanwhile either keeps it (we see it held) or retries on a fresh inode.
void sweep_stale_locks(const fs::path& dir) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        const auto& path = entry.path();
        if (path.extension() != ".lock") {
            continue;
        }
        std::int64_t id = 0;
        const auto stem = path.stem().string();
        const auto [end, err] = std::from_chars(stem.data(), stem.data() + stem.size(), id);
        if (err != std::errc{} || end != stem.data() + stem.size()) {
            continue; // not a session lock
        }
        if (auto stale = store::SessionLock::acquire(dir, id); !stale) {
            if (stale.error().code != store::Code::locked) {
                log::warn("stale lock {}: {}", path.string(), stale.error().message);
            }
        } // an acquired lock is released here: unlinked while held, then closed
    }
}

// The answers to `ask` as a compaction pins them: they hold at every one, not only at a hand-over.
std::vector<std::string> decision_lines(const std::vector<agent::Decision>& decided) {
    std::vector<std::string> lines;
    lines.reserve(decided.size());
    for (const auto& d : decided) {
        lines.push_back(agent::decision_line(d));
    }
    return lines;
}

// Usage a worker made counts in the session's tokens_subs; main's, and its judge's and pulse's,
// are the session's own.
bool made_by_worker(std::string_view agent) {
    return !agent.empty() && agent != "main" && agent != "judge" && agent != "pulse";
}

// One git or gh call the start waits for (probe_limit()). A slower one costs the first request its
// answer, not the start: the model is told that git did not answer, or has no pr tools.

// The forge tools (pr, pr_write) need a GitHub remote and a logged-in gh. Blocks: for the pool.
asio::awaitable<bool> forge_available(fs::path repo_root, CommandOwner owner) {
    if (repo_root.empty()) {
        co_return false;
    }
    const std::vector<std::string> remote{"git", "remote", "get-url", "origin"};
    const auto url = run_command(remote, repo_root, probe_limit(), owner);
    if (!url || url->exit != 0 || !url->out.contains("github.com")) {
        // An Enterprise host, an ssh alias, a remote not named origin: gh resolves the host and
        // the remote itself, and an answer proves it is logged in. Only here, and only with a
        // remote at all: a plain github.com repo and a local one never wait on the network.
        const std::vector<std::string> remotes{"git", "remote"};
        if (const auto any = run_command(remotes, repo_root, probe_limit(), owner);
            !any || any->exit != 0 || any->out.empty()) {
            co_return false;
        }
        const std::vector<std::string> view{
            "gh", "repo", "view", "--json", "nameWithOwner", "--jq", ".nameWithOwner"};
        const auto named = run_command(view, repo_root, probe_limit(), owner);
        co_return named && named->exit == 0 &&
            named->out.find_first_not_of(" \t\r\n") != std::string::npos;
    }
    // Not `gh auth status`: it asks GitHub, and the first request would wait for that.
    const std::vector<std::string> gh_auth{"gh", "auth", "token", "--hostname", "github.com"};
    const auto authed = run_command(gh_auth, repo_root, probe_limit(), owner);
    if (!authed || authed->exit != 0) {
        log::warn("forge tools off: gh auth token: {}", authed ? authed->err : authed.error());
        co_return false;
    }
    co_return true;
}

// The main agent's observer: everything goes to the session's fanout, and each completed tool
// exchange is checkpointed to lol.db, so a kill mid-run keeps what already happened on disk.
class Checkpointing final : public agent::Observer {
public:
    using Save = std::function<void(const std::vector<provider::Message>&)>;

    using Judged = std::function<void(const agent::Verdict&)>;

    Checkpointing(agent::Observer& inner, Save save, std::function<void()> compacted, Judged judged)
        : inner_(inner)
        , save_(std::move(save))
        , compacted_(std::move(compacted))
        , judged_(std::move(judged)) {}

    void on_text(std::string_view agent, std::string_view delta) override {
        inner_.on_text(agent, delta);
    }

    void on_tool(std::string_view agent, const provider::ToolCall& call) override {
        inner_.on_tool(agent, call);
    }

    void on_tool_result(std::string_view agent, const provider::ToolResult& result) override {
        inner_.on_tool_result(agent, result);
    }

    void on_agent(std::string_view name,
                  std::string_view role,
                  agent::AgentPhase state,
                  std::string_view model,
                  const std::vector<std::string>& files) override {
        inner_.on_agent(name, role, state, model, files);
    }

    void on_usage(std::string_view agent,
                  std::string_view model,
                  const provider::Usage& usage) override {
        inner_.on_usage(agent, model, usage);
    }

    void on_judge(const agent::Verdict& verdict) override {
        judged_(verdict);
        inner_.on_judge(verdict);
    }

    void on_mail(std::string_view from, std::string_view to, std::string_view text) override {
        inner_.on_mail(from, to, text);
    }

    void on_compact(std::string_view agent, std::int64_t before, std::int64_t after) override {
        compacted_(); // the saved prefix is gone from the history
        inner_.on_compact(agent, before, after);
    }

    void on_restart(std::string_view agent) override { inner_.on_restart(agent); }

    void on_exchange(std::string_view agent,
                     const std::vector<provider::Message>& history) override {
        save_(history);
        inner_.on_exchange(agent, history);
    }

private:
    agent::Observer& inner_;
    Save save_;
    std::function<void()> compacted_;
    Judged judged_;
};

// User turns never stand side by side: what comes after an unanswered one joins it.
void append_user(std::vector<provider::Message>& history, std::string text) {
    if (!history.empty() && history.back().role == provider::Role::user) {
        history.back().parts.emplace_back(provider::Text{"\n\n" + text});
    } else {
        history.push_back(agent::user_message(std::move(text)));
    }
}

// What lol.db keeps of a message: keys scrubbed, pictures left out (megabytes each; the result
// beside one names its file, so a resumed run can read it again).
provider::Message stored_form(const provider::Message& message, const config::Scrubber& scrubber) {
    auto m = scrub_message(message, scrubber);
    agent::drop_images(m, "[image not kept in the session: read the file again to see it]");
    return m;
}

// The same for the files git does not track yet, which `git diff` leaves out: each as a diff that
// adds it, one at a time. `listing`: the checkout's root on a line, then their names, each ended
// by a NUL.
std::vector<guards::Loosening> loosened_in_new_files(std::string_view listing) {
    constexpr std::size_t kLargest = std::size_t{1} << 20U; // of a source file; data is skipped
    std::vector<guards::Loosening> out;
    const auto eol = listing.find('\n');
    if (eol == std::string_view::npos) {
        return out;
    }
    const fs::path root{listing.substr(0, eol)};
    for (const auto part : std::views::split(listing.substr(eol + 1), '\0')) {
        const std::string_view name{part};
        std::error_code ec;
        if (name.empty() || !fs::is_regular_file(fs::symlink_status(root / name, ec))) {
            continue;
        }
        const auto text = tools::read_file(root / name, kLargest);
        if (!text || text->empty() || text->contains('\0')) {
            continue;
        }
        std::string_view body = *text;
        if (body.ends_with('\n')) {
            body.remove_suffix(1);
        }
        auto diff =
            std::format("diff --git a/{0} b/{0}\n--- /dev/null\n+++ b/{0}\n@@ -0,0 +1,{1} @@\n",
                        name,
                        std::ranges::count(body, '\n') + 1);
        for (const auto line : std::views::split(body, '\n')) {
            diff += std::format("+{}\n", std::string_view{line});
        }
        std::ranges::move(guards::loosened(diff), std::back_inserter(out));
    }
    return out;
}

// Stands for the new files a listing past its cap left out: reported, never silently skipped.
guards::Loosening unscanned_new_files() {
    return {.file = "new files",
            .line = 0,
            .what =
                std::format("not all scanned: git's list of them passed {} MiB", kOutputCap >> 20U),
            .text = {}};
}

// The checks the tree loosens against `commit` (09 § No gate loosening), nullopt when git does
// not say. The diff is scanned file by file as git streams it, however large; the new files one
// at a time.
asio::awaitable<std::optional<std::vector<guards::Loosening>>>
loosened_since(ProcessShell& shell, fs::path cwd, std::string commit) {
    if (commit.empty()) {
        co_return std::vector<guards::Loosening>{};
    }
    auto out = co_await shell.loosened(commit, cwd);
    if (!out) {
        log::warn("gate check: git diff: {}", out.error());
        co_return std::nullopt;
    }
    const auto fresh = co_await shell.run("cd \"$(git rev-parse --show-toplevel)\" && pwd && "
                                          "git ls-files -z --others --exclude-standard",
                                          cwd);
    if (!fresh || fresh->exit_code != 0) {
        log::warn("gate check: git: {}", fresh ? fresh->output : fresh.error());
        co_return std::nullopt;
    }
    std::string_view listing = fresh->output;
    if (fresh->truncated) {
        // The last name may be cut: only whole ones are read, and the report says the rest.
        listing = listing.substr(0, listing.rfind('\0') + 1);
        out->push_back(unscanned_new_files());
    }
    std::ranges::move(loosened_in_new_files(listing), std::back_inserter(*out));
    co_return std::move(*out);
}

// At most this many lines in the report's section: a codemod that skips a thousand tests is told
// in a screenful, with the count of the rest.
constexpr std::size_t kLoosenedShown = 40;

// The section the report gets, empty when the run loosened nothing. What was already there is
// matched by file, kind and text, since its line may have moved.
std::string loosened_section(const std::vector<guards::Loosening>& before,
                             const std::vector<guards::Loosening>& after,
                             std::string_view record) {
    const auto key = [](const guards::Loosening& l) {
        return l.file + '\0' + l.what + '\0' + l.text;
    };
    std::unordered_map<std::string, int> seen; // how often each was there already
    seen.reserve(before.size());
    for (const auto& l : before) {
        ++seen[key(l)];
    }
    std::string out;
    std::size_t found = 0;
    for (const auto& l : after) {
        if (const auto it = seen.find(key(l)); it != seen.end() && it->second > 0) {
            --it->second;
            continue;
        }
        if (++found <= kLoosenedShown) {
            out += l.line == 0 ? std::format("\n- {}: {}", l.file, l.what)
                               : std::format("\n- {}:{} {}", l.file, l.line, l.what);
        }
    }
    if (found > kLoosenedShown) {
        out += std::format("\n- … and {} more: `git diff -U0 {}` and the untracked files show "
                           "every one",
                           found - kLoosenedShown,
                           record.substr(0, 12));
    }
    return out.empty() ? out : "\n\nGate loosened by this run:" + out;
}

} // namespace

Session::Session(Launch launch)
    : launch_(std::move(launch))
    , cwd_(launch_.cwd)
    , work_(asio::make_work_guard(io_))
    , library_(prompt::Library::builtin()) {
    // Before any thread exists: the guard is a fork.
    if (auto guard = ProcessGuard::start(std::chrono::seconds{1}, launch_.terminal); guard) {
        guard_.emplace(std::move(*guard));
    } else {
        guard_error_ = guard.error();
    }
    const auto n = std::clamp(std::thread::hardware_concurrency(), 2U, 4U);
    try {
        for (unsigned i = 0; i < n; ++i) {
            threads_.emplace_back([this] { io_.run(); });
        }
    } catch (...) {
        // A thread that did start is inside io_.run(): release it before the join, or the
        // unwinding constructor waits on it forever.
        work_.reset();
        io_.stop();
        threads_.clear();
        throw;
    }
}

Session::~Session() {
    // Order: kill what runs (fastest first), stop starting work, then the threads, then members.
    const auto t0 = std::chrono::steady_clock::now();
    stop_commands_.request_stop(); // a git or gh that hangs must not hold blocking_.join()
    const auto ms = [&t0] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - t0)
            .count();
    };
    // The end of a wait is no news any more.
    if (inbox_) {
        inbox_->on_post({});
    }
    if (main_tools_.toolbox) {
        main_tools_.toolbox->reminders("main")->on_push({});
    }
    tasks_.kill_all();
    const auto tasks_ms = ms();
    if (hive_) {
        hive_->cancel_all();
    }
    try {
        // The hive drains its agents while the MCP servers close: side by side, not in turn.
        // MCP is bounded: every server's group was already stopped by stop_all (or dies with
        // the guard), so a server that ignores its closed stdin costs at most kMcpShutdown.
        block_on([](agent::Hive* hive, tools::mcp::Manager* mcp) -> asio::awaitable<void> {
            using namespace asio::experimental::awaitable_operators;
            auto agents = [](agent::Hive* h) -> asio::awaitable<void> {
                if (h != nullptr) {
                    co_await h->shutdown();
                }
            };
            auto servers = [](tools::mcp::Manager* m) -> asio::awaitable<void> {
                if (m == nullptr) {
                    co_return;
                }
                asio::steady_timer limit(co_await asio::this_coro::executor, kMcpShutdown);
                (void)co_await (m->shutdown() || limit.async_wait(asio::use_awaitable));
            };
            co_await (agents(hive) && servers(mcp));
        }(hive_.get(), mcp_.get()));
    } catch (const std::exception& e) {
        log::warn("agents/mcp shutdown: {}", e.what());
    }
    const auto agents_ms = ms();
    if (refresher_) {
        refresher_->stop();
    }
    if (background_) {
        background_->join();
    }
    work_.reset();
    io_.stop();
    threads_.clear(); // joins
    blocking_.join();
    // What is still suspended (a kill in its grace, a `pr` wait) is destroyed here and not with
    // io_: its destructors report to members that are gone by then.
    io_.drop_pending();
    // Nothing that runs can write there now. Then the guard is told: a lol that starts next on the
    // same session makes the same dir, which this guard must not delete when it ends.
    if (scratchpad_) {
        scratchpad_.reset();
        if (guard_) {
            if (auto told = guard_->remove_at_exit({}); !told) {
                log::warn("guard: {}", told.error());
            }
        }
    }
    // Only the instance that holds the session may close it: a refused second `lol -c` must not
    // mark the live window's session done.
    if (session_id_ != 0 && lock_) {
        const std::scoped_lock lock(db_mutex_);
        // Else the status says how its run ended, or that its end is not in lol.db.
        if (!unfinished_ && end_saved_) {
            // Opened and left without a word: nothing to come back to (07 § Retention).
            const auto unused = history_.empty()
                                    ? store::sessions::remove_if_unused(*db_, session_id_, lock_)
                                    : store::Result<bool>{false};
            if (!unused) {
                log::warn("unused session: {}", unused.error().message);
            } else if (!*unused) {
                if (auto ok = store::sessions::set_status(*db_, session_id_, "done"); !ok) {
                    log::warn("session status: {}", ok.error().message);
                }
            }
        }
    }
    // One line per exit: where a slow one spent its time.
    log::info("exit after {} ms (tasks {} ms, agents and mcp {} ms)", ms(), tasks_ms, agents_ms);
}

std::expected<std::unique_ptr<Session>, Error> Session::open(Launch launch, agent::Observer* ui) {
    std::unique_ptr<Session> s(new Session(std::move(launch)));
    for (auto step : {&Session::open_store,
                      &Session::open_config,
                      &Session::open_net,
                      &Session::choose_models,
                      &Session::open_tools,
                      &Session::open_record}) {
        if (auto ok = ((*s).*step)(); !ok) {
            return std::unexpected(s->scrubbed(std::move(ok.error())));
        }
    }
    if (auto ok = s->open_agent(ui); !ok) {
        return std::unexpected(s->scrubbed(std::move(ok.error())));
    }
    s->start_background();
    return s;
}

// A setup error can quote a failing command (a worktree setup script, git) that printed a key;
// the callers print it to the terminal, so it is scrubbed once the keys are known.
Error Session::scrubbed(Error error) const {
    if (scrubber_) {
        error.message = scrubber_->scrub(error.message);
        error.fix = scrubber_->scrub(error.fix);
    }
    return error;
}

std::expected<void, Error> Session::open_store() {
    auto paths = store::Paths::from_env();
    if (!paths) {
        return std::unexpected(setup_error(paths.error().message, paths.error().fix));
    }
    paths_ = std::move(*paths);
    if (const auto failed = config::close_to_others(paths_.lol_dir())) {
        home_error_ = failed.message();
    }
    auto db = store::Db::open(paths_.db()); // creates ~/.lol when it is not there
    if (!db) {
        return std::unexpected(setup_error(db.error().message, db.error().fix));
    }
    db_ = std::make_unique<store::Db>(std::move(*db));
    sweep_stale_locks(paths_.locks());
    // A crashed lol's leftovers go before this run starts anything (16 § FS and process).
    if (auto reaped = reap_orphans(*db_); !reaped) {
        log::warn("reaping leftovers: {}", reaped.error());
    }
    return {};
}

std::expected<void, Error> Session::open_config() {
    const auto env = config::process_env();
    auto_staff_on_ = auto_staff_on(env);
    auto path = config::default_path(env);
    if (!path) {
        return std::unexpected(setup_error(path.error().message, path.error().fix));
    }
    config_path_ = *path;
    // Taken before the read: an edit made while lol starts is seen at the first run.
    config_watch_ = tools::FileWatch({{.path = config_path_}});
    if (fs::exists(*path)) {
        auto loaded = config::load(*path);
        if (!loaded) {
            return std::unexpected(setup_error(loaded.error().message, loaded.error().fix));
        }
        config_ = std::move(*loaded);
    }
    providers_ = config::all_providers(config_, env);
    if (providers_.empty()) {
        return std::unexpected(setup_error("no provider configured", std::string{kNoProviderFix}));
    }
    keys_ = std::make_unique<config::KeyResolver>(
        env, config::shell_runner(guard_watch(guard_ ? &*guard_ : nullptr)));
    // Every key up front, so the scrubber knows them all before a byte reaches a log. Side by side
    // on the pool: three `!command` keys of a second each cost a second, not three.
    std::vector<std::future<std::expected<std::string, config::Error>>> resolving;
    resolving.reserve(providers_.size());
    for (const auto& p : providers_) {
        resolving.push_back(
            asio::post(blocking_, asio::use_future([this, &p] { return keys_->resolve(p.key); })));
    }
    for (std::size_t i = 0; i < resolving.size(); ++i) {
        if (auto key = resolving[i].get(); !key) {
            log::warn("provider {}: {}", providers_[i].name, key.error().message);
        }
    }
    if (config_.search && config_.search->url.empty() && !config_.search->brave.empty()) {
        auto key = keys_->resolve(config_.search->brave);
        if (!key) {
            return std::unexpected(setup_error(
                std::format("[search] brave key: {}", key.error().message), key.error().fix));
        }
        search_key_ = std::move(*key);
    }
    const auto secrets = keys_->resolved_values();
    scrubber_.use(secrets);
    if (!guard_error_.empty()) {
        log::warn("no process guard ({}): a kill -9 leaves groups for the next start",
                  guard_error_);
    }
    if (auto opened = log::open(paths_.logs(), *scrubber_); !opened) {
        // The log is best effort by design: lol runs without one, and says so once.
        std::fprintf(stderr, "lol: log disabled: %s\n", opened.error().c_str()); // NOLINT
    }
    if (!home_error_.empty()) {
        log::warn("{} stays open to other users: {}", paths_.lol_dir().string(), home_error_);
    }

    // run_command as the worktree helpers take it.
    const auto within = [owner = command_owner()](std::chrono::milliseconds limit) {
        return [owner, limit](std::span<const std::string> argv, const fs::path& cwd) {
            return run_command(argv, cwd, limit, owner);
        };
    };
    if (auto root = config::repo_root(cwd_); root) {
        repo_root_ = *root;
        // First use in a repo: lol's scratch and worktrees stay invisible to git (09-hygiene).
        if (auto hidden = exclude_lol_state(repo_root_, within(probe_limit())); !hidden) {
            log::warn("info/exclude: {}", hidden.error().message);
        }
    }
    if (!launch_.run.worktree.empty()) {
        if (repo_root_.empty()) {
            return std::unexpected(setup_error("-w needs a git repository", "cd into the repo"));
        }
        // The project's setup line is a build: it gets the setup's time and waits for a heavy
        // slot like any other, taken only when a setup runs.
        const RunCommand setup =
            [this, inner = within(kSetupTimeout)](
                std::span<const std::string> argv,
                const fs::path& dir) -> std::expected<CommandResult, std::string> {
            auto db = store::Db::open(paths_.db());
            if (!db) {
                return std::unexpected(db.error().message);
            }
            HeavyQueue queue(std::move(*db),
                             repo_root_.string(),
                             store::heavy::machine_slots(),
                             store::heavy::machine_small_slots());
            const auto slot =
                block_on(queue.acquire(std::format("worktree setup {}", launch_.run.worktree)));
            if (!slot) {
                return std::unexpected(slot.error());
            }
            return inner(argv, dir);
        };
        // Held for the session: a maintenance prune in another lol never moves it while it
        // works here. A prune that moved it before the hold took makes it be made again.
        auto wt = ensure_worktree(repo_root_, launch_.run.worktree, within(kCommandTimeout), setup);
        for (int again = 0; wt && !worktree_hold_ && again < 2; ++again) {
            worktree_hold_ = hold_live(wt->path);
            if (!worktree_hold_) {
                wt = ensure_worktree(
                    repo_root_, launch_.run.worktree, within(kCommandTimeout), setup);
            }
        }
        if (!wt) {
            return std::unexpected(std::move(wt.error()));
        }
        if (!worktree_hold_) {
            return std::unexpected(
                setup_error(std::format("{} kept being moved away: is another lol pruning it?",
                                        wt->path.string()),
                            "start lol -w again"));
        }
        cwd_ = wt->path;
        repo_root_ = wt->path;
    }
    auto scratch = config::scratch_dir(repo_root_.empty() ? cwd_ : repo_root_, env);
    if (!scratch) {
        return std::unexpected(setup_error(scratch.error().message, scratch.error().fix));
    }
    scratch_dir_ = std::move(*scratch);
    probe_repo();
    return {};
}

CommandOwner Session::command_owner() {
    return {.stop = stop_commands_.get_token(), .guard = guard_ ? &*guard_ : nullptr};
}

// The git and gh processes the first request waits for, started side by side as soon as the
// checkout is known: each takes milliseconds, most of the time to the first token.
void Session::probe_repo() {
    const auto owner = command_owner();
    shell_ = std::make_unique<ProcessShell>(blocking_.get_executor(), kCommandTimeout, owner);
    probe_shell_ = std::make_unique<ProcessShell>(blocking_.get_executor(), probe_limit(), owner);
    repo_probe_.environment = start(agent::probe_environment(*probe_shell_, cwd_, {}, {}));
    repo_probe_.forge = asio::co_spawn(
        blocking_.get_executor(), forge_available(repo_root_, owner), asio::use_future);
    if (launch_.run.headless) { // a REPL's first run may start minutes from now
        repo_probe_.gate = look_at_gate(*probe_shell_);
    }
}

std::expected<void, Error> Session::open_net() {
    net::ClientOptions options{};
    options.proxy = net::ProxyConfig::from_env(std::getenv); // NOLINT(concurrency-mt-unsafe)
    http_client_ = std::make_unique<net::HttpsClient>(std::move(options));
    transport_ = std::make_unique<provider::NetTransport>(*http_client_);
    auto cache_db = store::Db::open(paths_.db());
    if (!cache_db) {
        return std::unexpected(setup_error(cache_db.error().message, cache_db.error().fix));
    }
    kv_cache_ = std::make_unique<DbKvCache>(std::move(*cache_db));
    catalog_ = std::make_unique<provider::Catalog>(*transport_, *kv_cache_, clock_);
    ledger_ = std::make_unique<Ledger>(
        launch_.run.max_cost_usd,
        [this](double spent) {
            over_budget_ = true;
            log::warn("--max-cost reached: ${:.2f}", spent);
            cancel();
        },
        [this](const provider::UsageRecord& r) {
            const std::scoped_lock lock(db_mutex_);
            if (session_id_ == 0) {
                return;
            }
            auto ok = store::usage::record(*db_,
                                           store::UsageRow{.session_id = session_id_,
                                                           .profile = r.profile,
                                                           .provider = r.provider,
                                                           .model = r.model,
                                                           .tokens = tokens_of(r.usage),
                                                           .cost_usd = r.cost_usd,
                                                           .subagent = made_by_worker(r.agent)},
                                           std::chrono::system_clock::now());
            if (!ok) {
                log::warn("usage record: {}", ok.error().message);
            }
        },
        [this](provider::SystemTime until) {
            log::info("parked: every account is out of fuel");
            fanout_.on_park(until);
        });
    hub_ = std::make_unique<ModelHub>(
        providers_,
        *keys_,
        HubDeps{.transport = *transport_,
                .cache = *kv_cache_,
                .clock = clock_,
                .gauge = gauge_,
                .catalog = *catalog_,
                .listener = ledger_.get(),
                .priced_only = launch_.run.max_cost_usd.has_value(),
                .observer = &fanout_,
                .on_new_key = [this] { learn_keys(); },
                .on_stale = [this](const std::string& provider) { refresh_list(provider); },
                .fallbacks = config_.fallbacks});
    refresher_ = std::make_unique<ListRefresher>(io_.get_executor());
    models_ =
        std::make_unique<Models>(ModelsDeps{.hub = *hub_,
                                            .catalog = *catalog_,
                                            .scrubber = scrubber_,
                                            .io = io_,
                                            .blocking = blocking_,
                                            .main_model = [this] { return model(); },
                                            .priced_only = launch_.run.max_cost_usd.has_value()});
    return {};
}

void Session::learn_keys() {
    // The snapshot and its publication as one step: an older snapshot published last would leave
    // the newest key unscrubbed.
    const std::scoped_lock lock(keys_mutex_);
    scrubber_.use(keys_->resolved_values());
    fanout_.scrub_with(*scrubber_);
    if (auto opened = log::open(paths_.logs(), *scrubber_); !opened) {
        log::warn("log: {}", opened.error());
    }
}

std::expected<void, Error> Session::choose_models() {
    std::string wanted = launch_.run.model;
    if (resuming()) {
        // Picked first: its own model needs no default, so no provider has to list its models.
        auto chosen = choose_resumed();
        if (!chosen) {
            return std::unexpected(std::move(chosen.error()));
        }
        session_id_ = chosen->id;
        follow_session_cwd(*chosen);
        if (wanted.empty() && !models_->provider_of(chosen->model).empty()) {
            if (listed_no_more(chosen->model)) {
                resumed_model_gone_ = true;
                warnings_.push_back(std::format(
                    "{} is no longer listed by its provider: going on with the default model",
                    chosen->model));
            } else {
                wanted = chosen->model;
            }
        }
    }
    if (wanted.empty()) {
        if (auto stored = store::kv::get(*db_, kDefaultModelKey); stored) {
            if (const std::optional<std::string>& value = *stored; value.has_value()) {
                wanted = *value;
            }
        }
    }
    if (const auto ref = split_ref(wanted);
        ref &&
        std::ranges::any_of(providers_, [&](const auto& p) { return p.name == ref->provider; })) {
        main_model_ = wanted;
    } else {
        // Fuzzy `-m opus`, or no default yet: match against what the providers list.
        const auto names = wanted.empty() ? std::vector<std::string>{} : std::vector{wanted};
        const auto listing = models_->list({}, names);
        const auto& listed = listing.providers;
        if (listed.empty()) {
            return std::unexpected(setup_error(
                std::format("no provider answered: {}",
                            listing.failed.empty() ? std::string{} : listing.failed.back()),
                "check the key, or run: lol init"));
        }
        if (!wanted.empty()) {
            // `-m "glm 5.1 then openrouter/z-ai/glm-5.1"`: the first, with the rest as fallbacks.
            auto chain = models_->match_chain(wanted, listing);
            if (!chain) {
                return std::unexpected(setup_error(chain.error().message, chain.error().fix));
            }
            main_model_ = chain->front();
            if (auto used = models_->use_chain(*chain); !used) {
                return std::unexpected(setup_error(used.error().message, used.error().fix));
            }
        } else {
            // The first provider that lists anything: an empty catalog is skipped, not fatal.
            const auto first = std::ranges::find_if(
                listed, [](const config::CatalogProvider& cp) { return !cp.models.empty(); });
            if (first == listed.end()) {
                return std::unexpected(
                    setup_error("no provider lists any model", "check the keys, or run: lol init"));
            }
            std::vector<std::string> ids;
            for (const auto& m : first->models) {
                ids.push_back(m.id);
            }
            main_model_ = first->name + "/" + suggest_default(ids);
        }
    }
    // A resumed session may go on with another model: resume_model() checks the one it uses.
    if (!resuming() || !launch_.run.model.empty()) {
        if (auto ok = models_->check_price(main_model_); !ok) {
            return ok;
        }
    }
    // While the user types: the first request finds its connection open (16 § Startup).
    if (const auto ref = split_ref(main_model_)) {
        const auto provider = std::ranges::find(providers_, ref->provider, &config::Provider::name);
        if (provider != providers_.end() && !provider->url.empty()) {
            prewarm_.emplace(*http_client_, io_, provider->url);
        }
    }
    return {};
}

std::expected<std::unique_ptr<tools::web::SearchBackend>, std::string> Session::make_search() {
    tools::web::SearchConfig search{};
    if (config_.search) {
        if (!config_.search->url.empty()) {
            search.backend = "searxng";
            search.url = config_.search->url;
        } else if (!config_.search->brave.empty()) {
            search.backend = "brave";
            search.key = search_key_;
        }
    }
    return tools::web::make_search_backend(search, *web_http_);
}

std::expected<void, Error> Session::open_tools() {
    web_http_ = std::make_unique<NetWebHttp>(*http_client_);
    auto backend = make_search();
    if (!backend) {
        return std::unexpected(setup_error(std::format("[search]: {}", backend.error())));
    }
    search_ = std::move(*backend);
    gh_ = std::make_unique<tools::forge::ProcessGhRunner>(scratch_dir_);

    auto heavy_db = store::Db::open(paths_.db());
    if (!heavy_db) {
        return std::unexpected(setup_error(heavy_db.error().message, heavy_db.error().fix));
    }
    heavy_ = std::make_unique<HeavyQueue>(std::move(*heavy_db),
                                          (repo_root_.empty() ? cwd_ : repo_root_).string(),
                                          store::heavy::machine_slots(),
                                          store::heavy::machine_small_slots());

    tool_services_ = std::make_unique<tools::Services>(tools::Services{
        .executor = io_.get_executor(),
        .tasks = tasks_,
        .locks = locks_,
        .bash = {.external_heavy = !tools::find_program("heavy").empty()},
        .secret_env = secret_env_names(providers_, config_.search),
        .heavy = heavy_.get(),
        .skills = nullptr, // these two need the project and the session: open_agent()
        .summarizer = nullptr,
        .http = web_http_.get(),
        .search = search_.get(),
        .gh = gh_.get(),
        .on_spawn = [this](pid_t pgid, std::string_view cmd) { return on_spawn(pgid, cmd); },
        .on_exit = [this](std::uint64_t token) { on_exit(token); },
        .user_work = [this] { return user_work(); },
        // The keys known now (a renewed one replaces it; the old ones are kept alive).
        .scrubber = [this]() -> const config::Scrubber* { return scrubber_.operator->(); },
        .blocking = blocking_.get_executor()});

    const bool forge = repo_probe_.forge.get();
    log::info("forge tools {}", forge ? "on" : "off");
    const auto mcp_files =
        tools::mcp::default_files(repo_root_.empty() ? cwd_ : repo_root_, home_dir());
    std::vector<tools::Watched> mcp_watched;
    mcp_watched.reserve(mcp_files.size());
    for (const auto& file : mcp_files) {
        mcp_watched.push_back({.path = file});
    }
    // Before the read: an edit meanwhile is reconciled at main's first step.
    mcp_watch_ = std::make_unique<tools::FileWatch>(std::move(mcp_watched));
    auto mcp_config = tools::mcp::load(mcp_files, tools::mcp::process_env());
    for (const auto& problem : mcp_config.errors) {
        log::warn("mcp: {}", problem);
        // lol's own files; ~/.claude.json belongs to another tool and may hold what lol skips.
        if (!problem.starts_with((std::filesystem::path{home_dir()} / ".claude.json").string())) {
            warnings_.push_back(problem);
        }
    }
    tools::mcp::ManagerOptions mcp_options;
    mcp_options.cwd = cwd_;
    mcp_ = std::make_unique<tools::mcp::Manager>(
        io_.get_executor(), std::move(mcp_options), nullptr, web_http_.get());
    mcp_->start(std::move(mcp_config.servers)); // dials nothing: the first mcp call does

    // Main and workers get every tool; explore and review agents the reading ones only.
    for (const auto tier : {tools::Tier::main, tools::Tier::read_only}) {
        auto& set = tier == tools::Tier::main ? main_tools_ : read_only_tools_;
        if (auto ok = tools::register_builtins(set.registry, {.forge = forge, .tier = tier}); !ok) {
            return std::unexpected(setup_error(std::format("tools: {}", ok.error())));
        }
        if (auto ok = set.registry.add(tools::mcp::gateway_tool(*mcp_, tier)); !ok) {
            return std::unexpected(setup_error(std::format("tools: {}", ok.error())));
        }
        set.executor = std::make_unique<tools::LocalExecutor>(set.registry);
        set.toolbox = std::make_unique<RegistryToolbox>(
            set.registry,
            *set.executor,
            *tool_services_,
            RegistryToolbox::Where{
                .repo_root = repo_root_,
                .scratch_dir = scratch_dir_,
                .session_id = {},
                // Its bytes are paid on every step, so only with a server to use it on.
                .offered =
                    [this](std::string_view name) {
                        return name != "mcp" || !mcp_->servers().empty();
                    },
                .at_step =
                    [this](std::string_view agent) {
                        if (agent == "main") {
                            at_main_step();
                        }
                    }});
    }
    // A server that comes up is news to main at its next step. The reminders, not the session:
    // the manager may call after the session has begun to go.
    mcp_->on_up([reminders = main_tools_.toolbox->reminders("main")](std::string text) {
        reminders->push(std::move(text));
    });
    return {};
}

std::expected<std::vector<store::Session>, Error> Session::recent() {
    const std::scoped_lock lock(db_mutex_);
    auto listed =
        store::sessions::latest(*db_, store::scope_of(cwd_.string(), repo_root_.string()));
    if (!listed) {
        return std::unexpected(setup_error(listed.error().message, listed.error().fix));
    }
    return std::move(*listed);
}

std::expected<store::Session, Error> Session::choose_resumed() {
    if (launch_.resume_id) {
        const std::scoped_lock lock(db_mutex_);
        auto named = store::sessions::get(*db_, *launch_.resume_id);
        if (!named) {
            return std::unexpected(setup_error(named.error().message, named.error().fix));
        }
        return std::move(*named);
    }
    auto listed = this->recent();
    if (!listed) {
        return std::unexpected(std::move(listed.error()));
    }
    auto& recent = *listed;
    if (recent.empty()) {
        return std::unexpected(setup_error("no session to resume here", "start one: lol"));
    }
    std::size_t index = 0;
    if (launch_.run.resume == "pick") {
        if (recent.size() > 1 && launch_.pick) {
            // Not under db_mutex_: the user may take minutes, and MCP servers record there.
            auto picked = launch_.pick(recent);
            if (!picked) {
                return std::unexpected(std::move(picked.error()));
            }
            index = *picked;
        } else if (recent.size() > 1) {
            // No terminal to ask on: name the choices instead of guessing one.
            std::string listing;
            for (std::size_t i = 0; i < recent.size(); ++i) {
                const auto& r = recent[i];
                listing += std::format("\n  {}  {}", i + 1, r.title.empty() ? r.model : r.title);
            }
            return std::unexpected(
                setup_error(std::format("{} sessions here:{}", recent.size(), listing),
                            "pick one: lol -r <n>"));
        }
    } else if (launch_.run.resume == "last") {
        // Not one another window works in: `lol -c` there takes the next newest.
        index = first_not_held(recent);
    } else {
        const auto& n = launch_.run.resume;
        std::size_t wanted = 0;
        const auto [end, ec] = std::from_chars(n.data(), n.data() + n.size(), wanted);
        index = ec == std::errc{} && end == n.data() + n.size() && wanted > 0 ? wanted - 1
                                                                              : recent.size();
    }
    if (index >= recent.size()) {
        return std::unexpected(
            setup_error(std::format("no session {} here ({} kept)", index + 1, recent.size()),
                        "pick one: lol -r <n>"));
    }
    return std::move(recent[index]);
}

std::string Session::current_branch() {
    if (repo_root_.empty()) {
        return {};
    }
    const std::vector<std::string> argv{"git", "branch", "--show-current"};
    const auto ran = run_command(argv, cwd_, probe_limit(), command_owner());
    if (!ran || ran->exit != 0) {
        return {};
    }
    auto name = ran->out;
    while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) {
        name.pop_back();
    }
    return name; // empty when detached
}

std::size_t Session::first_not_held(std::span<const store::Session> recent) {
    const std::scoped_lock lock(db_mutex_);
    const auto held = store::sessions::held(*db_, paths_.locks());
    if (!held) {
        log::warn("sessions held: {}", held.error().message);
        return 0;
    }
    const auto it = std::ranges::find_if(recent, [&](const store::Session& s) {
        return std::ranges::none_of(*held, [&](const store::Session& h) { return h.id == s.id; });
    });
    return it == recent.end() ? 0 : static_cast<std::size_t>(it - recent.begin());
}

bool Session::listed_no_more(const std::string& model) {
    const auto ref = split_ref(model);
    if (!ref) {
        return false;
    }
    // A provider without a list, or one that did not answer, says nothing against it.
    const auto listing = models_->list(ref->provider);
    const auto it =
        std::ranges::find(listing.providers, ref->provider, &config::CatalogProvider::name);
    return it != listing.providers.end() && !it->models.empty() &&
           std::ranges::none_of(it->models,
                                [&](const config::CatalogModel& m) { return m.id == ref->model; });
}

std::optional<fs::path> Session::inside_repo(const fs::path& dir) const {
    if (repo_root_.empty()) {
        return std::nullopt;
    }
    // Where it leads now, not what it was called: a directory that became a link to another
    // checkout is not this repo's.
    std::error_code ec;
    auto real = fs::canonical(dir, ec);
    if (ec || !fs::is_directory(real, ec)) {
        return std::nullopt;
    }
    const auto root = fs::canonical(repo_root_, ec);
    if (ec) {
        return std::nullopt;
    }
    const auto rel = real.lexically_relative(root);
    if (rel.empty() || *rel.begin() == "..") {
        return std::nullopt;
    }
    // A checkout of its own inside it (a clone, a submodule) is another repository.
    for (auto at = real; at != root && at.has_relative_path(); at = at.parent_path()) {
        if (fs::exists(at / ".git", ec)) {
            return std::nullopt;
        }
    }
    return real;
}

void Session::follow_session_cwd(const store::Session& row) {
    const fs::path was{row.cwd};
    if (row.cwd.empty() || was == cwd_) {
        return;
    }
    if (const auto real = inside_repo(was)) {
        cwd_ = *real;
        // The first probe looked at the caller's directory: the tree and counts are of this one.
        repo_probe_.environment = start(agent::probe_environment(*probe_shell_, cwd_, {}, {}));
        return;
    }
    cwd_moved_ = std::format("The working directory was {}, and is {} now: a relative path in the "
                             "conversation above was relative to the old one.",
                             was.string(),
                             cwd_.string());
}

std::expected<void, Error> Session::open_record() {
    const bool resuming = this->resuming();
    const auto branch = current_branch(); // before the lock: a git call
    const std::scoped_lock lock(db_mutex_);
    const auto locks_dir = paths_.locks();
    const auto look_back = [&](const store::Session& before) {
        if (app::stopped_unexpectedly(before, locks_dir)) {
            cut_off_ = std::format(
                "cut-off:{}:{}", before.id, before.updated_at.time_since_epoch().count());
        }
    };
    if (!resuming) {
        const auto previous =
            store::sessions::latest(*db_, store::scope_of(cwd_.string(), repo_root_.string()), 1);
        if (previous && !previous->empty()) { // an unreadable lol.db fails create() below
            look_back(previous->front());
        }
        auto created = store::sessions::create(*db_,
                                               store::NewSession{.parent_id = std::nullopt,
                                                                 .cwd = cwd_.string(),
                                                                 .repo_root = repo_root_.string(),
                                                                 .branch = branch,
                                                                 .title = {},
                                                                 .model = main_model_,
                                                                 .models_json = "[]"},
                                               std::chrono::system_clock::now(),
                                               locks_dir);
        if (!created) {
            return std::unexpected(setup_error(created.error().message, created.error().fix));
        }
        session_id_ = created->id;
        if (auto mine = std::move(created->lock)) {
            lock_.emplace(std::move(*mine));
        }
        return {};
    }
    // Resuming, before this lol holds its lock.
    if (const auto before = store::sessions::get(*db_, session_id_)) {
        look_back(*before);
    }
    auto held = store::SessionLock::acquire(locks_dir, session_id_);
    if (!held) {
        return std::unexpected(setup_error(held.error().message, held.error().fix));
    }
    lock_.emplace(std::move(*held));
    // Under the lock: retention may have deleted the session between the listing and the lock,
    // and the previous holder may have saved more turns before it let go.
    auto still = store::sessions::get(*db_, session_id_);
    if (!still) {
        lock_.reset();
        return std::unexpected(setup_error(still.error().message, "start one: lol"));
    }
    // Where it runs now (follow_session_cwd), so that the row tells the truth.
    if (still->cwd != cwd_.string() || still->branch != branch) {
        if (auto placed = store::sessions::set_place(*db_, session_id_, cwd_.string(), branch);
            !placed) {
            log::warn("session place: {}", placed.error().message);
        }
    }
    titled_ = !still->title.empty();
    boost::system::error_code no_picks; // "[]": a session that never picked
    if (const auto picks = boost::json::parse(still->models_json, no_picks); !no_picks) {
        resumed_picks_ = picks_from_json(picks);
    }
    auto work = work_state_from(still->run_json);
    unfinished_ = std::move(work.run);
    resumed_ = unfinished_.has_value();
    // The provider the run itself used (its command's `model:`, else the session's) answered
    // before: down now, it is waited for.
    if (const auto ref =
            resumed_ ? split_ref(unfinished_->model.empty() ? still->model : unfinished_->model)
                     : std::nullopt) {
        hub_->wait_from_start(ref->provider);
        resumed_goal_ = unfinished_->goal;
    }
    main_tools_.toolbox->state("main").todo = std::move(work.todo);
    auto stored = store::messages::list(*db_, session_id_);
    if (!stored) {
        return std::unexpected(setup_error(stored.error().message, stored.error().fix));
    }
    // The store made every row that was not UTF-8 (written by an older lol) valid again.
    if (const auto repaired = std::ranges::count_if(
            *stored, [](const store::StoredMessage& m) { return m.repaired; });
        repaired > 0) {
        warnings_.push_back(std::format("session {}: {} stored message{} not valid UTF-8; "
                                        "repaired (each bad byte is now U+FFFD)",
                                        session_id_,
                                        repaired,
                                        repaired == 1 ? " was" : "s were"));
    }
    std::vector<provider::Message> resumed;
    for (const auto& m : *stored) {
        boost::system::error_code ec;
        const auto json = boost::json::parse(m.content_json, ec);
        if (ec) {
            return std::unexpected(setup_error(
                std::format("session {} message {}: {}", session_id_, m.seq, ec.message())));
        }
        auto msg = provider::message_from_json(json);
        if (!msg) {
            return std::unexpected(setup_error(msg.error().message));
        }
        resumed.push_back(std::move(*msg));
    }
    history_ = std::move(resumed);
    saved_messages_ = history_.size();
    if (!history_.empty()) {
        saved_last_ = history_.back();
        saved_last_id_ = stored->back().id;
    }
    return launch_.run.model.empty() ? resume_model(still->model) : std::expected<void, Error>{};
}

std::expected<void, Error> Session::resume_model(const std::string& model) {
    // Else its provider left the config, or lists it no more: the default goes on.
    if (!models_->provider_of(model).empty() && !resumed_model_gone_) {
        main_model_ = model;
    }
    return models_->check_price(main_model_);
}

void Session::open_staff() {
    staff_board_ = std::make_unique<agent::StaffBoard>(
        agent::Staff::all(main_model_),
        models_->resolver(),
        [this](const agent::Staff& s, bool just) { return save_default(s.main, just); });
    // "X then Y orchestrates": main's fallbacks are its ref's chain, as `/model X then Y` sets.
    staff_board_->chain_main(
        [this](std::span<const std::string> refs) -> std::expected<void, std::string> {
            if (auto used = models_->use_chain(refs); !used) {
                return std::unexpected(used.error().message);
            }
            return {};
        });
    // Picks saved by a run with auto staff on are not taken up while it is off.
    if (auto_staff_on_ && resumed_picks_ && resumed_picks_->main &&
        resumed_picks_->main->ref == main_model_ && picks_in_profile(*resumed_picks_, providers_)) {
        staff_board_->offer(std::move(*resumed_picks_));
    }
    {
        const std::scoped_lock lock(db_mutex_);
        const auto off = store::kv::get(*db_, kAllOnMainKey);
        if (off && *off == "1") {
            staff_board_->keep_all_on_main();
        }
    }
    auto_staff_ = std::make_unique<AutoStaff>(AutoStaffDeps{.hub = *hub_,
                                                            .transport = *transport_,
                                                            .cache = *kv_cache_,
                                                            .clock = clock_,
                                                            .refresher = *refresher_});
    staffed_ = std::make_unique<StaffedModel>(
        StaffedModel::Deps{
            .model = *hub_,
            .staff = *staff_board_,
            .price = [this](std::string_view ref) -> std::optional<provider::Pricing> {
                const auto split = split_ref(ref);
                const auto price =
                    split ? catalog_->run_price(split->provider, split->model) : std::nullopt;
                return price ? std::optional{price->cap} : std::nullopt;
            },
            .notice = [this](const std::string& text) { fanout_.on_notice(text); }},
        StaffLimits::under(launch_.run.max_cost_usd));
}

std::expected<void, std::string> Session::save_default(const std::string& model, bool just) {
    const std::scoped_lock lock(db_mutex_);
    for (const auto& [key, value] : {std::pair{kDefaultModelKey, model},
                                     std::pair{kAllOnMainKey, std::string{just ? "1" : ""}}}) {
        if (auto ok = store::kv::set(*db_, key, value); !ok) {
            return std::unexpected(ok.error().message);
        }
    }
    return {};
}

std::expected<void, Error> Session::open_agent(agent::Observer* ui) {
    fanout_.scrub_with(*scrubber_);
    facts_ = std::make_shared<RunFacts>(repo_root_.empty() ? cwd_ : repo_root_);
    fanout_.add(*facts_); // first: who hears after it may ask it
    if (ui != nullptr) {
        fanout_.add(*ui);
    }
    roots_ = agent::imports::find_roots(cwd_, home_dir());
    // Stamp, then read: an edit while discovery reads is seen at the next look.
    roles_watch_ = tools::FileWatch(agent::imports::role_paths(roots_));
    live_ = std::make_unique<agent::LiveProject>(roots_, library_);
    const auto project = live_->now();
    const auto reader_md = library_.get("prompts/web.md");
    if (!reader_md) {
        return std::unexpected(setup_error("prompts/web.md is not embedded"));
    }
    open_staff();
    skills_ = std::make_unique<SkillIndex>(project->skills, library_);
    page_reader_ = std::make_unique<PageReader>(
        *staffed_, [this] { return staff_board_->model_for("explore"); }, std::string{*reader_md});
    tool_services_->skills = skills_.get();
    tool_services_->summarizer = page_reader_.get();
    for (const auto& file : project->instructions.always()) {
        std::ranges::move(gate_commands(file.body),
                          std::back_inserter(tool_services_->bash.gate_commands));
    }
    {
        const std::scoped_lock lock(db_mutex_);
        auto secret = store::sessions::secret(*db_, session_id_);
        if (!secret) {
            return std::unexpected(setup_error(secret.error().message, secret.error().fix));
        }
        session_secret_ = std::move(*secret);
    }
    if (!cwd_moved_.empty()) {
        main_tools_.toolbox->reminders("main")->push(scrubber_->scrub(cwd_moved_));
    }
    open_scratchpad();
    for (auto* tier : {&main_tools_, &read_only_tools_}) {
        tier->toolbox->set_session(std::to_string(session_id_), scratchpad());
        if (const auto unmet = tools::unmet_needs(tier->registry, *tool_services_);
            !unmet.empty()) {
            return std::unexpected(setup_error("tools: " + unmet.front()));
        }
    }
    {
        const std::scoped_lock lock(db_mutex_);
        const auto saved = store::kv::get(*db_, kAutocompactKey);
        if (!saved) {
            log::warn("autocompact setting: {}", saved.error().message);
        } else if (const auto& text = *saved; text) {
            if (const auto policy = agent::CompactPolicy::parse(*text)) {
                autocompact_ = *policy;
            }
        }
    }
    post_ = std::make_unique<agent::PostOffice>(fanout_);
    inbox_ = post_->join("main");
    ownership_ = std::make_unique<agent::Ownership>(repo_root_.empty() ? cwd_ : repo_root_);
    // The one place a worker's files_owned holds: every edit goes through these toolboxes.
    for (auto* tier : {&main_tools_, &read_only_tools_}) {
        if (tier->toolbox) {
            tier->toolbox->set_ownership(*ownership_);
        }
    }
    if (!repo_root_.empty()) { // `task {worktree}` needs git
        worktrees_ = std::make_unique<GitWorktrees>(
            repo_root_,
            // Owned by the session: an exit stops a git that hangs, and the guard reaps it.
            [owner = command_owner()](std::span<const std::string> argv, const fs::path& cwd) {
                return run_command(argv, cwd, kCommandTimeout, owner);
            },
            blocking_.get_executor(),
            heavy_.get(), // a worktree's setup waits for a heavy slot like any build
            tools::ChildEnv{.strip = tool_services_->secret_env}); // no provider key in it
    }
    auto crew = crew_for(staff(), staff_board_->brief());
    if (!crew) {
        return std::unexpected(std::move(crew.error()));
    }
    compactors_.push_back(std::move(crew->compactor));
    judge_ = std::move(crew->judge);
    system_ = std::move(crew->system);
    env_ = std::move(crew->env);
    const auto subagent_md = library_.get("prompts/subagent.md");
    if (!subagent_md) {
        return std::unexpected(setup_error("prompts/subagent.md is not embedded"));
    }
    const auto plan_md = library_.get("prompts/plan.md");
    if (!plan_md) {
        return std::unexpected(setup_error("prompts/plan.md is not embedded"));
    }
    const auto advisor_md = library_.get("prompts/advisor.md");
    if (!advisor_md) {
        return std::unexpected(setup_error("prompts/advisor.md is not embedded"));
    }
    hive_ = agent::Hive::create(
        io_.get_executor(),
        agent::HiveDeps{.model = *staffed_,
                        .tools = *main_tools_.toolbox,
                        .observer = fanout_,
                        .shell = *shell_,
                        .post = *post_,
                        .ownership = *ownership_,
                        .staff = *staff_board_,
                        .resolver = models_->resolver(),
                        .roles = project->roles,
                        .cwd = cwd_,
                        .scratch_dir = scratch_dir_,
                        .commands = &commands_,
                        .compactor = compactors_.back().get(),
                        .read_only_tools = read_only_tools_.toolbox.get(),
                        .worktrees = worktrees_.get(),
                        .ledger = &facts_->ledger(),
                        .blocking = blocking_.get_executor(),
                        .scratchpad = scratchpad()},
        agent::HiveSetup{
            .width = launch_.run.width ? static_cast<std::size_t>(*launch_.run.width)
                                       : agent::kDefaultWidth,
            .brief_template = std::string{*subagent_md},
            .plan_brief = std::string{*plan_md},
            .advisor_brief = std::string{*advisor_md},
            .max_tokens = 32000,
            .window = 128'000,
            .compact = autocompact_,
            .instructions = project->instructions,
            .session = session_secret_,
            .id = std::to_string(session_id_),
            .skills = project->skills.skills,
            // A role file changed since the last spawn: the next one reads it.
            .fresh_roles = [this]() -> std::optional<agent::imports::RoleCatalog> {
                const std::scoped_lock lock(roles_mutex_);
                if (roles_watch_.changed().empty()) {
                    return std::nullopt;
                }
                return agent::imports::discover_roles(roots_);
            },
            .scrub = [this](std::string_view text) { return scrubber_->scrub(text); }});
    // A merge of the run's PRs: the worktrees stacked on it move onto its base. The hand-over and
    // status.yml read the ledger on main's strand.
    facts_->ledger().set_on_merged(
        [hive = std::weak_ptr<agent::Hive>(hive_)](const agent::PrEntry& entry) {
            if (const auto live = hive.lock()) {
                live->merged(entry);
            }
        });
    listen_for_news();
    return {};
}

std::expected<Session::Crew, Error> Session::crew_for(const agent::Staff& staff,
                                                      std::string brief) {
    auto env = repo_probe_.environment.valid()
                   ? repo_probe_.environment.get()
                   : block_on(agent::probe_environment(*shell_, cwd_, {}, {}));
    env.model = staff.main;
    env.staff = std::move(brief);
    env.scratchpad = scratchpad().string();
    auto system = system_for(*project(), env);
    if (!system) {
        return std::unexpected(std::move(system.error()));
    }

    auto prompt_of = [&](std::string_view path) -> std::expected<std::string, Error> {
        auto text = library_.get(path);
        if (!text) {
            return std::unexpected(setup_error(std::format("{} is not embedded", path)));
        }
        return std::string{*text};
    };
    auto judge_md = prompt_of("prompts/judge.md");
    auto compact_md = prompt_of("prompts/compact.md");
    for (const auto* p : {&judge_md, &compact_md}) {
        if (!*p) {
            return std::unexpected(p->error());
        }
    }
    auto judge = std::make_unique<agent::Judge>(
        *staffed_,
        [this] { return staff_board_->judge_now(); },
        std::move(*judge_md),
        [this](std::string_view text) { return scrubber_->scrub(text); });
    judge->set_session(session_secret_); // its calls go out as `judge` of this session (RT1)
    auto compactor = std::make_unique<agent::Compactor>(
        *staffed_, [this] { return staff_board_->compact_now(); }, std::move(*compact_md));
    return Crew{.system = std::move(*system),
                .env = std::move(env),
                .judge = std::move(judge),
                .compactor = std::move(compactor)};
}

void Session::open_scratchpad() {
    auto pad = config::Scratchpad::open(
        paths_.scratchpads, scratch_dir_, config::scratchpad_name(session_id_, paths_.lol_dir()));
    if (!pad) {
        log::warn("scratchpad: {}", pad.error().message);
        return;
    }
    if (!pad->refused().empty()) {
        log::warn("scratchpad: {}; using {}", pad->refused(), pad->path().string());
    }
    // A SIGTERM to the REPL or a kill -9 ends lol before its destructor: the guard deletes it then.
    if (guard_) {
        if (auto told = guard_->remove_at_exit(pad->path()); !told) {
            log::warn("guard: {}", told.error());
        }
    }
    scratchpad_.emplace(std::move(*pad));
}

std::filesystem::path Session::scratchpad() const {
    return scratchpad_ ? scratchpad_->path() : std::filesystem::path{};
}

std::expected<std::string, Error> Session::system_for(const agent::ProjectContext& project,
                                                      const agent::Environment& env) const {
    const auto scratch_rel =
        scratch_dir_.lexically_relative(repo_root_.empty() ? cwd_ : repo_root_);
    auto system = agent::system_prompt(library_, env, project, scratch_rel.string());
    if (!system) {
        return std::unexpected(
            setup_error(std::format("system prompt: {}", system.error().message)));
    }
    // It names the directory, its files and the branch, and goes to every provider in use: a key
    // of one, in such a name, is not for the others.
    return scrubber_->scrub(*system);
}

std::shared_ptr<const agent::ProjectContext> Session::project() {
    return live_->now();
}

void Session::reload_at_run_start() {
    // Stamp, then read: the instruction files are stamped before discovery may read them again,
    // so an edit during that read is a reminder at main's first step.
    {
        const auto before = project();
        const std::scoped_lock lock(step_mutex_);
        edits_ = agent::imports::InstructionEdits(roots_, before->instructions);
    }
    // The config first: a key it adds is masked in everything rendered from here on, the system
    // prompt and the instruction reminders too.
    const bool new_keys = reload_config();
    reload_project(new_keys);
    if (tool_settings_due_ && hive_->running() == 0) {
        apply_tool_settings();
    }
    const auto now = project();
    const std::scoped_lock lock(step_mutex_);
    // What the new discovery imports, exactly: a file it adds has no baseline (reminded), one it
    // dropped is no instruction any more (never reminded).
    edits_.use(now->instructions);
}

void Session::reload_project(bool new_keys) {
    auto next = live_->reload();
    if (next) {
        skills_->use(next->skills);
        hive_->use(next->instructions); // the subagents spawned from here on
        hive_->use(next->skills.skills);
        tool_settings_due_ = true; // the gate commands in them
    } else if (new_keys) {
        next = project(); // the same files, a key in them now known
    } else {
        return; // nothing to read: the system prompt stays byte for byte, its cache warm
    }
    auto system = system_for(*next, env_);
    if (!system) {
        log::warn("{}: the system prompt in use stays", system.error().message);
        return;
    }
    // Only bytes that differ cost a cold prefix: a touched file that says the same costs nothing.
    if (*system != system_) {
        system_ = std::move(*system);
        log::info("project files changed: the system prompt is built again");
    }
}

bool Session::reload_config() {
    if (config_watch_.changed().empty()) {
        return false;
    }
    // Said once per edit: the watch reports the next one only.
    const auto kept = [this](const std::string& why) {
        log::warn("config: {}", why);
        fanout_.on_notice(std::format("{}: lol goes on with the config it read before", why));
    };
    config::Config loaded;
    std::error_code ec;
    const bool there = fs::exists(config_path_, ec);
    if (ec) { // a parent lost its search permission: not the same as no file
        kept(std::format("{}: {}", config_path_.string(), ec.message()));
        return false;
    }
    if (there) {
        auto read = config::load(config_path_);
        if (!read) {
            kept(read.error().message);
            return false;
        }
        loaded = std::move(*read);
    }
    auto providers = config::all_providers(loaded, config::process_env());
    if (providers.empty()) {
        kept(std::format("{} leaves no provider", config_path_.string()));
        return false;
    }
    std::string search_key;
    if (loaded.search && loaded.search->url.empty() && !loaded.search->brave.empty()) {
        auto key = keys_->resolve(loaded.search->brave);
        if (!key) {
            kept(std::format("[search] brave key: {}", key.error().message));
            return false;
        }
        search_key = std::move(*key);
    }
    for (const auto& p : providers) {
        if (auto key = keys_->resolve(p.key); !key) {
            log::warn("provider {}: {}", p.name, key.error().message);
        }
    }
    // The resolver keeps every key it ever resolved: an old one stays scrubbed with the new.
    learn_keys();
    hub_->reconfigure(providers, loaded.fallbacks);
    providers_ = std::move(providers);
    config_ = std::move(loaded);
    search_key_ = std::move(search_key);
    tool_settings_due_ = true;
    log::info("config read again: {} providers", providers_.size());
    const auto main = split_ref(model());
    if (main && !std::ranges::contains(providers_, main->provider, &config::Provider::name)) {
        fanout_.on_notice(
            std::format("{} is no longer configured: /model picks another", main->provider));
    }
    return true;
}

void Session::apply_tool_settings() {
    tool_settings_due_ = false;
    const auto now = project();
    std::vector<std::string> gates;
    for (const auto& file : now->instructions.always()) {
        std::ranges::move(gate_commands(file.body), std::back_inserter(gates));
    }
    tool_services_->bash.gate_commands = std::move(gates);
    // A name once kept from children stays kept: a key the session used is never handed on.
    auto& secret = tool_services_->secret_env;
    for (auto& name : secret_env_names(providers_, config_.search)) {
        if (!std::ranges::contains(secret, name)) {
            secret.push_back(std::move(name));
        }
    }
    auto backend = make_search();
    if (!backend) {
        log::warn("[search]: {}", backend.error());
        fanout_.on_notice(std::format("[search]: {}: web search stays as it was", backend.error()));
        return;
    }
    search_ = std::move(*backend);
    tool_services_->search = search_.get();
}

void Session::at_main_step() {
    const std::scoped_lock lock(step_mutex_);
    // A server added, changed or removed (contracts § 9: each turn boundary).
    if (mcp_->reload_if_changed(*mcp_watch_, tools::mcp::process_env())) {
        log::info("mcp: configuration reloaded");
    }
    const auto reminders = main_tools_.toolbox->reminders("main");
    for (const auto& text : edits_.reminders()) {
        reminders->push(scrubber_->scrub(text));
    }
}

void Session::install(Crew crew, agent::Staff staff) {
    compactors_.push_back(std::move(crew.compactor));
    judge_ = std::move(crew.judge);
    system_ = std::move(crew.system);
    env_ = std::move(crew.env);
    hive_->use(*compactors_.back());
    {
        const std::scoped_lock lock(agent_mutex_);
        main_model_ = staff.main;
    }
    const auto picks = boost::json::serialize(to_json(staff_board_->picks()));
    const std::scoped_lock lock(db_mutex_);
    if (auto ok = store::sessions::set_model(*db_, session_id_, staff.main, picks); !ok) {
        log::warn("session model: {}", ok.error().message);
    }
    staff_board_->run_on(std::move(staff));
}

std::expected<void, Error> Session::adopt_staff() {
    bool picked = false;
    if (auto_staff_on_ && staff_board_->wants_picks()) {
        staff_board_->offer(block_on(auto_staff_->pick(staff_board_->base().main)));
        picked = staff_board_->picks().any();
    }
    auto wanted = staff_board_->base();
    if (!picked && wanted == staff()) {
        return {};
    }
    if (auto ok = models_->check_price(wanted.main); !ok) {
        return ok;
    }
    auto crew = crew_for(wanted, staff_board_->brief());
    if (!crew) {
        return std::unexpected(scrubbed(std::move(crew.error())));
    }
    install(std::move(*crew), std::move(wanted));
    return {};
}

std::expected<void, Error> Session::switch_model(const std::string& ref) {
    if (auto ok = models_->check_price(ref); !ok) {
        return ok;
    }
    auto staff = agent::Staff::all(ref);
    auto crew = crew_for(staff, staff.line());
    if (!crew) {
        return std::unexpected(scrubbed(std::move(crew.error())));
    }
    // Saves the default and moves every role, or changes nothing.
    if (auto ok = save_default(ref, false); !ok) {
        return std::unexpected(Error{.exit = Exit::stopped, .message = ok.error(), .fix = {}});
    }
    staff_board_->main_is(ref);
    install(std::move(*crew), std::move(staff));
    if (auto open = unfinished()) { // the user's pick also goes for a run that had its own
        open->model.clear();
        set_unfinished(std::move(open));
        save_work();
    }
    return {};
}

void Session::stop_agents() {
    block_on([](agent::Hive& hive) -> asio::awaitable<void> { co_await hive.shutdown(); }(*hive_));
}

void Session::refresh_list(const std::string& provider) {
    refresher_->want(provider, [this, provider] { return hub_->refresh(provider); });
}

std::string Session::model() const {
    const std::scoped_lock lock(agent_mutex_);
    return main_model_;
}

void Session::start_background() {
    background_ =
        std::make_unique<BackgroundTasks>([this](std::string_view task, std::string_view err) {
            log::warn("{}: {}", task, err);
            if (!launch_.run.headless) { // a script has no use for it
                fanout_.on_notice(std::format("{} failed: {}", task, err));
            }
        });
    // Now and every 24 h while lol lives, at idle priority; exit stops it, a VACUUM included.
    background_->start_periodic(
        "maintenance",
        std::chrono::duration_cast<std::chrono::milliseconds>(store::Maintenance::kEvery),
        maintenance_task(paths_));
}

void Session::finish_background() {
    if (background_) {
        background_->join();
    }
}

void Session::cancel() {
    std::function<void()> stop_compacting;
    {
        const std::scoped_lock lock(agent_mutex_);
        if (agent_ != nullptr) {
            agent_->cancel();
        } else {
            cancelled_early_ = true;
        }
        stop_compacting = stop_compacting_;
    }
    if (stop_compacting) {
        stop_compacting();
    }
    if (hive_) {
        hive_->cancel_all(); // background agents outlive the run that started them
    }
}

bool Session::agents_at_work() const {
    return hive_->running() > 0;
}

void Session::halt_agents(std::chrono::milliseconds limit) {
    hive_->cancel_all();
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (agents_at_work() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
}

void Session::clear_cancel() {
    const std::scoped_lock lock(agent_mutex_);
    cancelled_early_ = false;
}

std::size_t Session::queued() const {
    return inbox_->count("user");
}

std::vector<std::string> Session::agents() const {
    auto names = post_->names();
    std::erase(names, "main");
    return names;
}

std::expected<std::string, std::string> Session::mail(std::string_view to, std::string_view text) {
    if (!text.empty() && (to == "main" || to == "all")) {
        const std::scoped_lock lock(agent_mutex_);
        asked_to_remove_.typed(text); // main reads it like a queued line
    }
    return post_->send("user", to, text);
}

bool Session::add_context(std::string text) {
    append_user(history_, std::move(text));
    return save_history();
}

void Session::pause() {
    if (auto open = unfinished(); open && !open->paused) {
        open->paused = true;
        set_unfinished(std::move(open));
        save_work("paused");
    }
}

bool Session::open_elsewhere(std::int64_t id) const {
    return store::SessionLock::held(paths_.locks(), id);
}

std::expected<std::string, std::string> Session::set_autocompact(std::string_view arg) {
    const auto policy = agent::CompactPolicy::parse(arg);
    if (!policy) {
        return std::unexpected(policy.error());
    }
    {
        const std::scoped_lock lock(db_mutex_);
        if (auto ok = store::kv::set(*db_, kAutocompactKey, policy->str()); !ok) {
            return std::unexpected(ok.error().message);
        }
    }
    hive_->use(*policy);
    const std::scoped_lock lock(agent_mutex_);
    autocompact_ = *policy;
    return policy->str();
}

std::optional<std::int64_t> Session::compact_at() const {
    const auto limits = hub_->known_limits(model());
    agent::AgentSpec spec;
    const std::scoped_lock lock(agent_mutex_);
    return agent::compact_threshold(autocompact_,
                                    limits.window > 0 ? limits.window : spec.window,
                                    agent::reply_room(limits, spec.max_tokens));
}

std::vector<std::string> Session::command_names() {
    const auto now = project();
    auto names = skills_->names();
    for (const auto& command : now->commands.commands) {
        names.push_back(command.name);
    }
    std::ranges::sort(names);
    const auto twice = std::ranges::unique(names);
    names.erase(twice.begin(), twice.end());
    return names;
}

bool Session::has_instructions() const {
    const auto root = (repo_root_.empty() ? cwd_ : repo_root_).string() + "/";
    const auto now = live_->now();
    return std::ranges::any_of(now->instructions.always(),
                               [&](const auto& file) { return file.path.starts_with(root); });
}

bool Session::once(std::string_view key) {
    const std::scoped_lock lock(db_mutex_);
    const auto first = store::kv::replace_if(*db_, std::format("once:{}", key), std::nullopt, "1");
    if (!first) {
        log::warn("once {}: {}", key, first.error().message);
    }
    return first.value_or(false);
}

bool Session::stopped_unexpectedly() {
    return !cut_off_.empty() && once(cut_off_);
}

std::expected<std::vector<store::UsageTotal>, std::string>
Session::usage_since(store::TimePoint since) {
    const std::scoped_lock lock(db_mutex_);
    return store::usage::totals(*db_, since).transform_error([](store::Error e) {
        return std::move(e.message);
    });
}

std::string Session::fuel() const {
    const auto reading = gauge_.reading(models_->provider_of(model()));
    return reading ? reading->label : std::string{};
}

std::optional<Unfinished> Session::unfinished() const {
    const std::scoped_lock lock(agent_mutex_);
    return unfinished_;
}

// status.yml of the run's plan, its mechanical fields brought up to what the tools reported (12 §
// 5). Called on main's strand, which owns its todo list: the facts are taken here, the file is
// read and written on the blocking pool. Nothing without a plan of the run's own.
void Session::keep_plan_status() {
    const auto dir = facts_->plan().dir;
    if (dir.empty()) {
        return;
    }
    PlanStatusFacts facts{
        .todo = todo(),
        .prs = facts_->ledger().entries(),
        .evidence = evidence_of(commands_.proofs(), *scrubber_), // no key, no token
        .today = std::format(
            "{:%F}", std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now()))};
    asio::post(plan_status_,
               [path = (repo_root_.empty() ? cwd_ : repo_root_) / dir / "status.yml",
                facts = std::move(facts),
                locks = &locks_] { // outlives the pool: the destructor joins it first
                   std::error_code ec;
                   if (!fs::is_regular_file(path, ec)) {
                       return; // the plan keeps none
                   }
                   if (const auto written = update_plan_status(path, facts, locks); !written) {
                       log::warn("plan status {}: {}", path.string(), written.error());
                   }
               });
}

void Session::set_unfinished(std::optional<Unfinished> run) {
    const std::scoped_lock lock(agent_mutex_);
    if (resumed_goal_ && (!run || run->goal != *resumed_goal_)) {
        hub_->stop_waiting_from_start(); // a new goal may name a host that never answered
        resumed_goal_.reset();
    }
    unfinished_ = std::move(run);
}

void Session::on_wake(std::function<void()> waker) {
    {
        const std::scoped_lock lock(agent_mutex_);
        waker_ = std::move(waker);
    }
    news(); // what came before anyone listened
}

void Session::listen_for_news() {
    inbox_->on_post([this] { news(); });
    main_tools_.toolbox->reminders("main")->on_push([this] { news(); });
    news(); // what came while the last run wound down
}

void Session::news() {
    // Lines the user queued are the REPL's to run; they are no news.
    const bool any =
        !main_tools_.toolbox->reminders("main")->empty() || inbox_->count() > inbox_->count("user");
    std::function<void()> waker;
    {
        const std::scoped_lock lock(agent_mutex_);
        if (any && agent_ == nullptr && !closing_ && !over_budget_ &&
            !(unfinished_ && unfinished_->paused)) {
            waker = waker_;
        }
    }
    if (waker) {
        waker();
    }
}

void Session::queue(std::string text, std::string_view typed) {
    const std::scoped_lock queue(queue_mutex_);
    {
        const std::scoped_lock lock(agent_mutex_);
        asked_to_remove_.typed(typed);
    }
    inbox_->post(agent::Mail{.from = "user", .text = std::move(text)});
}

void Session::stop_all(std::chrono::milliseconds grace) {
    stop_commands_.request_stop(); // a git or gh that hangs must not hold the run being ended
    // Every group at once first: stopping them one by one, each with its own grace, is what
    // made an exit slow.
    std::vector<pid_t> groups;
    {
        const std::scoped_lock lock(db_mutex_);
        for (const auto& [token, pgid] : spawned_) {
            groups.push_back(pgid);
        }
    }
    for (const auto pgid : groups) {
        (void)::kill(-pgid, SIGTERM); // ESRCH: already gone, which is the goal
    }
    {
        const std::scoped_lock lock(agent_mutex_);
        closing_ = true; // a run that is just starting sees it instead of the cancel
    }
    cancel();
    const auto deadline = std::chrono::steady_clock::now() + grace;
    for (const auto pgid : groups) {
        while (::kill(-pgid, 0) == 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds{20});
        }
    }
    for (const auto pgid : groups) {
        (void)::kill(-pgid, SIGKILL); // zombies ignore it; the tools reap them
    }
    // The tools reap what died; once they have, the table's own (one by one) kill_all at
    // destruction has nothing left to wait for.
    const auto reaped_by = std::chrono::steady_clock::now() + grace;
    while (tasks_.running() > 0 && std::chrono::steady_clock::now() < reaped_by) {
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
    }
    log::info(
        "exit: {} process groups stopped, {} tasks still running", groups.size(), tasks_.running());
}

std::optional<std::string> Session::recall() {
    const std::scoped_lock queue(queue_mutex_);
    auto mails = inbox_->drain();
    std::optional<std::string> taken;
    for (auto it = mails.rbegin(); it != mails.rend(); ++it) {
        if (it->from == "user") {
            taken = std::move(it->text);
            mails.erase(std::next(it).base());
            break;
        }
    }
    for (auto& m : mails) {
        inbox_->post(std::move(m)); // the rest stays queued, in order
    }
    if (taken) {
        const std::scoped_lock lock(agent_mutex_);
        asked_to_remove_.recalled();
    }
    return taken;
}

agent::Pins Session::pins_between_runs() {
    agent::Pins pins;
    if (auto open = unfinished()) {
        pins.goal = std::move(open->goal);
        pins.done_when = std::move(open->done_when);
        pins.gaps = std::move(open->gaps);
        pins.decisions = decision_lines(open->decided);
    }
    pins.todo = todo();
    return pins;
}

asio::awaitable<std::expected<void, std::string>>
Session::compact_history(Session& s, std::vector<provider::Message>& history) {
    try {
        auto summarised = co_await s.compactors_.back()->summarise(
            history,
            s.system_,
            s.pins_between_runs(),
            agent::verbatim_budget(s.hub_->known_limits(s.model()).window));
        co_return std::move(summarised).transform_error([](agent::Failure why) {
            return std::move(why.message);
        });
    } catch (const std::exception& e) { // a throw would leave the wait beside it running
        co_return std::unexpected(std::string{e.what()});
    }
}

std::expected<void, std::string> Session::compact_now() {
    using Timer = asio::steady_timer;
    const auto strand = asio::make_strand(io_);
    const auto stop = std::make_shared<Timer>(strand, Timer::time_point::max());
    {
        const std::scoped_lock lock(agent_mutex_);
        if (over_budget_) {
            return std::unexpected(std::string{"--max-cost is spent, and a summary costs money"});
        }
        if (closing_ || cancelled_early_) {
            return std::unexpected(std::string{"stopped"});
        }
        stop_compacting_ = [strand, stop] {
            // Expired for good, so a wait that begins only now ends too.
            asio::post(strand, [stop] { stop->expires_at(Timer::time_point::min()); });
        };
    }
    auto history = history_; // an Esc as the summary comes in leaves the session's as it was
    auto waits =
        [](Session& s,
           std::vector<provider::Message>& messages,
           std::shared_ptr<Timer> ends) -> asio::awaitable<std::expected<void, std::string>> {
        using namespace asio::experimental::awaitable_operators;
        auto first = co_await (compact_history(s, messages) ||
                               ends->async_wait(asio::as_tuple(asio::use_awaitable)));
        if (first.index() == 1) {
            co_return std::unexpected(std::string{"stopped"});
        }
        co_return std::get<0>(std::move(first));
    };
    auto done = asio::co_spawn(strand, waits(*this, history, stop), asio::use_future).get();
    {
        const std::scoped_lock lock(agent_mutex_);
        stop_compacting_ = {};
        if (done && cancelled_early_) { // an Esc as the summary came in
            done = std::unexpected(std::string{"stopped"});
        }
    }
    if (!done) {
        return done;
    }
    std::swap(history_, history);
    const bool rewrite = compacted_.exchange(true);
    if (!save_history()) {
        history_ = std::move(history);
        compacted_ = rewrite;
        return std::unexpected(std::string{"the summary could not be saved, so the conversation "
                                           "stays as it was (see ~/.lol/logs/)"});
    }
    return done;
}

void Session::share_user_work(guards::UserWork work) {
    auto shared = std::make_shared<const guards::UserWork>(std::move(work));
    const std::scoped_lock lock(agent_mutex_);
    user_work_ = std::move(shared);
}

std::shared_ptr<const guards::UserWork> Session::user_work() const {
    const std::scoped_lock lock(agent_mutex_);
    return asked_to_remove_.applied_to(user_work_);
}

namespace {

// Is `commit` HEAD or one before it?
asio::awaitable<bool> builds_on(agent::Shell& shell, fs::path cwd, std::string commit) {
    const auto r = co_await shell.run(std::format("git merge-base --is-ancestor {} HEAD", commit),
                                      std::move(cwd));
    co_return r && r->exit_code == 0;
}

} // namespace

std::shared_ptr<Session::PendingGate> Session::look_at_gate(ProcessShell& shell) {
    auto gate = std::make_shared<PendingGate>(io_.get_executor());
    asio::co_spawn(
        asio::make_strand(io_),
        [](ProcessShell& git, fs::path cwd) -> asio::awaitable<GateBefore> {
            auto commit = co_await agent::EvidenceCollector::start_commit(git, cwd);
            auto loosened = co_await loosened_since(git, std::move(cwd), commit);
            co_return GateBefore{.commit = std::move(commit), .loosened = std::move(loosened)};
        }(shell, cwd_),
        [gate](const std::exception_ptr& error, GateBefore value) {
            if (error) { // it stays "git did not answer"
                try {
                    std::rethrow_exception(error);
                } catch (const std::exception& e) {
                    log::warn("gate baseline: {}", e.what());
                }
            } else {
                gate->value = std::move(value);
            }
            gate->ready.try_send(boost::system::error_code{});
        });
    return gate;
}

bool Session::others_may_write() const {
    return agents_at_work() || !mcp_->servers().empty() ||
           std::ranges::any_of(tasks_.list(), [](const auto& task) { return task.running; });
}

asio::awaitable<agent::EvidenceCollector::Start>
Session::record_start(Unfinished& run, std::shared_ptr<PendingGate> gate, GateBefore& before) {
    ProcessShell& git = run_shell();
    co_await gate->ready.async_receive(asio::use_awaitable);
    gate->ready.try_send(boost::system::error_code{}); // for whoever asks after an Esc
    auto found = gate->value;

    // From here on a change counts as made after the record, so no reading of git may hide one.
    const auto as_of = agent::wall_clock_ns();
    auto user_work = co_await agent::record_user_work(git, cwd_);
    auto commit = co_await agent::EvidenceCollector::start_commit(git, cwd_);
    if (commit != found.commit) { // committed while the model thought: not this run's doing
        found.loosened = co_await loosened_since(git, cwd_, commit);
        found.commit = commit;
    }
    // What it committed before it stopped is its work, too. Commits since then are not, and a
    // rebase may have dropped the old start: then it counts from here. A run that was closed or
    // killed could not say where it stopped: its start holds while HEAD still builds on it.
    const bool still_there =
        run.stop_commit.empty()
            ? !run.start_commit.empty() && co_await builds_on(git, cwd_, run.start_commit)
            : run.stop_commit == commit;

    // A run that goes on keeps its own record, or its changes so far would pass for the user's; so
    // does news about one. What the user changed while it stood still is added.
    if (run.user_work) {
        agent::add_later(*run.user_work, user_work);
    } else {
        run.user_work = std::move(user_work);
    }
    run.user_work->as_of = as_of;
    if (!still_there && !commit.empty()) {
        run.start_commit = std::move(commit);
    }
    run.stop_commit.clear();
    before = std::move(found);
    share_user_work(*run.user_work);
    co_return agent::EvidenceCollector::Start{.commit = run.start_commit,
                                              .user_work = *run.user_work};
}

std::optional<Outcome> Session::refuse_run() {
    // The cap is per session: once it tripped, a later line starts nothing (the ledger's cancel
    // fires once, so a new run would otherwise spend again before noticing).
    if (over_budget_) {
        return Outcome{.exit = Exit::budget,
                       .report = "stopped: --max-cost reached earlier in this session"};
    }
    if (auto ok = adopt_staff(); !ok) {
        const auto& e = ok.error();
        return Outcome{.exit = Exit::stopped,
                       .report = e.message + (e.fix.empty() ? "" : " (fix: " + e.fix + ")")};
    }
    return std::nullopt;
}

Outcome Session::run_line(const std::string& line) {
    const auto now = project(); // a command file added since the last line is one
    return run_input(line, agent::parse_input(line, now->commands, skills_.get()), now->commands);
}

Outcome Session::run_text(const std::string& text) {
    const auto now = project();
    return run_input(
        text, {.kind = agent::Invocation::Kind::goal, .name = {}, .args = text}, now->commands);
}

Outcome Session::run_input(const std::string& line,
                           const agent::Invocation& invocation,
                           const agent::imports::CommandCatalog& commands) {
    title_session(line);
    if (auto refused = refuse_run()) {
        return std::move(*refused);
    }
    const auto root = repo_root_.empty() ? cwd_ : repo_root_;
    // `/goal x` is a new goal; the same words without it are part of the one that is open.
    if (auto open = unfinished();
        open && invocation.kind == agent::Invocation::Kind::goal && invocation.name.empty()) {
        const auto said = agent::attach_files(line, root);
        if (!said) {
            return Outcome{.exit = Exit::stopped, .report = said.error()};
        }
        auto prompt = resumed_ ? after_resume(*open, *said) : after_stop(*open, *said);
        // The judge reads the goal, not the conversation: what the user adds belongs to it.
        open->goal += std::format("\nThe user added: {}", line);
        return run({.prompt = std::move(prompt), .run = std::move(*open)});
    }
    auto prepared = block_on(agent::prepare(invocation,
                                            library_,
                                            commands,
                                            *shell_,
                                            root,
                                            scratch_dir_.lexically_relative(root).string(),
                                            scratchpad().string(),
                                            skills_.get()));
    if (!prepared) {
        return Outcome{.exit = Exit::stopped, .report = prepared.error()};
    }
    main_tools_.toolbox->state("main")
        .todo.clear(); // the last goal's: compactions would carry it on
    return run({.prompt = std::move(prepared->prompt),
                .run = {.goal = std::move(prepared->goal),
                        .done_when = {},
                        .gaps = {},
                        .model = std::move(prepared->model),
                        // /planx ends with its plan, /feature is given one.
                        .plan = {.handed_over =
                                     invocation.name == "planx" || invocation.name == "feature"},
                        .judged = prepared->judged}});
}

Outcome Session::continue_run() {
    auto open = unfinished();
    if (!open) {
        return Outcome{};
    }
    if (auto refused = refuse_run()) {
        return std::move(*refused);
    }
    return run({.prompt = after_resume(*open, {}), .run = std::move(*open)});
}

Outcome Session::run_wake() {
    if (const auto open = unfinished(); open && open->paused) {
        return Outcome{}; // nothing goes to a model until the user types
    }
    if (auto refused = refuse_run()) {
        return std::move(*refused);
    }
    std::string told;
    for (const auto& text : main_tools_.toolbox->reminders("main")->drain()) {
        told += std::format("<lol-reminder>{}</lol-reminder>\n", text);
    }
    for (auto& mail : inbox_->drain()) {
        if (mail.from == "user") {
            inbox_->post(std::move(mail)); // stays queued: the loop delivers it in this run
        } else {
            told += agent::render_mail(mail) + "\n";
        }
    }
    if (told.empty()) {
        return Outcome{}; // a run that was in flight heard it
    }
    return run({.prompt = std::move(told),
                .run = {.goal = "Act on what arrived from the background work",
                        .done_when = {},
                        .gaps = {},
                        .model = {},
                        .plan = {.handed_over = true},
                        .judged = false},
                .wake = true});
}

std::string Session::command_model(const std::string& named) {
    if (named.empty() || named == "inherit" || named == main_model_) {
        return main_model_;
    }
    const auto provider = models_->provider_of(named);
    const auto listing = models_->list(provider, std::span{&named, 1});
    if (!provider.empty() && listing.providers.empty()) {
        return named; // a full ref, and its provider has no list or did not answer
    }
    const auto chain = models_->match_chain(named, listing);
    if (!chain) {
        // Another tool's id, in a file written for that tool (08 § Commands).
        fanout_.on_notice(std::format(
            "this command's model {} is not served here: using {}", named, main_model_));
        return main_model_;
    }
    if (auto used = models_->use_chain(*chain); !used) {
        fanout_.on_notice(
            std::format("{}: no fallbacks: {}", chain->front(), used.error().message));
    }
    return chain->front();
}

namespace {

// `record`, then `after`. A coroutine of its own: a coroutine lambda that captures may outlive what
// it captured.
asio::awaitable<void> then(asio::awaitable<agent::EvidenceCollector::Start> record,
                           std::function<void(agent::EvidenceCollector::Start)> after) {
    after(co_await std::move(record));
}

// What the judge's evidence counts from: `started`, which the run's record fills in.
asio::awaitable<agent::EvidenceCollector::Start>
evidence_start(RecordGate& record, const agent::EvidenceCollector::Start& started) {
    co_await record.ensure();
    co_return started;
}

} // namespace

Outcome Session::run(Work work) {
    reload_at_run_start();
    const auto before_run = unfinished();
    catalog_->begin_run();
    staff_board_->begin_run();
    staffed_->begin_run();
    ledger_->begin_run();
    for (const auto& p : providers_) { // lol can stay open for days
        if (catalog_->stale(p.name)) {
            refresh_list(p.name);
        }
    }
    agent::Goal goal(work.run.goal);
    goal.set_done_when(work.run.done_when);
    goal.set_gaps(work.run.gaps);
    facts_->begin(work.run.plan, work.run.prs); // a run that goes on keeps the PRs it had
    const bool judged = work.run.judged;
    const auto model = command_model(work.run.model);
    // Its own model goes with the run until it is done, however often it stops.
    const auto own_model = model == main_model_ ? std::string{} : model;
    // What is stored while it runs: a crash leaves it unfinished and not paused.
    bool at_work = false; // its record is complete, so what changes from here on is the run's
    // main's first change ends the start phase, also one made before the run last stopped.
    const auto begun = [this, &work] { return work.run.begun || facts_->work_begun(); };
    // On the screen while someone is at the keyboard; otherwise a question ends the run (017).
    agent::Asking asking(asker_,
                         asker_ != nullptr && !work.wake ? agent::AskMode::screen
                                                         : agent::AskMode::stop,
                         work.run.decided,
                         begun,
                         [this](std::string_view text) { return scrub_text(*scrubber_, text); });
    const auto decided = [&asking] { return asking.decisions(); };
    // The user's picks are no pin: the summary must not be all that keeps them.
    PlanHandover hand_over(
        *facts_,
        *shell_,
        repo_root_.empty() ? cwd_ : repo_root_,
        [this, &decided] {
            auto out = under_way();
            if (const auto picks = decided(); !picks.empty()) {
                out += "What the user decided when asked:\n";
                for (const auto& d : picks) {
                    out += "- " + agent::decision_line(d) + "\n";
                }
            }
            return out;
        },
        [this](const std::string& line) { fanout_.on_notice(line); },
        &facts_->ledger()); // a hand-over at every merge of the run's PRs
    const auto mark = [&](const std::vector<std::string>& gaps) {
        if (work.wake) {
            return;
        }
        auto pins = goal.pins();
        if (at_work) {
            work.run.user_work->as_of = agent::wall_clock_ns();
        }
        set_unfinished(Unfinished{.goal = std::move(pins.goal),
                                  .done_when = std::move(pins.done_when),
                                  .gaps = gaps,
                                  .model = own_model,
                                  .plan = facts_->plan(),
                                  .judged = judged,
                                  .user_work = work.run.user_work,
                                  .start_commit = work.run.start_commit,
                                  .stop_commit = work.run.stop_commit,
                                  .decided = decided(),
                                  .prs = facts_->ledger().entries(),
                                  .begun = begun()});
    };
    std::vector<agent::LocalTool> local{models_->with_catalog(hive_->task_tool()),
                                        hive_->send_tool("main")};
    if (judged) {
        local.push_back(agent::done_when_tool(goal));
    }
    local.push_back(models_->with_catalog(staff_board_->tool()));
    local.push_back(asking.tool()); // in every mode: the tool block stays byte-stable
    agent::ToolSet all_tools(*main_tools_.toolbox, std::move(local));
    GateBefore before;
    const auto gate =
        repo_probe_.gate ? std::exchange(repo_probe_.gate, nullptr) : look_at_gate(run_shell());
    // What the judge's evidence counts from; complete once `tools` says recorded.
    agent::EvidenceCollector::Start started;
    RecordGate tools(all_tools, io_.get_executor(), [&] {
        return then(record_start(work.run, gate, before),
                    [&](agent::EvidenceCollector::Start start) {
                        started = std::move(start);
                        // As of the record, with the gaps of now: it may come in a later judge
                        // round.
                        mark(goal.pins().gaps);
                        at_work = true;
                        save_work();
                    });
    });
    // On main's strand, like its todo list: a PR the ledger learned of reaches status.yml at
    // main's next exchange, a judge round at once.
    std::vector<agent::PrEntry> ledger_seen = facts_->ledger().entries();
    Checkpointing observer(
        fanout_,
        [&](const std::vector<provider::Message>& history) {
            mark(goal.pins().gaps);
            (void)save_messages(history, work_json()); // logged; the next one saves it too
            if (auto prs = facts_->ledger().entries(); prs != ledger_seen) {
                ledger_seen = std::move(prs);
                keep_plan_status();
            }
        },
        [this] { compacted_ = true; },
        [&](const agent::Verdict& verdict) {
            mark(verdict.gaps);
            save_work();
            keep_plan_status();
        });
    // What a compaction pins of the run's progress: its plan, what changed, its PRs.
    agent::RunProgress progress(*shell_,
                                repo_root_.empty() ? cwd_ : repo_root_,
                                {.plan_dir = [this] { return facts_->plan().dir; },
                                 .start = [&work] { return work.run.start_commit; },
                                 .ledger = &facts_->ledger()});
    agent::AgentSpec spec;
    spec.models = {model};
    spec.session = session_secret_; // the session key's secret (RT1)
    // The stable part is cached on its own; the environment (date, git, staff) follows it, so a
    // resume or a staff change keeps the long prefix warm.
    auto system = agent::split_volatile(system_);
    spec.system = std::move(system.stable);
    spec.system_tail = std::move(system.tail);
    spec.instructions = project()->instructions;
    spec.compact = autocompact_;
    spec.waits_for_commands = !judged;
    // cli parses --max-turns as an int, so the narrowing below never changes the value.
    spec.max_turns = launch_.run.max_turns ? static_cast<int>(*launch_.run.max_turns) : 0;
    agent::Agent agent(io_.get_executor(),
                       std::move(spec),
                       agent::Services{.model = *staffed_,
                                       .tools = tools,
                                       .observer = observer,
                                       .cwd = cwd_,
                                       .scratch_dir = scratch_dir_,
                                       .inbox = inbox_,
                                       .commands = &commands_,
                                       .compactor = compactors_.back().get(),
                                       .pins =
                                           [this, &goal, &decided] {
                                               auto pins = goal.pins();
                                               pins.todo = todo();
                                               pins.decisions = decision_lines(decided());
                                               return pins;
                                           },
                                       .hand_over = &hand_over,
                                       .progress = &progress});
    agent.on_cancel([this] { hive_->cancel_all(); });
    if (auto ok = agent.restore(history_); !ok) {
        listen_for_news(); // the agent had taken it over
        return Outcome{.exit = Exit::stopped, .report = ok.error()};
    }
    std::optional<Outcome> refused;
    {
        const std::scoped_lock lock(agent_mutex_);
        if (closing_) {
            refused = Outcome{.exit = Exit::stopped, .report = "stopped: lol is exiting"};
        } else if (over_budget_) {
            // Spent by a background agent since the check above: its cancel found no run to stop.
            refused = Outcome{.exit = Exit::budget, .report = "stopped: --max-cost reached"};
        } else if (cancelled_early_) {
            // As an Esc a moment later ends.
            refused = Outcome{.exit = Exit::stopped, .report = {}, .paused = true};
        }
        if (!refused) {
            agent_ = &agent;
        }
    }
    if (refused) {
        staff_board_->end_command();
        if (work.wake) {
            add_context(std::move(work.prompt)); // the news left the mailbox: keep it
            if (refused->paused) {
                pause(); // the Esc holds for the run that waits, too
            }
        } else if (refused->paused) {
            append_user(history_, work.prompt); // "the goal" that the next line speaks of
            work.run.model = own_model;
            work.run.paused = true;
            set_unfinished(std::move(work.run));
            resumed_ = false;
            save_end("paused");
        }
        listen_for_news(); // the agent had taken it over
        return std::move(*refused);
    }
    resumed_ = false;
    {
        // Before the record, so that a line typed while git reads counts for this run.
        const std::scoped_lock queue(queue_mutex_);
        const std::scoped_lock lock(agent_mutex_);
        asked_to_remove_.begin(work.wake && before_run ? before_run->goal : work.run.goal,
                               queued());
    }
    if (!work.wake && !work.run.user_work) {
        commands_.begin_request(); // a run that goes on counts what it did so far as its own
    }
    mark(work.run.gaps);
    // News about a run that stopped does not end that run: its status stays what it was.
    const bool aside = work.wake && before_run;
    save_work(aside ? "" : "active");

    if (work.wake) {
        const std::scoped_lock lock(agent_mutex_);
        work.run.user_work = before_run && before_run->user_work ? before_run->user_work
                             : user_work_                        ? std::optional(*user_work_)
                                                                 : std::nullopt;
    }
    if (work.wake || others_may_write()) {
        block_on(tools.ensure());
    }

    const auto asked = work.prompt;
    auto result = block_on(
        [](Session& s,
           agent::Agent& a,
           agent::Goal& g,
           agent::Observer& o,
           std::string prompt,
           bool with_judge,
           RecordGate& record,
           const agent::EvidenceCollector::Start& from) -> asio::awaitable<agent::RunResult> {
            if (!with_judge) {
                co_return co_await agent::drive(a, g, std::move(prompt), nullptr, o);
            }
            // An answer that called nothing is judged too.
            const auto start = [&record, &from] { return evidence_start(record, from); };
            agent::EvidenceCollector evidence(*s.shell_, s.cwd_, start);
            evidence.use_ledger(&s.facts_->ledger()); // the judge asks about the run's own PRs
            const double spent_before = s.ledger_->totals().cost_usd.value_or(0.0);
            agent::Judging judging{
                .judge = *s.judge_,
                .evidence = evidence,
                .commands = s.commands_,
                .running = [&s] { return s.background_work(); },
                // Ladder rung 3: the planner's model, the strongest auto staff picks. One that is
                // main's already has had its tries.
                .strongest =
                    [&s] {
                        const auto now = s.staff_now();
                        return now.plan.first() == now.main ? std::string{} : now.plan.first();
                    },
                .spent =
                    [&s, spent_before] {
                        return s.ledger_->totals().cost_usd.value_or(0.0) - spent_before;
                    }};
            co_return co_await agent::drive(a, g, std::move(prompt), &judging, o);
        }(*this, agent, goal, observer, std::move(work.prompt), judged, tools, started));

    bool closing = false;
    {
        const std::scoped_lock lock(agent_mutex_);
        agent_ = nullptr;
        closing = closing_;
    }
    // Else it ended before it could change anything.
    const bool recorded = tools.recorded() && work.run.user_work.has_value();
    if (recorded) {
        work.run.user_work.value().as_of = agent::wall_clock_ns();
    }
    fanout_.finish_text("main");
    history_ = agent.history();
    if (recorded) {
        auto kept = std::make_shared<const guards::UserWork>(work.run.user_work.value());
        const std::scoped_lock lock(agent_mutex_);
        user_work_ = std::move(kept); // as of now: the run stands still
    }
    if (!agent.heard() && !asked.empty()) {
        // An Esc before the first request. What goes on from here speaks of "the goal", so it has
        // to be in the conversation, as it is when the Esc comes a moment later.
        append_user(history_, asked);
    }
    staff_board_->end_command();
    if (const auto models = ledger_->by_model(); !models.empty()) {
        fanout_.on_notice(models);
    }

    using S = agent::RunResult::Status;
    using Cause = agent::Failure::Cause;
    Outcome out{.exit = Exit::stopped, .report = std::move(result.report)};
    const bool turns_cap =
        result.status == S::failed && out.report.starts_with("stopped: --max-turns");
    const bool finished = result.status == S::done || result.status == S::met;
    if (over_budget_ || turns_cap) {
        out.exit = Exit::budget;
    } else if (finished) {
        out.exit = Exit::done;
    } else if (result.cause != Cause::other) {
        out.exit = Exit::config; // the provider's doing (01 § Exit codes)
    }
    if (result.cause == Cause::human) {
        out.blocked = agent::first_line(out.report);
    }
    out.paused = result.status == S::cancelled && !closing && !over_budget_;
    const bool needs_input = result.status == S::asked && !over_budget_;
    if (needs_input) {
        out.exit = Exit::input;
        out.asked = asking.pending();
        out.report = std::format("Needs input: lol stopped to ask.\n{}{}",
                                 agent::questions_text(out.asked),
                                 asker_ == nullptr ? "Answer and go on: lol -c -p '<answers>'"
                                                   : "Your next line answers them and goes on.");
    }

    std::string status = "done";
    if (finished || result.status == S::deferred) {
        if (!work.wake) {
            set_unfinished(std::nullopt);
        }
    } else {
        // A report that already says why it stopped (`stopped: --max-turns 4 reached`) is not
        // prefixed again.
        const auto why = agent::first_line(out.report, 80);
        status = out.paused                     ? "paused"
                 : needs_input                  ? "stopped: needs input"
                 : closing                      ? "stopped: lol was closed"
                 : over_budget_                 ? "stopped: --max-cost"
                 : why.starts_with("stopped: ") ? std::string{why}
                                                : std::format("stopped: {}", why);
        auto pins = goal.pins();
        Unfinished left{.goal = std::move(pins.goal),
                        .done_when = std::move(pins.done_when),
                        .gaps = std::move(pins.gaps),
                        .model = own_model,
                        .plan = facts_->plan(),
                        .judged = judged,
                        // A cap is the user's: a resume must not spend past it by itself. Nor
                        // must it go on without the answers it stopped for.
                        .paused = out.paused || out.exit == Exit::budget || needs_input,
                        .user_work = work.run.user_work,
                        .start_commit = work.run.start_commit,
                        .decided = decided(),
                        .prs = facts_->ledger().entries(),
                        .begun = begun(),
                        .asked = needs_input};
        if (work.wake && needs_input) {
            // A woken run that stopped to ask is what the next line answers (017). An older run
            // it woke beside goes on inside it: its goal, items and record stand.
            if (auto older = unfinished()) {
                left.goal +=
                    std::format("\nIt woke beside an unfinished run, whose goal still stands:\n{}",
                                older->goal);
                left.done_when.insert(
                    left.done_when.end(), older->done_when.begin(), older->done_when.end());
                left.gaps.insert(left.gaps.end(), older->gaps.begin(), older->gaps.end());
                left.model = left.model.empty() ? older->model : left.model;
                left.plan = older->plan;
                left.judged = left.judged || older->judged;
                left.user_work = older->user_work;
                left.start_commit = older->start_commit;
                left.begun = left.begun || older->begun;
                left.decided.insert(
                    left.decided.begin(), older->decided.begin(), older->decided.end());
            }
            set_unfinished(std::move(left));
        } else if (!work.wake) {
            set_unfinished(std::move(left));
        } else if (auto open = unfinished(); open && out.paused) {
            open->paused = true; // the Esc holds for the run that waits, too
            set_unfinished(std::move(open));
        }
    }
    if (auto open = unfinished()) {
        open->prs = facts_->ledger().entries(); // what news did to its PRs is the run's, too
        if (work.wake) {
            open->user_work = work.run.user_work; // what this one changed is not the user's
            if (!open->stop_commit.empty() && open->stop_commit != before.commit) {
                open->start_commit = before.commit; // the user committed before the news came
            }
        }
        if (!recorded) {
            open->stop_commit = work.run.stop_commit; // it still stands where it stood
        } else if (closing) {
            open->stop_commit.clear(); // nothing waits for git while lol closes
        } else {
            open->stop_commit = block_on(agent::EvidenceCollector::start_commit(*shell_, cwd_));
        }
        set_unfinished(std::move(open));
    }
    // Together or not at all: a run whose last messages did not fit on the disk is not done.
    // An Esc on news paused the run beside it, and so do questions asked on news: that is what
    // its status says from now on.
    save_end(aside && !out.paused && !needs_input ? std::string{} : status);

    // Last: a lol that dies while git answers must not leave a finished run to be done again.
    if (recorded && before.loosened && !closing) {
        const auto now = block_on(loosened_since(*shell_, cwd_, before.commit));
        if (const auto section =
                now ? loosened_section(*before.loosened, *now, before.commit) : std::string{};
            !section.empty()) {
            out.report += section;
            fanout_.on_text("main", section);
            fanout_.finish_text("main");
        }
    }
    listen_for_news();
    return out;
}

std::string Session::under_way() {
    std::string out;
    if (const auto& items = todo(); !items.empty()) {
        out += "Todo list:\n";
        for (const auto& item : items) {
            out += std::format("- [{}] {}\n", tools::name_of(item.status), item.text);
        }
    }
    if (const auto busy = at_work(); !busy.empty()) {
        out += "Still at work in the background:\n";
        for (const auto& name : busy) {
            out += std::format("- {}\n", name);
        }
    }
    return out;
}

std::vector<std::string> Session::commands_at_work() const {
    std::vector<std::string> out;
    for (const auto& task : tasks_.list()) {
        if (task.running) {
            // Named after the command when the model gave no description: no key lol knows.
            out.push_back(scrubber_ ? scrub_text(*scrubber_, task.description) : task.description);
        }
    }
    return out;
}

std::vector<std::string> Session::at_work() const {
    std::vector<std::string> out;
    for (const auto& name : agents()) {
        out.push_back(std::format("agent {} still works", name));
    }
    for (const auto& task : tasks_.list()) {
        if (task.running) {
            out.push_back(std::format("command {} {} still runs", task.id, task.description));
        }
    }
    return out;
}

std::vector<std::string> Session::background_work() const {
    std::vector<std::string> out;
    for (const auto& name : agents()) {
        out.push_back(std::format("agent {} still works", name));
    }
    for (const auto& task : tasks_.list()) {
        auto what = task.description;
        std::ranges::replace(what, '\n', ' ');
        out.push_back(task.running
                          ? std::format("command {} {} still runs", task.id, what)
                          : std::format("command {} {} ended, exit {}\n{}",
                                        task.id,
                                        what,
                                        task.exit_code,
                                        agent::excerpt("bash", tasks_.output_of(task.id))));
    }
    return out;
}

std::string Session::work_json() {
    WorkState state{.run = unfinished(), .todo = main_tools_.toolbox->state("main").todo};
    const auto scrub = [this](std::string& text) { text = scrubber_->scrub(text); };
    if (state.run) {
        scrub(state.run->goal);
        for (auto& d : state.run->decided) {
            scrub(d.question);
            scrub(d.answer);
        }
        std::ranges::for_each(state.run->done_when, scrub);
        std::ranges::for_each(state.run->gaps, scrub);
    }
    for (auto& item : state.todo) {
        scrub(item.text);
        scrub(item.pr);
        scrub(item.why);
        std::ranges::for_each(item.needs, scrub);
    }
    return to_json(state);
}

void Session::save_work(std::string_view status) {
    const auto work = work_json();
    const std::scoped_lock lock(db_mutex_);
    auto ok = store::sessions::set_run(*db_, session_id_, work);
    if (ok && !status.empty()) {
        ok = store::sessions::set_status(*db_, session_id_, scrubber_->scrub(status));
    }
    if (!ok) {
        log::warn("saving the run: {}", ok.error().message);
    }
}

std::optional<double> Session::price(std::string_view model_ref,
                                     const provider::Usage& usage) const {
    const auto ref = split_ref(model_ref);
    if (!ref) {
        return std::nullopt;
    }
    const auto price = catalog_->run_price(ref->provider, ref->model);
    return price ? provider::cost_of(usage, price->shown) : std::nullopt;
}

std::int64_t Session::context_window(std::string_view model_ref) const {
    return hub_->known_limits(model_ref).window;
}

std::uint64_t Session::on_spawn(pid_t pgid, std::string_view cmd) noexcept {
    try {
        if (guard_) {
            if (auto ok = guard_->watch(pgid); !ok) {
                log::warn("guard: {}", ok.error());
            }
        }
        const auto child =
            store::ProcessId{.pid = pgid, .start = store::start_time(pgid).value_or(0)};
        const std::scoped_lock lock(db_mutex_);
        auto id = store::procs::record(*db_,
                                       store::self(),
                                       pgid,
                                       child,
                                       scrubber_->scrub(cmd),
                                       std::chrono::system_clock::now());
        if (!id) {
            log::warn("recording process group {}: {}", pgid, id.error().message);
            return 0;
        }
        spawned_.emplace(static_cast<std::uint64_t>(*id), pgid);
        return static_cast<std::uint64_t>(*id);
    } catch (const std::exception& e) {
        log::warn("recording process group {}: {}", pgid, e.what());
        return 0;
    }
}

void Session::on_exit(std::uint64_t token) noexcept {
    try {
        const std::scoped_lock lock(db_mutex_);
        const auto it = spawned_.find(token);
        if (it == spawned_.end()) {
            return; // recording failed at spawn: nothing to forget
        }
        if (guard_) {
            if (auto ok = guard_->unwatch(it->second); !ok) {
                log::warn("guard: {}", ok.error());
            }
        }
        spawned_.erase(it);
        if (auto ok = store::procs::forget(*db_, static_cast<std::int64_t>(token)); !ok) {
            log::warn("forgetting process group: {}", ok.error().message);
        }
    } catch (const std::exception& e) {
        log::warn("forgetting process group: {}", e.what());
    }
}

void Session::title_session(std::string_view line) {
    if (titled_) {
        return;
    }
    // Scrubbed before the cut: half a key is no longer one the scrubber knows.
    const auto scrubbed_line = scrubber_->scrub(std::string{line});
    const std::string title{agent::first_line(scrubbed_line, 80)};
    const std::scoped_lock lock(db_mutex_);
    if (auto ok = store::sessions::set_title(*db_, session_id_, title); !ok) {
        log::warn("session title: {}", ok.error().message);
        return; // the next line tries again
    }
    titled_ = true;
}

bool Session::save_history() {
    if (end_saved_) {
        return save_messages(history_);
    }
    // The last run's end did not fit then: with its messages alone, a resume would do it again.
    end_saved_ = save_messages(history_, work_json(), end_status_);
    return end_saved_;
}

void Session::save_end(std::string status) {
    end_status_ = std::move(status);
    end_saved_ = save_messages(history_, work_json(), end_status_);
    if (!end_saved_) {
        fanout_.on_notice("the end of this run could not be saved: a resume goes on from the last "
                          "step that was (see ~/.lol/logs/)");
    }
}

bool Session::save_messages(const std::vector<provider::Message>& history,
                            const std::optional<std::string>& work,
                            std::string_view status) {
    const std::scoped_lock lock(db_mutex_);
    const auto now = std::chrono::system_clock::now();
    auto last_id = saved_last_id_;
    const auto save = [&]() -> store::Result<void> {
        auto txn = store::Txn::begin(*db_);
        if (!txn) {
            return std::unexpected(txn.error());
        }
        // A line typed after an Esc joins the unanswered user message, which is already stored.
        const bool extended = saved_messages_ > 0 && saved_messages_ <= history.size() &&
                              !(history[saved_messages_ - 1] == saved_last_);
        const bool rewrite = compacted_;
        if (extended && !rewrite) {
            const auto m = stored_form(history[saved_messages_ - 1], *scrubber_);
            if (auto ok = store::messages::update(*db_,
                                                  last_id,
                                                  boost::json::serialize(provider::to_json(m)),
                                                  true,
                                                  tokens_of(m.usage),
                                                  now);
                !ok) {
                return ok;
            }
        }
        if (rewrite) {
            if (auto ok = store::messages::clear(*db_, session_id_); !ok) {
                return ok;
            }
        }
        for (std::size_t i = rewrite ? 0 : saved_messages_; i < history.size(); ++i) {
            const auto m = stored_form(history[i], *scrubber_);
            auto ok = store::messages::append(
                *db_,
                session_id_,
                store::NewMessage{.role = std::string{provider::to_string(m.role)},
                                  .content_json = boost::json::serialize(provider::to_json(m)),
                                  .model = m.model,
                                  .tokens = tokens_of(m.usage),
                                  .complete = true},
                now);
            if (!ok) {
                return std::unexpected(ok.error());
            }
            last_id = *ok;
        }
        if (work) {
            if (auto ok = store::sessions::set_run(*db_, session_id_, *work); !ok) {
                return ok;
            }
        }
        if (!status.empty()) {
            if (auto ok = store::sessions::set_status(*db_, session_id_, scrubber_->scrub(status));
                !ok) {
                return ok;
            }
        }
        return txn->commit();
    };
    if (auto ok = save(); !ok) {
        log::warn("saving messages: {}", ok.error().message);
        return false; // the next save retries from the same place
    }
    saved_last_id_ = last_id;
    saved_messages_ = history.size();
    saved_last_ = history.empty() ? provider::Message{} : history.back();
    compacted_ = false;
    return true;
}

} // namespace lol::app
