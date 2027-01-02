#include "lol/app/repl_desk.hpp"

#include "lol/agent/commands.hpp"
#include "lol/agent/history.hpp"
#include "lol/app/bug_report.hpp"
#include "lol/app/command.hpp"
#include "lol/app/log.hpp"
#include "lol/app/model_choices.hpp"
#include "lol/app/new_release.hpp"
#include "lol/app/plan_status.hpp"
#include "lol/app/redact.hpp"
#include "lol/app/stored_history.hpp"
#include "lol/app/thread.hpp"
#include "lol/app/unfinished.hpp"
#include "lol/app/work_elsewhere.hpp"
#include "lol/store/paths.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/typed.hpp"
#include "lol/tools/state.hpp"
#include "lol/ui/checklist.hpp"
#include "lol/ui/format.hpp"
#include "lol/ui/panel.hpp"
#include "lol/ui/report.hpp"
#include "lol/ui/status.hpp"
#include "lol/ui/terminal.hpp"
#include "lol/ui/text.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <iterator>
#include <ranges>
#include <utility>

namespace lol::app {

namespace {

constexpr std::chrono::milliseconds kBusyTick{100}; // 10 Hz while something moves
constexpr std::chrono::milliseconds kIdleTick{500}; // a resize still shows at once enough
// Command files are a dozen directory stats: looked at this often, not at every tick.
constexpr std::chrono::seconds kFilesEvery{3};
constexpr std::size_t kDetailLines = 40;        // of one output in the scrollback
constexpr std::size_t kNoteCap = 16UZ * 1024;   // of a `!cmd`'s output in the context
constexpr std::chrono::hours kShellTimeout{24}; // Esc ends it; this only bounds a forgotten one
constexpr std::chrono::seconds kShellGrace{2};  // for a stopped `!cmd` to end by itself

std::string typed_text(const ui::Input& input) {
    using K = ui::Input::Kind;
    switch (input.kind) {
    case K::command:
        return "/" + input.name + (input.text.empty() ? "" : " " + input.text);
    case K::shell:
        return "!" + input.text;
    case K::mention:
        return "@" + input.name + " " + input.text;
    case K::prompt:
        break;
    }
    return input.text;
}

// The start and the end of a long output: the command's setup and its verdict.
std::string middle_cut(const std::string& text, std::size_t cap) {
    if (text.size() <= cap) {
        return text;
    }
    const auto head = agent::utf8_prefix(text, cap / 2);
    auto tail = std::string_view{text}.substr(text.size() - (cap / 2));
    while (!tail.empty() && (static_cast<unsigned char>(tail.front()) & 0xC0U) == 0x80U) {
        tail.remove_prefix(1); // not inside a UTF-8 character
    }
    return std::format(
        "{}\n[… {} bytes left out …]\n{}", head, text.size() - head.size() - tail.size(), tail);
}

std::string spent_text(const Ledger::Totals& t) {
    auto out =
        ui::show::tokens(static_cast<std::uint64_t>(std::max<std::int64_t>(t.tokens, 0))) + " tok";
    if (t.cost_usd) {
        out += " · " + ui::show::money(*t.cost_usd, t.estimated);
    }
    return out;
}

// A run the judge never called met, and that ends for good all the same.
constexpr std::string_view kNotProven = "not proven";

std::string with_fix(const Error& e) {
    return e.message + (e.fix.empty() ? "" : " (fix: " + e.fix + ")");
}

RunState state_after(const Outcome& outcome) {
    return outcome.paused             ? RunState::paused
           : outcome.interrupted      ? RunState::idle // the user did that: nothing waits, no bell
           : !outcome.blocked.empty() ? RunState::blocked
           : outcome.exit == Exit::done ? RunState::done
                                        : RunState::stopped;
}

std::chrono::system_clock::time_point clock_time(std::int64_t ns) {
    return std::chrono::system_clock::time_point{
        std::chrono::duration_cast<std::chrono::system_clock::duration>(
            std::chrono::nanoseconds{ns})};
}

// The terminal's keys until `leaves` says that the thread is wanted: then a Ctrl-C, which closes a
// picker wherever in it the user is.
class LeavingKeys final : public ui::KeySource {
public:
    LeavingKeys(ui::KeySource& keys, std::function<bool()> leaves)
        : keys_(keys), leaves_(std::move(leaves)) {}

