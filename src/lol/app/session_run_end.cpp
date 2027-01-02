// What a run leaves once its agent has ended: its outcome, what is stored of it, and what lol says
// under its report.
#include "lol/agent/history.hpp"
#include "lol/app/log.hpp"
#include "lol/app/loosened.hpp"
#include "lol/app/record_gate.hpp"
#include "lol/app/scratch_left.hpp"
#include "lol/app/session.hpp"
#include "lol/app/uncommitted_proof.hpp"
#include "lol/app/unpushed.hpp"
#include "lol/ui/markdown.hpp"

#include <algorithm>
#include <chrono>
#include <format>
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

constexpr std::size_t kNamed = 5; // of what a run leaves, in a line under its question

// "<fact>: a, b, c, d, e and 2 more.", in lines of 80 columns.
std::string named(std::string_view fact, std::span<const std::string> names) {
    constexpr std::size_t kColumns = 80;
    auto out = std::string{fact} + ":";
    auto column = out.size();
    const auto shown = std::min(names.size(), kNamed);
    for (std::size_t i = 0; i < shown; ++i) {
        const auto piece =
            names[i] + (i + 1 < shown          ? ","
                        : shown < names.size() ? std::format(" and {} more.", names.size() - shown)
                                               : ".");
        const bool wraps = column + 1 + piece.size() > kColumns;
        column = (wraps ? 2 : column + 1) + piece.size();
        out += (wraps ? "\n  " : " ") + piece;
    }
    return out;
}

// A line of such a list, broken after a `,` or `;` to the same width.
std::string in_columns(std::string_view line) {
    constexpr std::size_t kColumns = 80;
    std::string out;
    std::size_t column = 0;
    while (!line.empty()) {
        const auto sign = line.find_first_of(",;");
        auto piece = line.substr(0, sign == line.npos ? sign : sign + 1);
        line.remove_prefix(piece.size());
        if (column > 0 && column + piece.size() > kColumns) {
            piece.remove_prefix(piece.starts_with(' ') ? 1 : 0);
            out += "\n  ";
            column = 2;
        }
        out += piece;
        column += piece.size();
    }
    return out;
}

asio::awaitable<std::string> nothing() {
    co_return std::string{};
}

// The commits a run that stops to ask leaves, for a line under its question: they stand on what
// nobody has confirmed, and the working tree alone does not show them. Not what the run took in (it
// is older than `began`) or landed (it is on a remote's default branch). Empty: none, or git does
// not say.
asio::awaitable<std::string> commits_left(agent::Shell& shell,
                                          fs::path cwd,
                                          std::string commit,
                                          std::chrono::system_clock::time_point began) {
    if (commit.empty()) {
        co_return std::string{};
    }
    const auto r = co_await shell.run(
        std::format(
            "git rev-list --abbrev-commit --since={} {}..HEAD --not --remotes='*/HEAD' "
            "--remotes='*/main' --remotes='*/master'",
            std::chrono::duration_cast<std::chrono::seconds>(began.time_since_epoch()).count(),
            commit),
        std::move(cwd));
    if (!r || r->exit_code != 0) {
        log::warn("commits of the run: git: {}", r ? r->output : r.error());
        co_return std::string{};
    }
    std::vector<std::string> hashes;
    for (const auto part : std::views::split(r->output, '\n')) {
        const std::string_view hash{part};
        if (hash.empty() || hash.find_first_not_of("0123456789abcdef") != std::string_view::npos) {
            continue; // the end, or a warning of git's
        }
        hashes.emplace_back(hash);
    }
    if (hashes.empty()) {
        co_return std::string{};
    }
    co_return named("Committed before the question, not accepted by anyone yet", hashes) +
        std::format("\nLook at {} before you merge.", hashes.size() == 1 ? "it" : "them");
}

// The files a run changed and did not commit, for a line under its report. Not what the user `had`
// uncommitted and the run left as it was. Empty: none. When git does not say, only a run that
// `asks` tells that: under every report outside a repository it would be noise. What `data` names
// has a line of its own.
asio::awaitable<std::string> changes_left(agent::Shell& shell,
                                          fs::path cwd,
                                          guards::UserWork had,
                                          bool asks,
                                          std::vector<DataChange> data) {
    constexpr std::string_view kFact = "Changed, not committed";
    auto files = co_await uncommitted_since(shell, std::move(cwd), std::move(had));
    if (!files) {
        co_return asks ? std::format("{}: unknown ({}).", kFact, files.error()) : std::string{};
    }
    std::erase_if(*files, [&data](const std::string& file) {
        return std::ranges::contains(data, file, &DataChange::path);
    });
    co_return files->empty() ? std::string{} : named(kFact, *files);
}

