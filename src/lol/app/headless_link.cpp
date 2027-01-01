#include "lol/app/headless_link.hpp"

#include "lol/agent/commands.hpp"
#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"
#include "lol/app/help.hpp"
#include "lol/app/run_board.hpp"
#include "lol/app/session.hpp"
#include "lol/ui/repl.hpp"
#include "lol/ui/report.hpp"
#include "lol/ui/status.hpp"

#include <cstddef>
#include <deque>
#include <format>
#include <string>
#include <utility>
#include <variant>

namespace lol::app {

namespace {

// Lines that main has not read yet: while its provider is down for an hour it reads none. As many
// bytes as a FIFO holds wait behind them; a program that writes on and on is held off then, and not
// kept in memory.
constexpr std::size_t kUnreadMax = 32;
constexpr std::size_t kHeldMax = 64UZ * 1024;
constexpr std::size_t kQuotedMax = 80; // of a line, where lol says what became of it

// What a held line takes. Its entry too: a line of one byte is mostly that.
std::size_t size_of(const std::string& line) {
    return sizeof(std::string) + line.size();
}

} // namespace

HeadlessLink::HeadlessLink(Link& link, Session& session, RunBoard& board)
    : link_(link), session_(session), board_(board) {
    link_.scrub_with([&session](std::string_view text) { return session.scrubber().scrub(text); });
}

HeadlessLink::~HeadlessLink() {
    link_.on_waiting({});
    link_.cut();
}

void HeadlessLink::begin(const std::string& line, bool adds) {
    const auto open = adds ? session_.unfinished() : std::nullopt;
    {
        const std::scoped_lock lock(state_mutex_);
        goal_ = open ? open->goal : line;
        started_at_ = std::chrono::system_clock::now();
        if (open && open->started_at > 0) {
            started_at_ = std::chrono::system_clock::time_point{
                std::chrono::duration_cast<std::chrono::system_clock::duration>(
                    std::chrono::nanoseconds{open->started_at})};
        }
        end_.reset();
        tell_locked();
    }
    link_.on_waiting([this] {
        const std::scoped_lock lock(lines_mutex_);
        hear_locked();
    });
}

void HeadlessLink::tick() {
    {
        const std::scoped_lock lock(lines_mutex_);
        hear_locked();
    }
    const std::scoped_lock lock(state_mutex_);
    tell_locked();
}

void HeadlessLink::pulse(const JsonEvents::Pulse& pulse) {
    link_.pulse(pulse);
}

void HeadlessLink::tell_locked() {
    const auto view = board_.view(session_.ledger().totals(), std::nullopt);
    LinkNow now{.cwd = session_.cwd().string(),
                .model = session_.model(),
                .state = RunState::working,
                .goal = goal_,
                .started_at = started_at_,
                .todo = board_.todo(),
                .prs = board_.pull_requests(),
                .numbers = status_of(view),
                .works = !end_};
    if (end_) {
        now.state = end_->state;
        now.reason = end_->reason;
        now.ask = end_->ask;
    } else if (!view.resumes_at.empty()) {
        now.state = RunState::parked;
        now.reason = "resumes " + view.resumes_at;
    } else if (!view.waits_for.empty()) {
        now.state = RunState::parked;
        now.reason = "waiting for " + view.waits_for;
    }
    link_.now(std::move(now), view.elapsed);
}

void HeadlessLink::ended(End end, std::string_view report) {
    link_.on_waiting({});
    {
        const std::scoped_lock lock(lines_mutex_);
        hear_locked(); // what came since the link's thread last looked
    }
    const auto state = end.state;
    const auto measured = board_.report({}, session_.ledger().totals());
    {
        const std::scoped_lock lock(state_mutex_);
        end_ = std::move(end);
        tell_locked(); // its last list and numbers stand before its end
    }
    const bool ran = measured.tokens > 0 || !measured.changed.empty();
    link_.ended(state, report, ran ? &measured : nullptr);
}

// --- `in` ---------------------------------------------------------------------------------------

void HeadlessLink::hear_locked() {
    const auto room = [this] { return session_.queued() < kUnreadMax; };
    while (!held_.empty() && room()) {
        enter(held_.front());
        held_bytes_ -= size_of(held_.front());
        held_.pop_front();
    }
    while (over_ || held_bytes_ < kHeldMax) {
        auto input = link_.take();
        if (!input) {
            return;
        }
        auto* const line = std::get_if<Link::Line>(&*input);
        if (line != nullptr && agent::trim_chars(line->text, " \t\r\n").empty()) {
            continue; // nothing was entered, as at the prompt
        }
        session_.hear(line != nullptr ? std::string_view{line->text} : std::string_view{});
        if (line != nullptr && over_) {
            link_.on_notice(std::format("not kept: {}: the run is over, and lol leaves",
                                        session_.scrubbed_line(line->text, kQuotedMax)));
        } else if (line != nullptr && held_.empty() && room()) {
            enter(line->text);
        } else if (line != nullptr) {
            held_bytes_ += size_of(line->text);
            held_.push_back(std::move(line->text));
        } else if (std::holds_alternative<Link::Answer>(*input)) {
            link_.on_notice("an answer came through LOL_LINK, and no question waits for one: "
                            "ignored (lol -p ends with exit 4 when it has to ask)");
        } else if (const auto* const refused = std::get_if<Link::Refused>(&*input)) {
            link_.on_notice("LOL_LINK: " + refused->why);
        } else {
            stopped_ = true;
            session_.cancel();
        }
    }
}

// As the desk takes one while a run works. What needs a prompt or a screen has none here.
void HeadlessLink::enter(std::string_view text) {
    using K = ui::Input::Kind;
    const auto agents = session_.agents();
    const auto commands = command_list(session_.file_commands());
    const auto input = ui::classify(text, agents, commands);
    switch (input.kind) {
    case K::command:
    case K::shell:
        link_.on_notice(std::format("not run: {}: lol -p has no prompt for a command; it takes "
                                    "words, `@<agent> <words>` and an esc",
                                    session_.scrubbed_line(text, kQuotedMax)));
        return;
    case K::mention:
        link_.say(text);
        if (const auto sent = session_.mail(input.name, input.text); !sent) {
            link_.on_notice(sent.error());
        }
        return;
    case K::prompt:
        break;
    }
    const auto& root = session_.repo_root().empty() ? session_.cwd() : session_.repo_root();
    auto said = agent::attach_files(input.text, root);
    if (!said) {
        link_.on_notice("not attached: " + said.error());
    }
    session_.queue(std::move(said).value_or(input.text), input.text);
    link_.say(input.text); // after it: who reads this knows that the run has the line
}

void HeadlessLink::close() {
    std::deque<std::string> unread;
    {
        const std::scoped_lock lock(lines_mutex_);
        hear_locked();
        over_ = true;
        unread = std::exchange(held_, {});
        while (auto line = session_.recall()) { // the newest first
            unread.push_front(std::move(*line));
        }
    }
    if (unread.empty()) {
        return;
    }
    std::string text = "The user typed this just before lol ended. Nothing has acted on it yet:";
    for (const auto& line : unread) {
        text += "\n\n" + line;
    }
    const bool kept = session_.add_context(std::move(text));
    for (const auto& line : unread) {
        link_.on_notice(std::format("{}: {}",
                                    kept ? "kept for lol -c" : "not kept",
                                    session_.scrubbed_line(line, kQuotedMax)));
    }
}

} // namespace lol::app