    [[nodiscard]] std::expected<std::vector<ui::Key>, ui::Error>
    read(std::chrono::milliseconds timeout) override {
        if (leaves_ && leaves_()) {
            return std::vector{ui::Key{.kind = ui::KeyKind::ctrl_c}};
        }
        return keys_.read(timeout);
    }

private:
    ui::KeySource& keys_;
    std::function<bool()> leaves_;
};

} // namespace

ReplDesk::ReplDesk(Deps deps)
    : session_(deps.session)
    , board_(deps.board)
    , out_(deps.out)
    , screen_(deps.screen)
    , style_(deps.style)
    , flags_(std::move(deps.flags))
    , open_(std::move(deps.open))
    , completions_(std::move(deps.completions))
    , launched_in_(std::move(deps.launched_in))
    , link_(deps.link)
    , line_(std::make_shared<Line>(this))
    , picks_({.clean = [this](std::string_view text) { return clean(text); },
              .changed =
                  [this] {
                      const std::scoped_lock lock(mutex_);
                      poke_locked();
                      tell_link_locked(); // now: a question answered at once was asked all the same
                  },
              .decided = [this](const auto& decisions) { decided(decisions); }})
    , schedule_(pulse_interval())
    , pulser_(session_.io().get_executor(),
              session_.model_calls(),
              session_.session_secret(),
              [this](auto written) { pulse_written(std::move(written)); })
    , worker_([this](const std::stop_token& stop) { work(stop); }) {
    if (const auto unfinished = session_.unfinished()) {
        const std::scoped_lock lock(mutex_);
        goal_ = unfinished->goal;
        if (unfinished->started_at > 0) {
            goal_at_ = clock_time(unfinished->started_at);
        }
        board_.seed_todo(session_.todo());
        if (unfinished->paused) {
            paused_ = unfinished->goal; // before anything can wake the worker
            state_ = RunState::paused;
        }
    }
    // The session may still be calling an old waker when this desk goes: it reaches the desk only
    // through `line_`, which the destructor cuts.
    session_.ask_at(&picks_);
    session_.on_wake([line = line_] {
        const std::scoped_lock lock(line->mutex);
        if (line->desk != nullptr) {
            line->desk->woken_ = true;
            line->desk->wake_.notify_all(); // a wait this misses is made good by the next tick
        }
    });
}

ReplDesk::~ReplDesk() {
    leave();
}

void ReplDesk::leave() {
    if (!worker_.joinable()) {
        return; // done before
    }
    log::info("repl: leaving the session, stopping what is in flight");
    {
        const std::scoped_lock lock(mutex_);
        leaving_ = true;
    }
    worker_.request_stop(); // first: a queued line must not start a run while this one stops
    shell_.request_stop();
    session_.on_wake({});
    {
        const std::scoped_lock lock(line_->mutex);
        line_->desk = nullptr;
    }
    session_.stop_all();
    wake_.notify_all();
    worker_.join();
    session_.ask_at(nullptr);
    if (shell_.joinable()) {
        shell_.join();
    }
    const std::scoped_lock lock(mutex_);
    take_back_locked();
    std::vector<std::string> commands;
    std::vector<std::string> lines;
    const auto keep = [&](const std::string& text, bool command) {
        (command ? commands : lines).push_back(text);
    };
    for (const auto& job : jobs_) {
        if (job.kind == Job::Kind::line) {
            keep(job.line, !job.command.empty());
        }
    }
    for (const auto& q : queued_) {
        keep(q.text, q.kind == Queued::Kind::command);
    }
    jobs_.clear();
    queued_.clear();
    if (!lines.empty()) {
        std::string text =
            "The user typed this just before lol was closed. Nothing has acted on it yet:";
        for (const auto& line : lines) {
            text += "\n\n" + line;
        }
        const bool kept = session_.add_context(std::move(text));
        for (const auto& line : lines) {
            say((kept ? "kept for lol -c: " : "not kept: ") + brief(line));
        }
    }
    for (const auto& command : commands) {
        say("not run: " + brief(command));
    }
}

std::string ReplDesk::clean(std::string_view text) const {
    return shown_text({&session_.scrubber()}, text);
}

std::string ReplDesk::brief(std::string_view text) const {
    return agent::opening(clean(text));
}

void ReplDesk::begin(const std::string& prompt) {
    {
        // Before the first key, which finds a list. The project's own commands, which take a look
        // at its files, come with the first tick.
        const std::scoped_lock lock(mutex_);
        offer_locked();
    }
    const auto unfinished = session_.unfinished();
    if (!prompt.empty()) {
        // `lol "fix the test"`: the prompt from argv is the first line, as if typed.
        out_.show_all(ui::asked_rows(clean(prompt), style_));
        submit(ui::classify(prompt, {}, command_list(session_.file_commands())));
    } else if (unfinished && unfinished->paused) {
        say_paused(unfinished->goal);
    } else if (unfinished) {
        say("going on with: " + brief(unfinished->goal));
        const std::scoped_lock lock(mutex_);
        start_locked(Job{.kind = Job::Kind::go_on});
    } else if (const auto last = session_.last_report()) {
        out_.end_run(clean(last->report));
        std::vector<std::string> rows;
        for (const auto& row : last->rows) { // made for the window of that time
            std::ranges::move(ui::text::wrap_line(row, width(), 2), std::back_inserter(rows));
        }
        out_.show_all(rows);
    }
}

// --- what was typed -----------------------------------------------------------------------------

std::optional<std::string> ReplDesk::sent() {
    while (auto input = link_ == nullptr ? std::nullopt : link_->take()) {
        if (auto* const line = std::get_if<Link::Line>(&*input)) {
            return std::move(line->text);
        }
        if (const auto* const answer = std::get_if<Link::Answer>(&*input)) {
            if (!picks_.choose(answer->picks)) {
                say("an answer came through LOL_LINK that fits no question on the screen: ignored");
            }
        } else if (const auto* const refused = std::get_if<Link::Refused>(&*input)) {
            say("LOL_LINK: " + refused->why);
        } else if (busy()) {
            interrupt();
        }
    }
    return std::nullopt;
}

void ReplDesk::submit(ui::Input input) {
    using K = ui::Input::Kind;
    if (link_ != nullptr) {
        link_->say(typed_text(input));
    }
    session_.typed(input.pieces); // none for argv's prompt: run_session() stored it
    switch (input.kind) {
    case K::shell:
        shell(input.text);
        return;
    case K::mention:
        mail(input.name, input.text);
        return;
    case K::command:
        if (input.name == "exit") { // the line editor quits on its own; this is `lol "/exit"`
            quit_ = true;
            return;
        }
        if (housekeeping(input.name, input.text)) {
            const std::scoped_lock lock(mutex_);
            offer_locked(); // a word of theirs may hold now that did not
            return;
        }
        if (!std::ranges::contains(agent::kRunCommands, input.name) &&
            !std::ranges::contains(session_.command_names(), input.name)) {
            if (input.name == "help") {
                help();
            } else if (std::ranges::contains(agent::kClearToo, input.name) && input.text.empty()) {
                (void)housekeeping("clear", {});
            } else {
                say(std::format("/{}: no such command (/help lists them)", input.name));
            }
            return;
        }
        break;
    case K::prompt:
        if (picks_.answer(input.text, input.sent)) {
            return;
        }
        if (input.text == "/") { // begun, and no list to take from: no task for a model
            help();
            return;
        }
        break;
    }
    enqueue(input);
}

void ReplDesk::decided(const std::vector<agent::Decision>& decisions) {
    std::vector<std::string> lines;
    for (const auto& d : decisions) {
        lines.push_back(brief(agent::decision_line(d)));
        out_.show("decided: " + lines.back());
    }
    if (link_ != nullptr) {
        link_->answered(decisions);
    }
    board_.decide(std::move(lines));
}

void ReplDesk::enqueue(const ui::Input& input) {
    const bool command = input.kind == ui::Input::Kind::command;
    auto line = typed_text(input);
    // One decision under the lock a run ends with: a line starts a run of its own, or waits for
    // the one in flight; it never waits on a run that is already over.
    const std::scoped_lock lock(mutex_);
    if (!has_run_locked()) {
        start_locked(Job{.line = std::move(line), .command = command ? input.name : ""});
        return;
    }
    queued_.push_back({.kind = command ? Queued::Kind::command : Queued::Kind::line,
                       .text = line,
                       .typed = input.typed.empty() ? line : input.typed});
    deliver_locked();
    poke_locked();
}

void ReplDesk::start_locked(Job job) {
    session_.clear_cancel(); // an Esc from here on is for this run
    jobs_.push_back(std::move(job));
    wake_.notify_all();
    poke_locked();
}

// Plain lines go to the run in flight; behind a queued command they belong to that command's run.
void ReplDesk::deliver_locked() {
    auto first = queued_.end(); // unsent: the sent ones are a prefix
    while (first != queued_.begin() && !std::prev(first)->sent) {
        --first;
    }
    for (auto& q : std::ranges::subrange(first, queued_.end())) {
        if (q.kind == Queued::Kind::command) {
            return;
        }
        auto text = q.text;
        if (q.kind == Queued::Kind::line) {
            if (auto attached = agent::attach_files(q.text, attach_root())) {
                text = std::move(*attached);
            } else {
                say("not attached: " + attached.error());
            }
        }
        session_.queue(std::move(text), q.typed); // nothing for a note: the user typed none of it
        q.sent = true;
    }
}

// Forgets what the agent has read: it reads in order, so the unread ones are the last sent.
void ReplDesk::sync_locked() {
    auto sent = static_cast<std::size_t>(std::ranges::count(queued_, true, &Queued::sent));
    const auto unread = session_.queued();
    // The sent ones are a prefix: deliver_locked() stops at the first it cannot send.
    for (; sent > unread; --sent) {
        read_.push_back(std::move(queued_.front()));
        queued_.pop_front();
    }
    // An Esc while it compacts makes the agent put back what it had just taken.
    for (; sent < unread && !read_.empty(); ++sent) {
        queued_.push_front(std::move(read_.back()));
        read_.pop_back();
    }
}

std::optional<std::string> ReplDesk::recall() {
    const std::scoped_lock lock(mutex_);
    sync_locked();
    // A `!cmd`'s output behind the line goes to the agent all the same.
    auto line = queued_.end();
    while (line != queued_.begin() && std::prev(line)->kind == Queued::Kind::note) {
        --line;
    }
    if (line == queued_.begin()) {
        return std::nullopt;
    }
    --line;
    for (auto q = queued_.end(); q != line;) {
        --q;
        if (q->sent && !session_.recall()) { // the agent read it just now
            sync_locked();
            deliver_locked();
            return std::nullopt;
        }
        q->sent = false;
    }
    auto typed = std::move(line->typed);
    queued_.erase(line);
    deliver_locked();
    poke_locked();
    return typed;
}

void ReplDesk::interrupt() {
    log::info("repl: interrupt");
    std::optional<std::string> paused;
    bool ends_run = false;
    {
        const std::scoped_lock lock(mutex_);
        if (shell_command_) {
            shell_.request_stop();
        }
        const bool agents = session_.agents_at_work();
        // Nothing goes to a model until the user types, whatever the stopped ones still report.
        quiet_ = quiet_ || has_run_locked() || agents;
        if (has_run_locked() || agents) {
            session_.cancel(); // one the worker has not taken yet, too: it pauses before it asks
        }
        const bool compacts = compacting_ || (!running_ && !jobs_.empty() &&
                                              jobs_.front().kind == Job::Kind::compact);
        ends_run = has_run_locked() && !compacts;
        if (running_ && !compacts) {
            pulses_ = false;
        }
        if (agents && !ends_run && !paused_) {
            session_.pause(); // the run they belong to is over, and waits too
            if (const auto open = session_.unfinished(); open && !session_.over_budget()) {
                paused = paused_ = open->goal;
                state_ = RunState::paused;
            }
        }
        poke_locked();
    }
    if (ends_run) {
        pulser_.cancel();
    }
    if (paused) {
        say_paused(*paused);
    }
}

bool ReplDesk::busy() const {
    const std::scoped_lock lock(mutex_);
    return has_run_locked() || shell_command_.has_value() || session_.agents_at_work();
}

void ReplDesk::key(ui::ReplKey key) {
    switch (key) {
    case ui::ReplKey::expand_tool: {
        const auto tools = board_.recent();
        if (tools.empty()) {
            say(session_.resuming() ? "no tool call since this session was taken up again"
                                    : "no tool call yet");
            return;
        }
        std::vector<std::string> lines;
        for (const auto& t : std::span{tools}.first(tools.size() - 1)) {
            lines.push_back(ui::tool_line(t, width(), style_));
        }
        for (auto& l : ui::tool_detail(tools.back(), width(), kDetailLines, style_)) {
            lines.push_back(std::move(l));
        }
        out_.say_all(lines);
        return;
    }
    case ui::ReplKey::agent_table:
        out_.say_all(ui::agent_table(board_.rows(/*main=*/true), width(), style_));
        return;
    case ui::ReplKey::pulse:
        status();
        return;
    }
}

// --- runs ---------------------------------------------------------------------------------------

void ReplDesk::work(const std::stop_token& stop) {
    for (;;) {
        Job job;
        {
            std::unique_lock lock(mutex_);
            // The stop_token overload: a stop requested between the predicate check and the sleep
            // still wakes it.
            const auto due = [this] {
                return !claimed_ && !leaving_ &&
                       (!jobs_.empty() || (woken_ && !paused_ && !quiet_));
            };
            if (!wake_.wait(lock, stop, due) || stop.stop_requested()) {
                return;
            }
            if (jobs_.empty()) {
                session_.clear_cancel();
                job.kind = Job::Kind::wake;
            } else {
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            running_ = true;
            compacting_ = job.kind == Job::Kind::compact;
            if (!compacting_) {
                woken_ = false; // this run reads what came in
                quiet_ = false;
                state_ = RunState::working;
            }
            poke_locked();
        }
        if (job.kind == Job::Kind::compact) {
            compact();
        } else {
            run(job);
        }
        finish_run();
    }
}

void ReplDesk::compact() {
    const auto done = session_.compact_now();
    say(done ? "compacted" : "/compact: " + done.error());
}

void ReplDesk::run(const Job& job) {
    const auto unfinished = session_.unfinished();
    const bool goes_on = unfinished && job.command.empty() && job.kind != Job::Kind::wake;
    if (goes_on) {
        const std::scoped_lock lock(mutex_);
        paused_.reset();
    }
    if (goes_on && std::exchange(board_unfinished_, false)) {
        board_.go_on();
    } else {
        board_unfinished_ = false;
        const auto goal = goes_on                       ? unfinished->goal
                          : job.kind == Job::Kind::wake ? std::string{"a background result"}
                                                        : job.line;
        board_.begin(brief(goal),
                     job.command,
                     session_.ledger().totals(),
                     goes_on ? session_.earlier() : Earlier{},
                     /*plain=*/!goes_on && job.kind == Job::Kind::line && job.command.empty());
        // The list main keeps and the board shows: a new task starts its own (Session::run_input
        // clears the last one), a run that goes on or acts on background news keeps it.
        board_.seed_todo(goes_on || job.kind == Job::Kind::wake ? session_.todo()
                                                                : std::vector<tools::TodoItem>{});
        if (goes_on) {
            std::vector<std::string> lines;
            std::ranges::transform(
                unfinished->decided, std::back_inserter(lines), [this](const auto& d) {
                    return brief(agent::decision_line(d));
                });
            board_.decide(std::move(lines));
        }
        const std::scoped_lock lock(mutex_);
        schedule_ = ui::PulseSchedule{pulse_interval()};
        if (job.kind != Job::Kind::wake) {
            paused_.reset(); // a new run replaces the paused one
        }
    }
    {
        const std::scoped_lock lock(mutex_);
        on_board_ = true;
        pulses_ = !quiet_; // after an Esc there is nothing to tell
        if (goal_.empty() || (!goes_on && job.kind == Job::Kind::line)) {
            goal_ = goes_on ? unfinished->goal : job.line; // none for news: nobody typed it
            goal_at_ = std::chrono::system_clock::now();
        }
        tell_link_locked();
    }
    const auto run_typed = [&] {
        return job.command.empty() ? session_.run_text(job.line) : session_.run_line(job.line);
    };
    auto outcome = job.kind == Job::Kind::line    ? run_typed()
                   : job.kind == Job::Kind::go_on ? session_.continue_run()
                                                  : session_.run_wake();
    log::info("repl: run ended, exit {} paused={}", code(outcome.exit), outcome.paused);
    outcome.report = clean(outcome.report);
    // Of a run that was cut short the screen has the lines, and there is no report over them.
    outcome.below = outcome.cut_short() ? std::string{} : clean(outcome.below);
    outcome.blocked = clean(outcome.blocked);
    {
        const std::scoped_lock lock(mutex_);
        pulses_ = false;
    }
    board_.stop();
    pulser_.cancel(); // one of a run that is over says nothing
    // A run that ends for good has a report: main's own, which the screen shows if it does not yet.
    const bool over = outcome.not_proven || (outcome.exit == Exit::done && !session_.unfinished());
    out_.end_run(over ? outcome.markdown() : std::string{});
    say_end(job, outcome);
    tell_link_end(job, outcome);

    const auto waiting = session_.unfinished();
    board_unfinished_ = waiting && job.kind != Job::Kind::wake;
    const std::scoped_lock lock(mutex_);
    // Past --max-cost no line continues anything: that is an end, not a pause.
    paused_ = waiting && waiting->paused && !session_.over_budget() ? std::optional{waiting->goal}
                                                                    : std::nullopt;
    state_reason_.clear();
    state_ = state_after(outcome);
    if (state_ == RunState::blocked) {
        state_reason_ = agent::first_line(outcome.blocked);
    } else if (state_ == RunState::stopped) {
        state_reason_ = outcome.not_proven ? kNotProven : agent::first_line(outcome.report, 60);
    }
}

void ReplDesk::tell_link_locked() {
    if (link_ == nullptr || (running_ && !compacting_ && !on_board_)) {
        return; // a run that is not on the board yet: what is there is the last one's
    }
    const auto view = board_.view(session_.ledger().totals(), std::nullopt);
    const auto title = title_locked(view);
    LinkNow now{.cwd = session_.cwd().string(),
                .model = session_.model(),
                .state = title.state,
                .reason = title.reason,
                .goal = goal_,
                .started_at = goal_at_,
                .todo = board_.todo(),
                .prs = board_.pull_requests(),
                .numbers = status_of(view),
                .works = running_ && !compacting_};
    if (auto open = picks_.open()) {
        now.ask.emplace(LinkNow::Ask{.questions = {}, .until = open->until});
        for (auto& q : open->questions) {
            now.ask->questions.push_back(
                {.q = std::move(q.text), .options = std::move(q.options), .why = std::move(q.why)});
        }
    }
    link_->now(std::move(now), view.elapsed);
}

void ReplDesk::tell_link_end(const Job& job, const Outcome& outcome) {
    if (link_ == nullptr) {
        return;
    }
    const auto report = board_.report({}, session_.ledger().totals());
    if (job.kind == Job::Kind::wake && report.tokens == 0 && !outcome.paused) {
        return; // there was nothing to hear
    }
    {
        const std::scoped_lock lock(mutex_);
        tell_link_locked(); // its last list and numbers stand before its end
    }
    const auto state = outcome.interrupted ? RunState::stopped : state_after(outcome);
    const bool ran = report.tokens > 0 || !report.changed.empty();
    link_->ended(state, outcome.markdown(), ran ? &report : nullptr);
}

void ReplDesk::say_paused(const std::string& goal) {
    out_.show_all({ui::paused_line(brief(goal), width(), style_)});
}

void ReplDesk::say_end(const Job& job, const Outcome& outcome) {
    say_checklist_news(); // before the report, which follows the list
    if (outcome.paused) {
        const auto waiting = session_.unfinished();
        say_paused(waiting                       ? waiting->goal
                   : job.kind == Job::Kind::wake ? std::string{"a background result"}
                                                 : job.line);
        return;
    }
    if (outcome.exit == Exit::input) {
        // Asked on news with nobody at the screen (decision 017): the questions, whole.
        std::vector<std::string> lines;
        const auto text = outcome.text();
        for (std::string_view rest = text; !rest.empty();) {
            const auto end = std::min(rest.find('\n'), rest.size());
            lines.emplace_back(rest.substr(0, end));
            rest.remove_prefix(std::min(end + 1, rest.size()));
        }
        out_.show_all(lines);
        return;
    }
    // Whole, but for a page of it: a provider says at the end what to do about its error.
    constexpr std::size_t kWhyMax = 1000;
    const std::string why{agent::first_line(outcome.report, kWhyMax)};
    const auto report = board_.report({}, session_.ledger().totals());
    if (job.kind == Job::Kind::wake && report.tokens == 0) {
        return; // there was nothing to hear
    }
    // The provider refused, and only a person can change that.
    const bool refused = !outcome.blocked.empty() && outcome.exit == Exit::config;
    // What net said of a certificate holds until lol starts again.
    std::vector<std::string> cure;
    if (refused) {
        cure.emplace_back(
            outcome.restart ? "fix: put that right and start lol again: lol -c goes on"
            : outcome.not_proven // main worked, so its model is not the one to change
                ? "fix: add credit or a working key; then: go on"
                : "fix: add credit or a working key, or /model for another one; then: go on");
        if (outcome.not_proven && !outcome.restart) { // the next line may look like a new request
            cure.emplace_back(
                "Any line you type goes on with this run; /goal <what> starts another");
        }
    }
    if (outcome.exit != Exit::done && report.tokens == 0 && report.changed.empty()) {
        // Nothing ran, so there is nothing to report but why. A run that is over has said it.
        session_.keep_report(why);
        if (why.empty()) {
            out_.show_all({outcome.interrupted ? "stopped" : "stopped before it started"});
        } else {
            if (!outcome.not_proven) {
                out_.show_all(ui::text::wrap_line(why, width(), 2));
            }
            out_.show_all(cure);
        }
        return;
    }
    auto full = report;
    const bool goes_on = [this] { // a line that waits starts the next run at once
        const std::scoped_lock lock(mutex_);
        return std::ranges::any_of(queued_,
                                   [](const Queued& q) { return q.kind != Queued::Kind::note; });
    }();
    if (!goes_on) {
        full.running = session_.still_running();
    }
    full.outcome = outcome.exit == Exit::done     ? "done"
                   : outcome.exit == Exit::budget ? "stopped: budget"
                                                  : "stopped";
    std::vector<std::string> lines;
    if (outcome.not_proven) {
        full.outcome += std::format(": {}", kNotProven); // the open gaps are its `deferred`
    } else if (outcome.exit != Exit::done && !why.empty()) {
        lines = ui::text::wrap_line(style_.paint(ui::Tone::red, "✗") + " " + why, width(), 2);
    }
    for (const auto& pr : full.prs) { // of a run taken up again nothing else says where they are
        screen_.learn_link(std::format("{}#{}", pr.repo, pr.number), pr.url);
    }
    session_.keep_report(outcome.markdown(), full, width());
    // Before it is broken into rows: half a key on each of two is not seen as one.
    full = scrubbed(std::move(full),
                    [this](std::string_view text) { return session_.scrubber().scrub(text); });
    for (auto& l : ui::render_report(full, width(), style_)) {
        lines.push_back(std::move(l));
    }
    if (auto where = work_elsewhere(session_, launched_in_); !where.empty()) {
        std::ranges::move(ui::text::wrap_line(clean(where), width(), 2), std::back_inserter(lines));
    }
    if (refused) {
        std::ranges::move(cure, std::back_inserter(lines));
    } else if (outcome.exit != Exit::done && !session_.over_budget() && session_.unfinished()) {
        lines.emplace_back("your next line continues it");
    }
    out_.show_all(lines);
}

// A run ended. What it never read is taken back; the first of it becomes the next run, in the
// order typed, so nothing the user entered is dropped. Otherwise the REPL goes idle.
void ReplDesk::finish_run() {
    const std::scoped_lock lock(mutex_);
    running_ = false;
    on_board_ = false;
    compacting_ = false;
    take_back_locked();
    read_.clear();
    poke_locked();
    tell_link_locked();
    if (queued_.empty()) {
        return;
    }
    Job next;
    if (queued_.front().kind == Queued::Kind::command) {
        next.line = std::move(queued_.front().text);
        next.command = next.line.substr(1, next.line.find(' ') - 1);
        queued_.pop_front();
    } else {
        while (!queued_.empty() && queued_.front().kind == Queued::Kind::line) {
            next.line += (next.line.empty() ? "" : "\n\n") + queued_.front().text;
            queued_.pop_front();
        }
    }
    log::info("repl: a queued line the run did not read starts the next run");
    start_locked(std::move(next));
    deliver_locked();
}

// With no run in flight: the unread lines leave main's mailbox and wait here, unsent; the notes
// become context.
void ReplDesk::take_back_locked() {
    sync_locked();
    while (session_.recall()) {
    }
    std::string context;
    std::erase_if(queued_, [&](const Queued& q) {
        if (q.kind == Queued::Kind::note) {
            context += (context.empty() ? "" : "\n\n") + q.text;
            return true;
        }
        return false;
    });
    if (!context.empty()) {
        session_.add_context(std::move(context));
    }
    std::ranges::for_each(queued_, [](Queued& q) { q.sent = false; });
}

// --- between runs -------------------------------------------------------------------------------

std::unique_ptr<ReplDesk::Claim> ReplDesk::claim(std::string_view command) {
    {
        const std::scoped_lock lock(mutex_);
        if (!has_run_locked()) {
            claimed_ = true;
            return std::make_unique<Claim>(*this);
        }
    }
    say(std::format("/{} runs between turns: wait for this one, or Esc", command));
    return nullptr;
}

void ReplDesk::release() {
    const std::scoped_lock lock(mutex_);
    for (auto& note : notes_) {
        session_.add_context(std::move(note));
    }
    notes_.clear();
    claimed_ = false;
    wake_.notify_all();
    poke_locked();
}

bool ReplDesk::housekeeping(const std::string& name, const std::string& args) {
    if (name == "status") {
        status();
    } else if (name == "usage") {
        usage();
    } else if (name == "mcp") {
        mcp(args);
    } else if (name == "bug") {
        bug(args);
    } else if (name == "effort") {
        effort(args);
    } else if (name == "model") {
        if (const auto mine = claim(name)) {
            choose_model(args);
        }
    } else if (name == "compact") {
        if (auto mine = claim(name)) {
            // On the worker: the prompt stays live, and an Esc stops it.
            const std::scoped_lock lock(mutex_);
            start_locked(Job{.kind = Job::Kind::compact});
        }
    } else if (name == "autocompact") {
        if (const auto mine = claim(name)) {
            autocompact(args);
        }
    } else if (name == "resume") {
        if (const auto mine = claim(name)) {
            resume(args);
        }
    } else if (name == "clear") {
        if (const auto mine = claim(name)) {
            clear();
        }
    } else {
        return false;
    }
    return true;
}

void ReplDesk::choose_model(const std::string& text) {
    const auto names = text.empty() ? std::vector<std::string>{} : std::vector{text};
    const auto listing = session_.models().list(session_.models().provider_of(text), names);
    if (!text.empty()) { // else each is a row of the list
        for (const auto& failed : listing.failed) {
            say(std::format("no model list from {}\nfix: {}", failed.line, failed.fix));
        }
    }
    // The model, then what stands in for it ("glm 5.1, then openrouter/z-ai/glm-5.1").
    std::expected<std::vector<std::string>, Error> chain;
    bool fallbacks_refused = false; // `text` names them: the reply leaves it out
    if (text.empty()) {
        auto picked = pick_model(listing);
        if (!picked && picked.error().code == ui::Code::cancelled) {
            say("model: " + session_.model() + " (unchanged)");
            say(staff_text());
            return;
        }
        if (picked) {
            chain = std::vector{picked->provider + "/" + picked->model};
        } else {
            chain = std::unexpected(Error{.exit = Exit::stopped,
                                          .message = std::move(picked.error().message),
                                          .fix = std::move(picked.error().fix)});
        }
    } else {
        chain = session_.models().match_chain(text, listing);
    }
    if (chain) {
        // The fallbacks only once the switch went through: a refused model gets none.
        if (auto ok = session_.switch_model(chain->front()); !ok) {
            chain = std::unexpected(std::move(ok.error()));
        } else if (auto used = session_.models().use_chain(*chain); !used) {
            say("/model: fallbacks not used: " + with_fix(used.error()));
            chain->resize(1); // the confirmation names only what is in use
            fallbacks_refused = true;
        }
    }
    if (!chain) {
        say("/model: " + with_fix(chain.error()));
        return;
    }
    const auto& first = chain->front();
    if (chain->size() > 1) {
        std::string rest;
        for (const auto& ref : std::span{*chain}.subspan(1)) {
            rest += (rest.empty() ? "" : ", ") + ref;
        }
        say(std::format("model: {} · then {} · saved as the default (fallbacks: this session only)",
                        first,
                        rest));
    } else {
        say(std::format("model: {}{} · saved as the default",
                        text.empty() || text == first || fallbacks_refused ? "" : text + " → ",
                        first));
    }
    say(staff_text()); // who does what now: the pick moved main, and the roles that follow it
}

void ReplDesk::help() {
    auto rows = help_rows(session_.file_commands(), width(), style_);
    for (auto& row : rows) {
        row = session_.scrubber().scrub(row);
    }
    out_.say_all(rows);
}

// At once, also for a run in flight: its next request thinks as much as this says.
void ReplDesk::effort(const std::string& typed) {
    auto& hub = session_.hub();
    const auto ref = split_ref(session_.model());
    if (!ref) {
        return; // a session has a model: it does not open without one
    }
    std::string word = typed;
    if (word.empty()) {
        const auto words = effort_words();
        std::vector<ui::Choice::Option> options;
        for (const auto& w : words) {
            options.push_back({.word = w.word, .means = w.means});
        }
        const auto now = std::ranges::find(words, true, &ui::Command::Word::now) - words.begin();
        const auto picked = choose(std::format("Effort · {}", ref->model),
                                   {.left = "Faster", .right = "Smarter"},
                                   std::move(options),
                                   static_cast<std::size_t>(now));
        if (!picked) {
            return;
        }
        word = words.at(*picked).word;
    }
    const auto level = provider::reasoning_from(word);
    if (!level && word != "auto") {
        std::string takes;
        for (const auto& w : effort_words()) {
            takes += (takes.empty() ? "" : ", ") + w.word;
        }
        say(std::format("/effort {}: on {} it takes {}", word, ref->model, takes));
        return;
    }
    hub.set_effort(level);
    auto said = level ? std::format("thinking: {} until you leave lol", word)
                      : std::format("thinking: auto ({} on {})",
                                    provider::name_of(hub.default_effort("main", *ref)),
                                    ref->model);
    if (const auto thinks = hub.thinks(*ref); !thinks) {
        said += std::format(" · nobody says that {} can think: no level is sent", ref->model);
    } else if (!*thinks) {
        said += std::format(" · {} does not think: no level is sent", ref->model);
    } else if (const auto most =
                   provider::within(level.value_or(provider::Reasoning::off), hub.efforts(*ref));
               level && most != *level) {
        said += std::format(
            " · {} is not known to take that: it gets {}", ref->model, provider::name_of(most));
    }
    say(said);
}

std::vector<ui::Command::Word> ReplDesk::effort_words() const {
    using Level = provider::Reasoning;
    const auto ref = split_ref(session_.model());
    if (!ref) {
        return {};
    }
    const auto& hub = session_.hub();
    auto levels = hub.efforts(*ref);
    if (levels.empty()) {
        levels = {Level::low, Level::medium, Level::high};
    }
    levels.insert(levels.begin(), Level::off);
    const auto means = [](Level level) -> std::string_view {
        switch (level) {
        case Level::off:
            return "no thinking: the fastest and cheapest";
        case Level::low:
            return "a little thinking";
        case Level::medium:
            return "more thinking";
        case Level::high:
            return "a lot of thinking: slower, and costs more";
        case Level::xhigh:
            return "still more, for long hard work: slow and dear";
        case Level::max:
            break;
        }
        return "all it can: the slowest and dearest by far";
    };
    std::vector<ui::Command::Word> words{
        {.word = "auto",
         .means = std::format("the default: {} on {}, more for judges",
                              provider::name_of(hub.default_effort("main", *ref)),
                              ref->model)}};
    // Set on another model, a level this one lacks shows as what it gets: the next one it has.
    const auto now = hub.effort();
    const auto gets =
        now ? std::ranges::lower_bound(levels, provider::within(*now, levels)) : levels.end();
    const auto at =
        now ? std::min(gets - levels.begin(), std::ssize(levels) - 1) + 1 : std::ptrdiff_t{0};
    for (const auto level : levels) {
        words.push_back({.word = std::string{provider::name_of(level)},
                         .means = std::format("{}, for main and the workers until you leave lol",
                                              means(level))});
    }
    words.at(static_cast<std::size_t>(at)).now = true;
    return words;
}

// When `policy` (`auto`, `70%`, `off`) shortens the conversation with this model.
std::string ReplDesk::compacts(std::string_view policy) const {
    const auto parsed = agent::CompactPolicy::parse(policy);
    const auto tokens = parsed ? session_.compact_at(*parsed) : std::nullopt;
    const auto window = session_.context_window(session_.model());
    if (!tokens) {
        return "never: a full context stops the request";
    }
    return std::format("at {} tokens{}",
                       ui::show::tokens(static_cast<std::uint64_t>(*tokens)),
                       window > 0
                           ? std::format(" of the {} this model holds",
                                         ui::show::tokens(static_cast<std::uint64_t>(window)))
                           : "");
}

void ReplDesk::autocompact(const std::string& typed) {
    auto policy = typed;
    if (policy.empty()) {
        std::vector<ui::Choice::Option> options;
        for (const auto* word : {"auto", "50%", "60%", "70%", "80%", "90%", "100%", "off"}) {
            options.push_back({.word = word, .means = compacts(word)});
        }
        options.front().means =
            "the default: 200k tokens, or when a smaller window is full. Here " +
            options.front().means;
        const auto now = session_.autocompact().str();
        if (!std::ranges::contains(options, now, &ui::Choice::Option::word)) {
            // One typed once: in its place among the others.
            const auto percent = [](std::string_view word) {
                int n = 0;
                std::from_chars(word.data(), word.data() + word.size(), n);
                return n;
            };
            const auto above = std::ranges::find_if(
                options.begin() + 1, options.end() - 1, [&](const ui::Choice::Option& option) {
                    return percent(option.word) > percent(now);
                });
            options.insert(above, {.word = now, .means = compacts(now)});
        }
        const auto at = std::ranges::find(options, now, &ui::Choice::Option::word);
        const auto picked =
            choose(std::format("Auto-compact · {}", ui::show::model(session_.model())),
                   {.left = "Shorter memory, cheaper", .right = "Longer memory"},
                   options,
                   static_cast<std::size_t>(at - options.begin()));
        if (!picked) {
            return;
        }
        policy = options[*picked].word;
    }
    const auto set = session_.set_autocompact(policy);
    say(set ? std::format("autocompact: {} · {}", *set, compacts(*set))
            : "/autocompact: " + set.error());
}

std::optional<std::size_t> ReplDesk::choose(std::string title,
                                            ui::Choice::Ends ends,
                                            std::vector<ui::Choice::Option> options,
                                            std::size_t now) {
    auto keys = ui::TtyKeys::open(STDIN_FILENO);
    if (!keys) {
        say(keys.error().message);
        return std::nullopt;
    }
    ui::Choice choice{std::move(title), std::move(ends), std::move(options), now};
    // A question of main's waits only so long: the slider must not hide it.
    const auto picked = [&] {
        const Picking mine{*this};
        return ui::run_choice(screen_, **keys, choice, style_, [this] {
            return picks_.waiting() > 0 || wanted_elsewhere();
        });
    }();
    if (!picked && picked.error().code != ui::Code::cancelled) {
        say(picked.error().message);
    } else if (!picked && picks_.waiting() > 0) {
        say("answer the question first, or type the value with the command: /effort high, "
            "/autocompact 80%");
    }
    return picked ? std::optional{*picked} : std::nullopt;
}

// Auto staff's own line when it picked; else who runs each role, which is main unless words
// moved one.
std::string ReplDesk::staff_text() const {
    if (auto line = session_.staff_line(); !line.empty()) {
        return line;
    }
    const auto staff = session_.staff_now(); // the views below point into it
    const auto main = ui::show::model(staff.main);
    // A role's list, short: its first model and how many more (`worker ds-4 +3`).
    const auto shown = [](const agent::Lineup& lineup) {
        const auto more = lineup.mix.size() + lineup.fallbacks.size();
        const auto first = std::string{ui::show::model(lineup.first())};
        return more > 1 ? std::format("{} +{}", first, more - 1) : first;
    };
    const std::array<std::pair<std::string_view, std::string>, 5> roles{{
        {"plan", shown(staff.plan)},
        {"worker", shown(staff.worker)},
        {"explore", shown(staff.explore)},
        {"judge", shown(staff.judge)},
        {"compact", shown(staff.compact)},
    }};
    std::string others;
    for (const auto& [role, model] : roles) {
        if (!model.empty() && model != main) {
            others += std::format(" · {} {}", role, model);
        }
    }
    return others.empty() ? std::format("staff: every role on {}", main)
                          : std::format("staff: main {}{}", main, others);
}

ModelListFacts ReplDesk::list_facts(const provider::ScoreIndex& scores) const {
    return {
        .info = [this](std::string_view provider,
                       std::string_view model) { return session_.model_info(provider, model); },
        .account = [this](std::string_view provider) { return session_.account_reading(provider); },
        .scrub = [this](std::string_view said) { return session_.scrubber().scrub(said); },
        .scores = scores,
        .current = session_.model()};
}

std::expected<ui::ModelChoice, ui::Error> ReplDesk::pick_model(ModelListing listing) {
    auto& models = session_.models();
    // The profile in use first, the others as they are configured.
    std::ranges::stable_partition(
        listing.providers,
        [now = models.profile_in_use()](const auto& p) { return p.profile == now; });
    models.read_accounts(listing);
    const auto scores = session_.scores();
    const auto facts = list_facts(scores);
    const auto choices = model_choices(listing, facts);
    const auto sources = model_sources(listing, facts, std::chrono::system_clock::now());
    auto keys = ui::TtyKeys::open(STDIN_FILENO);
    if (!keys) {
        return std::unexpected(std::move(keys.error()));
    }
    LeavingKeys leaving(**keys, [this] { return wanted_elsewhere(); });
    const Picking mine{*this};
    return ui::run_model_picker(screen_, leaving, choices, sources, style_);
}

void ReplDesk::set_picking(bool on) {
    const std::scoped_lock lock(mutex_);
    picking_ = on;
}

void ReplDesk::resume(const std::string& args) {
    auto recent = session_.recent();
    if (!recent) {
        say("/resume: " + with_fix(recent.error()));
        return;
    }
    std::erase_if(*recent, [this](const store::Session& s) { return s.id == session_.id(); });
    if (recent->empty()) {
        say("/resume: no other session here" + session_.of_gone_dirs());
        return;
    }
    std::size_t index = 0;
    if (!args.empty()) {
        const auto* const end = args.data() + args.size();
        const auto [at, ec] = std::from_chars(args.data(), end, index);
        if (ec != std::errc{} || at != end || index < 1 || index > recent->size()) {
            say(std::format("/resume {}: pick 1 to {}", args, recent->size()));
            return;
        }
        --index;
    } else if (recent->size() > 1) {
        const auto picked = [&] {
            const Picking mine{*this};
            return pick_session(
                screen_, style_, *recent, {}, [this] { return wanted_elsewhere(); });
        }();
        if (!picked) {
            say("/resume: " + picked.error().message);
            return;
        }
        index = *picked;
    }
    switch_to(recent->at(index).id, {});
}

void ReplDesk::clear() {
    switch_to(std::nullopt, session_.model());
}

// What does a /resume (of session `id`) or a /clear once only a lol started anew can: `lol` starts
// it, and a session of `lol -w` is found only from its worktree.
std::string ReplDesk::way_on(std::string_view lol, std::optional<std::int64_t> id) {
    const auto where = flags_.worktree.empty() ? "" : " -w " + flags_.worktree;
    const auto resume = [&](std::int64_t session) {
        return std::format("{} --resume={}{}{}", lol, cli::kSessionId, session, where);
    };
    if (id) {
        return "/exit, then " + resume(*id);
    }
    const auto anew = std::format("/exit, then {}{}", lol, where);
    // One without a line is deleted as lol leaves.
    const auto kept = session_.recent();
    return kept && std::ranges::contains(*kept, session_.id(), &store::Session::id)
               ? anew + "; this session goes on with " + resume(session_.id())
               : anew;
}

// The next session opens beside this one, so a failure leaves the user where they were. The
// REPL leaves this one when it sees leaving().
void ReplDesk::switch_to(std::optional<std::int64_t> id, std::string model) {
    if (id && session_.open_elsewhere(*id)) { // before anything is stopped for it
        say(std::format("/resume: session {} is open in another lol", *id));
        return;
    }
    const std::string_view command = id ? "resume" : "clear";
    if (auto ok = session_.opens_another(); !ok) { // nor is anything stopped for this
        const auto told =
            db_error(std::move(ok.error()), [&](std::string_view lol) { return way_on(lol, id); });
        say(std::format("/{}: {}", command, with_fix(told)));
        return;
    }
    auto run = flags_;
    run.prompt.clear();
    run.resume.clear();
    run.model = std::move(model); // empty: a resumed session goes on with its own
    // The cap is for this lol, not per session: the next one gets what is left of it, which is
    // known once this session's agents spend no more. Their end starts nothing here.
    {
        const std::scoped_lock lock(mutex_);
        quiet_ = true;
    }
    const bool agents = session_.agents_at_work();
    session_.halt_agents();
    run.max_cost_usd = session_.ledger().left_usd();
    if (run.max_cost_usd && *run.max_cost_usd <= 0) {
        say("--max-cost is spent: start lol again with a new cap");
        return;
    }
    auto opened = open_(id, run);
    if (!opened) {
        say(std::format("/{}: {}{}",
                        command,
                        with_fix(opened.error()),
                        agents ? ". This session's agents were stopped for it" : ""));
        return;
    }
    (*opened)->hub().set_effort(session_.hub().effort()); // until lol exits, not the session
    {
        const std::scoped_lock lock(mutex_);
        leaving_ = true;
    }
    next_ = std::make_unique<Next>(Next{.session = std::move(*opened), .flags = std::move(run)});
}

// --- answers without a model --------------------------------------------------------------------

void ReplDesk::usage() {
    auto lines = ui::agent_table(board_.rows(/*main=*/true), width(), style_);
    if (lines.size() == 1) {
        lines.clear(); // the header alone: nothing ran yet
    }
    const auto spent = session_.ledger().session();
    lines.push_back(" session  " + spent_text(spent) + "  (judge, compaction and pulses included)");
    if (const auto here = session_.ledger().totals(); here.tokens != spent.tokens) {
        // Taken up again: the rows of the agents above are of this part.
        lines.push_back(" of that  " + spent_text(here) + "  since it was opened here");
    }
    const auto totals = session_.usage_since(ui::show::day_start(std::chrono::system_clock::now()));
    if (!totals) {
        lines.push_back(" today    unknown: " + totals.error());
    } else {
        for (const auto& t : *totals) {
            lines.push_back(
                std::format(" today    {}  {}/{}",
                            spent_text({.tokens = t.tokens.in + t.tokens.out + t.tokens.cached,
                                        .cost_usd = t.cost_usd}),
                            t.provider,
                            t.model));
        }
    }
    const auto provider = session_.models().provider_of(session_.model());
    const bool answered = session_.models().read_account(provider);
    if (const auto account = session_.account(); account.empty()) {
        if (!answered) {
            lines.push_back(
                std::format(" account  {} · not known yet, ask again in a moment", provider));
        }
    } else {
        lines.push_back(" account  " + account);
        if (const auto reading = session_.account_reading(provider);
            reading && !reading->sources.empty()) {
            auto pool = source_facts(reading->sources);
            if (std::ranges::any_of(pool, &std::string::empty, &ui::SourceFacts::billing)) {
                const provider::ScoreIndex unused;
                add_billing(pool,
                            model_choices(session_.models().list(provider), list_facts(unused)));
            }
            std::ranges::move(
                ui::source_rows(pool, std::chrono::system_clock::now(), width(), style_),
                std::back_inserter(lines));
        }
    }
    for (auto& l : lines) {
        l = session_.scrubber().scrub(l);
    }
    out_.say_all(lines);
}

void ReplDesk::bug(const std::string& text) {
    const auto staff = session_.staff_now();
    const auto report = file_bug_report(
        {.text = text,
         .cwd = session_.repo_root().empty() ? session_.cwd() : session_.repo_root(),
         .owner = session_.command_owner(),
         .session = session_.id(),
         .models = {{"main", staff.main},
                    {"worker", staff.worker.first()},
                    {"explore", staff.explore.first()},
                    {"judge", staff.judge.first()},
                    {"compact", staff.compact.first()}},
         .scrubber = &session_.scrubber(),
         .narrow = true});
    std::vector<std::string> lines;
    for (const auto& line : report) {
        std::ranges::move(ui::text::wrap_line(clean(line), width(), 2), std::back_inserter(lines));
    }
    out_.say_all(lines);
}

void ReplDesk::mcp(const std::string& args) {
    if (!args.empty()) {
        say("/mcp only lists: add a server to .mcp.json or ~/.lol/mcp.json; the next turn has it");
        return;
    }
    const auto servers = session_.mcp_status();
    if (servers.empty()) {
        say("no MCP server configured: add one to .mcp.json or ~/.lol/mcp.json");
        return;
    }
    std::vector<std::string> lines;
    for (const auto& s : servers) {
        lines.push_back("  " + clean(s));
    }
    out_.say_all(lines);
}

// `/status` and Ctrl-S: the pulse of a run in flight; with none, what lol knows, for free.
void ReplDesk::status() {
    {
        const std::scoped_lock lock(mutex_);
        if (!has_run_locked()) {
            board_.seed_todo(session_.todo()); // a resumed list shows before its first run
        }
    }
    // What lol knows, for free: every item, before the pulse.
    out_.say_all(ui::checklist(board_.checklist(), /*whole=*/true, width(), style_));
    std::optional<std::string> paused;
    {
        const std::scoped_lock lock(mutex_);
        if (has_run_locked()) {
            if (session_.over_budget()) {
                say("no pulse: --max-cost is reached");
            } else if (!start_pulse_locked()) {
                say("no pulse now: one is being written, or the run is just starting or ending");
            }
            return;
        }
        paused = paused_;
    }
    if (paused) {
        say_paused(*paused);
    }
    say(std::format(" {} · {} · session {}",
                    paused ? "paused" : "idle",
                    session_.model(),
                    spent_text(session_.ledger().session())));
}

bool ReplDesk::start_pulse_locked() {
    return pulses_ && !session_.over_budget() &&
           pulser_.start(session_.compact_model(), board_.pulse_state(), board_.pace());
}

void ReplDesk::pulse_written(std::expected<Pulser::Written, std::string> written) {
    if (!written) {
        say("no pulse: " + brief(written.error()));
        return;
    }
    const auto& [pulse, state] = *written;
    if (pulse.eta) {
        board_.set_eta(*pulse.eta, pulse.range);
    }
    if (link_ != nullptr) {
        link_->pulse(pulse_of(pulse, state));
    }
    const auto view = board_.whole_view(session_.ledger(), std::nullopt);
    auto lines = ui::render_pulse(pulse,
                                  state,
                                  {.tokens = view.tokens,
                                   .tokens_subs = view.tokens_subs,
                                   .cost_usd = view.cost.usd,
                                   .cost_estimated = view.cost.estimated},
                                  ui::show::clock_hm(std::chrono::system_clock::now()),
                                  width(),
                                  style_);
    for (auto& l : lines) {
        l = session_.scrubber().scrub(l);
    }
    out_.show_all(lines);
}

void ReplDesk::mail(const std::string& to, const std::string& text) {
    // A delivery shows as its ✉ line.
    if (const auto sent = session_.mail(to, text); !sent) {
        say(sent.error());
    }
}

// --- !cmd ---------------------------------------------------------------------------------------

void ReplDesk::shell(const std::string& command) {
    {
        const std::scoped_lock lock(mutex_);
        if (!shell_command_) {
            shell_command_ = {command, std::chrono::steady_clock::now()};
            poke_locked();
        } else {
            out_.say("one ! command at a time: wait for it, or Esc");
            return;
        }
    }
    shell_ =
        start_thread([this, command](const std::stop_token& stop) { run_shell(stop, command); });
}

void ReplDesk::run_shell(const std::stop_token& stop, const std::string& command) {
    const std::vector<std::string> argv{"bash", "-c", command};
    const auto started = std::chrono::steady_clock::now();
    auto owner = session_.command_owner();
    owner.stop = stop; // Esc, or this desk going away
    owner.grace = kShellGrace;
    const auto ran = run_command(argv, session_.cwd(), kShellTimeout, owner);
    session_.user_ran(command);
    ui::ToolLine line{.ok = ran && ran->exit == 0, .name = "!" + command};
    std::string how;
    if (!ran) {
        how = ran.error();
    } else {
        how = ran->stopped      ? "stopped: Esc"
              : ran->exit == -1 ? "killed by a signal"
                                : std::format("exit {}", ran->exit);
        line.output = clean(ui::text::overprinted(ran->out + ran->err.shown()));
    }
    const auto took = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - started);
    line.name = clean(line.name);
    line.note = std::format("({}, {})", how, ui::show::duration(took));
    {
        // Before it shows: a line typed at the sight of it must come after it.
        const std::scoped_lock lock(mutex_);
        shell_command_.reset();
        add_note_locked(std::format("The user ran `{}` themselves ({}). Its output:\n{}",
                                    line.name.substr(1),
                                    how,
                                    middle_cut(line.output, kNoteCap)));
        poke_locked();
    }
    out_.say_all(ui::tool_detail(line, width(), kDetailLines, style_));
}

// Output the model sees with whatever it reads next; it starts nothing by itself.
void ReplDesk::add_note_locked(std::string text) {
    if (has_run_locked()) {
        queued_.push_back({.kind = Queued::Kind::note, .text = std::move(text), .typed = {}});
        deliver_locked();
    } else if (claimed_) {
        notes_.push_back(std::move(text));
    } else {
        session_.add_context(std::move(text));
    }
}

// --- the live rows ------------------------------------------------------------------------------

std::filesystem::path ReplDesk::attach_root() const {
    return session_.repo_root().empty() ? session_.cwd() : session_.repo_root();
}

void ReplDesk::poke_locked() {
    poked_ = true;
    tick_.notify_all();
}

void ReplDesk::wait_tick(const std::stop_token& stop, bool owed) {
    std::unique_lock lock(mutex_);
    const bool moving = owed || has_run_locked() || shell_command_;
    (void)tick_.wait_for(lock, stop, moving ? kBusyTick : kIdleTick, [this] { return poked_; });
    poked_ = false;
}

std::vector<std::string>
ReplDesk::frame_locked(const ui::RunView& view, bool running, std::size_t& held) {
    std::vector<std::string> frame;
    frame = picks_.render(width(), screen_.held_room(), style_); // none, most of the time
    held = frame.size();
    if (compacting_) {
        frame.emplace_back(" ● compacting the conversation · Esc stops it");
    } else if (running) {
        for (auto& row : ui::run_rows(view, width(), style_, std::chrono::steady_clock::now())) {
            frame.push_back(std::move(row));
        }
    } else if (paused_) {
        frame.push_back(ui::paused_line(brief(*paused_), width(), style_));
    } else {
        frame.push_back(ui::idle_line(view, width(), style_));
    }
    if (shell_command_) {
        const auto took = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - shell_command_->second);
        frame.push_back(ui::text::truncate(
            std::format(" ● {} · !{}", ui::show::duration(took), brief(shell_command_->first)),
            width()));
    }
    // Main's row while it works: what it does now, and for how long.
    const auto agents = board_.rows(/*main=*/running && !compacting_);
    for (auto& row : ui::panel(agents, std::chrono::steady_clock::now(), width(), style_)) {
        frame.push_back(std::move(row));
    }
    std::vector<std::string> waiting;
    for (const auto& q : queued_) {
        if (q.kind != Queued::Kind::note) {
            waiting.push_back(clean(q.typed));
        }
    }
    for (auto& row : ui::queued_rows(waiting, width(), style_)) {
        frame.push_back(std::move(row));
    }
    return frame;
}