// The databases that are not as they were before the run, for a line under its report.
std::string data_left(const std::vector<DataChange>& data) {
    std::vector<std::string> files;
    files.reserve(data.size());
    for (const auto& [path, how] : data) {
        files.push_back(how == "changed" ? path : std::format("{} ({})", path, how));
    }
    return files.empty() ? std::string{}
                         : named("Database files changed since this run began", files);
}

// The pages it changed that no agent looked at: tests are green on a page that nobody can read.
std::string pages_unseen(const std::vector<std::string>& pages) {
    return pages.empty() ? std::string{} : named("Changed, not looked at in a browser", pages);
}

bool finished(const agent::RunResult& result) {
    using S = agent::RunResult::Status;
    return result.status == S::done || result.status == S::met;
}

// A woken run that stopped to ask goes on inside the `older` one it woke beside.
void go_on_inside(Unfinished& left, const Unfinished& older) {
    left.goal +=
        std::format("\nIt woke beside an unfinished run, whose goal still stands:\n{}", older.goal);
    left.done_when.insert(left.done_when.end(), older.done_when.begin(), older.done_when.end());
    left.gaps.insert(left.gaps.end(), older.gaps.begin(), older.gaps.end());
    left.report = older.report;
    left.model = left.model.empty() ? older.model : left.model;
    left.plan = older.plan;
    left.judged = left.judged || older.judged;
    left.user_work = older.user_work;
    left.start_commit = older.start_commit;
    left.started_at = older.started_at;
    left.begun = left.begun || older.begun;
    left.so_far = older.so_far;
    left.decided.insert(left.decided.begin(), older.decided.begin(), older.decided.end());
}

std::string under(const std::string& report, const std::string& below) {
    return report + (report.empty() || below.empty() ? "" : "\n\n") + below;
}

} // namespace

std::string Outcome::text() const {
    return under(report, below);
}

std::string Outcome::markdown() const {
    return under(report, ui::literal(below)); // the report is markdown: main wrote it
}

std::string Session::asks_report(const std::vector<agent::Question>& asked,
                                 std::string_view how_to_answer,
                                 std::string_view said) {
    return std::format("Needs input: lol stopped to ask.\n{}{}{}{}",
                       agent::questions_text(asked),
                       how_to_answer,
                       said.empty() ? "" : "\n\nReported before that:\n",
                       said);
}

RunStart Session::run_start(const Running& now) const {
    const auto& run = now.work.run;
    RunStart start{.commit = now.before.commit, .at = now.began};
    if (run.started_at != 0) { // what it did before it last stopped counts, too
        start.commit = run.start_commit;
        start.at = std::chrono::system_clock::time_point{
            std::chrono::duration_cast<std::chrono::system_clock::duration>(
                std::chrono::nanoseconds{run.started_at})};
    }
    for (const auto& pr : facts_->ledger().entries()) {
        if (pr.state == "merged") {
            start.landed.push_back(pr.head_sha);
        }
    }
    return start;
}

asio::awaitable<agent::JudgedChange> Session::judged_change(const Running& now) {
    const auto change = co_await run_change(*shell_, cwd_, run_start(now));
    auto hosts = co_await new_hosts(*shell_, cwd_, change, now.before.hosts);
    co_return agent::JudgedChange{.loosened = loosened_rows(change, now.before.loosened),
                                  .hosts = std::move(hosts)};
}

asio::awaitable<std::string> Session::unpushed(const Running& now) {
    auto pins = now.goal.pins();
    pins.user_lines = now.main->user_lines();
    return repo_root_.empty() || says_not_to_push(pins.goal_with_user_lines())
               ? nothing()
               : not_pushed(*shell_, cwd_, run_start(now));
}

