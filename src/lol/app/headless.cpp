#include "lol/agent/ask.hpp"
#include "lol/agent/commands.hpp"
#include "lol/agent/history.hpp"
#include "lol/app/headless_link.hpp"
#include "lol/app/input.hpp"
#include "lol/app/json_events.hpp"
#include "lol/app/link.hpp"
#include "lol/app/log.hpp"
#include "lol/app/observers.hpp"
#include "lol/app/pulser.hpp"
#include "lol/app/redact.hpp"
#include "lol/app/run.hpp"
#include "lol/app/run_board.hpp"
#include "lol/app/session.hpp"
#include "lol/app/signals.hpp"
#include "lol/app/thread.hpp"
#include "lol/app/title.hpp"
#include "lol/app/work_elsewhere.hpp"
#include "lol/os/process.hpp"
#include "lol/provider/router.hpp"
#include "lol/tools/fs.hpp"
#include "lol/ui/format.hpp"
#include "lol/ui/markdown.hpp"
#include "lol/ui/pulse.hpp"
#include "lol/ui/repl.hpp"
#include "lol/ui/report.hpp"
#include "lol/ui/status.hpp"
#include "lol/ui/terminal.hpp"
#include "lol/ui/text.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <boost/asio/dispatch.hpp>
#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>

namespace lol::app {

namespace asio = boost::asio;

namespace {

constexpr std::size_t kMaxStdin = 8UZ * 1024 * 1024;
constexpr std::size_t kReportWidth = 100; // of what lol measured: stdout may be no terminal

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

bool is_blank(std::string_view text) {
    return text.find_first_not_of(" \t\r\n") == std::string_view::npos;
}

void print_error(const Error& e) {
    tell_stderr(std::format("lol: {}\n", e.message));
    if (!e.fix.empty()) {
        tell_stderr(std::format("fix: {}\n", e.fix));
    }
}

// The exit code, with what stdout got: a run that did not deliver its result is never exit 0.
int finish(Exit exit, bool delivered, std::string_view what) {
    if (delivered) {
        return code(exit);
    }
    if (stdout_widowed()) {
        return kClosedPipe;
    }
    tell_stderr(std::format("lol: {} could not be written to stdout\n", what));
    return exit == Exit::done ? code(Exit::stopped) : code(exit);
}

// What a run without a terminal UI still tells: the status every 30 s and the 10-minute pulse, as
// --json events or on stderr (the status only when someone watches it there), and to `link` when
// there is one. From its construction to its end, on a thread of its own.
class Beacon {
public:
    Beacon(Session& session, RunBoard& board, JsonObserver* json, HeadlessLink* link)
        : session_(session)
        , board_(board)
        , json_(json)
        , link_(link)
        , watched_(::isatty(STDERR_FILENO) != 0)
        , pulser_(session.io().get_executor(),
                  session.model_calls(),
                  session.session_secret(),
                  [this](auto written) { pulse_written(written); })
        , ticker_(start_thread([this](const std::stop_token& stop) { work(stop); })) {}

    // The run is over: no pulse of it, and the --json stream gets its last numbers.
    void end() {
        ticker_.request_stop();
        ticker_.join();
        pulser_.cancel();
        if (json_ != nullptr) {
            json_->settle();
            status();
        }
    }

private:
    void work(const std::stop_token& stop) {
        std::mutex mutex;
        std::condition_variable_any wait;
        std::unique_lock lock(mutex);
        auto schedule = ui::PulseSchedule{pulse_interval()};
        const int status_every = status_interval_s(); // seconds
        for (int tick = 1; !wait.wait_for(
                 lock, stop, std::chrono::seconds{1}, [&] { return stop.stop_requested(); });
             ++tick) {
            if (tick % status_every == 0) {
                status();
            }
            if (link_ != nullptr) {
                link_->tick();
            }
            const auto state = board_.pulse_state();
            if (schedule.due(board_.elapsed(), ui::fingerprint(state)) && !session_.over_budget() &&
                !pulser_.hopeless()) {
                (void)pulser_.start(session_.compact_model(), state, board_.pace());
            }
        }
    }