TitleState ReplDesk::title_locked(const ui::RunView& view) const {
    TitleState t;
    t.repo = brief(session_.cwd().filename().string());
    // How a run ended shows, and rings, once the REPL takes what runs between two.
    t.state = running_ && !compacting_ ? RunState::working : state_;
    t.reason = state_reason_;
    if (const auto n = picks_.waiting(); n > 0) {
        t.state = RunState::asking;
        t.reason = std::format("{} pick{}", n, n == 1 ? "" : "s");
    }
    if (t.state != RunState::working) {
        return t;
    }
    if (!view.resumes_at.empty()) {
        t.state = RunState::parked;
        t.reason = "resumes " + view.resumes_at;
        return t;
    }
    if (!view.waits_for.empty()) {
        t.state = RunState::parked;
        t.reason = "waiting for " + view.waits_for;
        return t;
    }
    if (const auto at = std::ranges::find(view.stages, ui::StageState::active, &ui::Stage::state);
        at != view.stages.end()) {
        t.stage = at->name;
        if (at->total > 0) {
            t.percent = at->done * 100 / at->total;
        }
    }
    t.eta = view.eta;
    t.eta_range = view.eta_range;
    t.prs_open = board_.prs_open();
    t.cost_usd = view.cost.usd;
    return t;
}

