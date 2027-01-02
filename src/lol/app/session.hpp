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
#include "lol/app/auto_staff.hpp"
#include "lol/app/error.hpp"
#include "lol/app/guard.hpp"
#include "lol/app/help.hpp"
#include "lol/app/io_context.hpp"
#include "lol/app/kv_cache.hpp"
#include "lol/app/list_refresher.hpp"
#include "lol/app/live_scrubber.hpp"
#include "lol/app/loosened.hpp"
#include "lol/app/model_hub.hpp"
#include "lol/app/models.hpp"
#include "lol/app/new_hosts.hpp"
#include "lol/app/observers.hpp"
#include "lol/app/pulser.hpp"
#include "lol/app/run_board.hpp"
#include "lol/app/run_facts.hpp"
#include "lol/app/secret_env.hpp"
#include "lol/app/shell.hpp"
#include "lol/app/staffed_model.hpp"
#include "lol/app/startup.hpp"
#include "lol/app/tool_services.hpp"
#include "lol/app/toolbox.hpp"
#include "lol/app/transcript.hpp"
#include "lol/app/unfinished.hpp"
#include "lol/app/web_http.hpp"
#include "lol/app/worktree.hpp"
#include "lol/cli.hpp"
#include "lol/config/config.hpp"
#include "lol/config/keys.hpp"
#include "lol/config/refs.hpp"
#include "lol/config/scratchpad.hpp"
#include "lol/config/scrub.hpp"
#include "lol/guards/guards.hpp"
#include "lol/net/https_client.hpp"
#include "lol/prompt/library.hpp"
#include "lol/provider/fuel.hpp"
#include "lol/provider/net_transport.hpp"
#include "lol/provider/scores.hpp"
#include "lol/store/db.hpp"
#include "lol/store/paths.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/typed.hpp"
#include "lol/store/usage.hpp"
#include "lol/tools/code_index.hpp"
#include "lol/tools/forge/gh.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/mcp/config.hpp"
#include "lol/tools/mcp/manager.hpp"
#include "lol/tools/tasks.hpp"
#include "lol/tools/watch.hpp"
#include "lol/tools/web/search.hpp"
#include "lol/ui/pastes.hpp"
#include "lol/ui/report.hpp"

#include <termios.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_future.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace lol::app {

class RecordGate;

// Asks the user which session a bare `-r` resumes (newest first): its index, or why none.
using PickSession =
    std::function<std::expected<std::size_t, Error>(std::span<const store::Session>)>;

// How a session starts: the parsed flags and where lol was run.
struct Launch {
    cli::Run run;
    std::filesystem::path cwd;
    PickSession pick; // empty without a terminal: a bare `-r` then lists the choices
    std::optional<std::int64_t> resume_id{}; // exactly this session (/resume), whatever `run` says
    // The terminal's mode before lol changed it (the REPL): the process guard puts it back after a
    // kill -9. nullopt: the guard reads fd 0 itself.
    std::optional<termios> terminal{};
    // Hears the session too, from its first event on, beside the `ui` of Session::open.
    agent::Observer* link = nullptr;
    // Session::own_typed() of the one before it in this process.
    std::vector<std::int64_t> own_typed{};
    // What takes minutes while it opens, a line each before it begins: the checkout of a `-w`.
    // Nothing else shows yet that lol is at work. Empty: nobody hears it.
    std::function<void(std::string_view line)> says{};
};

// How a run or a plain line ended, mapped to lol's exit codes (contracts § 13).
struct Outcome {
    Exit exit = Exit::done;
    std::string report;
    // lol's own lines under that, each name in them as it is: whether the work is safe. Of a run
    // that was cut short a reader wants to know how far it came first, so what lol measured of it
    // stands above them.
    std::string below{};
    bool paused = false; // Esc stopped a run: the next plain line goes on with it
    // Esc stopped a plain line: that is over, and the next one is the next message (decision 027).
    bool interrupted = false;
    // The report stands, and the judge never called it met. Over for good, unless `blocked`.
    bool not_proven = false;
    // Of Exit::config: what the provider said, alone. `report` has what was done before it, too.
    std::string why{};
    // Only a person can fix it (payment, a refused key, a file it cannot read), and what it is.
    std::string blocked{};
    bool restart = false; // it is this machine's certificates: the report says how, then lol anew
    std::vector<agent::Question> asked{}; // Exit::input: what the run stopped to ask

    // An Esc, a signal or a cap ended it, and not its work.
    [[nodiscard]] bool cut_short() const { return paused || interrupted || exit == Exit::budget; }

    // Report and lines as a pipe and --json have them, and for what renders them as markdown: the
    // screen, and the page that reads the link.
    [[nodiscard]] std::string text() const;
    [[nodiscard]] std::string markdown() const;
};