    void status() {
        if (json_ != nullptr) { // of this lol alone (15-contracts § 6)
            json_->status(status_of(board_.view(session_.ledger().totals(), std::nullopt)));
        } else if (watched_) {
            say({ui::status_line(view(), width(), ui::Style{})});
        }
    }

    void pulse_written(const std::expected<Pulser::Written, std::string>& written) {
        if (!written) {
            log::warn("pulse: {}", written.error());
            return;
        }
        if (const auto& eta = written->pulse.eta) {
            board_.set_eta(*eta, written->pulse.range);
        }
        if (link_ != nullptr) {
            link_->pulse(pulse_of(written->pulse, written->state));
        }
        if (json_ != nullptr) {
            json_->pulse(pulse_of(written->pulse, written->state));
            return;
        }
        const auto v = view();
        say(ui::render_pulse(written->pulse,
                             written->state,
                             {.tokens = v.tokens,
                              .tokens_subs = v.tokens_subs,
                              .cost_usd = v.cost.usd,
                              .cost_estimated = v.cost.estimated},
                             ui::show::clock_hm(std::chrono::system_clock::now()),
                             width(),
                             ui::Style{}));
    }

    [[nodiscard]] ui::RunView view() {
        auto v = board_.whole_view(session_.ledger(), session_.compact_at());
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

    Session& session_;
    RunBoard& board_;
    JsonObserver* json_;
    HeadlessLink* link_;
    bool watched_;
    Pulser pulser_;
    std::jthread ticker_; // last: stops before the rest goes
};

// What the handler of StopSignals knows; a handler can reach nothing but a global.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)
volatile std::sig_atomic_t g_stop_fd = -1;
std::atomic<int> g_stopped_by = 0;          // the first signal; 0 = none
std::atomic<std::int64_t> g_stopped_at = 0; // and when, monotonic ns
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
static_assert(std::atomic<std::int64_t>::is_always_lock_free &&
              std::atomic<int>::is_always_lock_free);

// SIGTERM, SIGINT or SIGHUP (`timeout`, a Ctrl-C, a closed ssh) ends a run like Esc, from its first
// wait for stdin to its last word: the report or the `done` event is still written, the run is
// paused for `lol -c`, exit 1. The first one is written to a pipe, which is all a handler can do;
// its byte stays there, so whoever waits for room on stdout or stderr wakes too (write_all).
// A later one ends lol at once, unless it comes within a second: `timeout` sends its signal twice,
// to lol and to its process group. One that is ignored stays so: `nohup lol -p` outlives its
// terminal. The handlers it replaced come back when it goes.
class StopSignals {
public:
    StopSignals() {
        std::array<int, 2> fds{-1, -1};
        if (os::pipe2(fds.data(), O_CLOEXEC | O_NONBLOCK) != 0) {
            return; // the default action stays: a signal kills lol
        }
        read_ = above_stdio(tools::UniqueFd{fds[0]});
        write_ = above_stdio(tools::UniqueFd{fds[1]});
        if (read_.get() < 0 || write_.get() < 0) {
            return;
        }
        g_stop_fd = write_.get();
        g_stopped_by = 0;
        g_stopped_at = 0;
        give_up_after(read_.get());
        struct sigaction on_signal{};
        on_signal.sa_handler = note;
        sigemptyset(&on_signal.sa_mask);
        for (auto& [sig, before] : before_) {
            ::sigaction(sig, is_ignored(sig) ? nullptr : &on_signal, &before);
        }
        installed_ = true;
    }

    StopSignals(const StopSignals&) = delete;
    StopSignals& operator=(const StopSignals&) = delete;
    StopSignals(StopSignals&&) = delete;
    StopSignals& operator=(StopSignals&&) = delete;

    ~StopSignals() {
        if (installed_) {
            for (const auto& [sig, before] : before_) {
                ::sigaction(sig, &before, nullptr);
            }
        }
        g_stop_fd = -1;
        give_up_after(-1);
    }

