#pragma once

#include "lol/agent/commands.hpp"
#include "lol/agent/compact.hpp"
#include "lol/agent/context.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/loop.hpp"
#include "lol/agent/mailbox.hpp"
#include "lol/agent/ownership.hpp"
#include "lol/agent/run.hpp"
#include "lol/agent/staff.hpp"
#include "lol/agent/subagents.hpp"
#include "lol/agent/toolset.hpp"
#include "lol/app/error.hpp"
#include "lol/app/guard.hpp"
#include "lol/app/kv_cache.hpp"
#include "lol/app/model_hub.hpp"
#include "lol/app/observers.hpp"
#include "lol/app/shell.hpp"
#include "lol/app/startup.hpp"
#include "lol/app/toolbox.hpp"
#include "lol/app/web_http.hpp"
#include "lol/cli.hpp"
#include "lol/config/config.hpp"
#include "lol/config/keys.hpp"
#include "lol/config/refs.hpp"
#include "lol/config/scrub.hpp"
#include "lol/net/https_client.hpp"
#include "lol/prompt/library.hpp"
#include "lol/provider/net_transport.hpp"
#include "lol/store/db.hpp"
#include "lol/store/paths.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sessions.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/mcp/manager.hpp"
#include "lol/tools/tasks.hpp"
#include "lol/tools/web/search.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>

#include <atomic>
#include <expected>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace lol::tools::forge {
class ProcessGhRunner;
}

namespace lol::app {

// Asks the user which session a bare `-r` resumes (newest first): its index, or why none.
using PickSession =
    std::function<std::expected<std::size_t, Error>(std::span<const store::Session>)>;

// How a session starts: the parsed flags and where lol was run.
struct Launch {
    cli::Run run;
    std::filesystem::path cwd;
    PickSession pick; // empty without a terminal: a bare `-r` then lists the choices
};

// The outcome of one judged or plain run, mapped to lol's exit codes (contracts § 13).
struct Outcome {
    Exit exit = Exit::done;
    std::string report;
};

// What the configured providers serve now (cached 24 h).
struct ModelListing {
    std::vector<config::CatalogProvider> providers; // those that answered, in configured order
    std::vector<std::string> failed;                // `name: why` for the others
    std::vector<std::string> without_list; // of those, the endpoints that have no model list
};

// The composition root of one lol session: config, keys, lol.db, the network, the model hub,
// the tools (built-ins + MCP), the agent and its judge, compactor and hive. Everything here is
// owned by the session and released in reverse order; the io threads stop before anything they
// touch is destroyed.
class Session {
public:
    // Opens everything a run needs; an Error carries the exit code (2 for setup problems).
    [[nodiscard]] static std::expected<std::unique_ptr<Session>, Error> open(Launch launch,
                                                                             agent::Observer* ui);

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    Session(Session&&) = delete;
    Session& operator=(Session&&) = delete;
    ~Session();

    // One line of input (a goal, `/feature …`, `/planx …`): prepares it and drives the agent
    // to the end (judged runs to a verdict). Blocks the calling thread, never an io thread.
    [[nodiscard]] Outcome run_line(const std::string& line);

    // Esc: aborts the running turn (any thread).
    void cancel();

    // Leaving lol: cancels the run and ends every process group a tool started (TERM, then KILL
    // after `grace`), so a foreground command cannot hold the exit. Any thread.
    void stop_all(std::chrono::milliseconds grace = std::chrono::seconds{1});

    // Enter while the agent works: delivered at the next tool boundary.
    void queue(std::string text);

    // ↑ on an empty prompt: takes the last queued line back, if the agent has not read it yet.
    [[nodiscard]] std::optional<std::string> recall();

    // `/compact`.
    [[nodiscard]] std::expected<void, std::string> compact_now();

    [[nodiscard]] std::int64_t id() const { return session_id_; }

    // The main model's ref. Any thread.
    [[nodiscard]] std::string model() const;

    // `/model`, between runs only, on the thread that calls run_line or while it is idle.
    // `only`: that provider alone, so a slow one nobody named is not waited for. `wanted`: names
    // the caller will match; one the cached lists lack has the providers asked once more.
    [[nodiscard]] ModelListing list_models(std::string_view only = {},
                                           std::span<const std::string> wanted = {});
    // The provider a full ref names; empty when `text` is no full ref.
    [[nodiscard]] std::string provider_of(std::string_view text) const;
    // `opus`, `glm 5.4 from z.ai` or a full ref → `provider/model`; ties go to the profile in use.
    [[nodiscard]] std::expected<std::string, Error> match_model(std::string_view text,
                                                                const ModelListing& listing) const;
    // Every role runs on `ref` from the next line on, and it becomes the default of later
    // sessions (lol.db). On an error the session keeps its model.
    [[nodiscard]] std::expected<void, Error> switch_model(const std::string& ref);