Outcome Session::end_run(Running& now,
                         const agent::Agent& agent,
                         const RecordGate& tools,
                         const std::string& asked,
                         const agent::RunResult& result) {
    auto& work = now.work;
    bool closing = false;
    {
        const std::scoped_lock lock(agent_mutex_);
        agent_ = nullptr;
        closing = closing_;
        stop_look_ = {}; // an Esc from here on is for it
    }
    // Else it ended before it could change anything.
    auto* const record = tools.recorded() && work.run.user_work ? &*work.run.user_work : nullptr;
    if (record != nullptr) {
        record->as_of = agent::wall_clock_ns();
    }
    fanout_.finish_text("main");
    none_under_way();
    history_ = agent.history();
    note_sent(agent, now.model);
    if (agent.heard()) {
        last_request_ = agent.request_shape();
    }
    if (record != nullptr) {
        auto kept = std::make_shared<const guards::UserWork>(*record);
        const std::scoped_lock lock(agent_mutex_);
        user_work_ = std::move(kept); // as of now: the run stands still
    }
    if (!agent.heard() && !asked.empty()) {
        // An Esc before the first request. What goes on from here speaks of "the goal", so it has
        // to be in the conversation, as it is when the Esc comes a moment later.
        agent::add_user_text(history_, asked);
    }
    staff_board_->end_command();
    if (const auto models = ledger_->by_model(); !models.empty()) {
        fanout_.on_notice(models);
    }

    // Before the run is stored, which keeps what it learns of its PRs. Nothing is asked when its
    // tools have told how each of them stands.
    if (forge_ && !closing && result.status != agent::RunResult::Status::cancelled) {
        block_on(look_at_prs(facts_, *probe_shell_, repo_root_.empty() ? cwd_ : repo_root_));
    }
    auto out = outcome_of(now, result, closing);
    store_end(now, result, out, record != nullptr, closing);
    // Last: a lol that dies while git answers must not leave a finished run to be done again.
    if (record != nullptr && !closing) {
        tell_left(now, out);
    }
    if (!closing) {
        std::stop_token stop;
        {
            const std::scoped_lock lock(agent_mutex_);
            stop = stop_look_.get_token();
        }
        facts_->look(stop); // the report tells how its checks stand
    }
    listen_for_news();
    return out;
}

Outcome
Session::outcome_of(const Running& now, const agent::RunResult& result, bool closing) const {
    using S = agent::RunResult::Status;
    using Cause = agent::Failure::Cause;
    Outcome out{.exit = Exit::stopped, .report = result.report};
    const bool turns_cap =
        result.status == S::failed && out.report.starts_with("stopped: --max-turns");
    if (over_budget_ || turns_cap) {
        out.exit = Exit::budget;
    } else if (finished(result)) {
        out.exit = Exit::done;
    } else if (result.cause != Cause::other) {
        out.exit = Exit::config; // the provider's doing (01 § Exit codes)
    }
    const bool blocked = agent::needs_person(result.cause);
    if (blocked) {
        constexpr std::size_t kWhyMax = 1000; // a provider says at the end what to do about it
        out.blocked = scrubbed_line(result.why, kWhyMax);
        out.restart = result.cause == Cause::machine;
    }
    if (out.exit == Exit::config) {
        out.why = result.why;
    }
    const bool by_esc = result.status == S::cancelled && !closing && !over_budget_;
    out.paused = by_esc && !now.work.plain;
    out.interrupted = by_esc && now.work.plain;
    if (out.interrupted) {
        out.report.clear(); // the screen has what main said, and nothing of it is a report
    }
    out.not_proven = result.status == S::deferred && out.exit != Exit::budget;
    const bool needs_input = result.status == S::asked && !over_budget_;
    if (needs_input) {
        out.exit = Exit::input;
        out.asked = now.asking->pending();
        const auto said = std::move(out.report); // before it asked
        out.report =
            asks_report(out.asked,
                        asker_ == nullptr ? "Answer and go on: " +
                                                cli::next_command(launch_.run, true, session_id_)
                                          : "Your next line answers them and goes on.",
                        said);
    }
    return out;
}