    // Readable once a signal came; -1 when nothing listens.
    [[nodiscard]] int fd() const { return read_.get(); }

    // The signal that stopped the run, if any.
    [[nodiscard]] static std::optional<int> heard() {
        const int sig = g_stopped_by;
        return sig == 0 ? std::nullopt : std::optional{sig};
    }

private:
    // A descriptor lol was started without (`lol -p <&-`) is the first pipe2 hands out: fd 0 as
    // the pipe's end would be read as stdin. Moved to 3 or above.
    static tools::UniqueFd above_stdio(tools::UniqueFd fd) {
        if (fd.get() > STDERR_FILENO) {
            return fd;
        }
        return tools::UniqueFd{::fcntl(fd.get(), F_DUPFD_CLOEXEC, STDERR_FILENO + 1)};
    }

    static void note(int sig) {
        constexpr std::int64_t kSecond = 1'000'000'000;
        const auto saved = errno;
        timespec t{};
        ::clock_gettime(CLOCK_MONOTONIC, &t);
        const auto now = (static_cast<std::int64_t>(t.tv_sec) * kSecond) + t.tv_nsec;
        int none = 0;
        if (g_stopped_by.compare_exchange_strong(none, sig)) {
            g_stopped_at = now;
            [[maybe_unused]] const auto wrote = ::write(g_stop_fd, "!", 1); // it is empty
        } else if (const auto first = g_stopped_at.load(); first != 0 && now - first > kSecond) {
            struct sigaction by_default{};
            by_default.sa_handler = SIG_DFL;
            ::sigaction(sig, &by_default, nullptr);
            ::raise(sig);
        }
        errno = saved;
    }

    tools::UniqueFd read_;
    tools::UniqueFd write_;
    std::array<std::pair<int, struct sigaction>, 3> before_{
        {{SIGINT, {}}, {SIGTERM, {}}, {SIGHUP, {}}}};
    bool installed_ = false;
};

// Cancels the session once StopSignals heard one. The wait is shared with its handler, which may
// still run on an io thread at the end: it happens on one strand, and does nothing once this goes.
class Stopper {
public:
    Stopper(Session& session, const StopSignals& signals)
        : state_(std::make_shared<State>(asio::make_strand(session.io()), session)) {
        const int own = signals.fd() < 0 ? -1 : ::fcntl(signals.fd(), F_DUPFD_CLOEXEC, 0);
        if (own < 0) {
            return;
        }
        boost::system::error_code failed;
        state_->signalled.assign(own, failed);
        if (failed) {
            ::close(own);
            log::warn("a signal will not stop this run: {}", failed.message());
            return;
        }
        asio::dispatch(state_->signalled.get_executor(), [state = state_] { listen(state); });
    }

    Stopper(const Stopper&) = delete;
    Stopper& operator=(const Stopper&) = delete;
    Stopper(Stopper&&) = delete;
    Stopper& operator=(Stopper&&) = delete;

    ~Stopper() {
        state_->over = true; // a handler that runs from now on does not act
        asio::post(state_->signalled.get_executor(), [state = state_] {
            boost::system::error_code ignored; // nothing to undo when it fails: lol is ending
            state->signalled.cancel(ignored);
        });
    }

private:
    struct State {
        State(const asio::strand<asio::io_context::executor_type>& strand, Session& s)
            : signalled(strand), session(s) {}

        asio::posix::stream_descriptor signalled;
        Session& session;
        std::atomic<bool> over = false;
    };

    // On a busy machine the wait can end with nothing to read: the reactor hands a new descriptor
    // an event of the one that had its slot before. Only a signal stops the run, and ends the
    // waiting: its byte stays, so another wait would end at once, again and again.
    static void listen(const std::shared_ptr<State>& state) {
        if (state->over) {
            return;
        }
        if (StopSignals::heard()) {
            log::info("a signal: stopping the run");
            state->session.cancel();
            return;
        }
        state->signalled.async_wait(asio::posix::descriptor_base::wait_read,
                                    [state](const boost::system::error_code& ec) {
                                        if (!ec) {
                                            listen(state);
                                        }
                                    });
    }