// Terminal title, and the bell on done/blocked/stopped (18-fleet): through the Screen, which owns
// the terminal.
void ReplDesk::show_title_locked(const TitleState& state) {
    screen_.set_title(title_text(state));
    if (rings_bell(rung_, state.state)) {
        if (auto ok = screen_.bell(); !ok) {
            log::warn("bell: {}", ok.error().message);
        }
    }
    rung_ = state.state;
}

void ReplDesk::offer_locked() {
    auto commands = command_list(files_);
    for (auto& c : commands) {
        c.takes = session_.scrubber().scrub(c.takes);
        c.does = session_.scrubber().scrub(c.does);
        if (c.name == "effort") {
            c.words = effort_words();
        } else if (c.name == "autocompact") {
            const auto now = session_.autocompact().str();
            for (const std::string_view word : {"auto", "off"}) {
                c.words.push_back(
                    {.word = std::string{word}, .means = compacts(word), .now = word == now});
            }
            if (now != "auto" && now != "off") {
                c.words.insert(c.words.begin() + 1,
                               {.word = now, .means = compacts(now), .now = true});
            }
        }
    }
    completions_({.commands = std::move(commands), .agents = agents_, .root = attach_root()});
}

void ReplDesk::tick() {
    bool begun = false; // asked before the view, which is then of the run at work
    {
        const std::scoped_lock lock(mutex_);
        begun = on_board_;
    }
    auto view = board_.whole_view(session_.ledger(), session_.compact_at());
    view.fuel = session_.fuel();
    const auto main = split_ref(session_.model());
    if (const auto set = session_.hub().effort();
        set && main && session_.hub().thinks(*main) == true) {
        view.effort = provider::name_of(*set);
    }
    // The live staff, main first: what an idle REPL or a run before its first agent shows.
    std::vector<std::string> staff_models;
    {
        const auto staff = session_.staff_now();
        staff_models.emplace_back(
            ui::show::model(staff.main.empty() ? session_.model() : staff.main));
        for (const auto& worker : staff.worker.mix) {
            staff_models.emplace_back(ui::show::model(worker));
        }
    }
    // A command file added since is offered after the next look.
    const auto now = std::chrono::steady_clock::now();
    const bool look = !files_looked_ || now - *files_looked_ >= kFilesEvery;
    if (look) {
        files_looked_ = now;
    }
    auto files = look ? session_.file_commands() : std::vector<FileCommand>{};
    std::vector<std::string> frame;
    std::size_t held = 0;
    {
        const std::scoped_lock lock(mutex_);
        sync_locked();
        // Idle, the last run's agents are not what the next one runs on; a run shows its agents
        // once it has some.
        const bool running = begun && has_run_locked();
        if (!running || view.models.empty()) {
            view.models = std::move(staff_models);
        }
        frame = frame_locked(view, running, held);
        show_title_locked(title_locked(view));
        tell_link_locked();
        if (running_ && !compacting_ && !pulser_.hopeless() &&
            schedule_.due(board_.elapsed(), ui::fingerprint(board_.pulse_state()))) {
            (void)start_pulse_locked(); // one being written already is as good
        }
        if (woken_) {
            wake_.notify_all();
        }
    }
    // What is on the screen can be completed: Tab learns the names before the frame shows. They are
    // read after it was made, and an agent has its mailbox before its row, so none is missing.
    auto agents = session_.agents();
    {
        const std::scoped_lock lock(mutex_);
        if (look) {
            files_ = std::move(files);
        }
        if (look || agents != agents_) {
            agents_ = std::move(agents);
            offer_locked();
        }
        if (!picking_) { // a picker owns the rows while it is open
            screen_.set_frame(std::move(frame), held);
        }
    }
    say_checklist_news();
}