// The composition root of one lol session: config, keys, lol.db, the network, the model hub,
// the tools (built-ins + MCP), the agent and its judge, compactor and hive. Everything here is
// owned by the session and released in reverse order; the io threads stop before anything they
// touch is destroyed.
//
// Five files define it: session.cpp opens and ends it, session_record.cpp is its row in lol.db
// (resume, saves), session_staff.cpp its models, its prompt and what is read again, session_run.cpp
// a run and session_run_end.cpp what one leaves.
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

    // One line of input (a message, `/goal …`, `/planx …`): prepares it and drives the agent
    // to the end (judged runs to a verdict). Blocks the calling thread, never an io thread.
    // A plain line while a run is unfinished() goes on with that run, its goal unchanged; `/goal`,
    // any other command and a skill replace it. Else it is a message, over however it ends; in a
    // headless run a goal, as nobody is there to say "go on" (decision 027).
    [[nodiscard]] Outcome run_line(const std::string& line);
    // The same for what is no command, whatever it starts with: a pasted log can start with a path.
    [[nodiscard]] Outcome run_text(const std::string& text);

    // The run in progress, or the one that Esc, an error, a cap or a crash left; never a plain
    // line. Any thread.
    [[nodiscard]] std::optional<Unfinished> unfinished() const;

    // Where the runs may ask the user (the REPL); nullptr = nowhere, so an `ask` ends the run
    // with exit 4 (decision 017).
    // Between runs.
    void ask_at(agent::Asker* asker) { asker_ = asker; }

    // Goes on with it when nobody typed anything: after a resume, when it is not paused.
    [[nodiscard]] Outcome continue_run();

    // Was this session taken up again (-c, -r, /resume)?
    [[nodiscard]] bool resuming() const { return launch_.resume_id || !launch_.run.resume.empty(); }

    // How a session that was taken up again had ended; nothing when its last run or message is not
    // over. Any thread.
    [[nodiscard]] std::optional<LastReport> last_report() const;
    // Keeps that for the next lol: a run or a message is over, `measured` is what the screen shows
    // below its report, `width` how wide.
    // Without `measured`: nothing ran, and `report` says why.
    void
    keep_report(std::string report, std::optional<ui::Report> measured = {}, std::size_t width = 0);

    // `waker` is called (any thread) when a background command, a `pr` wait or a subagent has
    // something for main and no run is in flight to hear it. run_wake() is the turn that hears
    // it; while a run is paused it does nothing, and the next line brings the news instead.
    void on_wake(std::function<void()> waker);
    [[nodiscard]] Outcome run_wake();

    // Esc: aborts the running turn or /compact and stops every subagent, also one whose run is
    // over (any thread). Background commands and `pr` waits go on. With no run in flight the next
    // one starts cancelled, until clear_cancel(): the caller clears it when it accepts a line.
    void cancel();
    void clear_cancel();

    // Leaving lol: cancels the run and ends every process group a tool started (TERM, then KILL
    // after `grace`), so a foreground command cannot hold the exit. Any thread.
    void stop_all(std::chrono::milliseconds grace = std::chrono::seconds{1});

    // Enter while the agent works: delivered at the next tool boundary.
    void queue(std::string text, std::string_view typed);

    // A `!` line of the user's has ended: what it did to a PR, GitHub is asked at the end of the
    // run. Any thread.
    void user_ran(std::string_view command);

    // ↑ on an empty prompt: takes the last queued line back, if the agent has not read it yet.
    [[nodiscard]] std::optional<std::string> recall();
    // How many queued lines the agent has not read. Any thread.
    [[nodiscard]] std::size_t queued() const;

    // Live subagents, and mail to one of them (or "main", "all") from the user. Any thread.
    [[nodiscard]] std::vector<std::string> agents() const;
    // What still works between two runs and ends with lol: subagents, and commands in the
    // background by what they do. Any thread.
    [[nodiscard]] std::vector<std::string> still_running() const;
    [[nodiscard]] std::expected<std::string, std::string> mail(std::string_view to,
                                                               std::string_view text);

    // Between runs: text the next run's model reads, without a turn of its own (`!cmd`).
    // Whether lol.db has it too.
    bool add_context(std::string text);

    // The sessions `/resume` offers here, newest first.
    [[nodiscard]] std::expected<std::vector<store::Session>, Error> recent();

    // Where there is none: the last sessions of directories that are gone, one of which may be this
    // one under an older name, each with what resumes it. Empty: none.
    [[nodiscard]] std::string of_gone_dirs();

    // Between runs: an unfinished run waits for the user's next line, after a resume too.
    void pause();
    // Can another session be opened here? Not once a newer lol has migrated lol.db; this one goes
    // on with it.
    [[nodiscard]] store::Result<void> opens_another();
    // Does another lol have that session open?
    [[nodiscard]] bool open_elsewhere(std::int64_t id) const;
    // Is a subagent running? Any thread.
    [[nodiscard]] bool agents_at_work() const;
    // Subagents and background commands still running.
    [[nodiscard]] std::vector<std::string> at_work() const;
    // The todo list and at_work(), as the next phase of a run is told.
    [[nodiscard]] std::string under_way();
    // The background commands that still run, by what they were described as.
    [[nodiscard]] std::vector<std::string> commands_at_work() const;
    // The same and the commands that have ended, how they did: for the judge.
    [[nodiscard]] std::vector<std::string> background_work() const;
    // Between runs: stops the subagents and waits, at most `limit`, until they spend no more.
    void halt_agents(std::chrono::milliseconds limit = std::chrono::seconds{5});

    // `/compact`, between runs; cancel() ends it. Refused once --max-cost is spent.
    [[nodiscard]] std::expected<void, std::string> compact_now();
    // `/autocompact N% | auto | off`, between runs: saved in lol.db for every session. The policy
    // as it now is.
    [[nodiscard]] std::expected<std::string, std::string> set_autocompact(std::string_view arg);

    // The tokens at which main compacts; nullopt = never (`off`). Any thread.
    [[nodiscard]] std::optional<std::int64_t> compact_at() const {
        return compact_at(autocompact());
    }

    // The same were `policy` set.
    [[nodiscard]] std::optional<std::int64_t> compact_at(const agent::CompactPolicy& policy) const;
    // The policy set. Any thread.
    [[nodiscard]] agent::CompactPolicy autocompact() const;

    // One line per MCP server. Any thread.
    // `/mcp`: the servers as their files say now, not as of the last step.
    [[nodiscard]] std::vector<std::string> mcp_status();

    // Main's checklist. Between runs.
    [[nodiscard]] const std::vector<tools::TodoItem>& todo() {
        return main_tools_.toolbox->state("main").todo;
    }

    // Repo commands and skills, for Tab; a command file added or edited since shows. Any thread.
    [[nodiscard]] std::vector<std::string> command_names();
    // The same with what each does, for /help. Any thread.
    [[nodiscard]] std::vector<FileCommand> file_commands();
    // The project has instruction files of its own.
    [[nodiscard]] bool has_instructions() const;

    // What the user should fix and lol worked around, one line each (a broken .mcp.json).
    [[nodiscard]] const std::vector<std::string>& warnings() const { return warnings_; }

    // True the first time `key` is asked about on this machine.
    [[nodiscard]] bool once(std::string_view key);

    // True once for a run here that a lol left without an end: the previous session's, or that of
    // the one resumed.
    [[nodiscard]] bool stopped_unexpectedly();

    // Totals per model since `since`, deleted sessions included. Any thread.
    [[nodiscard]] std::expected<std::vector<store::UsageTotal>, std::string>
    usage_since(store::TimePoint since);

    // A line the user entered at the prompt, for ↑ in a later lol: stored after the next save, or
    // as the session closes.
    void typed(std::span<const ui::Pastes::Piece> line);
    // Those entered in this repository in other lols, newest first.
    [[nodiscard]] std::vector<std::vector<ui::Pastes::Piece>> typed_before();
    // The rows of the lines this process stored: its prompt's history has them.
    [[nodiscard]] std::vector<std::int64_t> own_typed();

    // What the open run used before now, for the board that shows it from here on; nothing without
    // one, or when `line` begins another. Between two runs.
    [[nodiscard]] Earlier earlier(std::string_view line = {});

    // What is left at the main model's provider ("82% left"); empty without a reading. Any thread.
    [[nodiscard]] std::string fuel() const;
    // What its account itself says is left ("router · pool 4/5 ready", "openrouter · $41.70 of $50
    // left"); empty where it says nothing. Any thread.
    [[nodiscard]] std::string account() const;

    // The compact role's model. Any thread.
    [[nodiscard]] std::string compact_model() const { return staff_board_->model_for("compact"); }

    // Every role's model. Any thread.
    [[nodiscard]] agent::Staff staff_now() const { return staff_board_->current(); }

    [[nodiscard]] std::int64_t id() const { return session_id_; }

    // The secret this session's model calls are keyed with (RT1); empty before open_agent().
    [[nodiscard]] const std::string& session_secret() const { return session_secret_; }

    // The main model's ref. Any thread.
    [[nodiscard]] std::string model() const;

    // `/effort`, for the model calls. Any thread.
    [[nodiscard]] ModelHub& hub() { return *hub_; }

    [[nodiscard]] Models& models() { return *models_; }

    // For the list of `/model`: what the catalog knows of a listed model, what the provider's
    // account page said last, and how capable the models are (no scores when Epoch's index is not
    // here within a second).
    [[nodiscard]] std::optional<provider::ModelInfo> model_info(std::string_view provider,
                                                                std::string_view model) const {
        return catalog_->find(provider, model);
    }

    [[nodiscard]] std::optional<provider::FuelReading>
    account_reading(std::string_view provider) const {
        return gauge_.reading(provider);
    }

    [[nodiscard]] provider::ScoreIndex scores();

    // `/model`, between runs only, on the thread that calls run_line or while it is idle:
    // every role runs on `ref` from the next line on, and it becomes the default of later
    // sessions (lol.db). On an error the session keeps its model.
    [[nodiscard]] std::expected<void, Error> switch_model(const std::string& ref);

    [[nodiscard]] const std::filesystem::path& cwd() const { return cwd_; }

    [[nodiscard]] const std::filesystem::path& repo_root() const { return repo_root_; }

    [[nodiscard]] const config::Scrubber& scrubber() const { return *scrubber_; }

    // The first line of `text`, at most `max` bytes, without secrets. Scrubbed before it is cut:
    // what is left of a key at the edge is not known as one.
    [[nodiscard]] std::string scrubbed_line(std::string_view text, std::size_t max = 160) const;

    [[nodiscard]] Ledger& ledger() { return *ledger_; }

    // Who does what when lol picked models; empty when main does it all. Any thread.
    [[nodiscard]] std::string staff_line() const { return staff_board_->summary(); }

    // For calls beside a run (the pulse).
    [[nodiscard]] agent::Model& model_calls() { return *staffed_; }

    // The price of a usage on a model ref, when the catalog knows it (never a fake 0).
    [[nodiscard]] std::optional<double> price(std::string_view model_ref,
                                              const provider::Usage& usage) const;
    // A model ref's context window in tokens, as far as the catalog knows; 0 = unknown.
    [[nodiscard]] std::int64_t context_window(std::string_view model_ref) const;
    // That, and whose accounts serve it behind a gateway.
    [[nodiscard]] RunBoard::Served served(std::string_view model_ref) const;

    [[nodiscard]] Fanout& observers() { return fanout_; }

    // How far the run is, by what it did.
    [[nodiscard]] std::shared_ptr<const RunFacts> facts() const { return facts_; }

    // What each role runs on now. Any thread.
    [[nodiscard]] agent::Staff staff() const { return staff_board_->running(); }

    // Before a run: lol's picks, once per main model, and what set_models changed for the session
    // since the last one. run_line() does it, too.
    [[nodiscard]] std::expected<void, Error> adopt_staff();

    [[nodiscard]] store::Db& db() { return *db_; }

    [[nodiscard]] boost::asio::io_context& io() { return io_; }

    // The user types and no run goes on: the first request will find its connection open.
    void typing();

    // Ends every background agent and waits for it. No run may start afterwards.
    void stop_agents();

    // --max-cost was reached, by any agent.
    [[nodiscard]] bool over_budget() const { return over_budget_; }

    // Whether lol.db has how the last run ended; tried again when it did not fit then.
    [[nodiscard]] bool keep_end();

    // Ends the background tasks: the daily maintenance stops at once, a VACUUM in flight too.
    void finish_background();

    // Of every command this session runs itself, the REPL's `!cmd` included. That one is the user's
    // own, so it gets their whole environment; for the others see harness_owner().
    [[nodiscard]] CommandOwner command_owner();

    // Of what runs for the project (git and its hooks, a worktree's setup, a command file's
    // `!cmd`): it gets no provider key.
    [[nodiscard]] CommandOwner harness_owner();

    // On a strand of its own: several threads run io_. Where `task` races two waits (`||`,
    // cancel_after), both can end on other threads, and the task resume, while this thread is
    // still setting the race up.
    template <class T>
    std::future<T> start(boost::asio::awaitable<T> task) {
        return boost::asio::co_spawn(
            boost::asio::make_strand(io_), std::move(task), boost::asio::use_future);
    }

    template <class T>
    T block_on(boost::asio::awaitable<T> task) {
        return start(std::move(task)).get();
    }