    [[nodiscard]] const std::filesystem::path& cwd() const { return cwd_; }

    [[nodiscard]] const std::filesystem::path& repo_root() const { return repo_root_; }

    [[nodiscard]] const config::Scrubber& scrubber() const { return *scrubber_; }

    [[nodiscard]] Ledger& ledger() { return *ledger_; }

    [[nodiscard]] ModelHub& hub() { return *hub_; }

    // The price of a usage on a model ref, when the catalog knows it (never a fake 0).
    [[nodiscard]] std::optional<double> price(std::string_view model_ref,
                                              const provider::Usage& usage) const;

    [[nodiscard]] Fanout& observers() { return fanout_; }

    [[nodiscard]] const agent::Staff& staff() const { return staff_; }

    [[nodiscard]] store::Db& db() { return *db_; }

    [[nodiscard]] boost::asio::io_context& io() { return io_; }

    // Ends every background agent and waits for it. No run may start afterwards.
    void stop_agents();

    // --max-cost was reached, by any agent.
    [[nodiscard]] bool over_budget() const { return over_budget_; }

    // Waits for the startup tasks (maintenance) before exit.
    void finish_background();

    template <class T>
    T block_on(boost::asio::awaitable<T> task) {
        return boost::asio::co_spawn(io_, std::move(task), boost::asio::use_future).get();
    }

private:
    explicit Session(Launch launch);

    [[nodiscard]] std::expected<void, Error> open_store();
    [[nodiscard]] std::expected<void, Error> open_config();
    [[nodiscard]] CommandOwner command_owner(); // of every command this session runs itself
    void probe_repo();
    [[nodiscard]] std::expected<void, Error> open_net();
    [[nodiscard]] std::expected<void, Error> choose_models();
    [[nodiscard]] std::expected<void, Error> open_tools();
    [[nodiscard]] std::expected<void, Error> open_agent(agent::Observer* ui);
    // Refuses `model` under --max-cost when its price is unknown.
    [[nodiscard]] std::expected<void, Error> check_price(const std::string& model);

    // What is built for one staff, and rebuilt when /model or set_models changes it.
    struct Crew {
        std::string system;
        std::unique_ptr<agent::Judge> judge;
        std::unique_ptr<agent::Compactor> compactor;
    };

    [[nodiscard]] std::expected<Crew, Error> crew_for(const agent::Staff& staff);
    // Moves the session to `staff`: the next run and the agents it spawns use it. Background
    // agents already running finish on what they started with.
    void install(Crew crew, agent::Staff staff);
    // Before a run: what set_models changed for the session since the last one.
    [[nodiscard]] std::expected<void, Error> adopt_staff();
    [[nodiscard]] std::expected<void, Error> open_record();
    // The session `-c` / `-r` names here.
    [[nodiscard]] std::expected<store::Session, Error> choose_resumed();
    // A resumed session goes on with its own model, unless -m names one.
    [[nodiscard]] std::expected<void, Error> resume_model(const std::string& model);
    // `tool`, with the provider catalogs read first when a model name in its call is fuzzy.
    [[nodiscard]] agent::LocalTool with_catalog(agent::LocalTool tool);
    using ToolRun = decltype(agent::LocalTool::run);
    static boost::asio::awaitable<agent::CallOutcome>
    run_with_catalog(Session& s, ToolRun run, provider::ToolCall call, agent::CallContext ctx);
    static boost::asio::awaitable<ModelListing> list_on_pool(Session& s,
                                                             std::vector<std::string> wanted);
    [[nodiscard]] ModelListing list_once(std::string_view only);
    [[nodiscard]] std::vector<std::string> fuzzy_models(const boost::json::object& args) const;
    [[nodiscard]] std::string profile_in_use() const;
    void start_background();
    // The first line typed names the session in the `-r` picker.
    void title_session(std::string_view line);
    void save_history();
    [[nodiscard]] Error scrubbed(Error error) const;
    // Appends what `history` holds past the saved prefix, keys scrubbed; when a compaction or an
    // extended last message changed that prefix, the stored messages are replaced (any thread;
    // under db_mutex_).
    void save_messages(const std::vector<provider::Message>& history);
    // tools::Services hooks: every process group a tool starts, recorded in lol.db (the next
    // start reaps it after a crash) and told to the guard (kill -9 of this lol).
    std::uint64_t on_spawn(pid_t pgid, std::string_view cmd) noexcept;
    void on_exit(std::uint64_t token) noexcept;
    std::map<std::uint64_t, pid_t> spawned_; // guarded by db_mutex_