void ReplDesk::say_checklist_news() {
    if (board_.take_checklist_news()) {
        out_.show_all(ui::checklist(board_.checklist(), /*whole=*/false, width(), style_));
    }
}

ui::SessionSummary summary_of(const store::Session& session,
                              store::TimePoint now,
                              const std::filesystem::path& locks) {
    const auto tokens =
        session.tokens.in + session.tokens.out + session.tokens.cached + session.tokens_subs;
    ui::SessionSummary out{
        .age = std::chrono::duration_cast<std::chrono::seconds>(now - session.updated_at),
        .title = session.title.empty() ? session.model : session.title,
        .status = session.status,
        .tokens = static_cast<std::uint64_t>(std::max<std::int64_t>(tokens, 0))};
    // No lol wrote its end: a kill, a power cut, a disk that was full.
    if (session.status == "active" && !store::SessionLock::held(locks, session.id)) {
        out.status = "stopped: cut off";
    }
    const auto work = work_state_from(session.run_json);
    // Counted as the status line does: what was dropped is no part of the work, and a PR that was
    // only reviewed has no state and is not the run's.
    for (const auto& item : work.todo) {
        out.done += item.status == tools::TodoStatus::done ? 1 : 0;
        out.total += item.status == tools::TodoStatus::dropped ? 0 : 1;
    }
    if (session.status == "done" && out.done == out.total) {
        out.total = 0; // `done` says it
    }
    if (work.run) {
        for (const auto& pr : work.run->prs) {
            out.prs_merged += pr.state == "merged" ? 1 : 0;
            out.prs_opened += pr.state.empty() ? 0 : 1;
        }
        if (const auto plan =
                plan_dir_of(session.repo_root, session.cwd, work.run->plan.dir, work.run->goal)) {
            out.plan = plan->filename().string();
        }
    }
    return out;
}

