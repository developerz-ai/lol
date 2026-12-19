#include "lol/agent/commands.hpp"
#include "lol/agent/history.hpp"
#include "lol/app/input.hpp"
#include "lol/app/json_events.hpp"
#include "lol/app/log.hpp"
#include "lol/app/observers.hpp"
#include "lol/app/pulser.hpp"
#include "lol/app/run.hpp"
#include "lol/app/run_board.hpp"
#include "lol/app/session.hpp"
#include "lol/provider/router.hpp"
#include "lol/ui/format.hpp"
#include "lol/ui/pulse.hpp"
#include "lol/ui/status.hpp"
#include "lol/ui/terminal.hpp"
#include "lol/ui/text.hpp"

#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <format>
#include <mutex>
#include <optional>
#include <thread>

namespace lol::app {

namespace {

constexpr std::size_t kMaxStdin = 8UZ * 1024 * 1024;

// A run of days must not end on one bad hour: a run that failed (not one the judge deferred, which
// is an answer) goes on by itself from where it stopped, this many times, before `-p` exits 1.
constexpr int kSelfResumes = 3;

// Whether the run that ended with `outcome` goes on by itself: it failed with work left, and
// nothing a resume cannot fix stopped it. Not after an Esc or a signal (paused), a cap (budget), a
// provider's refusal (config) or what only a person can fix (blocked).
bool resumes_itself(const Outcome& outcome,
                    bool over_budget,
                    const std::optional<Unfinished>& left) {
    return outcome.exit == Exit::stopped && !outcome.paused && outcome.blocked.empty() &&
           !over_budget && left.has_value() && !left->paused;
}

void print_error(const Error& e) {
    tell_stderr(std::format("lol: {}\n", e.message));
    if (!e.fix.empty()) {
        tell_stderr(std::format("fix: {}\n", e.fix));
    }
}

// A run whose --json stream lost an event did not deliver its result: never exit 0 then.
int finish(const JsonEvents& events, const cli::Run& run, Exit exit) {
    if (run.json && events.failed()) {
        tell_stderr("lol: --json: an event could not be written to stdout\n");
        return exit == Exit::done ? code(Exit::stopped) : code(exit);
    }
    return code(exit);
}

// `done` as its fragments: `net merged (#12) · config green`.
std::vector<std::string> fragments(std::string_view text) {
    constexpr std::string_view kSeparator = " · ";
    std::vector<std::string> out;
    while (!text.empty()) {
        const auto at = std::min(text.find(kSeparator), text.size());
        if (at > 0) {
            out.emplace_back(text.substr(0, at));
        }
        text.remove_prefix(std::min(at + kSeparator.size(), text.size()));
    }
    return out;
}

std::int64_t seconds_of(std::chrono::minutes m) {
    return std::chrono::duration_cast<std::chrono::seconds>(m).count();
}

JsonEvents::Pulse event_of(const Pulser::Written& written) {
    const auto& [pulse, state] = written;
    JsonEvents::Pulse e;
    e.done = fragments(pulse.done);
    e.now = fragments(pulse.now);
    e.next = fragments(pulse.next);
    e.eta_s = pulse.eta.transform(seconds_of);
    e.eta_range_s = pulse.range.transform(seconds_of);
    for (const auto& pr : state.prs) {
        ++(pr.state == "merged" ? e.prs_merged : e.prs_open);
    }
    return e;
}

// What a run without a terminal UI still tells: the status every 30 s and the 10-minute pulse, as
// --json events or on stderr (the status only when someone watches it there). From its
// construction to its end, on a thread of its own.
class Beacon {
public:
    Beacon(Session& session, RunBoard& board, JsonObserver* json)
        : session_(session)
        , board_(board)
        , json_(json)
        , watched_(::isatty(STDERR_FILENO) != 0)
        , pulser_(session.io().get_executor(),
                  session.model_calls(),
                  [this](auto written) { pulse_written(written); })
        , ticker_([this](const std::stop_token& stop) { work(stop); }) {}