private:
    explicit Session(Launch launch);

    [[nodiscard]] std::expected<void, Error> open_store();
    [[nodiscard]] std::expected<void, Error> open_config();
    // tools::Services hooks: every process group a tool starts, recorded in lol.db (the next start
    // reaps it after a crash) and told to the guard (kill -9 of this lol).
    std::uint64_t on_spawn(pid_t pgid, std::string_view cmd) noexcept;
    void on_exit(std::uint64_t token) noexcept;
    void probe_repo();
    // Whether pr and pr_write work here (forge_available), and lol.db told for the next start.
    [[nodiscard]] bool ask_forge();
    // What the start asked git and gh, in before the first request; the prompt waits for neither.
    // False: an Esc or the exit ended the wait, and the run it was for does not start.
    [[nodiscard]] bool settle_probes();
    [[nodiscard]] std::expected<void, Error> open_net();
    [[nodiscard]] std::expected<void, Error> choose_models();
    [[nodiscard]] std::expected<void, Error> open_tools();
    // The search backend config_ names.
    [[nodiscard]] std::expected<std::unique_ptr<tools::web::SearchBackend>, std::string>
    make_search();
    [[nodiscard]] std::expected<void, Error> open_agent(agent::Observer* ui);

    // Who works beside main in a run.
    struct Helpers {
        std::unique_ptr<agent::Judge> judge;
        std::unique_ptr<agent::Compactor> compactor;
    };

    // What is built for one staff, and rebuilt when /model or set_models changes it.
    struct Crew {
        std::string system;
        agent::Environment env; // what `system` was rendered with
        Helpers helpers;
    };

    // One run, ready to go: what the model is told, and what the judge holds it to.
    struct Work {
        std::string prompt;
        Unfinished run;
        bool wake = false;  // run_wake(): never takes the place of an unfinished run
        bool plain = false; // a plain line: no run, so nothing of it is left to go on with
    };

    struct Running; // one of them, at work
    struct GateBefore;
    struct PendingGate;
    [[nodiscard]] Outcome run(Work asked);
    // Its parts, in the order they come. First the bill, the staff and what the run was before.
    void open_run(Running& now);
    // What main starts with: the prompt and the environment, or what is new in them.
    [[nodiscard]] agent::AgentSpec spec_for(const Running& now);
    // Main takes the conversation, and cancel() finds it. An Outcome: it does not start, and what
    // it was asked is kept for the next line.
    [[nodiscard]] std::optional<Outcome> take_up(Running& now, agent::Agent& agent);
    // The run is at work from here on, for lol.db too.
    void note_start(Running& now);
    // Main works until the judge says met; a run without one, until its turn ends.
    boost::asio::awaitable<agent::RunResult> drive(Running& now,
                                                   agent::Agent& agent,
                                                   agent::Observer& observer,
                                                   RecordGate& tools,
                                                   std::string prompt);
    // The agent has ended: what it was `asked` stays in the conversation, then the next three.
    [[nodiscard]] Outcome end_run(Running& now,
                                  const agent::Agent& agent,
                                  const RecordGate& tools,
                                  const std::string& asked,
                                  const agent::RunResult& result);
    [[nodiscard]] Outcome
    outcome_of(const Running& now, const agent::RunResult& result, bool closing) const;
    // `recorded`: it came as far as to change something. `closing`: nothing waits for git.
    void store_end(const Running& now,
                   const agent::RunResult& result,
                   const Outcome& out,
                   bool recorded,
                   bool closing);
    // Lol's own lines under the report: what is not committed, not pushed, left on the disk.
    void tell_left(const Running& now, Outcome& out);

    [[nodiscard]] bool begun(const Running& now) const;
    // What it did in every lol that worked on it.
    [[nodiscard]] SoFar so_far(const Running& now) const;
    // The run as lol.db keeps it, neither paused nor asked. Without the commit it stopped at.
    [[nodiscard]] Unfinished as_it_stands(const Running& now, std::vector<std::string> gaps) const;
    // Kept so while it works: a crash leaves it unfinished and not paused.
    void mark(Running& now, const std::vector<std::string>& gaps);
    // What its changes are measured from, and what it did to them, a row each: the judge weighs
    // these, and the report names them. The checks it loosened (09 § No gate loosening), whom the
    // code talks to now, and its commits that stayed here, unless the user wants them to.
    [[nodiscard]] RunStart run_start(const Running& now) const;
    [[nodiscard]] boost::asio::awaitable<agent::JudgedChange> judged_change(const Running& now);
    [[nodiscard]] boost::asio::awaitable<std::string> unpushed(const Running& now);
    // The report of a run that stopped to ask. `said`: what it reported before that.
    [[nodiscard]] static std::string asks_report(const std::vector<agent::Question>& asked,
                                                 std::string_view how_to_answer,
                                                 std::string_view said = {});
    // What every run checks before anything is prepared; an Outcome = do not start.
    [[nodiscard]] std::optional<Outcome> refuse_run();
    [[nodiscard]] Outcome run_input(const std::string& line,
                                    agent::Invocation invocation,
                                    const agent::imports::CommandCatalog& commands);
    // The user wrote, or picked a model: what is out of fuel until a time is asked once more now
    // (02 § Fuel). Any thread.
    void ask_again_now();
    // The ref a command file's `model:` names, else the main model and a notice.
    [[nodiscard]] std::string command_model(const std::string& named);
    void set_unfinished(std::optional<Unfinished> run);
    // The plain line at work, for lol.db; empty once it is over.
    void set_message(std::string line);
    // The plain line is over; when something cut it off, the conversation says so.
    void end_message(std::optional<CutOff> by);
    // How a judged run is done, when the conversation holds it no more: an older lol had it in the
    // system prompt, and its summaries have none. Else empty.
    [[nodiscard]] std::string lost_rules(const Unfinished& run) const;
    // Marks where the bill of a run that starts now begins.
    void begin_bill(SoFar& run);
    [[nodiscard]] Earlier earlier_of(const SoFar& run);
    void keep_plan_status();
    // A run of `goal` is done: a plan it wrote and did not build is what /feature alone builds.
    void note_plan(std::string_view goal);
    // That plan's directory from the repo root, `docs/plans/…/101-x/`; empty without one.
    [[nodiscard]] std::string plan_to_build() const;
    // Keeps what main's last request had before the conversation (sent_).
    void note_sent(const agent::Agent& main, const std::string& model);
    // A key that lol learned since main was last sent something goes out no more, whatever the
    // vendor has cached: not in the prompt, nor in what main was told of it.
    void mask_sent();
    // unfinished() and the todo list as lol.db keeps them, keys scrubbed.
    [[nodiscard]] WorkState work_state();
    // Stores work_state() with the session, and its status when given.
    void save_work(std::string_view status = {});
    // Stores the lines typed since the last save (under db_mutex_), in a transaction of their own:
    // a full disk undoes a whole one, and a line must never cost what was saved before it.
    void store_typed();

    // Called when something arrives for main; tells the waker unless a run hears it.
    void news();
    // A PR begins to wait for a person's review, or no longer does: for the ledger, and a line on
    // the screen where main does not hear of it. Any thread.
    void in_review(const tools::forge::InReview& pr);
    void listen_for_news();

    [[nodiscard]] std::expected<Helpers, Error> make_helpers();
    [[nodiscard]] std::expected<Crew, Error> crew_for(const agent::Staff& staff, std::string brief);
    // What the system prompt says of the checkout and of `staff`: the start's own look at git the
    // first time, a new one after.
    [[nodiscard]] agent::Environment environment_for(const agent::Staff& staff, std::string brief);
    // Builds system_ when the start, which does not wait for git, has left it empty.
    [[nodiscard]] std::expected<void, Error> ready_system();
    // The session's scratchpad, a new directory; none (logged) when lol-<uid> is not ours.
    void open_scratchpad();
    // Its path; empty when there is none.
    [[nodiscard]] std::filesystem::path scratchpad() const;
    // What this session's summaries replaced, in the scratchpad; on a resume written again there.
    void open_transcript();
    // Main's part of it anew, from lol.db. `with_current`: the stored messages too, which a
    // compaction is about to replace. Any thread; it blocks on the disk.
    [[nodiscard]] std::expected<void, std::string> write_transcript(bool with_current);
    // agent::KeepReplaced, for every compactor.
    [[nodiscard]] boost::asio::awaitable<std::string> keep_replaced(std::string agent,
                                                                    provider::Messages replaced);
    // The system prompt for `project` with the environment of the one in use, keys scrubbed.
    [[nodiscard]] std::expected<std::string, Error> system_for(const agent::ProjectContext& project,
                                                               const agent::Environment& env) const;

    // Hot reload (docs/idea/08 § When a change takes effect).
    // The project now: its commands read again when their files changed. Any thread.
    [[nodiscard]] std::shared_ptr<const agent::ProjectContext> project();
    // At a run's start: what changed on disk since the last one (instructions, skills, roles,
    // commands; ~/.lol/config.toml) is read again, and system_ replaced only when its bytes
    // differ.
    void reload_at_run_start();
    void tell_no_prs(bool judged);
    // The same without the config, at a summary of main's, on the pool: the cached part of the
    // prompt that main goes on behind. Empty when that failed: it stays.
    [[nodiscard]] boost::asio::awaitable<std::string> system_at_summary();
    // Main's instruction edits are watched from here.
    void read_files(bool config);
    // `new_keys`: the config brought keys, so the system prompt is rendered again to mask them.
    void reload_project(bool new_keys);
    // True when a config was read and its keys are known to the scrubber now.
    [[nodiscard]] bool reload_config();
    // Gate commands, secret env names and search: what tools read on every call, so set only while
    // no subagent works; else at a later run start.
    void apply_tool_settings();
    // Before each model request of main, off its strand: MCP config, and as reminders news_ and
    // the instruction files edited during the run.
    void at_main_step();
    // The MCP servers again when a file that names them changed. With step_mutex_ held.
    void reload_mcp();
    // Two lols in one checkout take each other's changes for their own, and one's `git switch`
    // moves the other's branch: main and the user are told of each run another lol has open here,
    // once a run. The later of the two is told to move out. At main's step, step_mutex_ held.
    void tell_of_others();
    // Auto staff's picks for the base main model, asked for once: as the session opens, so that the
    // lists come in while the user types, else when a run wants them.
    void ask_picks();
    // Those picks, once they are there. `wait`: a moment for them, once per question.
    [[nodiscard]] std::optional<agent::StaffPicks> take_picks(bool wait);
    // At main's steps: picks that came after its run began go to the roles they are for, and main
    // is told who does what. False: none came.
    bool adopt_late_picks();
    // Moves the session to `staff`: the next run and the agents it spawns use it. Background
    // agents already running finish on what they started with.
    void install(Crew crew, agent::Staff staff);
    void open_staff();
    // The default of later sessions; `just` = with every role on it.
    [[nodiscard]] std::expected<void, std::string> save_default(const std::string& model,
                                                                bool just);
    // In the background, when nobody else is at it.
    void refresh_list(const std::string& provider);
    [[nodiscard]] std::expected<void, Error> open_record();
    // The session `-c` / `-r` names here.
    [[nodiscard]] std::expected<store::Session, Error> choose_resumed();
    // Takes over the sessions this directory had under the name it had before, and says so.
    void adopt_moved();
    // Of the open session: which directory it works in. Under db_mutex_.
    void note_place();
    // `lol -c` from elsewhere in the repo goes on in the directory the session ran in, where its
    // history's relative paths point; when that is gone, main is told the directory changed.
    void follow_session_cwd(const store::Session& row);
    // `dir` resolved, when it is a directory of this repo itself: not outside it through a link,
    // nor in a checkout of its own inside it.
    [[nodiscard]] std::optional<std::filesystem::path>
    inside_repo(const std::filesystem::path& dir) const;
    // A resumed session's model that its provider lists no more: a request would only be a 404.
    [[nodiscard]] bool listed_no_more(const std::string& model);
    // The newest of `recent` that no other lol holds open; the newest when all are.
    [[nodiscard]] std::size_t first_not_held(std::span<const store::Session> recent);
    // The checked-out branch; empty outside a repo or detached.
    [[nodiscard]] std::string current_branch();
    // A resumed session goes on with its own model, unless -m names one.
    [[nodiscard]] std::expected<void, Error> resume_model(const std::string& model);
    static boost::asio::awaitable<std::expected<void, std::string>>
    compact_history(Session& s, provider::Messages& history);
    void start_background();
    // The first line typed names the session in the `-r` picker.
    void title_session(std::string_view line);
    // With the last run's end, when that could not be saved then. False = nothing was saved.
    bool save_history();
    // What a run leaves: the messages, the run state and its status, together. Says so if it
    // cannot.
    void save_end(std::string status);
    [[nodiscard]] Error scrubbed(Error error) const;
    // Launch::says, and the link.
    void say_opening(std::string_view line) const;
    // run_command as the worktree helpers take it. Owned by the session: an exit stops a git that
    // hangs, and the guard reaps it.
    [[nodiscard]] RunCommand run_within(std::chrono::milliseconds limit);
    // Appends what `history` holds past the saved prefix, keys scrubbed; when a compaction or an
    // extended last message changed that prefix, the stored messages are replaced (any thread;
    // under db_mutex_). `work` (work_state()) goes into the same transaction: a crash never leaves
    // a todo or done-when call in the transcript without what it set, nor messages beside a
    // sent_ that is another history's.
    // So does `status`, when given. False = nothing was saved, and the log says why.
    bool save_messages(const provider::Messages& history,
                       std::optional<WorkState> work = {},
                       std::string_view status = {});

    // main begins `call`: kept until its step is saved (WorkState::under_way).
    void note_under_way(const provider::ToolCall& call);
    // That step is over, or the run is.
    void none_under_way();
    // Keeps `row` for lol.db, and writes it at once unless saves fail already. Under db_mutex_.
    void record_usage(store::UsageRow row);
    // Writes `used_` and `title_`, in a transaction of their own; what fails stays for the next
    // time. Under db_mutex_.
    void save_due();
    // What the user is told when saving begins to fail, and when it works again: hours of work that
    // would be lost with lol went on without a word. Under db_mutex_; to be said without it.
    [[nodiscard]] std::optional<std::string> saving_news(const store::Result<void>& saved,
                                                         bool at_end = false);

    // lol.db is one thread at a time; usage arrives from io threads. Declared before everything
    // that locks it (spawned_, db_, the tools, the MCP servers), so it is destroyed after them: a
    // late on_exit never locks a dead mutex.
    std::mutex db_mutex_;
    std::map<std::uint64_t, pid_t> spawned_; // guarded by db_mutex_

    struct Used {
        store::UsageRow row;
        std::chrono::system_clock::time_point at;
    };

    // What lol.db has not taken yet, for after the next save; under db_mutex_.
    std::vector<Used> used_;
    std::string title_;
    // Lines not stored yet. A lock of its own, held for no call: the REPL's thread never waits for
    // lol.db to take a line. Taken after db_mutex_.
    std::mutex typed_mutex_;
    std::vector<std::string> typed_;

    Launch launch_;
    std::filesystem::path cwd_;
    std::filesystem::path repo_root_; // empty outside a git repo
    // Whose typed lines these are (typed_repo). Asked once, at the open: a worktree can be removed
    // while its session goes on, and then nothing says any more what it was of.
    std::string typed_repo_;
    std::filesystem::path scratch_dir_;

    // Before any member that starts a thread, as the guard is a fork; and so it closes last: its
    // pipe ends after every member that spawns is gone.
    std::string guard_error_;
    std::optional<ProcessGuard> guard_;
    std::string home_error_; // why ~/.lol stays open to others; logged once the log is open

    // Threads first in, last out of use: stopped in the destructor before members go.
    IoContext io_;
    Runners threads_{io_, std::clamp(std::thread::hardware_concurrency(), 2U, 4U)};
    // Disk, git, walks, index builds and scans (12-architecture): one thread a core, at least the
    // three processes repo_probe_ runs side by side at start, at most 8.
    boost::asio::io_context blocking_;
    Runners blockers_{blocking_, std::clamp(std::thread::hardware_concurrency(), 3U, 8U)};
    // status.yml writes, in order and off the agents' threads: a later state never loses to an
    // earlier one.
    boost::asio::strand<boost::asio::io_context::executor_type> plan_status_{
        boost::asio::make_strand(blocking_)};

    store::Paths paths_{};
    std::unique_ptr<store::Db> db_; // opened in open_store()
    std::optional<store::SessionLock> lock_;
    // The session's scratchpad (07 § Where): after the lock and the guard, so it goes before
    // either; deleted in the destructor, by the guard when lol dies before that.
    std::optional<config::Scratchpad> scratchpad_;
    std::optional<Transcript> transcript_; // none without a scratchpad
    std::int64_t saved_last_id_ = 0;       // saved_last_'s row
    Sent saved_sent_;                      // with the stored messages; guarded by db_mutex_
    // No stored message differs from the one that was sent (a masked key, a picture left out);
    // guarded by db_mutex_.
    bool saved_as_sent_ = true;
    std::int64_t session_id_ = 0;
    // The session's stored secret: every model call's session key is hashed from it and the
    // provider's host (RT1), so the row id, a path or a name never leaves the machine.
    std::string session_secret_;
    std::string cwd_moved_; // the reminder follow_session_cwd() leaves main; empty = none
    std::size_t saved_messages_ = 0;
    provider::Message saved_last_{}; // the last of them, as it was then
    std::string cut_off_;            // names the run stopped_unexpectedly() tells of; empty = none

    config::Config config_{};
    std::vector<config::Provider> providers_;
    std::unique_ptr<config::KeyResolver> keys_;
    LiveScrubber scrubber_;

    std::mutex keys_mutex_; // two renewals publish their snapshots of the keys in order
    std::string search_key_;
    SecretEnv secret_env_; // the env names of all of them

    std::unique_ptr<net::HttpsClient> http_client_;
    std::unique_ptr<provider::NetTransport> transport_;
    std::unique_ptr<DbKvCache> kv_cache_;
    provider::SystemClock clock_{test_clock_speed()};
    provider::FuelGauge gauge_;
    std::unique_ptr<provider::Catalog> catalog_;
    std::unique_ptr<Ledger> ledger_;
    std::unique_ptr<ModelHub> hub_;
    std::unique_ptr<ListRefresher> refresher_; // set once, right after hub_
    std::string main_model_;
    std::unique_ptr<Models> models_;
    std::optional<Prewarm> prewarm_; // after http_client_: its end cancels a warm in flight
    agent::Asker* asker_ = nullptr;

    std::unique_ptr<NetWebHttp> web_http_;
    std::unique_ptr<NetWebHttp> mcp_http_;
    std::unique_ptr<tools::web::SearchBackend> search_;
    std::unique_ptr<tools::forge::ProcessGhRunner> gh_;
    tools::TaskTable tasks_;
    tools::PathLocks locks_;
    std::unique_ptr<tools::Services> tool_services_;
    std::unique_ptr<tools::mcp::Manager> mcp_;
    std::unique_ptr<tools::CodeIndex> code_index_; // asks mcp_
    std::vector<std::string> warnings_;
    std::unique_ptr<tools::FileWatch> mcp_watch_; // under step_mutex_

    // One tier's tools (contracts § 3c): what its agents see, and what runs the calls.
    struct ToolTier {
        tools::Registry registry;
        std::unique_ptr<tools::LocalExecutor> executor;
        std::unique_ptr<RegistryToolbox> toolbox;
    };

    std::unique_ptr<HeavyQueue> heavy_;
    std::unique_ptr<PageReader> page_reader_;

    ToolTier main_tools_;
    ToolTier read_only_tools_;
    std::unique_ptr<ProcessShell> shell_;
    std::unique_ptr<ProcessShell> probe_shell_; // repo_probe_'s: gives up on a hung git soon
    std::stop_source stop_commands_;            // ends what command_owner() runs
    std::stop_source stop_look_; // ends the look at the files after a run; under agent_mutex_

    // What the checkout loosened before the run, which its report leaves out (09 § No gate
    // loosening). The one slow read of a large diff, so it goes on beside the first request.
    struct GateBefore {
        std::string commit;                 // what it was compared with
        std::optional<Loosened> loosened{}; // nullopt: git did not answer
        std::optional<Hosts> hosts{};       // the user's own uncommitted ones
    };

    // What the parts of run() share. run() declares it first: the tools, the observer and the agent
    // hold references into it, and it is gone after all of them.
    struct Running {
        explicit Running(Work asked) : work(std::move(asked)), goal(work.run.goal) {}

        // The goal as it stands: what the user typed while the run worked is part of it, and an
        // agent knows only the lines of its own run.
        [[nodiscard]] agent::Pins pins() const;

        // News about a run that stopped does not end that run: its status stays what it was.
        [[nodiscard]] bool aside() const { return work.wake && before_run; }

        std::chrono::system_clock::time_point began = std::chrono::system_clock::now();
        std::chrono::steady_clock::time_point at_work_since = std::chrono::steady_clock::now();
        Work work;
        std::optional<Unfinished> before_run{}; // as it stood when this one came
        agent::Goal goal;
        std::string model{};
        // It goes with the run until that is done, however often it stops. Empty: the session's.
        std::string own_model{};
        agent::Report reported{}; // stored with the run
        bool at_work = false;     // its record is complete: what changes from here on is the run's
        GateBefore before{};
        // What the judge's evidence counts from; complete once the tools say recorded.
        agent::EvidenceCollector::Start started{};
        const agent::Asking* asking = nullptr; // both live in run(), once they are there
        const agent::Agent* main = nullptr;
        // On main's strand. "Like /feature": main loaded the prompt of a run, and its line is that
        // run's goal from there on (prompts/system.md § A run or a message).
        std::string loaded_run{};
        // The same, like its todo list: a PR the ledger learned of reaches status.yml at main's
        // next exchange, a judge round at once.
        std::vector<agent::PrEntry> ledger_seen{};
    };

    // What `/compact` must not lose, with no run in flight.
    [[nodiscard]] agent::Pins pins_between_runs();
    // Tells whoever shows or writes text of the keys there are now. A key renewed in the middle of
    // a run is as secret as the first one.
    void learn_keys();
    // Resolves the key of every provider and of `search`, used or not, and returns once each is
    // known or cannot be had: a file the agent reads can hold any of them, and until lol knows a
    // key it cannot redact it. After a moment the user is told whose it waits for. learn_keys()
    // comes next, before anything is written or sent.
    void fetch_keys(const std::vector<config::Provider>& providers,
                    const std::optional<config::Search>& search);

    struct PendingGate {
        explicit PendingGate(const boost::asio::any_io_executor& executor) : ready(executor, 1) {}

        boost::asio::experimental::concurrent_channel<void(boost::system::error_code)> ready;
        GateBefore value{}; // complete once `ready` holds its message
    };

    [[nodiscard]] std::shared_ptr<PendingGate> look_at_gate(ProcessShell& shell);

    // The checkout as the run finds it (contracts § 4), into `run` and to the tools, and what the
    // judge's evidence counts from. Complete before the run changes anything; `run` is untouched
    // when it throws.
    boost::asio::awaitable<agent::EvidenceCollector::Start>
    record_start(Unfinished& run,
                 std::shared_ptr<const guards::UserWork> last,
                 std::shared_ptr<PendingGate> gate,
                 GateBefore& before);

    // A headless run gives up on a hung git soon; a person at the REPL can press Esc.
    [[nodiscard]] ProcessShell& run_shell() {
        return launch_.run.headless ? *probe_shell_ : *shell_;
    }

    // Can something started earlier write to the checkout while the model thinks?
    [[nodiscard]] bool others_may_write() const;
    // What bash must not lose; null when the user asked for a removal.
    [[nodiscard]] std::shared_ptr<const guards::UserWork> user_work() const;
    // The last record itself; null before the first.
    [[nodiscard]] std::shared_ptr<const guards::UserWork> recorded_work() const;
    // With the tools, as of now.
    void share_user_work(guards::UserWork work);

    struct RepoProbe {
        std::future<agent::Environment> environment;
        std::future<bool> forge;
        std::shared_ptr<PendingGate> gate; // headless only
    };

    RepoProbe repo_probe_;
    // main and its agents are offered pr and pr_write; once the first request went out, for good.
    std::atomic<bool> forge_{false};
    std::optional<bool> forge_before_; // the answer at the last start here; nullopt: never asked

    prompt::Library library_;
    agent::imports::Roots roots_;
    // The project's snapshots: a reader keeps the one it took. reload() at run starts only, on
    // the run's thread.
    std::unique_ptr<agent::LiveProject> live_;
    tools::FileWatch config_watch_; // ~/.lol/config.toml, the same
    std::filesystem::path config_path_;
    std::mutex roles_mutex_;       // a spawn on any agent's strand asks
    tools::FileWatch roles_watch_; // under roles_mutex_
    std::mutex step_mutex_;
    agent::imports::InstructionEdits edits_; // under step_mutex_, and so are:
    MainKnows knows_;                        // of the run at work
    std::string news_; // what main's next step tells it of that part; a summary before it need not
    agent::Environment env_;             // what system_ was rendered with
    bool told_no_prs_ = false;           // the user, once
    std::unique_ptr<SkillIndex> skills_; // reads library_
    Fanout fanout_;
    std::shared_ptr<RunFacts> facts_; // fanout_'s first sink; the board reads it, too
    std::unique_ptr<agent::StaffBoard> staff_board_;
    std::optional<agent::StaffPicks> resumed_picks_;
    std::unique_ptr<AutoStaff> auto_staff_;
    std::future<agent::StaffPicks> picking_; // under step_mutex_, and so is:
    std::string picking_for_;                // its main model
    std::chrono::milliseconds picks_wait_{}; // what is left of the wait for them
    bool looked_for_others_ = false;         // in this run; under step_mutex_, and so is:
    std::set<std::int64_t> told_of_;         // the other lols' sessions
    std::unique_ptr<StaffedModel> staffed_;  // every agent's way to the hub
    std::unique_ptr<agent::PostOffice> post_;
    std::unique_ptr<agent::Ownership> ownership_;
    std::vector<std::unique_ptr<agent::Compactor>> compactors_; // the last is in use; a background
                                                                // agent may hold an earlier one
    std::unique_ptr<agent::Judge> judge_;
    agent::CommandLog commands_;
    std::optional<tools::UniqueFd> worktree_hold_; // lol -w: its worktree, held live
    std::unique_ptr<GitWorktrees> worktrees_; // null outside git; outlives hive_, which uses it
    std::shared_ptr<agent::Hive> hive_;       // set once, in open_agent
    std::string system_;                      // empty until the first run (ready_system)
    std::shared_ptr<agent::Mailbox> inbox_;
    // The conversation so far; each run builds a fresh Agent (its Goal and done_when are per
    // run) and restores this into it.
    provider::Messages history_;
    // What history_ was last sent behind, and that request without its messages: for the next
    // run and a /compact between two. Main's strand while a run works.
    Sent sent_;
    std::optional<provider::Request> last_request_;
    // Guards agent_ for cancel() from the UI thread, and main_model_ once the session is open.
    mutable std::mutex agent_mutex_;
    std::function<void()> stop_compacting_; // set while compact_now() waits
    agent::Agent* agent_ = nullptr;
    std::optional<Unfinished> unfinished_; // guarded by agent_mutex_
    std::string message_;                  // set_message()'s; guarded by agent_mutex_
    std::optional<LastReport> last_;       // guarded by agent_mutex_
    std::string plan_;                     // note_plan()'s; guarded by agent_mutex_
    tools::forge::ReviewsKept reviews_;    // of the lol before, for this one to go on with
    std::vector<std::string> under_way_;   // WorkState's; guarded by agent_mutex_
    // Of the current request, kept between two, where background agents still work, and stored: the
    // next plain line goes on with it. Guarded by agent_mutex_.
    std::shared_ptr<const guards::UserWork> user_work_;
    guards::RemovalAsked asked_to_remove_; // guarded by agent_mutex_; bash then refuses nothing
    // A queued line and what it asks for come and go together. Taken before agent_mutex_.
    std::mutex queue_mutex_;
    std::string end_status_;           // what its status is to be, when it is not
    std::string save_error_;           // why the last save did not fit; under db_mutex_
    agent::CompactPolicy autocompact_; // guarded by agent_mutex_
    std::function<void()> waker_;      // guarded by agent_mutex_
    // The goal of the run resumed from lol.db, while its provider is waited for from the start.
    std::optional<std::string> resumed_goal_; // guarded by agent_mutex_

    std::unique_ptr<BackgroundTasks> background_;

    // The flags last, together: spread among the members above, each one padded the class.
    bool resumed_model_gone_ = false; // the resumed session's model is listed no more
    bool titled_ = false;
    std::atomic<bool> compacted_{false}; // the history shrank: saved_messages_ no longer counts it
    bool tool_settings_due_ = false;     // apply_tool_settings() still has to run
    bool end_saved_ = true;              // the last run's end is in lol.db
    bool saved_all_ = true;        // the last save fit: lol.db has main's messages; under db_mutex_
    bool save_fails_ = false;      // no save fits, and the user was told; under db_mutex_
    bool resumed_ = false;         // unfinished_ came from lol.db: its run starts with a re-check
    bool cancelled_early_ = false; // cancel() came while the next run was still being prepared
    bool closing_ = false;         // stop_all() ran: no run starts any more
    bool auto_staff_on_ = false;   // on unless LOL_AUTO_STAFF=0
    std::atomic<bool> over_budget_{false};
};

} // namespace lol::app