namespace {

// The whole titles, and what was typed in each session.
std::vector<ui::Beyond> beyond_rows(std::span<const store::Session> sessions,
                                    std::span<const ui::SessionSummary> summaries,
                                    const std::filesystem::path& file) {
    constexpr std::size_t kSaid = std::size_t{16} << 10U; // of a session: more is a pasted file
    constexpr std::chrono::milliseconds kWait{200};       // for a lol.db that somebody locks
    auto db = store::Db::open_to_read(file, kWait);
    if (!db) {
        log::warn("typed lines: {}", db.error().message);
    }
    std::vector<ui::Beyond> out;
    out.reserve(sessions.size());
    for (std::size_t i = 0; i < sessions.size(); ++i) {
        ui::Beyond beyond{.whole = ui::show::one_line(summaries[i].title), .said = {}};
        const auto lines = db ? store::typed::of_session(*db, sessions[i].id, kSaid)
                              : store::Result<std::vector<std::string>>{};
        for (const auto& line : lines.value_or(std::vector<std::string>{})) {
            if (const auto pieces = typed_from_json(line)) {
                for (const auto& piece : *pieces) {
                    beyond.said += piece.text;
                }
            }
            beyond.said += '\n'; // no word goes over two lines
        }
        out.push_back(std::move(beyond));
    }
    return out;
}

} // namespace