    // The run is over: no pulse of it, and the --json stream gets its last numbers.
    void end() {
        ticker_.request_stop();
        ticker_.join();
        pulser_.cancel();
        if (json_ != nullptr) {
            status();
        }
    }

private:
    void work(const std::stop_token& stop) {
        std::mutex mutex;
        std::condition_variable_any wait;
        std::unique_lock lock(mutex);
        auto schedule = ui::PulseSchedule{pulse_interval()};
        for (int tick = 1; !wait.wait_for(
                 lock, stop, std::chrono::seconds{1}, [&] { return stop.stop_requested(); });
             ++tick) {
            if (tick % kStatusEvery == 0) {
                status();
            }
            const auto state = board_.pulse_state();
            if (schedule.due(state.elapsed, ui::fingerprint(state)) && !session_.over_budget()) {
                (void)pulser_.start(session_.compact_model(), state, board_.pace());
            }
        }
    }

    void status() {
        const auto v = view();
        if (json_ != nullptr) {
            json_->status({.tokens = static_cast<std::int64_t>(v.tokens),
                           .tokens_subs = static_cast<std::int64_t>(v.tokens_subs),
                           .cost_usd = v.cost.usd,
                           .eta_s = v.eta.transform([](auto d) { return std::int64_t{d.count()}; }),
                           .prs_merged = v.prs_merged,
                           .prs_opened = v.prs_opened,
                           .done_items = v.done,
                           .total_items = v.total});
        } else if (watched_) {
            say({ui::status_line(v, width(), ui::Style{})});
        }
    }

    void pulse_written(const std::expected<Pulser::Written, std::string>& written) {
        if (!written) {
            log::warn("pulse: {}", written.error());
            return;
        }
        if (const auto& eta = written->pulse.eta) {
            board_.set_eta(*eta);
        }
        if (json_ != nullptr) {
            json_->pulse(event_of(*written));
            return;
        }
        const auto v = view();
        say(ui::render_pulse(
            written->pulse,
            written->state,
            {.tokens = v.tokens, .tokens_subs = v.tokens_subs, .cost_usd = v.cost.usd},
            ui::show::clock_hm(std::chrono::system_clock::now()),
            width(),
            ui::Style{}));
    }

    [[nodiscard]] ui::RunView view() {
        auto v = board_.view(session_.ledger().totals(), session_.compact_at());
        v.fuel = session_.fuel();
        return v;
    }

    [[nodiscard]] static std::size_t width() {
        return ui::terminal_size(STDERR_FILENO).value_or(ui::Size{}).cols;
    }

    // One write per block, so a status and a pulse never mix.
    void say(const std::vector<std::string>& lines) const {
        std::string text;
        for (const auto& l : lines) {
            text += session_.scrubber().scrub(l) + "\n";
        }
        tell_stderr(text);
    }

    static constexpr int kStatusEvery = 30; // seconds