    std::shared_ptr<State> state_;
};

// `stopped by SIGTERM`: what a stopped run says instead of the report it had no time for.
std::string stopped_by(std::optional<int> sig, bool through_link = false) {
    return !sig              ? through_link ? "stopped through LOL_LINK" : "stopped"
           : *sig == SIGINT  ? "stopped by SIGINT"
           : *sig == SIGTERM ? "stopped by SIGTERM"
                             : "stopped by SIGHUP";
}

// The rows of a report as one text, the last one without its end.
std::string rows_of(ui::Report report, std::size_t width, const config::Scrubber& scrubber) {
    std::string out;
    const auto safe = scrubbed(std::move(report),
                               [&scrubber](std::string_view text) { return scrubber.scrub(text); });
    for (const auto& row : ui::render_report(safe, width, {})) {
        out += (out.empty() ? "" : "\n") + row;
    }
    return out;
}

// What lol measured, for a run that ended before main could report: what it changed, checked and
// opened, and what it was waiting for.
std::string measured(RunBoard& board,
                     const std::string& outcome,
                     const Ledger::Totals& spent,
                     const config::Scrubber& scrubber) {
    auto out = rows_of(board.report(outcome, spent), kReportWidth, scrubber);
    const auto view = board.view(spent, std::nullopt);
    if (!view.resumes_at.empty()) {
        out += "\nwaiting   out of quota until " + view.resumes_at;
    } else if (!view.waits_for.empty()) {
        out += "\nwaiting   for " + view.waits_for;
    }
    return out;
}

// The command that goes on with the run; empty when nothing is left to do, or nothing to do it in.
std::string next_step(const cli::Run& run, Session& session, const Outcome& outcome) {
    const bool asks = !outcome.asked.empty();
    if (asks || session.unfinished()) {
        return cli::next_command(run, asks, session.id());
    }
    // Stopped with nothing unfinished, after a model was asked: the judge gave no verdict. The work
    // stands, and only its proof is owed.
    if (outcome.exit == Exit::stopped && !outcome.paused && session.ledger().totals().tokens > 0) {
        if (const auto command = cli::next_command(run, false, session.id()); !command.empty()) {
            return command + " 'prove it'";
        }
    }
    return {};
}

// What to do about a provider's error. The run is kept, so `again`, the same command, goes on with
// it once that is put right.
std::string fix_of(const Outcome& outcome, std::string_view again) {
    if (outcome.restart) {
        return std::format("put that right, then: {}", again);
    }
    if (outcome.not_proven) { // main worked, so its model is not the one to change
        return std::format("add credit or a working key, then: {}", again);
    }
    return std::format("{}try another model: {} -m <model> (lol models)",
                       outcome.blocked.empty() ? "" : "add credit or a working key, or ",
                       again);
}

// What to run next, on stderr for a script and for who reads its log. The questions on stdout end
// with it, so a terminal that shows both does not get it twice.
void say_next(std::string_view next, bool asks) {
    if (next.empty() || stdout_widowed() || (asks && ::isatty(STDOUT_FILENO) != 0)) {
        return;
    }
    tell_stderr(std::format(
        "{}next: {}\n", asks ? "lol: stopped to ask: the questions are on stdout\n" : "", next));
}

// A GitHub Actions job has no terminal to ring: what the run waits for a person for becomes an
// annotation, which the runner shows on the job's page. It reads stderr for them too.
void annotate_job(const Session& session, const Outcome& outcome) {
    const bool asks = !outcome.asked.empty();
    // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing in lol writes the environment
    const char* const actions = std::getenv("GITHUB_ACTIONS");
    if (actions == nullptr || std::string_view{actions} != "true" ||
        (!asks && outcome.blocked.empty())) {
        return;
    }
    auto what = asks ? agent::questions_text(outcome.asked) : outcome.blocked;
    what = shown_text({&session.scrubber()}, what);
    what.erase(what.find_last_not_of('\n') + 1);
    std::string message; // one line, with the runner's own escapes
    for (const char c : what) {
        if (c == '%' || c == '\n') {
            message += std::format("%{:02X}", static_cast<unsigned>(c));
        } else {
            message += c;
        }
    }
    tell_stderr(std::format(
        "::error title=lol {}::{}\n", asks ? "stopped to ask" : "needs a person", message));
}

// How a run that ended with `outcome` stands, at a glance.
TitleState state_of(const Session& session, const Outcome& outcome) {
    TitleState out{.repo = session.cwd().filename().string()};
    if (!outcome.asked.empty()) {
        out.state = RunState::asking;
        out.reason = std::format(
            "{} question{}", outcome.asked.size(), outcome.asked.size() == 1 ? "" : "s");
    } else if (!outcome.blocked.empty()) {
        out.state = RunState::blocked;
        out.reason = session.scrubbed_line(outcome.blocked);
    } else if (outcome.exit == Exit::done) {
        out.state = RunState::done;
    } else {
        out.state = RunState::stopped;
        out.reason =
            session.unfinished() ? session.scrubbed_line(outcome.report, 60) : "not proven";
    }
    return out;
}

// Whoever started it may be at another window by now: the terminal's title says how it ended, and
// a run that waits for a person rings.
void signal_end(const cli::Run& run, const Session& session, const Outcome& outcome) {
    const int terminal = ::isatty(STDERR_FILENO) != 0                ? STDERR_FILENO
                         : !run.json && ::isatty(STDOUT_FILENO) != 0 ? STDOUT_FILENO
                                                                     : -1;
    // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing in lol writes the environment
    if (terminal < 0 || !ui::can_edit(std::getenv("TERM"))) {
        return;
    }
    const auto signal = end_signal(state_of(session, outcome));
    if (::write(terminal, signal.data(), signal.size()) < 0) {
        log::warn("the terminal's title: {}", std::generic_category().message(errno));
    }
}

std::vector<JsonEvents::Question> questions_of(const Outcome& outcome) {
    std::vector<JsonEvents::Question> out;
    for (const auto& q : outcome.asked) {
        out.push_back({.q = q.text, .options = q.options, .why = q.why});
    }
    return out;
}

// The same for the link of a lol that leaves now with `exit`: a question waits for nobody here, so
// it is what the run is blocked on, with the command that answers it.
HeadlessLink::End link_end(const Session& session,
                           const Outcome& outcome,
                           Exit exit,
                           const std::string& next,
                           bool by_link) {
    auto now = state_of(session, outcome);
    HeadlessLink::End end{.state = now.state, .reason = std::move(now.reason)};
    if (end.state == RunState::asking) {
        end.state = RunState::blocked;
        end.ask = LinkNow::Ask{.questions = questions_of(outcome), .go_on = next};
    } else if (outcome.paused) {
        end.reason = stopped_by(StopSignals::heard(), by_link);
    } else if (end.state == RunState::done && exit != Exit::done) {
        end.state = RunState::stopped;
        const auto sig = StopSignals::heard();
        end.reason = sig ? stopped_by(sig) + ", after the run was done"
                         : "done, but its report or its end could not be written";
    }
    return end;
}

} // namespace

int refuse(const Error& why, bool json) {
    JsonEvents events([](std::string_view line) { return write_all(STDOUT_FILENO, line); },
                      [](std::string_view s) { return std::string{s}; });
    if (json) {
        events.done(code(why.exit), why.message);
    }
    print_error(why);
    return finish(why.exit, !events.failed(), "--json: an event");
}

int run_headless(const cli::Run& run,
                 const std::filesystem::path& cwd,
                 const std::filesystem::path& link_dir) {
    StopSignals signals;        // to the end: `timeout` can signal while the report goes out
    std::unique_ptr<Link> link; // outlives the session, whose agents tell it things to the end
    // The scrubber exists only once the session has resolved the keys; until then nothing
    // secret can reach an event. Asked each time: a key renewed mid-run replaces it.
    Session* session_ptr = nullptr;
    // `--json | head -1`: once nobody reads the stream, the run has no one to work for.
    // Posted, never called here: an event can be told under a lock that cancel() takes.
    std::atomic<bool> widowed = false;
    const auto write_event = [&session_ptr, &widowed](std::string_view line) {
        const bool written = write_all(STDOUT_FILENO, line);
        if (!written && session_ptr != nullptr && stdout_widowed() && !widowed.exchange(true)) {
            asio::post(session_ptr->io(), [session = session_ptr] { session->cancel(); });
        }
        return written;
    };
    JsonEvents events(write_event, [&session_ptr](std::string_view s) {
        return session_ptr == nullptr ? std::string{s} : session_ptr->scrubber().scrub(s);
    });
    // A setup failure ends a --json stream with its `done` event, like any other end.
    const auto setup_failed = [&](const Error& e) {
        if (run.json) {
            events.done(code(e.exit), e.message);
        }
        if (link) { // whoever waits there sees no stderr
            link->on_notice(e.message + (e.fix.empty() ? "" : "\nfix: " + e.fix));
            if (StopSignals::heard()) {
                link->cut();
            } else {
                link->bye();
            }
        }
        print_error(e);
        return finish(e.exit, !events.failed(), "--json: an event");
    };

    const auto stopped_early = [&](int sig) {
        return setup_failed(
            {.exit = Exit::stopped,
             .message = std::format("stopped by signal {} before the run began", sig),
             .fix = {}});
    };
    if (!link_dir.empty()) {
        auto opened = Link::open(link_dir, cwd);
        if (!opened) {
            return setup_failed(opened.error());
        }
        link = std::move(*opened);
    }
    std::string prompt = run.prompt; // UTF-8 already: cli::parse made it so, and said it
    if (::isatty(STDIN_FILENO) == 0) {
        auto piped = read_piped_stdin(
            kMaxStdin,
            [] {
                tell_stderr("lol: waiting for stdin to close (its text is part of the prompt); "
                            "if nothing is piped in, start lol with </dev/null\n");
            },
            signals.fd());
        if (const auto sig = StopSignals::heard()) {
            return stopped_early(*sig);
        }
        if (!piped) {
            return setup_failed({.exit = Exit::config, .message = piped.error(), .fix = {}});
        }
        auto stdin_text = as_utf8(std::move(*piped));
        if (stdin_text.replaced) {
            tell_stderr("lol: stdin is not UTF-8; each byte that is no character became U+FFFD\n");
        }
        prompt = with_stdin(prompt, stdin_text.text);
    }
    // `-c` with nothing to add goes on with the open run; a new one needs an ask.
    if (run.resume.empty() && is_blank(prompt)) {
        return setup_failed({.exit = Exit::config,
                             .message = "the prompt is empty",
                             .fix = "lol -p '<what to do>', or pipe the text in: cat x | lol -p"});
    }
    JsonObserver json(events);
    std::optional<RunBoard> opened_board; // outlives the session, whose agents report to the end
    auto session = Session::open(
        Launch{.run = run,
               .cwd = cwd,
               .pick = {},
               .resume_id = {},
               .link = link.get(),
               .says = [](std::string_view line) { tell_stderr(std::format("lol: {}\n", line)); }},
        run.json ? &json : nullptr);
    if (!session) {
        return setup_failed(session.error());
    }
    session_ptr = session->get();
    std::optional<Stopper> stopper{std::in_place, **session, signals};
    if (const auto sig = StopSignals::heard()) {
        return stopped_early(*sig);
    }
    for (const auto& warning : (*session)->warnings()) {
        tell_stderr(std::format("lol: {}\n", shown_text({&(*session)->scrubber()}, warning)));
    }
    StderrObserver standstill; // a parked run looks hung otherwise
    (*session)->observers().add(standstill);
    if (run.json || link) {
        (*session)->ledger().tell([json = run.json ? &json : nullptr, &link](const auto& record) {
            if (json != nullptr) {
                json->on_spent(record);
            }
            if (link) {
                link->on_spent(record);
            }
        });
        // Picked now, so that the event names it.
        if (auto ok = (*session)->adopt_staff(); !ok) {
            log::warn("staff: {}", ok.error().message); // run_line() tries again and reports it
        }
        const auto picked = (*session)->staff();
        const JsonEvents::Staff staff{.main = picked.main,
                                      .worker = picked.worker.all(),
                                      .explore = picked.explore.first(),
                                      .judge = picked.judge.first(),
                                      .plan = picked.plan.first()};
        if (run.json) {
            events.session(std::to_string((*session)->id()), staff);
        }
        if (link) {
            link->session((*session)->id(), staff);
        }
    }

    auto& board = opened_board.emplace(
        (*session)->facts(),
        [&session = **session](std::string_view model_ref, const provider::Usage& usage) {
            return session.price(model_ref, usage);
        },
        [&session = **session](std::string_view model_ref) { return session.served(model_ref); });
    (*session)->observers().add(board);
    const auto invocation = agent::parse_input(prompt, agent::imports::CommandCatalog{});
    board.begin(std::string{agent::first_line((*session)->scrubber().scrub(prompt))},
                invocation.name,
                (*session)->ledger().totals(),
                (*session)->earlier(prompt));
    std::optional<HeadlessLink> window; // gone before the session, whose keys the link leaves out
    if (link) {
        window.emplace(*link, **session, board);
        for (const auto& warning : (*session)->warnings()) {
            link->on_notice(warning);
        }
        if (!is_blank(prompt)) {
            link->say(prompt);
        }
        window->begin(prompt, adds_to_open_run(invocation));
    }
    Outcome outcome;
    {
        // Gone before the session.
        Beacon beacon(**session, board, run.json ? &json : nullptr, window ? &*window : nullptr);
        (*session)->hear(prompt == run.prompt ? prompt : ""); // nothing was piped in with it
        outcome = (*session)->run_line(prompt);
        for (int again = 1;
             again <= kSelfResumes &&
             resumes_itself(outcome, (*session)->over_budget(), (*session)->unfinished());
             ++again) {
            const auto why = (*session)->scrubbed_line(outcome.report, 120);
            log::warn("run failed ({}); resuming it, {} of {}", why, again, kSelfResumes);
            const auto said = std::format("the run stopped ({}); resuming it ({} of {})",
                                          ui::text::sanitize(why),
                                          again,
                                          kSelfResumes);
            tell_stderr(std::format("lol: {}\n", said));
            if (link) {
                link->on_notice(said);
            }
            outcome = (*session)->continue_run();
        }
        (*session)->stop_agents(); // nothing speaks after the report or the `done` event
        beacon.end();
    }
    stopper.reset();
    if (window) {
        window->close();
    }
    if ((*session)->over_budget() && outcome.exit == Exit::done) {
        outcome.exit = Exit::budget; // a background agent spent past the cap meanwhile
    }
    const bool stopped_by_link = window && window->stopped();
    // A run that was cut short may have made no report: what lol measured stands in for it.
    const bool cut_short = outcome.paused || outcome.exit == Exit::budget;
    if (cut_short) {
        const auto why = outcome.paused ? stopped_by(StopSignals::heard(), stopped_by_link)
                         : (*session)->over_budget() ? std::string{"stopped: --max-cost reached"}
                                                     : std::string{};
        const bool told = !outcome.report.empty();
        if (!told) {
            outcome.report = why; // first, whatever cut it short
        }
        outcome.report += (outcome.report.empty() ? "" : "\n\n") +
                          measured(board,
                                   told && outcome.paused ? why : "so far",
                                   (*session)->ledger().totals(),
                                   (*session)->scrubber());
    }
    outcome.report += (outcome.below.empty() ? "" : "\n\n") + outcome.below;
    for (const auto& command : (*session)->commands_at_work()) {
        outcome.report += std::format("\nStopped: {}. It was still running, and it ends with lol.",
                                      ui::literal(agent::first_line(command)));
    }
    if (const auto where = work_elsewhere(**session, cwd); !where.empty()) {
        outcome.report += "\n\n" + ui::literal(where);
    }
    (*session)->finish_background();
    const bool asks = !outcome.asked.empty();
    const auto next = next_step(run, **session, outcome);
    const bool kept = (*session)->keep_end();
    // Exit 0 says all of it: the verdict, a record a resume finds done, a stream without a hole,
    // and no signal up to the last word, which with --json holds the exit code itself.
    bool delivered = true;
    const auto settled = [&] {
        const bool whole = kept && delivered && !StopSignals::heard();
        return outcome.exit == Exit::done && !whole ? Exit::stopped : outcome.exit;
    };
    auto exit = outcome.exit;
    if (outcome.exit == Exit::config) {
        // The provider's error, not a report: stdout stays for what the run delivers. With --json,
        // too: a job's log is often stderr alone. There the stream has what was done before it.
        const auto& why = outcome.not_proven                 ? outcome.blocked
                          : run.json && !outcome.why.empty() ? outcome.why
                                                             : outcome.report;
        tell_stderr(std::format("lol: {}\nfix: {}\n",
                                for_fd(STDERR_FILENO, (*session)->scrubber().scrub(why)),
                                fix_of(outcome, next.empty() ? "lol -p" : next)));
    }
    if (run.json) {
        if (asks) {
            events.ask(questions_of(outcome), next);
        }
        delivered = !events.failed();
        exit = settled();
        const auto all = board.report({}, (*session)->ledger().totals());
        events.done(code(exit), outcome.report, next, &all);
        delivered = !events.failed();
    } else {
        if (outcome.exit != Exit::config || outcome.not_proven) {
            const auto report =
                for_fd(STDOUT_FILENO, (*session)->scrubber().scrub(outcome.report)) + "\n";
            delivered = write_all(STDOUT_FILENO, report); // a full disk shows only here
            exit = settled();
        }
        if (!cut_short && !stdout_widowed()) { // else the report has it
            const auto size = ui::terminal_size(STDERR_FILENO);
            tell_stderr(rows_of(board.report(exit == Exit::done ? "lol: done" : "lol: stopped",
                                             (*session)->ledger().totals()),
                                size ? size->cols : kReportWidth,
                                (*session)->scrubber()) +
                        "\n");
        }
    }
    if (exit == Exit::done) {
        (*session)->keep_report(
            outcome.report, board.report("done", (*session)->ledger().totals()), kReportWidth);
    }
    log::info("run ended, exit {}", code(exit));
    if (const auto sig = StopSignals::heard();
        sig && outcome.exit == Exit::done && exit != Exit::done) {
        tell_stderr(std::format("lol: {}, after the run was done\n", stopped_by(sig)));
    }
    if (outcome.exit == Exit::budget) {
        tell_stderr(std::format("lol: stopped at a budget cap ({})\n",
                                (*session)->over_budget() ? "--max-cost" : "--max-turns"));
    }
    say_next(next, asks);
    signal_end(run, **session, outcome);
    annotate_job(**session, outcome);
    if (window) {
        if (!next.empty() && !asks) {
            link->on_notice("next: " + next);
        }
        const auto left =
            delivered || exit != Exit::done ? exit : Exit::stopped; // as finish() does
        window->ended(link_end(**session, outcome, left, next, stopped_by_link), outcome.report);
        if (!StopSignals::heard()) { // else lol was taken away: whoever reads there may start it
            link->bye();
        }
        window.reset();
    }
    session_ptr = nullptr; // what speaks after this neither prices nor holds a key
    session->reset();
    log::close();
    return finish(exit, delivered, run.json ? "--json: an event" : "the report");
}

} // namespace lol::app