std::expected<std::size_t, Error> pick_session(ui::Screen& screen,
                                               const ui::Style& style,
                                               std::span<const store::Session> sessions,
                                               std::string typed,
                                               std::function<bool()> leaves) {
    const auto paths = store::Paths::from_env();
    if (!paths) {
        return std::unexpected(setup_error(paths.error().message, paths.error().fix));
    }
    const auto now = std::chrono::system_clock::now();
    std::vector<ui::SessionSummary> summaries;
    summaries.reserve(sessions.size());
    for (const auto& s : sessions) {
        summaries.push_back(summary_of(s, now, paths->locks()));
    }
    auto keys = ui::TtyKeys::open(STDIN_FILENO, std::move(typed));
    if (!keys) {
        return std::unexpected(
            Error{.exit = Exit::config, .message = keys.error().message, .fix = {}});
    }
    ui::Picker picker{"/resume",
                      ui::resume_rows(summaries, screen.size().cols),
                      true,
                      beyond_rows(sessions, summaries, paths->db())};
    LeavingKeys leaving(**keys, std::move(leaves));
    auto picked = ui::run_picker(screen, leaving, picker, style);
    screen.set_frame({});
    if (!picked) {
        return std::unexpected(Error{.exit = Exit::config,
                                     .message = picked.error().message,
                                     .fix = "pick one: lol -r <n>, or start one: lol"});
    }
    return *picked;
}

} // namespace lol::app