    Session& session_;
    RunBoard& board_;
    JsonObserver* json_;
    bool watched_;
    Pulser pulser_;
    std::jthread ticker_; // last: stops before the rest goes
};

} // namespace

int run_headless(const cli::Run& run, const std::filesystem::path& cwd) {
    // The scrubber exists only once the session has resolved the keys; until then nothing
    // secret can reach an event. Asked each time: a key renewed mid-run replaces it.
    Session* session_ptr = nullptr;
    JsonEvents events(JsonEvents::to(stdout), [&session_ptr](std::string_view s) {
        return session_ptr == nullptr ? std::string{s} : session_ptr->scrubber().scrub(s);
    });
    // A setup failure ends a --json stream with its `done` event, like any other end.
    const auto setup_failed = [&](const Error& e) {
        if (run.json) {
            events.done(code(e.exit), e.message);
        }
        print_error(e);
        return finish(events, run, e.exit);
    };

    std::string prompt = run.prompt;
    if (::isatty(STDIN_FILENO) == 0) {
        auto piped = read_piped_stdin(kMaxStdin, [] {
            tell_stderr("lol: waiting for stdin to close (its text is part of the prompt); "
                        "if nothing is piped in, start lol with </dev/null\n");
        });
        if (!piped) {
            return setup_failed({.exit = Exit::config, .message = piped.error(), .fix = {}});
        }
        prompt = with_stdin(prompt, *piped);
    }
    JsonObserver json(events,
                      [&session_ptr](std::string_view model_ref,
                                     const provider::Usage& usage) -> std::optional<double> {
                          if (session_ptr == nullptr) {
                              return std::nullopt;
                          }
                          return session_ptr->price(model_ref, usage);
                      });

    std::optional<RunBoard> opened_board; // outlives the session, whose agents report to the end
    auto session = Session::open(Launch{.run = run, .cwd = cwd, .pick = {}, .resume_id = {}},
                                 run.json ? &json : nullptr);
    if (!session) {
        return setup_failed(session.error());
    }
    session_ptr = session->get();
    for (const auto& warning : (*session)->warnings()) {
        tell_stderr(
            std::format("lol: {}\n", ui::text::sanitize((*session)->scrubber().scrub(warning))));
    }
    StderrObserver standstill; // a parked run looks hung otherwise
    (*session)->observers().add(standstill);
    if (run.json) {
        // Picked now, so that the event names it.
        if (auto ok = (*session)->adopt_staff(); !ok) {
            log::warn("staff: {}", ok.error().message); // run_line() tries again and reports it
        }
        const auto staff = (*session)->staff();
        events.session(std::to_string((*session)->id()),
                       JsonEvents::Staff{.main = staff.main,
                                         .worker = staff.worker,
                                         .explore = staff.explore,
                                         .judge = staff.judge,
                                         .plan = staff.plan});
    }

    auto& board = opened_board.emplace(
        (*session)->facts(),
        [&session = **session](std::string_view model_ref, const provider::Usage& usage) {
            return session.price(model_ref, usage);
        });
    (*session)->observers().add(board);
    const auto invocation = agent::parse_input(prompt, agent::imports::CommandCatalog{});
    board.begin(std::string{agent::first_line((*session)->scrubber().scrub(prompt))},
                invocation.name,
                (*session)->ledger().totals());
    Outcome outcome;
    {
        Beacon beacon(**session, board, run.json ? &json : nullptr); // gone before the session
        outcome = (*session)->run_line(prompt);
        for (int again = 1;
             again <= kSelfResumes &&
             resumes_itself(outcome, (*session)->over_budget(), (*session)->unfinished());
             ++again) {
            const auto why = (*session)->scrubber().scrub(agent::first_line(outcome.report, 120));
            log::warn("run failed ({}); resuming it, {} of {}", why, again, kSelfResumes);
            tell_stderr(std::format("lol: the run stopped ({}); resuming it ({} of {})\n",
                                    ui::text::sanitize(why),
                                    again,
                                    kSelfResumes));
            outcome = (*session)->continue_run();
        }
        (*session)->stop_agents(); // nothing speaks after the report or the `done` event
        beacon.end();
    }
    if ((*session)->over_budget() && outcome.exit == Exit::done) {
        outcome.exit = Exit::budget; // a background agent spent past the cap meanwhile
    }
    for (const auto& command : (*session)->commands_at_work()) {
        outcome.report += std::format("\nStopped: {}. It was still running, and it ends with lol.",
                                      agent::first_line(command));
    }
    log::info("run ended, exit {}", code(outcome.exit));
    (*session)->finish_background();
    bool delivered = true;
    if (run.json) {
        if (!outcome.asked.empty()) {
            std::vector<JsonEvents::Question> questions;
            for (const auto& q : outcome.asked) {
                questions.push_back({.q = q.text, .options = q.options, .why = q.why});
            }
            events.ask(questions, R"(lol -c -p "<answers>")");
        }
        events.done(code(outcome.exit), outcome.report);
    } else {
        const auto report = (*session)->scrubber().scrub(outcome.report) + "\n";
        // Flushed here: a full disk shows only at the write, and must not exit 0.
        delivered = std::fwrite(report.data(), 1, report.size(), stdout) == report.size();
        delivered = std::fflush(stdout) == 0 && delivered;
    }
    if (outcome.exit == Exit::budget) {
        tell_stderr("lol: stopped at a budget cap (--max-turns / --max-cost)\n");
    }
    session_ptr = nullptr; // what speaks after this neither prices nor holds a key
    session->reset();
    log::close();
    if (!delivered) {
        tell_stderr("lol: the report could not be written to stdout\n");
        return outcome.exit == Exit::done ? code(Exit::stopped) : code(outcome.exit);
    }
    return finish(events, run, outcome.exit);
}

} // namespace lol::app
