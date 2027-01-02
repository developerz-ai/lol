#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/user_work.hpp"
#include "lol/app/log.hpp"
#include "lol/app/loosened.hpp"
#include "lol/app/plan_handover.hpp"
#include "lol/app/plan_status.hpp"
#include "lol/app/record_gate.hpp"
#include "lol/app/redact.hpp"
#include "lol/app/session.hpp"
#include "lol/app/uncommitted_proof.hpp"
#include "lol/guards/guards.hpp"
#include "lol/tools/todo_list.hpp"
#include "lol/ui/format.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::app {

namespace fs = std::filesystem;
namespace asio = boost::asio;

namespace {

asio::awaitable<std::vector<agent::CheckFact>>
judge_checks(asio::awaitable<std::vector<CheckList::Check>> checks) {
    const auto now = co_await std::move(checks);
    co_return for_judge(now);
}

asio::awaitable<std::vector<std::string>> check_pins(std::shared_ptr<RunFacts> facts,
                                                     asio::any_io_executor pool) {
    co_await checks_now(facts, pool);
    co_return as_pins(facts->check_rows());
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

// The main agent's observer: everything goes to the session's fanout, and each completed tool
// exchange is checkpointed to lol.db, so a kill mid-run keeps what already happened on disk.
class Checkpointing final : public agent::Observer {
public:
    using Save = std::function<void(const provider::Messages&)>;

    using Judged = std::function<void(const agent::Verdict&)>;
    using Called = std::function<void(const provider::ToolCall&)>;

    // `called`: each tool call of main's.
    Checkpointing(agent::Observer& inner,
                  Save save,
                  std::function<void()> compacted,
                  Judged judged,
                  Called called)
        : inner_(inner)
        , save_(std::move(save))
        , compacted_(std::move(compacted))
        , judged_(std::move(judged))
        , called_(std::move(called)) {}

    void on_text(std::string_view agent, std::string_view delta) override {
        inner_.on_text(agent, delta);
    }

    void on_tool(std::string_view agent, const provider::ToolCall& call) override {
        if (agent == "main") {
            called_(call);
        }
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

    void on_judging(std::string_view model) override { inner_.on_judging(model); }

    void on_ask(std::string_view agent, std::string_view model) override {
        inner_.on_ask(agent, model);
    }

    void on_restart(std::string_view agent) override { inner_.on_restart(agent); }

    void on_notice(std::string_view text) override { inner_.on_notice(text); }

    void on_exchange(std::string_view agent, const provider::Messages& history) override {
        save_(history);
        inner_.on_exchange(agent, history);
    }

private:
    agent::Observer& inner_;
    Save save_;
    std::function<void()> compacted_;
    Judged judged_;
    Called called_;
};

// The run whose prompt this call loads: "feature" of `skill {"name": "feature add auth"}`.
std::string run_loaded_by(const provider::ToolCall& call) {
    const auto* name = call.name == "skill" ? call.args.if_contains("name") : nullptr;
    if (name == nullptr || !name->is_string()) {
        return {};
    }
    const std::string_view typed{name->get_string()};
    const auto word = typed.substr(0, typed.find(' '));
    return std::ranges::contains(agent::kRunCommands, word) ? std::string{word} : std::string{};
}

// Is `commit` HEAD or one before it?
asio::awaitable<bool> builds_on(agent::Shell& shell, fs::path cwd, std::string commit) {
    const auto r = co_await shell.run(std::format("git merge-base --is-ancestor {} HEAD", commit),
                                      std::move(cwd));
    co_return r && r->exit_code == 0;
}

// What a run stopped to ask, from the call that ended it. Empty: its last reply holds none.
asio::awaitable<std::vector<agent::Question>> asked_last(const provider::Messages& history) {
    const provider::Message* last = nullptr;
    for (const auto& message : history) {
        last = message.role == provider::Role::assistant ? &message : last;
    }
    if (last == nullptr) {
        co_return std::vector<agent::Question>{};
    }
    agent::Asking asking(
        nullptr,
        agent::AskMode::stop,
        {},
        [] { return false; },
        [](std::string_view text) { return std::string{text}; }); // it is stored without keys
    const auto tool = asking.tool();
    const auto calls = agent::tool_calls_of(*last);
    for (const auto* call : calls) {
        if (call->name == tool.def.name) {
            co_await tool.run(*call, agent::CallContext{});
        }
    }
    co_return asking.pending();
}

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

// The record before main's first turn. On the strand that an Esc is told on: one that came before
// is seen, a later one finds the slot filled.
void record_first(const auto& strand,
                  RecordGate& record,
                  const agent::Agent& main,
                  std::shared_ptr<asio::cancellation_signal> esc) {
    auto recorded = asio::co_spawn(
        strand,
        [](RecordGate& gate,
           const agent::Agent& agent,
           std::shared_ptr<asio::cancellation_signal> stop) -> asio::awaitable<void> {
            if (!agent.cancelled()) {
                const auto here = co_await asio::this_coro::executor;
                co_await asio::co_spawn(
                    here,
                    gate.ensure(),
                    asio::bind_cancellation_slot(stop->slot(), asio::use_awaitable));
            }
        }(record, main, std::move(esc)),
        asio::use_future);
    try {
        recorded.get();
    } catch (const boost::system::system_error&) { // each wait has its own code for an Esc
        if (!main.cancelled()) {
            throw;
        } // else the agent ends before its first request
    }
}

} // namespace

bool Session::add_context(std::string text) {
    agent::add_user_text(history_, std::move(text));
    return save_history();
}

void Session::ask_again_now() {
    ledger_->unpark(); // these first: who is refused at once parks anew
    fanout_.on_unpark();
    gauge_.ask_again();
}

void Session::queue(std::string text, std::string_view typed) {
    const std::scoped_lock queue(queue_mutex_);
    {
        const std::scoped_lock lock(agent_mutex_);
        asked_to_remove_.typed(typed);
    }
    staff_board_->heard(typed);
    inbox_->post(agent::Mail{.from = "user", .text = std::move(text), .note = typed.empty()});
    if (!typed.empty()) {
        ask_again_now();
    }
}

void Session::user_ran(std::string_view command) {
    facts_->user_ran(command);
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
        pins.rules = open->judged ? agent::run_rules(library_) : std::string{};
        pins.goal = std::move(open->goal);
        pins.done_when = std::move(open->done_when);
        pins.gaps = std::move(open->gaps);
        pins.decisions = decision_lines(open->decided);
    }
    pins.todo = todo();
    return pins;
}

std::string Session::lost_rules(const Unfinished& run) const {
    // How the prompts of `/goal` and `/feature` begin, and run_rules().
    const auto told = [](const provider::Message& message) {
        const auto text = provider::text_of(message);
        return text.contains("# /goal\n") || text.contains("# /feature\n");
    };
    return run.judged && std::ranges::none_of(history_, told) ? agent::run_rules(library_)
                                                              : std::string{};
}

void Session::end_message(std::optional<CutOff> by) {
    if (by) {
        agent::add_user_text(history_, cut_off_note(*by));
    }
    set_message({});
}

void Session::note_sent(const agent::Agent& main, const std::string& model) {
    if (!main.heard()) {
        return; // no request of its own went out: what the last run sent holds
    }
    const auto& prompt = main.spec().system;
    const auto& tail = main.system_tail();
    const auto at = main.sent_at(); // not now: the run may have waited since
    const std::scoped_lock lock(step_mutex_);
    knows_.took(main_tools_.toolbox->reminders("main")->empty());
    sent_ = Sent{.model = model,
                 .stable = prompt == sent_.prompt ? sent_.stable : agent::fnv1a(prompt),
                 .tail = tail,
                 .told = tail == sent_.tail ? sent_.told : std::string{},
                 .prefix = main.prefix(),
                 .at = at ? std::chrono::nanoseconds{at->time_since_epoch()}.count() : 0,
                 .prompt = prompt,
                 .known = knows_.known};
}

void Session::mask_sent() {
    bool any = false;
    for (auto* text : {&sent_.prompt, &sent_.known, &sent_.tail, &sent_.told}) {
        auto masked = scrubber_->scrub(*text);
        any = any || masked != *text;
        *text = std::move(masked);
    }
    if (!any) {
        return;
    }
    sent_.model.clear(); // nothing is cached of what goes out now
    sent_.stable = agent::fnv1a(sent_.prompt);
    provider::Messages masked;
    masked.reserve(history_.size());
    for (const auto& message : history_) {
        masked.push_back(scrub_message(message, *scrubber_));
    }
    history_ = std::move(masked);
    compacted_ = true; // the next save writes the masked ones in their place
}

asio::awaitable<std::expected<void, std::string>>
Session::compact_history(Session& s, provider::Messages& history) {
    try {
        const auto keep = agent::verbatim_budget(s.hub_->known_limits(s.model()).window);
        auto& compactor = *s.compactors_.back();
        // Asked as main last asked, tools and all, the summary reads the conversation from the
        // vendor's cache.
        auto summarised =
            s.last_request_
                ? co_await compactor.summarise(
                      history, *s.last_request_, s.pins_between_runs(), keep)
                : co_await compactor.summarise(history, s.system_, s.pins_between_runs(), keep);
        co_return std::move(summarised).transform_error([](agent::Failure why) {
            return std::move(why.message);
        });
    } catch (const std::exception& e) { // a throw would leave the wait beside it running
        co_return std::unexpected(std::string{e.what()});
    }
}

std::expected<void, std::string> Session::compact_now() {
    using Timer = asio::steady_timer;
    if (!settle_probes()) {
        return std::unexpected(std::string{"stopped"});
    }
    if (auto ok = ready_system(); !ok) { // the summary's request starts as the conversation's do
        return std::unexpected(ok.error().message);
    }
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
    auto waits = [](Session& s, provider::Messages& messages, std::shared_ptr<Timer> ends)
        -> asio::awaitable<std::expected<void, std::string>> {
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
    const auto sent = std::exchange(sent_, sent_.uncached());
    if (!save_history()) {
        history_ = std::move(history);
        compacted_ = rewrite;
        sent_ = sent;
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

std::shared_ptr<const guards::UserWork> Session::recorded_work() const {
    const std::scoped_lock lock(agent_mutex_);
    return user_work_;
}

std::shared_ptr<const guards::UserWork> Session::user_work() const {
    const std::scoped_lock lock(agent_mutex_);
    return asked_to_remove_.applied_to(user_work_);
}

std::shared_ptr<Session::PendingGate> Session::look_at_gate(ProcessShell& shell) {
    auto gate = std::make_shared<PendingGate>(io_.get_executor());
    asio::co_spawn(
        asio::make_strand(io_),
        [](ProcessShell& git, fs::path cwd) -> asio::awaitable<GateBefore> {
            auto commit = co_await agent::EvidenceCollector::start_commit(git, cwd);
            auto loosened = co_await loosened_since(git, cwd, commit);
            auto hosts = co_await hosts_since(git, std::move(cwd), commit);
            co_return GateBefore{.commit = std::move(commit),
                                 .loosened = std::move(loosened),
                                 .hosts = std::move(hosts)};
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
Session::record_start(Unfinished& run,
                      std::shared_ptr<const guards::UserWork> last,
                      std::shared_ptr<PendingGate> gate,
                      GateBefore& before) {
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
        found.hosts = co_await hosts_since(git, cwd_, commit);
        found.commit = commit;
    }
    const bool goes_on = !run.start_commit.empty();
    // What it committed before it stopped is its work, too. Commits since then are not, and a
    // rebase may have dropped the old start: then it counts from here. A run that was closed or
    // killed could not say where it stopped: its start holds while HEAD still builds on it.
    const auto still_there = run.stop_commit.empty()
                                 ? goes_on && co_await builds_on(git, cwd_, run.start_commit)
                                 : run.stop_commit == commit;

    // The last wait, before anything is noted in `run`: an Esc while lol copies leaves it as it
    // was. A run that goes on keeps what stood there before its first change.
    std::optional<DataBefore> data;
    if (run.so_far.data) {
        keep_copies(data_copies_dir(paths_.lol_dir()), run.so_far.copies);
    } else {
        data = co_await data_before(blocking_.get_executor(),
                                    data_copies_dir(paths_.lol_dir()),
                                    repo_root_.empty() ? cwd_ : repo_root_);
    }

    // A run that goes on keeps its own record, or its changes so far would pass for the user's; so
    // does news about one. What the user changed while it stood still is added.
    if (run.user_work) {
        agent::add_later(*run.user_work, user_work);
    } else if (last) {
        run.user_work = agent::carried(*last, std::move(user_work));
    } else {
        run.user_work = std::move(user_work);
    }
    run.user_work->as_of = as_of;
    if (goes_on && run.user_work->incomplete.empty()) {
        // What it changed before it stopped was not there before it.
        const auto own = [&had = *run.user_work](const auto& what) {
            return had.find(what.file) == nullptr;
        };
        if (found.loosened) {
            std::erase_if(found.loosened->rows, own);
            std::erase_if(found.loosened->floors, own);
        }
        if (found.hosts) {
            std::erase_if(*found.hosts, own);
        }
    }
    if (!still_there && !commit.empty()) {
        run.start_commit = std::move(commit);
        run.started_at = as_of;
    }
    run.stop_commit.clear();
    before = std::move(found);
    if (data) {
        run.so_far.data = std::move(data->files);
        run.so_far.copies = std::move(data->copies);
    }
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
    if (!settle_probes()) {
        return std::nullopt; // run() ends it as the Esc or the exit it saw
    }
    for (auto step : {&Session::adopt_staff, &Session::ready_system}) {
        if (auto ok = (this->*step)(); !ok) {
            const auto& e = ok.error();
            return Outcome{.exit = Exit::stopped,
                           .report = e.message + (e.fix.empty() ? "" : " (fix: " + e.fix + ")")};
        }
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
        text, {.kind = agent::Invocation::Kind::plain, .name = {}, .args = text}, now->commands);
}

Outcome Session::run_input(const std::string& line,
                           agent::Invocation invocation,
                           const agent::imports::CommandCatalog& commands) {
    using Kind = agent::Invocation::Kind;
    title_session(line);
    if (auto refused = refuse_run()) {
        return std::move(*refused);
    }
    ask_again_now();
    const auto root = repo_root_.empty() ? cwd_ : repo_root_;
    if (auto open = unfinished(); open && adds_to_open_run(invocation)) {
        if (agent::trim_chars(line, " \t\r\n").empty()) {
            // `lol -c -p` without a word. That is no answer: a run that stopped for one asks again,
            // and does not guess (decision 017).
            auto asked =
                open->asked ? block_on(asked_last(history_)) : std::vector<agent::Question>{};
            if (!asked.empty()) {
                auto report = asks_report(asked,
                                          "Answer and go on: " +
                                              cli::next_command(launch_.run, true, session_id_));
                return Outcome{
                    .exit = Exit::input, .report = std::move(report), .asked = std::move(asked)};
            }
            return continue_run(); // the goal stays as it is
        }
        const auto said = agent::attach_files(line, root);
        if (!said) { // blocked: going on by itself would leave out what the user said
            return Outcome{.exit = Exit::stopped, .report = said.error(), .blocked = said.error()};
        }
        staff_board_->heard(line);
        auto prompt =
            resumed_ ? after_resume(*open, *said, lost_rules(*open)) : after_stop(*open, *said);
        // The judge reads the goal, not the conversation: what the user adds belongs to it.
        open->goal += std::format("\nThe user added: {}", line);
        return run({.prompt = std::move(prompt), .run = std::move(*open)});
    }
    if (invocation.kind == Kind::plain && launch_.run.headless) {
        invocation.kind = Kind::goal; // nobody is there to say "go on" (decision 027)
        invocation.name = "goal";
    }
    const bool plain = invocation.kind == Kind::plain;
    if (invocation.kind == Kind::feature && invocation.args.empty()) {
        invocation.args = plan_to_build(); // empty without one, which is refused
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
        return Outcome{
            .exit = Exit::stopped, .report = prepared.error(), .blocked = prepared.error()};
    }
    staff_board_->heard(line); // not the page of the command: its CLAUDE.md is no word on a model
    main_tools_.toolbox->state("main")
        .todo.clear(); // the last goal's: compactions would carry it on
    return run({.prompt = std::move(prepared->prompt),
                .run = {.goal = std::move(prepared->goal),
                        .done_when = {},
                        .gaps = {},
                        .model = std::move(prepared->model),
                        // /planx ends with its plan, /feature is given one, and what a plain line
                        // wrote is built when the user says so.
                        .plan = {.handed_over = plain || invocation.name == "planx" ||
                                                invocation.name == "feature"},
                        .judged = prepared->judged,
                        .as_message = !prepared->run},
                .plain = plain});
}

Outcome Session::continue_run() {
    auto open = unfinished();
    if (!open) {
        return Outcome{};
    }
    if (auto refused = refuse_run()) {
        return std::move(*refused);
    }
    return run({.prompt = after_resume(*open, {}, lost_rules(*open)), .run = std::move(*open)});
}

Outcome Session::run_wake() {
    auto open = unfinished();
    if (open && open->paused) {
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
                        .judged = false,
                        // The news may be of them, and what it did to them is kept with them.
                        .prs = open ? std::move(open->prs) : std::vector<agent::PrEntry>{}},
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
    const auto chain = models_->match_chain(named, listing, /*of_a_file=*/true);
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

std::string Session::scrubbed_line(std::string_view text, std::size_t max) const {
    return std::string{agent::first_line(scrubber_->scrub(text), max)};
}

// Work that could end as a merged pull request ends as a push here. The model knows; whoever goes
// away for the night hears it now, while a login still changes it.
void Session::tell_no_prs(bool judged) {
    if (!judged || told_no_prs_ || env_.prs != false || !env_.remote) {
        return;
    }
    if (const auto login = env_.remote->login(); !login.empty()) {
        told_no_prs_ = true;
        fanout_.on_notice(std::format("no pull requests from here, work ends with a push: gh is "
                                      "missing or not logged in ({}, then start lol again)",
                                      login));
    }
}

void Session::open_run(Running& now) {
    auto& work = now.work;
    reload_at_run_start();
    tell_no_prs(work.run.judged);
    now.before_run = unfinished();
    auto& before_now = work.run.so_far; // of a run that goes on
    const auto earlier = earlier_of(before_now);
    ledger_->begin_run(earlier.by_model, earlier.estimated);
    if (resumed_ && launch_.run.max_cost_usd && (earlier.tokens > 0 || before_now.older)) {
        const bool known = earlier.cost_usd && !before_now.older;
        fanout_.on_notice(
            std::format("{} before now; --max-cost counts only what this lol spends: up to {} more",
                        known ? std::format("This run cost {}{}",
                                            earlier.estimated ? "~" : "",
                                            ui::show::money(earlier.cost_usd.value_or(0)))
                              : "Nobody knows what this run cost",
                        ui::show::money(ledger_->left_usd().value_or(0))));
    }
    if (!before_now.usage_after) {
        begin_bill(before_now);
    }
    catalog_->begin_run();
    staff_board_->begin_run();
    staffed_->begin_run();
    if (!work.wake) { // news goes on with what the run was told
        const std::scoped_lock lock(step_mutex_);
        looked_for_others_ = false;
        told_of_.clear();
    }
    hub_->begin_run();
    for (const auto& p : providers_) { // lol can stay open for days
        if (catalog_->stale(p.name)) {
            refresh_list(p.name);
        }
    }
    now.goal.set_done_when(work.run.done_when);
    now.goal.set_gaps(work.run.gaps);
    // A run that goes on keeps the PRs it had and what it did.
    facts_->begin(work.run.plan, work.run.prs, before_now);
    now.model = command_model(work.run.model);
    now.own_model = now.model == main_model_ ? std::string{} : now.model;
    if (!work.run.report.empty()) {
        now.reported.add(work.run.report);
        now.reported.stands();
    }
}

agent::Pins Session::Running::pins() const {
    auto pins = goal.pins();
    if (main != nullptr) {
        pins.user_lines = main->user_lines();
        pins.goal = pins.goal_with_user_lines();
    }
    return pins;
}

// main's first change ends the start phase, also one made before the run last stopped.
bool Session::begun(const Running& now) const {
    return now.work.run.begun || facts_->work_begun();
}

SoFar Session::so_far(const Running& now) const {
    auto out = facts_->so_far(now.work.run.so_far);
    out.worked += std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - now.at_work_since);
    out.estimated = ledger_->run_estimated();
    return out;
}

Unfinished Session::as_it_stands(const Running& now, std::vector<std::string> gaps) const {
    constexpr std::size_t kMost = 32UZ * 1024; // as of a line of the user's (user_words.cpp)
    const auto& run = now.work.run;
    auto pins = now.pins();
    return Unfinished{.goal = std::move(pins.goal),
                      .done_when = std::move(pins.done_when),
                      .gaps = std::move(gaps),
                      // Main may say no more than "see above" when it goes on.
                      .report =
                          now.reported.kept()
                              ? agent::middle_cut(scrubber_->scrub(now.reported.text()), kMost)
                              : std::string{},
                      .model = now.own_model,
                      .plan = facts_->plan(),
                      .judged = run.judged,
                      .as_message = run.as_message,
                      .user_work = run.user_work,
                      .start_commit = run.start_commit,
                      .started_at = run.started_at,
                      .decided = now.asking->decisions(),
                      .prs = facts_->ledger().entries(),
                      .begun = begun(now),
                      .so_far = so_far(now)};
}

void Session::mark(Running& now, const std::vector<std::string>& gaps) {
    auto& work = now.work;
    auto* const record = now.at_work && work.run.user_work ? &*work.run.user_work : nullptr;
    if (record != nullptr) {
        record->as_of = agent::wall_clock_ns();
    }
    if (work.wake || work.plain) {
        if (record != nullptr) { // no run holds it: the session keeps it for the next line
            share_user_work(*record);
        }
        return;
    }
    auto run = as_it_stands(now, gaps);
    run.stop_commit = work.run.stop_commit;
    set_unfinished(std::move(run));
}

agent::AgentSpec Session::spec_for(const Running& now) {
    const auto& work = now.work;
    agent::AgentSpec spec;
    spec.models = {now.model};
    spec.session = session_secret_; // the session key's secret (RT1)
    // The conversation is cached behind the prompt and the environment it was sent with: new ones
    // (an edited CLAUDE.md, a resume's scratchpad, a staff change) are told at its end, and take
    // their place at the next summary.
    {
        const std::scoped_lock lock(step_mutex_);
        if (!knows_.queued.empty()) { // the last run ended first: main's next step tells it
            sent_.known = std::exchange(knows_.queued, {});
        }
    }
    mask_sent();
    auto system = agent::split_volatile(system_);
    const auto starts = agent::wall_clock_ns();
    const bool warm = sent_.warm(now.model, starts);
    const bool cached = warm && std::chrono::nanoseconds{starts - sent_.at} <=
                                    agent::cache_life(history_); // mostly less than that hour
    auto next = go_on(sent_, system.stable, warm, cached ? agent::estimate_tokens(history_) : 0);
    {
        const std::scoped_lock lock(step_mutex_);
        news_ = std::move(next.news);
        const bool told = !sent_.known.empty();
        if (news_.empty()) {
            knows_.known = told ? system.stable : std::string{};
        } else { // until main's first step has told it
            knows_.known = told ? sent_.known : sent_.prompt;
        }
    }
    spec.system = next.behind && !sent_.prompt.empty() ? sent_.prompt : std::move(system.stable);
    spec.system_tail = std::move(system.tail);
    if (next.behind) {
        if (const auto& known = sent_.told.empty() ? sent_.tail : sent_.told;
            known != spec.system_tail) {
            if (auto news = environment_news(known, spec.system_tail); !news.empty()) {
                main_tools_.toolbox->reminders("main")->push(std::move(news));
            }
            sent_.told = spec.system_tail;
        }
        if (sent_.tail != spec.system_tail) {
            spec.next_tail = std::exchange(spec.system_tail, sent_.tail);
        }
    }
    spec.instructions = project()->instructions;
    staff_board_->instructed(project()->instructions.render());
    spec.compact = autocompact_;
    spec.waits_for_commands = !work.run.judged;
    if (work.run.as_message || work.wake) { // whatever main says ends the turn: later news wakes it
        spec.reported = [](std::string_view) { return true; };
    }
    if (work.plain || (work.wake && !now.before_run)) { // nothing is left to go on with
        spec.go_on = "ask again";
    }
    // cli parses --max-turns as an int, so the narrowing below never changes the value.
    spec.max_turns = launch_.run.max_turns ? static_cast<int>(*launch_.run.max_turns) : 0;
    return spec;
}

std::optional<Outcome> Session::take_up(Running& now, agent::Agent& agent) {
    auto& work = now.work;
    const bool same_model = sent_.model == now.model;
    const std::chrono::system_clock::time_point sent_at{
        std::chrono::duration_cast<std::chrono::system_clock::duration>(
            std::chrono::nanoseconds{sent_.at})};
    if (auto ok = agent.restore(history_,
                                same_model ? sent_.prefix : 0,
                                same_model ? std::optional{sent_at} : std::nullopt);
        !ok) {
        listen_for_news(); // the agent had taken it over
        return Outcome{.exit = Exit::stopped, .report = ok.error()};
    }
    std::optional<Outcome> refused;
    {
        const std::scoped_lock lock(agent_mutex_);
        if (!work.wake) { // the report of the line before is not this one's, however this one ends
            last_.reset();
        }
        if (closing_) {
            refused = Outcome{.exit = Exit::stopped, .report = "stopped: lol is exiting"};
        } else if (over_budget_) {
            // Spent by a background agent since the check above: its cancel found no run to stop.
            refused = Outcome{.exit = Exit::budget, .report = "stopped: --max-cost reached"};
        } else if (cancelled_early_ || system_.empty()) { // without one, settle_probes() saw it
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
        } else if (work.plain && refused->exit != Exit::budget) {
            refused->interrupted = std::exchange(refused->paused, false);
            agent::add_user_text(history_, work.prompt);
            end_message(refused->interrupted ? CutOff::esc : CutOff::closed);
            save_end(refused->interrupted ? "stopped: Esc" : "stopped: lol was closed");
        } else if (refused->exit != Exit::budget) {
            agent::add_user_text(history_, work.prompt); // "the goal" that the next line speaks of
            work.run.model = now.own_model;
            work.run.paused = refused->paused; // else the exit cut it short, and lol -c goes on
            set_unfinished(std::move(work.run));
            resumed_ = false;
            save_end(refused->paused ? "paused" : "stopped: lol was closed");
        }
        listen_for_news(); // the agent had taken it over
    }
    return refused;
}

void Session::note_start(Running& now) {
    auto& work = now.work;
    resumed_ = false;
    {
        // Before the record, so that a line typed while git reads counts for this run.
        const std::scoped_lock queue(queue_mutex_);
        const std::scoped_lock lock(agent_mutex_);
        asked_to_remove_.begin(work.wake && now.before_run ? now.before_run->goal : work.run.goal,
                               queued());
    }
    if (!work.wake && !work.run.user_work) {
        commands_.begin_request(); // a run that goes on counts what it did so far as its own
    }
    mark(now, work.run.gaps);
    if (work.wake &&
        now.before_run) { // if lol is killed in the middle of the news, its run has to say so
        auto open = *now.before_run;
        open.so_far.killed = true;
        set_unfinished(std::move(open));
    }
    if (work.plain) {
        // A run's goal is kept on its own; the line stands in the conversation alone, which is
        // else stored with the first tool result. The agent adds the same message to its own.
        set_message(work.run.goal);
        auto told = history_;
        agent::add_user_text(told, work.prompt);
        save_messages(told, work_state(), "active");
    } else {
        save_work(now.aside() ? "" : "active");
    }

    if (work.wake) {
        const std::scoped_lock lock(agent_mutex_);
        if (now.before_run) {
            work.run.so_far.data = now.before_run->so_far.data;
            work.run.so_far.copies = now.before_run->so_far.copies;
        }
        work.run.user_work = now.before_run && now.before_run->user_work ? now.before_run->user_work
                             : user_work_ ? std::optional(*user_work_)
                                          : std::nullopt;
    }
}

asio::awaitable<agent::RunResult> Session::drive(Running& now,
                                                 agent::Agent& agent,
                                                 agent::Observer& observer,
                                                 RecordGate& tools,
                                                 std::string prompt) {
    if (!now.work.run.judged) {
        co_return co_await agent::drive(agent, now.goal, std::move(prompt), nullptr, observer);
    }
    // An answer that called nothing is judged too.
    agent::EvidenceCollector evidence(
        *shell_, cwd_, [&tools, &now] { return evidence_start(tools, now.started); });
    evidence.use_ledger(&facts_->ledger()); // the judge asks about the run's own PRs
    evidence.nobody_answers(asker_ == nullptr);
    const double spent_before = ledger_->totals().cost_usd.value_or(0.0);
    agent::Judging judging{
        .judge = *judge_,
        .evidence = evidence,
        .commands = commands_,
        .report = &now.reported,
        .running = [this] { return background_work(); },
        .user_waits = [this] { return launch_.run.headless && inbox_->user_waits(); },
        .loosened = [this, &now] { return loosened(now); },
        .hosts = [this, &now] { return hosts(now); },
        .data =
            [this, &now] {
                const auto& run = now.work.run.so_far;
                return data_rows_since(blocking_.get_executor(),
                                       run.data,
                                       run.copies,
                                       repo_root_.empty() ? cwd_ : repo_root_);
            },
        .unpushed = [this, &now] { return unpushed(now); },
        // As the files are now, and which of them the run broke.
        .checks =
            [this, &now] {
                facts_->began_on(run_start(now).commit, recorded_work());
                return judge_checks(checks_now(facts_, blocking_.get_executor()));
            },
        // Ladder rung 3: the planner's model, the strongest auto staff picks. One that is
        // main's already has had its tries.
        .strongest =
            [this] {
                const auto staff = staff_now();
                return staff.plan.first() == staff.main ? std::string{} : staff.plan.first();
            },
        .spent =
            [this, spent_before] {
                return ledger_->totals().cost_usd.value_or(0.0) - spent_before;
            }};
    co_return co_await agent::drive(agent, now.goal, std::move(prompt), &judging, observer);
}

Outcome Session::run(Work asked) {
    Running now(std::move(asked)); // first: all below refer to it
    auto& work = now.work;
    open_run(now);
    // On the screen while someone is at the keyboard; otherwise a question ends the run (017).
    agent::Asking asking(
        asker_,
        asker_ == nullptr || work.wake ? agent::AskMode::stop
        : work.run.as_message          ? agent::AskMode::any_time
                                       : agent::AskMode::screen,
        work.run.decided,
        [this, &now] { return begun(now); },
        [this](std::string_view text) { return scrub_text(*scrubber_, text); },
        [this](std::string_view text) { staff_board_->heard(text); });
    now.asking = &asking;
    // The user's picks are no pin: the summary must not be all that keeps them.
    PlanHandover hand_over(
        *facts_,
        *shell_,
        repo_root_.empty() ? cwd_ : repo_root_,
        [this, &asking] {
            auto out = under_way();
            if (const auto picks = asking.decisions(); !picks.empty()) {
                out += "What the user decided when asked:\n";
                for (const auto& d : picks) {
                    out += "- " + agent::decision_line(d) + "\n";
                }
            }
            return out;
        },
        [this](const std::string& line) { fanout_.on_notice(line); },
        &facts_->ledger()); // a hand-over at every merge of the run's PRs
    std::vector<agent::LocalTool> local{models_->with_catalog(hive_->task_tool()),
                                        hive_->send_tool("main"),
                                        agent::done_when_tool(now.goal, work.run.judged)};
    local.push_back(models_->with_catalog(staff_board_->tool()));
    local.push_back(asking.tool()); // in every mode: the tool block stays byte-stable
    agent::ToolSet all_tools(*main_tools_.toolbox, std::move(local));
    const auto gate =
        repo_probe_.gate ? std::exchange(repo_probe_.gate, nullptr) : look_at_gate(run_shell());
    // "No, not like that": what lol did a line ago is not the user's (decision 027).
    const auto last_record = work.plain ? recorded_work() : nullptr;
    RecordGate tools(all_tools, io_.get_executor(), [&] {
        return then(record_start(work.run, last_record, gate, now.before),
                    [&](agent::EvidenceCollector::Start start) {
                        now.started = std::move(start);
                        // As of the record, with the gaps of now: it may come in a later judge
                        // round.
                        mark(now, now.goal.pins().gaps);
                        now.at_work = true;
                        save_work();
                    });
    });
    now.ledger_seen = facts_->ledger().entries();
    Checkpointing observer(
        fanout_,
        [&](const provider::Messages& history) {
            mark(now, now.goal.pins().gaps);
            if (now.main != nullptr) {
                note_sent(*now.main, now.model);
            }
            none_under_way();
            (void)save_messages(history, work_state()); // logged; the next one saves it too
            if (auto prs = facts_->ledger().entries(); prs != now.ledger_seen) {
                now.ledger_seen = std::move(prs);
                keep_plan_status();
            }
        },
        [this] { compacted_ = true; },
        [&](const agent::Verdict& verdict) {
            mark(now, verdict.gaps);
            save_work();
            keep_plan_status();
        },
        [this, &now](const provider::ToolCall& call) {
            note_under_way(call);
            if (const auto name = run_loaded_by(call); !name.empty()) {
                now.loaded_run = name;
            }
        });
    // What a compaction pins of the run's progress: its plan, its checks, what changed, its PRs.
    agent::RunProgress progress(
        *shell_,
        repo_root_.empty() ? cwd_ : repo_root_,
        {.plan_dir =
             [this, &work] {
                 // The file the run wrote first may lie below the plan's
                 // directory, and a plan it was given it never wrote.
                 auto wrote = facts_->plan().dir;
                 const auto dir = plan_dir_of(repo_root_, cwd_, wrote, work.run.goal);
                 const auto& root = repo_root_.empty() ? cwd_ : repo_root_;
                 return dir ? dir->lexically_relative(root.lexically_normal()).string()
                            : std::move(wrote);
             },
         .start = [&work] { return work.run.start_commit; },
         .ledger = &facts_->ledger(),
         .checks = [this] { return check_pins(facts_, blocking_.get_executor()); }});
    auto spec = spec_for(now);
    UncommittedProof proof(facts_, run_shell(), blocking_.get_executor(), repo_root_);
    agent::Agent agent(
        io_.get_executor(),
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
                            [this, &now, &work] {
                                auto pins = now.goal.pins();
                                if (work.plain && now.loaded_run.empty()) {
                                    pins.message = std::move(pins.goal);
                                    pins.goal.clear();
                                }
                                if (work.run.judged || now.loaded_run == "feature") {
                                    pins.rules = agent::run_rules(library_);
                                }
                                pins.todo = todo();
                                pins.decisions = decision_lines(now.asking->decisions());
                                return pins;
                            },
                        .hand_over = &hand_over,
                        .progress = &progress,
                        .cap = [this]() -> std::optional<agent::Services::Cap> {
                            const auto left = ledger_->left_usd();
                            return left.transform([this](double usd) {
                                return agent::Services::Cap{
                                    .of = launch_.run.max_cost_usd.value_or(0), .left = usd};
                            });
                        },
                        .proven = [&proof, &work] { return proof.holds(work.run.user_work); },
                        .system = [this] { return system_at_summary(); },
                        .scrubber = [this] { return scrubber_.operator->(); }});
    agent.on_cancel([this] { hive_->cancel_all(); });
    // For the record, when it has to come before main's first turn.
    const auto recording = asio::make_strand(io_);
    const auto esc = std::make_shared<asio::cancellation_signal>();
    agent.on_cancel([recording, esc] {
        asio::post(recording, [esc] { esc->emit(asio::cancellation_type::terminal); });
    });
    now.main = &agent;
    if (auto refused = take_up(now, agent)) {
        return std::move(*refused);
    }
    note_start(now);
    if (work.wake || others_may_write()) {
        record_first(recording, tools, agent, esc);
    }
    const auto prompt = work.prompt;
    const auto result = block_on(drive(now, agent, observer, tools, std::move(work.prompt)));
    return end_run(now, agent, tools, prompt, result);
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
        out.push_back(task.running ? std::format("command {} {} still runs", task.id, what)
                                   : std::format("command {} {} ended, exit {}\n{}",
                                                 task.id,
                                                 what,
                                                 task.exit_code,
                                                 agent::excerpt("bash",
                                                                tasks_.output_of(task.id),
                                                                scrubber_.operator->())));
    }
    return out;
}

} // namespace lol::app