    Launch launch_;
    std::filesystem::path cwd_;
    std::filesystem::path repo_root_; // empty outside a git repo
    std::filesystem::path scratch_dir_;

    // Declared first, so it closes last: its pipe ends after every member that spawns is gone.
    std::optional<ProcessGuard> guard_;
    std::string guard_error_;

    // Threads first in, last out of use: stopped in the destructor before members go.
    boost::asio::io_context io_;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work_;
    boost::asio::thread_pool blocking_{3}; // the processes of repo_probe_, side by side
    std::vector<std::jthread> threads_;

    store::Paths paths_{};
    std::unique_ptr<store::Db> db_; // opened in open_store()
    std::optional<store::SessionLock> lock_;
    std::int64_t saved_last_id_ = 0; // saved_last_'s row
    std::int64_t session_id_ = 0;
    std::size_t saved_messages_ = 0;
    provider::Message saved_last_{}; // the last of them, as it was then
    bool titled_ = false;
    std::atomic<bool> compacted_{false}; // the history shrank: saved_messages_ no longer counts it

    config::Config config_{};
    std::vector<config::Provider> providers_;
    std::unique_ptr<config::KeyResolver> keys_;
    std::unique_ptr<config::Scrubber> scrubber_;
    std::string search_key_;

    std::unique_ptr<net::HttpsClient> http_client_;
    std::unique_ptr<provider::NetTransport> transport_;
    std::unique_ptr<DbKvCache> kv_cache_;
    provider::SystemClock clock_;
    provider::FuelGauge gauge_;
    std::unique_ptr<provider::Catalog> catalog_;
    std::unique_ptr<Ledger> ledger_;
    std::unique_ptr<ModelHub> hub_;
    std::string main_model_;
    agent::Staff staff_{};

    std::unique_ptr<NetWebHttp> web_http_;
    std::unique_ptr<tools::web::SearchBackend> search_;
    std::unique_ptr<tools::forge::ProcessGhRunner> gh_;
    tools::TaskTable tasks_;
    tools::PathLocks locks_;
    std::unique_ptr<tools::Services> tool_services_;
    std::unique_ptr<tools::mcp::Manager> mcp_;

    // One tier's tools (contracts § 3c): what its agents see, and what runs the calls.
    struct ToolTier {
        tools::Registry registry;
        std::unique_ptr<tools::LocalExecutor> executor;
        std::unique_ptr<RegistryToolbox> toolbox;
    };

    ToolTier main_tools_;
    ToolTier read_only_tools_;
    std::unique_ptr<ProcessShell> shell_;
    std::unique_ptr<ProcessShell> probe_shell_; // repo_probe_'s: gives up on a hung git soon
    std::stop_source stop_commands_;            // ends what command_owner() runs

    // Started by probe_repo(); each is taken once, a later need probes again.
    struct RepoProbe {
        std::future<agent::Environment> environment;
        std::future<bool> forge;
        std::future<std::string> start_commit; // headless only
    };

    RepoProbe repo_probe_;

    prompt::Library library_;
    std::unique_ptr<agent::ProjectContext> project_;
    Fanout fanout_;
    class Resolver;
    std::unique_ptr<Resolver> resolver_;
    std::unique_ptr<agent::StaffBoard> staff_board_;
    std::unique_ptr<agent::PostOffice> post_;
    std::unique_ptr<agent::Ownership> ownership_;
    std::vector<std::unique_ptr<agent::Compactor>> compactors_; // the last is in use; a background
                                                                // agent may hold an earlier one
    std::unique_ptr<agent::Judge> judge_;
    agent::CommandLog commands_;
    std::shared_ptr<agent::Hive> hive_; // set once, in open_agent
    std::string system_;
    std::shared_ptr<agent::Mailbox> inbox_;
    // The conversation so far; each run builds a fresh Agent (its Goal and done_when are per
    // run) and restores this into it.
    std::vector<provider::Message> history_;
    // Guards agent_ for cancel() from the UI thread, and main_model_ once the session is open.
    mutable std::mutex agent_mutex_;
    agent::Agent* agent_ = nullptr;
    bool cancelled_early_ = false; // cancel() came while the next run was still being prepared
    bool closing_ = false;         // stop_all() ran: no run starts any more
    std::mutex db_mutex_;          // lol.db is one thread at a time; usage arrives from io threads

    std::unique_ptr<BackgroundTasks> background_;
    std::atomic<bool> over_budget_{false};
};

} // namespace lol::app
