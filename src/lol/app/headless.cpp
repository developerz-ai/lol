#include "lol/app/input.hpp"
#include "lol/app/json_events.hpp"
#include "lol/app/log.hpp"
#include "lol/app/observers.hpp"
#include "lol/app/run.hpp"
#include "lol/app/session.hpp"
#include "lol/provider/router.hpp"

#include <unistd.h>

#include <cstdio>
#include <print>

namespace lol::app {

namespace {

constexpr std::size_t kMaxStdin = 8UZ * 1024 * 1024;

void print_error(const Error& e) {
    std::println(stderr, "lol: {}", e.message);
    if (!e.fix.empty()) {
        std::println(stderr, "fix: {}", e.fix);
    }
}

// A run whose --json stream lost an event did not deliver its result: never exit 0 then.
int finish(const JsonEvents& events, const cli::Run& run, Exit exit) {
    if (run.json && events.failed()) {
        std::println(stderr, "lol: --json: an event could not be written to stdout");
        return exit == Exit::done ? code(Exit::stopped) : code(exit);
    }
    return code(exit);
}

} // namespace

int run_headless(const cli::Run& run, const std::filesystem::path& cwd) {
    // The scrubber exists only once the session has resolved the keys; until then nothing
    // secret can reach an event.
    const config::Scrubber* scrubber = nullptr;
    JsonEvents events(JsonEvents::to(stdout), [&scrubber](std::string_view s) {
        return scrubber == nullptr ? std::string{s} : scrubber->scrub(s);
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
        auto piped = read_piped_stdin(kMaxStdin);
        if (!piped) {
            return setup_failed({.exit = Exit::config, .message = piped.error(), .fix = {}});
        }
        prompt = with_stdin(prompt, *piped);
    }
    Session* session_ptr = nullptr;
    JsonObserver json(events,
                      [&session_ptr](std::string_view model_ref,
                                     const provider::Usage& usage) -> std::optional<double> {
                          if (session_ptr == nullptr) {
                              return std::nullopt;
                          }
                          return session_ptr->price(model_ref, usage);
                      });

    auto session =
        Session::open(Launch{.run = run, .cwd = cwd, .pick = {}}, run.json ? &json : nullptr);
    if (!session) {
        return setup_failed(session.error());
    }
    session_ptr = session->get();
    StderrObserver standstill; // a parked run looks hung otherwise
    (*session)->observers().add(standstill);
    scrubber = &(*session)->scrubber();
    if (run.json) {
        const auto& staff = (*session)->staff();
        events.session(std::to_string((*session)->id()),
                       JsonEvents::Staff{.main = staff.main,
                                         .worker = staff.worker,
                                         .explore = staff.explore,
                                         .judge = staff.judge});
    }

    auto outcome = (*session)->run_line(prompt);
    (*session)->stop_agents(); // nothing speaks after the report or the `done` event
    if ((*session)->over_budget() && outcome.exit == Exit::done) {
        outcome.exit = Exit::budget; // a background agent spent past the cap meanwhile
    }
    (*session)->finish_background();
    bool delivered = true;
    if (run.json) {
        events.done(code(outcome.exit), outcome.report);
    } else {
        const auto report = (*session)->scrubber().scrub(outcome.report) + "\n";
        // Flushed here: a full disk shows only at the write, and must not exit 0.
        delivered = std::fwrite(report.data(), 1, report.size(), stdout) == report.size();
        delivered = std::fflush(stdout) == 0 && delivered;
    }
    if (outcome.exit == Exit::budget) {
        std::println(stderr, "lol: stopped at a budget cap (--max-turns / --max-cost)");
    }
    session->reset();
    log::close();
    if (!delivered) {
        std::println(stderr, "lol: the report could not be written to stdout");
        return outcome.exit == Exit::done ? code(Exit::stopped) : code(outcome.exit);
    }
    return finish(events, run, outcome.exit);
}

} // namespace lol::app
