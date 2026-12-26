#include "lol/ui/repl.hpp"

#include "lol/app/link.hpp"
#include "lol/app/log.hpp"
#include "lol/app/repl_desk.hpp"
#include "lol/app/run.hpp"
#include "lol/app/run_board.hpp"
#include "lol/app/screen_observer.hpp"
#include "lol/app/session.hpp"
#include "lol/ui/pastes.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/style.hpp"
#include "lol/ui/terminal.hpp"

#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <expected>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <thread>
#include <utility>

namespace lol::app {

namespace {

// The answer to where the cursor is takes a round trip to the terminal: the session opens
// meanwhile, and only what is left of this is waited for. A terminal that never answers, or over a
// slower line, gets the prompt on its last row.
constexpr std::chrono::milliseconds kCursorAnswer{50};

struct Window {
    ui::Screen& screen;
    ScreenObserver& out;
    ui::Style style;
    cli::Run flags; // as they now are: a later session gets what is left of --max-cost
    const std::filesystem::path& cwd;
    std::optional<termios> terminal; // before lol changed it: for the process guard
    Link* link;                      // LOL_LINK's; null without one
    ui::Pastes pastes{};
    std::string typed; // before the first prompt was there
};

// What was typed before lol took the terminal over. The terminal sent Enter as a newline then,
// which on the prompt is one more line of the same message, not its end.
std::string typed_before(int terminal) {
    std::string out;
    std::array<char, 4096> buf{};
    pollfd in{.fd = terminal, .events = POLLIN, .revents = 0};
    while (::poll(&in, 1, 0) > 0) {
        const auto n = ::read(terminal, buf.data(), buf.size());
        if (n <= 0) {
            break; // a Ctrl-D, or no terminal any more: the editor finds out
        }
        out.append(buf.data(), static_cast<std::size_t>(n));
    }
    std::ranges::replace(out, '\n', '\r');
    return out;
}

// The terminal went away under lol: the user did not leave.
bool hung_up(int terminal) {
    pollfd in{.fd = terminal, .events = POLLIN, .revents = 0};
    return ::poll(&in, 1, 0) > 0 && (in.revents & (POLLHUP | POLLERR)) != 0;
}

// What stands above the first prompt of a session: which one this is, the very first time what to
// type, and, the first time in a repo without instructions, how to give it some.
void greet(Window& w, Session& session, std::string_view what) {
    const auto& scrubber = session.scrubber();
    w.out.show_all({scrubber.scrub(
        std::format("lol · {} · {}{}", session.model(), session.cwd().string(), what))});
    if (session.once("welcome")) {
        w.out.show_all(
            {"type what you want; /goal <what> works until it is done; / lists the commands"});
    }
    const auto& where = session.repo_root().empty() ? session.cwd() : session.repo_root();
    if (!session.has_instructions() && session.once("init-hint:" + where.string())) {
        w.out.show_all({"no CLAUDE.md or AGENTS.md here: /init writes one (lol works without it)"});
    }
    if (session.stopped_unexpectedly()) {
        w.out.say("lol stopped unexpectedly last time: /bug makes a report");
    }
    for (const auto& warning : session.warnings()) {
        w.out.say(scrubber.scrub(warning));
    }
}

// The keys that stay out of the link are those `session` knows.
void scrub_link(Link& link, const Session& session) {
    link.scrub_with([&session](std::string_view text) { return session.scrubber().scrub(text); });
}

// The user works in `session` from now on.
void tell_link(Link& link, Session& session) {
    const auto staff = session.staff_now();
    link.session(session.id(),
                 {.main = session.model(),
                  .worker = staff.worker.all(),
                  .explore = staff.explore.first(),
                  .judge = staff.judge.first(),
                  .plan = staff.plan.first()});
    session.ledger().tell([&link](const auto& record) { link.on_spent(record); });
}

// The session's board, told of its events from the first one on.
std::unique_ptr<RunBoard> watch(Session& session) {
    auto board = std::make_unique<RunBoard>(
        session.facts(),
        [&session](std::string_view model, const provider::Usage& usage) {
            return session.price(model, usage);
        },
        [&session](std::string_view model) { return session.context_window(model); });
    session.observers().add(*board);
    return board;
}

// One session on the screen, until the user quits (nullptr) or goes on in another one.
std::expected<std::unique_ptr<ReplDesk::Next>, ui::Error>
run_session(Window& w, Session& session, RunBoard& board, const std::string& prompt) {
    ui::Repl* editor = nullptr;
    const auto open = [&w, &session](std::optional<std::int64_t> id, cli::Run run) {
        return Session::open(Launch{.run = std::move(run),
                                    .cwd = w.cwd,
                                    .pick = {},
                                    .resume_id = id,
                                    .terminal = w.terminal,
                                    .link = w.link,
                                    .own_typed = session.own_typed()},
                             &w.out);
    };
    ReplDesk desk(
        {.session = session,
         .board = board,
         .out = w.out,
         .screen = w.screen,
         .style = w.style,
         .flags = w.flags,
         .open = open,
         .completions =
             [&editor](ui::CompletionSource source) { editor->set_completions(std::move(source)); },
         .launched_in = w.cwd,
         .link = w.link});
    auto repl =
        ui::Repl::create(w.screen,
                         desk,
                         w.pastes,
                         ui::ReplOptions{.color = w.style.color,
                                         .quit_window = std::chrono::milliseconds{2000},
                                         .typed = std::exchange(w.typed, {}),
                                         .wake = w.link == nullptr ? -1 : w.link->waiting_fd()});
    if (!repl) {
        return std::unexpected(std::move(repl.error()));
    }
    editor = repl->get();
    if (!prompt.empty()) {
        // As it stands on the screen.
        session.typed(editor->remember(session.scrubber().scrub(prompt)));
    }
    desk.begin(prompt);
    // `lol "/clear"` goes on in another session at once; `lol "/exit"` quits before the editor.
    if (!desk.leaving()) {
        const std::jthread ticker([&w, &desk](const std::stop_token& stop) {
            while (!stop.stop_requested()) {
                desk.tick();
                w.out.show_open(); // main's open text, rendered once a frame
                if (auto painted = w.screen.tick(std::chrono::steady_clock::now()); !painted) {
                    log::warn("screen: {}", painted.error().message);
                }
                desk.wait_tick(stop, w.screen.owes_frame());
            }
        });
        auto ran = (*repl)->run();
        if (w.link != nullptr && (!ran || hung_up(STDIN_FILENO))) {
            w.link->cut(); // before the run is stopped: the link says that it was at work
        }
        if (!ran) {
            return std::unexpected(std::move(ran.error()));
        }
    }
    desk.leave();
    w.screen.set_frame({});
    return desk.take_next();
}

} // namespace

int run_repl(const cli::Run& run,
             const std::filesystem::path& cwd,
             const std::filesystem::path& link_dir) {
    if (::isatty(STDIN_FILENO) == 0 || ::isatty(STDOUT_FILENO) == 0) {
        std::println(stderr, "lol: the REPL needs a terminal");
        std::println(stderr, "fix: lol -p \"<prompt>\" for scripts and pipes");
        return code(Exit::config);
    }
    if (const auto over = link_dir.empty() ? set_up_first() : std::nullopt) {
        return *over; // the first lol here, and its questions were called off
    }
    std::unique_ptr<Link> link; // outlives every session, whose agents tell it things to the end
    if (!link_dir.empty()) {
        auto opened = Link::open(link_dir, cwd);
        if (!opened) {
            std::println(stderr, "lol: {}", opened.error().message);
            std::println(stderr, "fix: {}", opened.error().fix);
            return code(opened.error().exit);
        }
        link = std::move(*opened);
    }
    // A terminal an earlier program left O_NONBLOCK: blocking while lol runs, as it was after.
    const ui::Blocking blocking({STDIN_FILENO, STDOUT_FILENO});
    auto guard = ui::TerminalGuard::install(STDIN_FILENO, STDOUT_FILENO);
    if (!guard) {
        std::println(stderr, "lol: {}", guard.error().message);
        return code(Exit::config);
    }
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any thread
    const char* const term = std::getenv("TERM");
    const bool edits = ui::can_edit(term);
    // Until lol leaves: between two prompts nothing typed or answered is echoed into the screen.
    // Without a line editor the terminal's own echo and Backspace are all there is.
    std::optional<termios> terminal{termios{}};
    if (::tcgetattr(STDIN_FILENO, &*terminal) != 0) {
        terminal.reset();
    }
    std::optional<std::expected<ui::RawMode, ui::Error>> quiet;
    if (edits) {
        quiet.emplace(ui::RawMode::quiet(STDIN_FILENO));
        if (!*quiet) {
            std::println(stderr, "lol: {}", quiet->error().message);
            return code(Exit::config);
        }
    }
    const auto early = edits ? typed_before(STDIN_FILENO) : std::string{};
    ui::FdSink sink(STDOUT_FILENO);
    const bool asked = edits && ui::mark_pastes(sink) && ui::ask_cursor(sink);
    const auto answer_by = std::chrono::steady_clock::now() + kCursorAnswer;
    const auto size = ui::terminal_size(STDOUT_FILENO).value_or(ui::Size{});
    // --width is the subagent cap (docs/idea/05-subagents.md), the session's business; the
    // render width is the terminal's.
    const auto width = size.cols;
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any thread
    const char* const no_color = std::getenv("NO_COLOR");
    const ui::Style style{.color = ui::color_enabled(true, no_color, term)};
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any thread
    const auto links = ui::link_support([](const char* name) { return std::getenv(name); });
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any thread
    const bool wraps_anew = ui::wraps_anew([](const char* name) { return std::getenv(name); });
    ui::Screen screen(sink,
                      ui::Screen::Options{.size = size,
                                          .style = style,
                                          .prompt_marker = "❯ ",
                                          .sync = true,
                                          .wraps_anew = wraps_anew,
                                          .asks = edits,
                                          .live = edits,
                                          .min_frame = std::chrono::milliseconds{100},
                                          .links = ui::Links{links, cwd}});
    ScreenObserver out(screen, style, width);
    if (link) {
        out.tell([&link](std::string_view text) { link->on_notice(text); });
    }
    // Once: for the picker, else when the session is there.
    std::optional<std::expected<void, ui::Error>> opened;
    std::string typed;
    const auto open_screen = [&] {
        if (!opened) {
            auto answer = asked ? ui::cursor_row(STDIN_FILENO, answer_by) : ui::CursorAnswer{};
            // Without an answer yet it draws from where the cursor is; without a question, low.
            opened = screen.open(asked && answer ? answer->row : std::optional{size.rows});
            typed = early + (answer ? answer->typed : "");
        }
        return *opened;
    };
    const auto pick =
        [&](std::span<const store::Session> sessions) -> std::expected<std::size_t, Error> {
        if (auto ok = open_screen(); !ok) {
            return std::unexpected(
                Error{.exit = Exit::config, .message = ok.error().message, .fix = {}});
        }
        return pick_session(screen, style, sessions, std::exchange(typed, {}));
    };
    std::unique_ptr<RunBoard> board; // outlives the session, whose agents report to it to the end
    auto session = Session::open(Launch{.run = run,
                                        .cwd = cwd,
                                        .pick = pick,
                                        .resume_id = {},
                                        .terminal = terminal,
                                        .link = link.get()},
                                 &out);
    if (const auto ok = open_screen(); !ok) {
        std::println(stderr, "lol: {}", ok.error().message);
        return code(Exit::config);
    }
    if (!session) {
        if (auto closed = screen.close(); !closed) {
            std::println(stderr, "lol: {}", closed.error().message);
        }
        std::println(stderr, "lol: {}", session.error().message);
        if (!session.error().fix.empty()) {
            std::println(stderr, "fix: {}", session.error().fix);
        }
        if (link) { // whoever waits there sees no stderr
            const auto& fix = session.error().fix;
            link->on_notice(session.error().message + (fix.empty() ? "" : "\nfix: " + fix));
            link->bye();
        }
        return code(session.error().exit);
    }
    Window window{.screen = screen,
                  .out = out,
                  .style = style,
                  .flags = run,
                  .cwd = cwd,
                  .terminal = terminal,
                  .link = link.get(),
                  .typed = std::move(typed)};
    if (link) {
        scrub_link(*link, **session);
        tell_link(*link, **session);
    }
    board = watch(**session);
    greet(window, **session, "");
    // Off the REPL thread: the banner line arrives when the (cached, 24 h) check answers and what
    // it installs is in place. Its stop token cancels the request in flight and ends the update,
    // so exit never waits on the network.
    std::jthread update_check([&out](const std::stop_token& stop) {
        if (const auto line = update_line(stop)) {
            out.show_all({*line});
        }
    });

    int exit_code = 0;
    std::string failure;
    for (auto prompt = run.prompt;; prompt.clear()) {
        auto next = run_session(window, **session, *board, prompt);
        if (!next) {
            log::warn("repl: {}", next.error().message);
            failure = std::move(next.error().message);
            exit_code = code(Exit::stopped);
            break;
        }
        if (!*next) {
            break;
        }
        (*session)->finish_background();
        window.flags = std::move((*next)->flags);
        if (link) {
            scrub_link(*link, *(*next)->session); // what the old one's end still tells, too
        }
        *session =
            std::move((*next)->session); // the old one ends here, with its commands and agents
        if (link) {
            tell_link(*link, **session); // so nothing of the old one stands behind this
        }
        board = watch(**session);
        greet(window, **session, " · session " + std::to_string((*session)->id()));
    }
    update_check.request_stop(); // cancels a check or an update still in flight
    update_check.join();         // its banner line needs the screen still open
    (*session)->finish_background();
    if (auto closed = screen.close(); !closed) {
        log::warn("screen close: {}", closed.error().message);
    }
    if (link) { // while the session can still scrub: nothing is told once it is gone
        if (failure.empty() && !hung_up(STDIN_FILENO)) {
            link->bye();
        } else {
            link->cut();
        }
    }
    session->reset();
    log::close();
    if (!failure.empty()) {
        std::println(stderr, "lol: {}", failure);
    }
    return exit_code;
}

} // namespace lol::app
