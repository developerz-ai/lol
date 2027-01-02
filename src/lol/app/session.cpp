#include "lol/app/session.hpp"

#include "lol/agent/user_work.hpp"
#include "lol/app/check_list.hpp"
#include "lol/app/log.hpp"
#include "lol/app/new_release.hpp"
#include "lol/app/plan_status.hpp"
#include "lol/app/reaper.hpp"
#include "lol/app/stored_history.hpp"
#include "lol/app/unpushed.hpp"
#include "lol/app/worktree.hpp"
#include "lol/config/env.hpp"
#include "lol/config/env_profile.hpp"
#include "lol/config/private_dir.hpp"
#include "lol/config/project.hpp"
#include "lol/net/proxy.hpp"
#include "lol/store/heavy.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/maintenance.hpp"
#include "lol/store/process.hpp"
#include "lol/store/procs.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/usage.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/forge/gh.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/mcp/config.hpp"
#include "lol/tools/mcp/gateway.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/walk.hpp"

#include <signal.h>

#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_future.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <format>
#include <functional>
#include <future>
#include <iterator>
#include <ranges>
#include <string_view>
#include <utility>

namespace lol::app {

namespace fs = std::filesystem;
namespace asio = boost::asio;

namespace {

constexpr std::string_view kAutocompactKey = "autocompact";
constexpr auto kMcpShutdown = std::chrono::seconds{1};
constexpr auto kMaintenanceAfter = std::chrono::seconds{1};
constexpr auto kSettlePoll = std::chrono::milliseconds{10}; // an Esc is seen this soon

std::string home_dir() {
    const char* home = std::getenv("HOME"); // NOLINT(concurrency-mt-unsafe): read before threads
    return home == nullptr ? std::string{} : std::string{home};
}

// The git directory that all work trees of the repository around `dir` share; empty outside one.
fs::path shared_git_dir(const fs::path& dir) {
    const auto top = tools::search::enclosing_repo(dir);
    auto git = top.empty() ? fs::path() : tools::search::git_dir(top);
    if (git.parent_path().filename() == "worktrees") { // <shared>/worktrees/<name>
        git = git.parent_path().parent_path();
    }
    std::error_code ec;
    return git.empty() ? git : fs::weakly_canonical(git, ec);
}

asio::awaitable<std::vector<tools::CheckRecord>>
receipts_now(asio::awaitable<std::vector<CheckList::Check>> checks,
             std::vector<std::string> gates,
             std::string home,
             std::function<std::string(std::string_view)> scrub) {
    const auto now = co_await std::move(checks);
    co_return receipts(now, gates, home, scrub);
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

// Usage a worker made counts in the session's tokens_subs; main's, and its judge's and pulse's,
// are the session's own.
bool made_by_worker(std::string_view agent) {
    return !agent.empty() && agent != "main" && agent != "judge" && agent != "pulse";
}

// The forge tools (pr, pr_write) need a GitHub remote and a logged-in gh. In a directory of no
// repository, as one that holds several, the login alone: each call names a checkout then (`dir`).
// Each git or gh call ends at probe_limit(). Blocks: for the pool.
bool forge_available(const fs::path& repo_root, const fs::path& cwd, const CommandOwner& owner) {
    SecretEnv hidden; // from gh: its own tokens are its login, whatever else they are used for
    if (owner.secrets != nullptr) {
        hidden.add(tools::forge::kept_from_gh(owner.secrets->names()));
    }
    auto gh_owner = owner;
    gh_owner.secrets = &hidden;
    // Not `gh auth status`: it asks GitHub, and the first request would wait for that.
    const auto logged_in = [&gh_owner](const fs::path& dir) {
        const std::vector<std::string> gh_auth{"gh", "auth", "token", "--hostname", "github.com"};
        const auto authed = run_command(gh_auth, dir, probe_limit(), gh_owner);
        if (!authed || authed->exit != 0) {
            auto said = authed ? authed->err.shown() : authed.error();
            if (authed && said.empty()) {
                said = std::format("exit {}", authed->exit);
            }
            log::warn("forge tools off: gh auth token: {}", said);
            return false;
        }
        return true;
    };
    if (repo_root.empty()) {
        return logged_in(cwd);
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
            return false;
        }
        const std::vector<std::string> view{
            "gh", "repo", "view", "--json", "nameWithOwner", "--jq", ".nameWithOwner"};
        const auto named = run_command(view, repo_root, probe_limit(), gh_owner);
        return named && named->exit == 0 &&
               named->out.find_first_not_of(" \t\r\n") != std::string::npos;
    }
    return logged_in(repo_root);
}

// Where lol.db keeps what forge_available said of a checkout at the last start.
std::string forge_key(const fs::path& repo_root) {
    return "forge:" + repo_root.string();
}

std::optional<ProcessGuard> start_guard(const std::optional<termios>& terminal,
                                        std::string& error) {
    auto guard = ProcessGuard::start(std::chrono::seconds{1}, terminal);
    if (!guard) {
        error = guard.error();
        return std::nullopt;
    }
    return std::move(*guard);
}

} // namespace

Session::Session(Launch launch)
    : launch_(std::move(launch))
    , cwd_(launch_.cwd)
    , guard_(start_guard(launch_.terminal, guard_error_))
    , library_(prompt::Library::builtin()) {
}

Session::~Session() {
    // Order: kill what runs (fastest first), stop starting work, then the threads, then members.
    const auto t0 = std::chrono::steady_clock::now();
    stop_commands_.request_stop(); // a git or gh that hangs must not hold blockers_.join()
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
    threads_.stop();
    blockers_.join();
    // What is still suspended (a kill in its grace, a `pr` wait) is destroyed here and not with
    // io_: its destructors report to members that are gone by then.
    io_.drop_pending();
    // Nothing that runs can write there now. Then the guard lets go of it too.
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
        save_due();
        bool deleted = false;
        // Else the status says how its run ended, or that its end is not in lol.db.
        if (!unfinished_ && end_saved_) {
            // Opened and left without a word: nothing to come back to (07 § Retention).
            const auto unused = history_.empty()
                                    ? store::sessions::remove_if_unused(*db_, session_id_, lock_)
                                    : store::Result<bool>{false};
            if (!unused) {
                log::warn("unused session: {}", unused.error().message);
            } else if (!*unused && end_status_.empty()) { // else it says how its last line ended
                if (auto ok = store::sessions::set_status(*db_, session_id_, "done"); !ok) {
                    log::warn("session status: {}", ok.error().message);
                }
            }
            deleted = unused.value_or(false);
        }
        if (!deleted) {
            store_typed();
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

RunCommand Session::run_within(std::chrono::milliseconds limit) {
    return
        [owner = harness_owner(), limit](std::span<const std::string> argv, const fs::path& cwd) {
            return run_command(argv, cwd, limit, owner);
        };
}

void Session::say_opening(std::string_view line) const {
    const auto said = scrubber_ ? scrubber_->scrub(line) : std::string{line}; // no key known yet
    if (launch_.says) {
        launch_.says(said);
    }
    if (launch_.link != nullptr) {
        launch_.link->on_notice(said);
    }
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
        return std::unexpected(db_error(std::move(db.error())));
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
    secret_env_.add(secret_env_names(providers_, config_.search));
    keys_ = std::make_unique<config::KeyResolver>(
        env,
        config::shell_runner(guard_watch(guard_ ? &*guard_ : nullptr),
                             config::kKeyCommandTimeout,
                             stop_commands_.get_token()));
    // Before a byte reaches a log: the scrubber has to know them all.
    fetch_keys(providers_, config_.search);
    if (config_.search && config_.search->url.empty() && !config_.search->brave.empty()) {
        auto key = keys_->resolve(config_.search->brave);
        if (!key) {
            return std::unexpected(setup_error(
                std::format("[search] brave key: {}", key.error().message), key.error().fix));
        }
        search_key_ = std::move(*key);
    }
    // The search keys in the environment are secrets as well. The user's own commands keep them.
    for (const auto name : tools::web::search_key_vars()) {
        if (!env(name)) {
            continue;
        }
        if (auto key = keys_->resolve(std::format("${}", name)); !key) {
            log::warn("search key {}: {}", name, key.error().message);
        }
    }
    scrubber_.use(keys_->resolved_values());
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

    if (auto root = config::repo_root(cwd_); root) {
        repo_root_ = *root;
        // First use in a repo: lol's scratch and worktrees stay invisible to git (09-hygiene).
        if (auto hidden = exclude_lol_state(repo_root_, run_within(probe_limit())); !hidden) {
            log::warn("info/exclude: {}", hidden.error().message);
        }
    }
    if (!launch_.run.worktree.empty()) {
        if (repo_root_.empty()) {
            return std::unexpected(
                setup_error("-w needs a git repository", "cd into it, or: git init"));
        }
        if (auto ok = check_worktree_name(launch_.run.worktree, *scrubber_); !ok) {
            return std::unexpected(std::move(ok.error()));
        }
        const RunCommand checkout = [this, inner = run_within(kSetupTimeout)](
                                        std::span<const std::string> argv, const fs::path& dir) {
            say_opening(std::format("making the worktree {}: git checks its files out",
                                    launch_.run.worktree));
            return inner(argv, dir);
        };
        // The project's setup line is a build: it gets the setup's time and waits for a heavy
        // slot like any other, taken only when a setup runs.
        const RunCommand setup =
            [this, inner = run_within(kSetupTimeout)](
                std::span<const std::string> argv,
                const fs::path& dir) -> std::expected<CommandResult, std::string> {
            const auto line = std::format("worktree setup {}", launch_.run.worktree);
            HeavyQueue queue(paths_.db(),
                             repo_root_.string(),
                             store::heavy::machine_slots(),
                             store::heavy::machine_small_slots());
            const auto slot =
                block_on(queue.acquire(line, [this, &line](const tools::HeavyWait& wait) {
                    say_opening(queue_line(line, wait));
                }));
            if (!slot) {
                return std::unexpected(slot.error());
            }
            say_opening(std::format("{}: {}", line, argv.back()));
            return inner(argv, dir);
        };
        // Held for the session: a maintenance prune in another lol never moves it while it
        // works here. A prune that moved it before the hold took makes it be made again.
        const auto ready = [&] {
            return ensure_worktree(repo_root_,
                                   launch_.run.worktree,
                                   run_within(kCommandTimeout),
                                   setup,
                                   scrubber_.operator->(),
                                   checkout);
        };
        auto wt = ready();
        for (int again = 0; wt && !worktree_hold_ && again < 2; ++again) {
            worktree_hold_ = hold_live(wt->path);
            if (!worktree_hold_) {
                wt = ready();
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
        if (wt->created && !wt->setup) {
            say_opening(std::format("no setup command in CLAUDE.md or AGENTS.md, so nothing is "
                                    "installed in the worktree {} (a line such as - Setup: "
                                    "`npm ci` names one)",
                                    launch_.run.worktree));
        }
        cwd_ = wt->path;
        repo_root_ = wt->path;
    }
    typed_repo_ = typed_repo(store::scope_of(cwd_.string(), repo_root_.string())).string();
    adopt_moved();
    auto scratch = config::scratch_dir(repo_root_.empty() ? cwd_ : repo_root_, env);
    if (!scratch) {
        return std::unexpected(setup_error(scratch.error().message, scratch.error().fix));
    }
    scratch_dir_ = std::move(*scratch);
    // What an edit that was killed half-way left beside the user's files.
    tools::FileBatch::sweep(tools::FileBatch::journals(scratch_dir_));
    probe_repo();
    return {};
}

CommandOwner Session::command_owner() {
    return {.stop = stop_commands_.get_token(),
            .guard = guard_ ? &*guard_ : nullptr,
            .scrubber = [this] { return scrubber_.operator->(); }};
}

CommandOwner Session::harness_owner() {
    auto owner = command_owner();
    owner.secrets = &secret_env_;
    return owner;
}

// The git and gh processes the first request waits for (settle_probes), started side by side as
// soon as the checkout is known.
void Session::probe_repo() {
    if (tools::find_program("git").empty()) {
        warnings_.push_back("git is not installed: no branches, commits or pull requests until it "
                            "is (your package manager calls it git)");
    } else if (const auto let_in = repo_root_.empty()
                                       ? std::nullopt
                                       : let_git_in(repo_root_, run_within(probe_limit()))) {
        warnings_.push_back(std::format("git refuses {}, as another user owns it: no branches, "
                                        "commits or pull requests until you run: {}",
                                        repo_root_.string(),
                                        *let_in));
    }
    const auto owner = harness_owner();
    shell_ = std::make_unique<ProcessShell>(blocking_.get_executor(), kCommandTimeout, owner);
    probe_shell_ = std::make_unique<ProcessShell>(blocking_.get_executor(), probe_limit(), owner);
    repo_probe_.environment = start(agent::probe_environment(*probe_shell_, cwd_, {}, {}));
    // gh takes 100 ms to say it is logged in: where it was at the last start, the first request
    // does not wait for it. Logged out since, gh's own error tells the model.
    {
        const std::scoped_lock lock(db_mutex_);
        const auto before = store::kv::get(*db_, forge_key(repo_root_));
        if (before) {
            if (const auto& answer = *before; answer) {
                forge_before_ = *answer == "1";
            }
        }
    }
    forge_ = forge_before_.value_or(false);
    repo_probe_.forge = asio::post(blocking_, asio::use_future([this] { return ask_forge(); }));
    if (launch_.run.headless) { // a REPL's first run may start minutes from now
        repo_probe_.gate = look_at_gate(*probe_shell_);
    }
}

bool Session::ask_forge() {
    const auto owner = harness_owner();
    const bool works = forge_available(repo_root_, cwd_, owner);
    log::info("forge tools {}", works ? "on" : "off");
    if (works != forge_before_ && !owner.stop.stop_requested()) { // an exit cut the question short
        const std::scoped_lock lock(db_mutex_);
        if (auto ok = store::kv::set(*db_, forge_key(repo_root_), works ? "1" : "0"); !ok) {
            log::warn("forge tools: {}", ok.error().message);
        }
    }
    return works;
}

bool Session::settle_probes() {
    const auto came = [this](const auto& answer) {
        while (answer.wait_for(kSettlePoll) != std::future_status::ready) {
            const std::scoped_lock lock(agent_mutex_);
            if (cancelled_early_ || closing_) {
                return false;
            }
        }
        return true;
    };
    if (repo_probe_.environment.valid() && !came(repo_probe_.environment)) {
        return false;
    }
    if (auto& forge = repo_probe_.forge; forge.valid()) {
        // A no is asked again each time, and waited for: the user may have logged in since, as the
        // last report told them to.
        if (!forge_) {
            if (!came(forge)) {
                return false;
            }
            forge_ = forge.get();
        }
    }
    return true;
}

std::expected<void, Error> Session::open_net() {
    net::ClientOptions options{};
    options.proxy = net::ProxyConfig::from_env(std::getenv); // NOLINT(concurrency-mt-unsafe)
    options.denials_unseen = [](const std::string& why) {
        log::warn("what is set to Never Trust in the keychain is not seen: {}", why);
    };
    http_client_ = std::make_unique<net::HttpsClient>(std::move(options));
    transport_ = std::make_unique<provider::NetTransport>(*http_client_);
    auto cache_db = store::Db::open(paths_.db());
    if (!cache_db) {
        return std::unexpected(db_error(std::move(cache_db.error())));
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
            if (staffed_) { // made after this, and before anything is billed
                staffed_->on_usage(r);
            }
            const std::scoped_lock lock(db_mutex_);
            if (session_id_ == 0) {
                return;
            }
            record_usage({.session_id = session_id_,
                          .profile = r.profile,
                          .provider = r.provider,
                          .model = r.model,
                          .tokens = tokens_of(r.usage),
                          .cost_usd = r.cost_usd,
                          .subagent = made_by_worker(r.agent)});
        },
        [this](const provider::Park& park) {
            // The log and the fan-out each cut the keys out of a gateway's words.
            log::warn("parked: {}", out_of_fuel(park, std::chrono::system_clock::now()));
            fanout_.on_park(park);
        });
    hub_ = std::make_unique<ModelHub>(
        providers_,
        *keys_,
        HubDeps{.transport = *transport_,
                .cache = *kv_cache_,
                .clock = clock_,
                .gauge = gauge_,
                .catalog = *catalog_,
                .blocking = blocking_.get_executor(),
                .listener = ledger_.get(),
                .priced_only = launch_.run.max_cost_usd.has_value(),
                .observer = &fanout_,
                .on_new_key = [this] { learn_keys(); },
                .on_stale = [this](const std::string& provider) { refresh_list(provider); },
                .fallbacks = config_.fallbacks});
    std::ranges::copy(hub_->left_out(), std::back_inserter(warnings_));
    refresher_ = std::make_unique<ListRefresher>(io_.get_executor());
    models_ =
        std::make_unique<Models>(ModelsDeps{.hub = *hub_,
                                            .catalog = *catalog_,
                                            .scrubber = scrubber_,
                                            .io = io_,
                                            .blocking = blocking_.get_executor(),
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

void Session::fetch_keys(const std::vector<config::Provider>& providers,
                         const std::optional<config::Search>& search) {
    struct Fetch {
        std::string of;
        std::future<std::expected<std::string, config::Error>> key;
    };

    // Side by side on the pool: three `!command` keys of a second each cost a second, not three.
    std::vector<Fetch> fetching;
    const auto fetch = [&](std::string of, std::string spec) {
        fetching.push_back(
            {.of = std::move(of), .key = asio::post(blocking_, asio::use_future([this, spec] {
                                                        return keys_->resolve(spec);
                                                    }))});
    };
    for (const auto& p : providers) {
        fetch(p.name, p.key);
    }
    if (search) {
        fetch("[search]", search->brave);
    }
    constexpr std::chrono::seconds kQuiet{2};
    const auto until = std::chrono::steady_clock::now() + kQuiet;
    std::string late;
    for (const auto& [of, key] : fetching) {
        if (key.wait_until(until) != std::future_status::ready) {
            late += (late.empty() ? "" : ", ") + of;
        }
    }
    if (!late.empty()) {
        say_opening(std::format("waiting for the key of {}: its command in {} has {} s",
                                late,
                                config_path_.string(),
                                config::kKeyCommandTimeout / std::chrono::seconds{1}));
    }
    for (auto& [of, key] : fetching) {
        if (const auto got = key.get(); !got) {
            log::warn("provider {}: {}", of, got.error().message);
        }
    }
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
    search.env = config::process_env();
    return tools::web::make_search(search, *web_http_);
}

std::expected<void, Error> Session::open_tools() {
    web_http_ = std::make_unique<NetWebHttp>(*http_client_, /*pages=*/true);
    mcp_http_ = std::make_unique<NetWebHttp>(*http_client_);
    auto backend = make_search();
    if (!backend) {
        return std::unexpected(setup_error(std::format("[search]: {}", backend.error())));
    }
    search_ = std::move(*backend);
    gh_ = std::make_unique<tools::forge::ProcessGhRunner>(scratch_dir_,
                                                          [this] { return secret_env_.names(); });
    gh_->use([this] { return scrubber_.operator->(); }); // a renewed key replaces it
    gh_->state().wait_first /= test_clock_speed();
    gh_->state().wait_max /= test_clock_speed();
    gh_->state().review_first /= test_clock_speed();
    gh_->state().review_max /= test_clock_speed();
    if (!launch_.run.headless) { // who stays open goes on when a person has reviewed a PR
        gh_->state().home = repo_root_.empty() ? cwd_ : repo_root_;
        gh_->state().on_review = [this](const tools::forge::InReview& pr) { in_review(pr); };
    }

    heavy_ = std::make_unique<HeavyQueue>(paths_.db(),
                                          (repo_root_.empty() ? cwd_ : repo_root_).string(),
                                          store::heavy::machine_slots(),
                                          store::heavy::machine_small_slots());

    tool_services_ = std::make_unique<tools::Services>(tools::Services{
        .executor = io_.get_executor(),
        .tasks = tasks_,
        .locks = locks_,
        .bash = {.external_heavy = !tools::find_program("heavy").empty()},
        .secret_env = secret_env_.names(),
        .heavy = heavy_.get(),
        .on_heavy_wait =
            [this](std::string_view agent,
                   std::string_view command,
                   const tools::HeavyWait& wait,
                   bool waits) {
                facts_->queued(agent, command, waits || wait.gave_up);
                fanout_.on_queue(agent, command, wait, waits);
            },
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
        .checks =
            [this, home = home_dir()] {
                return receipts_now(checks_now(facts_, blocking_.get_executor()),
                                    tool_services_->bash.gate_commands,
                                    home,
                                    [this](std::string_view s) { return scrubber_->scrub(s); });
            },
        .unpushed =
            [this](std::string branch, std::string head, fs::path cwd) {
                return only_here(*probe_shell_, std::move(cwd), std::move(branch), std::move(head));
            },
        .in_project =
            [home = shared_git_dir(cwd_)](const fs::path& cwd) {
                return !home.empty() && shared_git_dir(cwd) == home;
            },
        .main_news = [this] { return main_tools_.toolbox->reminders("main"); },
        .blocking = blocking_.get_executor()});

    // Servers start in the project, wherever in it lol did.
    const auto mcp_root = repo_root_.empty() ? cwd_ : repo_root_;
    const auto mcp_files = tools::mcp::default_files(mcp_root, home_dir());
    std::vector<tools::Watched> mcp_watched;
    mcp_watched.reserve(mcp_files.size());
    for (const auto& file : mcp_files) {
        mcp_watched.push_back({.path = file});
    }
    // Before the read: an edit meanwhile is reconciled at main's first step.
    mcp_watch_ = std::make_unique<tools::FileWatch>(std::move(mcp_watched));
    auto mcp_config = tools::mcp::load(mcp_files, tools::mcp::process_env(), mcp_root);
    for (const auto& problem : mcp_config.errors) {
        log::warn("mcp: {}", problem);
        warnings_.push_back(problem);
    }
    for (const auto& note : mcp_config.notes) { // in another agent's file: nothing to fix here
        log::info("mcp: {}", note);
    }
    tools::mcp::ManagerOptions mcp_options;
    mcp_options.cwd = mcp_root;
    mcp_options.ulsp = tools::find_program("ulsp");
    mcp_options.stdio.hooks = {
        .on_spawn = [this](pid_t pgid, std::string_view cmd) { return on_spawn(pgid, cmd); },
        .on_exit = [this](std::uint64_t token) { on_exit(token); }};
    mcp_options.stdio.scrubber = [this] { return scrubber_.operator->(); };
    mcp_ = std::make_unique<tools::mcp::Manager>(
        io_.get_executor(), std::move(mcp_options), nullptr, mcp_http_.get());
    // Dials nothing: the first mcp call does.
    mcp_->start(std::move(mcp_config));
    code_index_ = std::make_unique<tools::CodeIndex>(
        *mcp_,
        tools::CodeIndexOptions{
            .log = [](const std::string& why) { log::info("code graph: {}", why); },
            .scrubber = [this] { return scrubber_.operator->(); }});
    tool_services_->code_index = code_index_.get();

    // Main and workers get every tool; explore and review agents the reading ones only.
    for (const auto tier : {tools::Tier::main, tools::Tier::read_only}) {
        auto& set = tier == tools::Tier::main ? main_tools_ : read_only_tools_;
        if (auto ok = tools::register_builtins(set.registry, {.forge = true, .tier = tier}); !ok) {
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
                // Its bytes are paid on every step, so only with a server or a forge to use it on.
                .withheld = [this](std::string_view name) -> std::string {
                    if ((name == "pr" || name == "pr_write") && !forge_) {
                        return std::format("{} is not one of your tools: PRs do not work from this "
                                           "checkout (no GitHub remote, or gh has no login there), "
                                           "and `gh` in bash meets the same. Commit, push when "
                                           "there is a remote, and say so in your report",
                                           name);
                    }
                    if (name == "mcp" && mcp_->servers().empty()) {
                        return "mcp is not one of your tools: no MCP servers are configured "
                               "(.mcp.json, ~/.lol/mcp.json)";
                    }
                    return {};
                },
                .at_step =
                    [this](std::string_view agent) {
                        if (agent == "main") {
                            at_main_step();
                        }
                    },
                .around =
                    [this](const std::string& agent,
                           const std::string& call,
                           const fs::path& cwd,
                           const std::string* result,
                           const std::stop_token& stop) {
                        if (result == nullptr) {
                            facts_->starts(agent, call, cwd, stop);
                        } else {
                            facts_->ended(agent, call, *result, stop);
                        }
                    },
                .files_now =
                    [this](const fs::path& cwd,
                           const std::string& since,
                           const std::stop_token& stop) {
                        return facts_->files_now(cwd, since, stop);
                    }});
    }
    // A server that comes up is news to main at its next step. The reminders, not the session:
    // the manager may call after the session has begun to go.
    mcp_->on_up([reminders = main_tools_.toolbox->reminders("main")](std::string text) {
        reminders->push(std::move(text));
    });
    return {};
}

std::expected<void, Error> Session::open_agent(agent::Observer* ui) {
    fanout_.scrub_with(*scrubber_);
    facts_ = std::make_shared<RunFacts>(repo_root_.empty() ? cwd_ : repo_root_);
    tasks_.on_end([this](const std::string& id, const tools::Job& job) {
        asio::post(
            blocking_,
            [facts = facts_, id, said = tools::render_job(job), stop = stop_commands_.get_token()] {
                facts->task_ended(id, said, stop);
            });
    });
    fanout_.add(*facts_); // first: who hears after it may ask it
    for (auto* const hears : {ui, launch_.link}) {
        if (hears != nullptr) {
            fanout_.add(*hears);
        }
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
    // Else the user believes that their rules are followed: the model alone would hear of it.
    const auto tell_unread = [this](std::span<const agent::imports::Listed> files) {
        for (const auto& file : files) {
            if (file.fix.empty()) {
                continue;
            }
            auto said =
                std::format("{}: {}. Nothing in it is followed: {}", file.path, file.why, file.fix);
            // A `.claude` that links to nothing is that for the rules, the roles and the skills.
            if (!std::ranges::contains(warnings_, said)) {
                warnings_.push_back(std::move(said));
            }
        }
    };
    tell_unread(project->instructions.listed());
    tell_unread(project->roles.problems);
    tell_unread(project->skills.problems);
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
    open_transcript();
    facts_->read_with(std::make_unique<GitTrees>(
        (scratchpad_ ? scratchpad() : scratch_dir_) / ".trees", harness_owner()));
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
            run_within(kCommandTimeout),
            blocking_.get_executor(),
            heavy_.get(), // a worktree's setup waits for a heavy slot like any build
            &secret_env_, // no provider key in its setup
            // The guard and lol.db know it, as every tool's: a kill -9 leaves none of it running.
            tools::SpawnHooks{
                .on_spawn = [this](pid_t pgid,
                                   std::string_view cmd) { return on_spawn(pgid, cmd); },
                .on_exit = [this](std::uint64_t token) { on_exit(token); }},
            [this] { return scrubber_.operator->(); },
            run_within(kSetupTimeout));
    }
    auto helpers = make_helpers();
    if (!helpers) {
        return std::unexpected(std::move(helpers.error()));
    }
    compactors_.push_back(std::move(helpers->compactor));
    judge_ = std::move(helpers->judge);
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
            // On the blocking pool: the goal and the plan's place are copies, each under its lock.
            .learned =
                [this] {
                    const auto run = unfinished();
                    return learned_so_far(
                        repo_root_, cwd_, facts_->plan().dir, run ? run->goal : std::string{});
                },
            .scrubber = [this] { return scrubber_.operator->(); }});
    // A merge of the run's PRs: the worktrees stacked on it move onto its base. The hand-over and
    // status.yml read the ledger on main's strand.
    facts_->ledger().set_on_merged(
        [hive = std::weak_ptr<agent::Hive>(hive_)](const agent::PrEntry& entry) {
            if (const auto live = hive.lock()) {
                live->merged(entry);
            }
        });
    listen_for_news();
    tools::forge::watch_reviews_again(
        {*gh_, io_.get_executor(), main_tools_.toolbox->reminders("main")}, reviews_);
    if (auto_staff_on_ && staff_board_->wants_picks()) {
        ask_picks();
    }
    return {};
}

void Session::open_scratchpad() {
    auto pad = config::Scratchpad::open(paths_.scratchpads,
                                        config::scratchpad_name(session_id_, paths_.lol_dir()));
    if (!pad) {
        log::warn("scratchpad: {}", pad.error().message); // none: the prompt names none
        return;
    }
    // A SIGTERM to the REPL or a kill -9 ends lol before its destructor: the guard deletes it then.
    if (guard_) {
        if (auto told = guard_->remove_at_exit(pad->path(), pad->fd()); !told) {
            log::warn("guard: {}", told.error());
        }
    }
    scratchpad_.emplace(std::move(*pad));
}

std::filesystem::path Session::scratchpad() const {
    return scratchpad_ ? scratchpad_->path() : std::filesystem::path{};
}

void Session::stop_agents() {
    block_on([](agent::Hive& hive) -> asio::awaitable<void> { co_await hive.shutdown(); }(*hive_));
}

void Session::start_background() {
    background_ =
        std::make_unique<BackgroundTasks>([this](std::string_view task, std::string_view err) {
            log::warn("{}: {}", task, err);
            if (!launch_.run.headless) { // a script has no use for it
                fanout_.on_notice(std::format("{} failed: {}", task, err));
            }
        });
    // At the start and every 24 h while lol lives; exit stops it, a VACUUM included. Not at once:
    // its claim on the day writes lol.db just as the first message is saved there.
    background_->start_periodic(
        "maintenance",
        std::chrono::duration_cast<std::chrono::milliseconds>(store::Maintenance::kEvery),
        maintenance_task(paths_, store::system_now(), [this] { return scrubber_.operator->(); }),
        kMaintenanceAfter);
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
        stop_look_.request_stop();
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

std::vector<std::string> Session::still_running() const {
    auto out = agents();
    for (auto& task : tasks_.list()) {
        if (task.running) {
            out.push_back(std::move(task.description));
        }
    }
    for (const auto& url : gh_->state().in_review()) {
        out.push_back(std::format("waiting for a review of #{}", url.substr(url.rfind('/') + 1)));
    }
    return out;
}

void Session::in_review(const tools::forge::InReview& pr) {
    auto& ledger = facts_->ledger();
    const auto number = static_cast<int>(pr.pr);
    // Another repository can have the same number.
    if (const auto known = ledger.find(number);
        known && (known->url.empty() || known->url == pr.url)) {
        ledger.note_review(number, pr.state == tools::forge::kWaitsForReview);
        if (pr.state == "merged" || pr.state == "closed") {
            ledger.upsert({.number = number, .head_sha = pr.head_sha, .state = pr.state});
        }
    }
    if (!pr.said.empty()) {
        fanout_.on_notice(pr.said);
    }
}

std::expected<std::string, std::string> Session::mail(std::string_view to, std::string_view text) {
    if (!text.empty() && (to == "main" || to == "all")) {
        staff_board_->heard(text); // main reads it like a queued line
        const std::scoped_lock lock(agent_mutex_);
        asked_to_remove_.typed(text);
    }
    auto sent = post_->send("user", to, text);
    if (sent) {
        ask_again_now();
    }
    return sent;
}

void Session::pause() {
    if (auto open = unfinished(); open && !open->paused) {
        open->paused = true;
        set_unfinished(std::move(open));
        save_work("paused");
    }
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

agent::CompactPolicy Session::autocompact() const {
    const std::scoped_lock lock(agent_mutex_);
    return autocompact_;
}

std::optional<std::int64_t> Session::compact_at(const agent::CompactPolicy& policy) const {
    const auto limits = hub_->known_limits(model());
    const agent::AgentSpec spec;
    return agent::compact_threshold(policy,
                                    limits.window > 0 ? limits.window : spec.window,
                                    agent::reply_room(limits, spec.max_tokens),
                                    limits.dear_from);
}

std::string Session::fuel() const {
    const auto reading = gauge_.reading(models_->provider_of(model()));
    return reading ? reading->label : std::string{};
}

std::string Session::account() const {
    const auto provider = models_->provider_of(model());
    const auto reading = gauge_.reading(provider);
    return reading && reading->account ? std::format("{} · {}", provider, reading->label)
                                       : std::string{};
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
    for (const auto pgid : running_after(groups, grace)) {
        (void)::kill(-pgid, SIGKILL);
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

} // namespace lol::app