void Session::store_end(const Running& now,
                        const agent::RunResult& result,
                        const Outcome& out,
                        bool recorded,
                        bool closing) {
    const auto& work = now.work;
    const bool needs_input = out.exit == Exit::input;
    const bool blocked = agent::needs_person(result.cause);
    const bool done = finished(result);
    std::string status = "done";
    if (done || (result.status == agent::RunResult::Status::deferred && !blocked)) {
        if (!work.wake) {
            set_unfinished(std::nullopt);
        }
    } else {
        // A report that already says why it stopped (`stopped: --max-turns 4 reached`) is not
        // prefixed again.
        const auto why = scrubbed_line(blocked ? out.blocked : out.report, 80);
        status = out.paused                     ? "paused"
                 : out.interrupted              ? "stopped: Esc"
                 : needs_input                  ? "stopped: needs input"
                 : closing                      ? "stopped: lol was closed"
                 : over_budget_                 ? "stopped: --max-cost"
                 : why.starts_with("stopped: ") ? why
                                                : std::format("stopped: {}", why);
        auto left = as_it_stands(now, now.goal.pins().gaps);
        // A cap is the user's: a resume must not spend past it by itself. Nor must it go on without
        // the answers it stopped for.
        left.paused = out.paused || out.exit == Exit::budget || needs_input;
        left.asked = needs_input;
        if (work.wake) {
            left.so_far = work.run.so_far; // what news did is added below, to the run it is of
        }
        if (work.wake && needs_input) {
            // A woken run that stopped to ask is what the next line answers (017). An older run
            // it woke beside goes on inside it: its goal, items and record stand.
            if (const auto older = unfinished()) {
                go_on_inside(left, *older);
            }
            set_unfinished(std::move(left));
        } else if (!work.wake && !work.plain) {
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
            add(open->so_far, so_far(now));
            open->so_far.killed = now.before_run && now.before_run->so_far.killed; // it was not
            if (!open->stop_commit.empty() && open->stop_commit != now.before.commit) {
                open->start_commit = now.before.commit; // the user committed before the news came
                open->started_at = work.run.started_at;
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
    if (work.plain) {
        const bool whole = done || needs_input; // its question is the end of what it said
        end_message(whole             ? std::nullopt
                    : out.interrupted ? std::optional{CutOff::esc}
                    : closing         ? std::optional{CutOff::closed}
                                      : std::optional{CutOff::failed});
    }
    if (done) {
        note_plan(work.run.goal);
    }
    // Together or not at all: a run whose last messages did not fit on the disk is not done.
    // An Esc on news paused the run beside it, and so do questions asked on news: that is what
    // its status says from now on.
    save_end(now.aside() && !out.paused && !needs_input ? std::string{} : status);
}

void Session::tell_left(const Running& now, Outcome& out) {
    const auto& work = now.work;
    const bool needs_input = out.exit == Exit::input;
    std::vector<std::string> lines;
    if (needs_input) {
        const auto start = run_start(now); // of the run, also when it stopped since
        lines.push_back(block_on(commits_left(run_shell(), cwd_, start.commit, start.at)));
    }
    const auto changed_data = block_on(data_changed_since(blocking_.get_executor(),
                                                          work.run.so_far.data,
                                                          work.run.so_far.copies,
                                                          repo_root_.empty() ? cwd_ : repo_root_));
    const bool cut_short = out.cut_short();
    // Without git there is nothing to commit to; `changed` names the files. A plain line owes
    // neither a commit nor a push: the user says when.
    if (work.run.user_work && !repo_root_.empty() && !work.plain &&
        (!out.report.empty() || cut_short)) {
        lines.push_back(block_on(
            changes_left(run_shell(), cwd_, *work.run.user_work, needs_input, changed_data)));
    }
    if (!needs_input && !work.plain) { // else commits_left() has told them
        lines.push_back(block_on(unpushed(now)));
    }
    std::vector<std::string> changed_paths;
    for (const auto& change : changed_data) {
        changed_paths.push_back(change.path);
    }
    // A command that is still at work in the background may change one yet.
    const bool over = !unfinished() && std::ranges::none_of(tasks_.list(), [](const auto& task) {
        return task.running;
    });
    lines.push_back(
        data_left(changed_data) +
        copies_text(settle(
            data_copies_dir(paths_.lol_dir()), work.run.so_far.copies, changed_paths, over)));
    const auto change = block_on(judged_change(now));
    lines.push_back(in_columns(change.hosts));
    if (!work.plain && !cut_short && !needs_input) { // who types a plain line is there to look
        lines.push_back(pages_unseen(facts_->unseen_pages()));
    }
    lines.push_back(scratch_left(scratch_dir_, run_start(now).at));
    std::string below;
    for (const auto& line : lines) {
        if (!line.empty()) {
            below += (below.empty() ? "\n\n" : "\n") + line;
        }
    }
    if (!change.loosened.empty()) {
        below += "\n\nGate loosened by this run:\n" +
                 by_file(change.loosened, cut_short ? kLoosenedWhenCut : kLoosenedShown);
    }
    if (!below.empty()) {
        out.below = below.substr(below.find_first_not_of('\n'));
        fanout_.on_lines_below(below);
    }
}

} // namespace lol::app
