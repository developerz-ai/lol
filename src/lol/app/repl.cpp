#include "lol/ui/repl.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/app/log.hpp"
#include "lol/app/run.hpp"
#include "lol/app/session.hpp"
#include "lol/app/title.hpp"
#include "lol/ui/markdown.hpp"
#include "lol/ui/panel.hpp"
#include "lol/ui/picker.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/status.hpp"
#include "lol/ui/style.hpp"
#include "lol/ui/terminal.hpp"
#include "lol/update/self_update.hpp"

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <print>
#include <span>
#include <thread>

namespace lol::app {

namespace {

constexpr auto kTick = std::chrono::milliseconds{100}; // the 10 Hz status line

// Agent events into the terminal: text as rendered markdown blocks, one line per tool call.
class ScreenObserver final : public agent::Observer {
public:
    ScreenObserver(ui::Screen& screen, ui::Style style, std::size_t width)
        : screen_(screen), style_(style), width_(width), markdown_(width, style) {}

    void on_text(std::string_view agent, std::string_view delta) override {
        if (agent != "main") {
            return; // subagents show in the panel, not the scrollback
        }
        const std::scoped_lock lock(mutex_);
        print(markdown_.feed(delta));
        const std::vector<std::string> preview{std::string{markdown_.pending()}};
        screen_.set_preview(preview);
    }

    void on_tool(std::string_view agent, const provider::ToolCall& call) override {
        const std::scoped_lock lock(mutex_);
        flush_text();
        pending_[{std::string{agent}, call.id}] = ui::ToolLine{
            .ok = true,
            .name = agent == "main" ? call.name : std::format("{} {}", agent, call.name),
            .summary = summary_of(call),
            .output = {}};
    }

    void on_tool_result(std::string_view agent, const provider::ToolResult& result) override {
        const std::scoped_lock lock(mutex_);
        auto it = pending_.find({std::string{agent}, result.call_id});
        if (it == pending_.end()) {
            return;
        }
        it->second.ok = !result.is_error;
        it->second.output = result.content;
        print({ui::tool_line(it->second, width_, style_)});
        pending_.erase(it);
    }

    void on_judge(const agent::Verdict& verdict) override {
        const std::scoped_lock lock(mutex_);
        flush_text();
        std::string line = verdict.met ? "✓ judge: met" : "✗ judge: not met";
        for (const auto& gap : verdict.gaps) {
            line += " · " + gap;
        }
        print({line});
    }

    void on_mail(std::string_view from, std::string_view to, std::string_view text) override {
        const std::scoped_lock lock(mutex_);
        print({std::format("✉ {} → {}: {}", from, to, agent::first_line(text))});
    }

    // End of a run: whatever text is still open goes to the scrollback.
    void end_run() {
        const std::scoped_lock lock(mutex_);
        flush_text();
    }

    void say(std::string line) {
        const std::scoped_lock lock(mutex_);
        print({std::move(line)});
    }

private:
    static std::string summary_of(const provider::ToolCall& call) {
        for (const auto* key : {"command", "path", "pattern", "query", "action", "tool"}) {
            if (const auto* v = call.args.if_contains(key); v != nullptr && v->is_string()) {
                return std::string{agent::first_line(v->as_string(), 120)};
            }
        }
        return {};
    }

    void flush_text() {
        print(markdown_.finish());
        screen_.set_preview({});
    }

    void print(const std::vector<std::string>& lines) {
        if (lines.empty()) {
            return;
        }
        if (auto ok = screen_.print(lines); !ok) {
            log::warn("screen: {}", ok.error().message);
        }
    }

    std::mutex mutex_;
    ui::Screen& screen_;
    ui::Style style_;
    std::size_t width_;
    ui::MarkdownStream markdown_;
    std::map<std::pair<std::string, std::string>, ui::ToolLine> pending_; // by agent and call id
};

// The REPL's side of the app: lines become runs on a worker thread, so input stays live; a
// line entered while a run works is queued for its next tool boundary; Esc cancels.
class Handler final : public ui::ReplHandler {
public:
    Handler(Session& session, ScreenObserver& out, ui::Screen& screen, const ui::Style& style)
        : session_(session)
        , out_(out)
        , screen_(screen)
        , style_(style)
        , worker_([this](const std::stop_token& stop) { work(stop); }) {}

    ~Handler() override {
        log::info("repl: exit, stopping the run in flight");
        worker_.request_stop(); // first: a queued line must not start a run while this one stops
        session_.stop_all();
        wake_.notify_all();
    }

    Handler(const Handler&) = delete;
    Handler& operator=(const Handler&) = delete;
    Handler(Handler&&) = delete;
    Handler& operator=(Handler&&) = delete;

    void submit(ui::Input input) override {
        log::info("repl: submit kind={} name={} busy={}",
                  static_cast<int>(input.kind),
                  input.name,
                  busy_.load());
        using K = ui::Input::Kind;
        if (input.kind == K::command && input.name == "compact") {
            if (busy_) {
                out_.say("/compact runs between turns: wait for this one, or Esc");
                return;
            }
            const auto done = session_.compact_now();
            say(done ? "compacted" : "compact failed: " + done.error());
            return;
        }
        if (input.kind == K::command && input.name == "model") {
            if (busy_) {
                out_.say("/model runs between turns: wait for this one, or Esc");
                return;
            }
            choose_model(input.text);
            return;
        }
        std::string line;
        switch (input.kind) {
        case K::command:
            line = "/" + input.name + (input.text.empty() ? "" : " " + input.text);
            break;
        case K::shell:
            line = "run this shell command and show its output: " + input.text;
            break;
        case K::mention:
            line = "@" + input.name + " " + input.text;
            break;
        case K::prompt:
            line = input.text;
            break;
        }
        bool queued = false;
        {
            // One decision under the lock the worker ends a run with: a line is either queued
            // for the run in flight (which delivers it, or hands it on to the next run) or
            // starts a run of its own; it is never queued into a run that already finished.
            const std::scoped_lock lock(mutex_);
            queued = busy_;
            if (queued) {
                session_.queue(std::move(line)); // the next tool boundary
                typed_.push_back(typed(input));
            } else {
                lines_.push_back(std::move(line));
                typed_.clear(); // a new run: nothing of the last one is still queued
                busy_ = true;
            }
        }
        if (queued) {
            out_.say("queued");
            return;
        }
        wake_.notify_all();
    }

    void interrupt() override {
        log::info("repl: interrupt (busy={})", busy_.load());
        session_.cancel();
    }

    void key(ui::ReplKey /*key*/) override {}

    // The last queued message exactly as typed, while the agent has not read it yet.
    [[nodiscard]] std::optional<std::string> recall() override {
        // One step under the lock finish_run() takes: the line leaves the queue and typed_
        // together, or stays for the next run.
        const std::scoped_lock lock(mutex_);
        if (!session_.recall() || typed_.empty()) {
            return std::nullopt;
        }
        auto line = std::move(typed_.back());
        typed_.pop_back();
        return line;
    }

    // What the 10 Hz status line shows about the run in flight.
    struct View {
        bool busy = false;
        std::string goal;
        std::chrono::steady_clock::time_point started{};
    };

    [[nodiscard]] View view() const {
        const std::scoped_lock lock(mutex_);
        return View{.busy = busy_, .goal = goal_, .started = started_};
    }

    [[nodiscard]] bool busy() const override { return busy_; }

    // Shows `line` while a run works, nothing otherwise. A picker owns the frame rows while it is
    // open: drawn under the lock that opening one takes, so a tick that is late never covers it.
    void set_status(std::string line) {
        const std::scoped_lock lock(mutex_);
        if (picking_) {
            return;
        }
        std::vector<std::string> frame;
        if (busy_ && !line.empty()) {
            frame.push_back(std::move(line));
        }
        screen_.set_frame(std::move(frame));
    }

private:
    // What the user typed or a provider answered can hold a key.
    void say(const std::string& line) { out_.say(session_.scrubber().scrub(line)); }

    // `/model` (the picker) and `/model <ref>`. On the REPL thread between two prompts, so the
    // editor is not reading the keyboard, and no run is using the model.
    void choose_model(const std::string& text) {
        const auto names = text.empty() ? std::vector<std::string>{} : std::vector{text};
        const auto listing = session_.list_models(session_.provider_of(text), names);
        for (const auto& why : listing.failed) {
            say("no model list from " + why);
        }
        std::expected<std::string, Error> ref;
        if (text.empty()) {
            auto picked = pick_model(listing);
            if (!picked && picked.error().code == ui::Code::cancelled) {
                say("model: " + session_.model() + " (unchanged)");
                return;
            }
            if (picked) {
                ref = picked->provider + "/" + picked->model;
            } else {
                ref = std::unexpected(Error{.exit = Exit::stopped,
                                            .message = std::move(picked.error().message),
                                            .fix = std::move(picked.error().fix)});
            }
        } else {
            ref = session_.match_model(text, listing);
        }
        if (ref) {
            if (auto ok = session_.switch_model(*ref); !ok) {
                ref = std::unexpected(std::move(ok.error()));
            }
        }
        if (!ref) {
            const auto& e = ref.error();
            say("/model: " + e.message + (e.fix.empty() ? "" : " (fix: " + e.fix + ")"));
            return;
        }
        say(std::format("model: {}{} · saved as the default",
                        text.empty() || text == *ref ? "" : text + " → ",
                        *ref));
    }

    std::expected<ui::ModelChoice, ui::Error> pick_model(const ModelListing& listing) {
        std::vector<ui::ModelChoice> choices;
        for (const auto& p : listing.providers) {
            for (const auto& m : p.models) {
                choices.push_back({.profile = p.profile.empty() ? "default" : p.profile,
                                   .provider = p.name,
                                   .model = m.id});
            }
        }
        auto keys = ui::TtyKeys::open(STDIN_FILENO);
        if (!keys) {
            return std::unexpected(std::move(keys.error()));
        }
        set_picking(true);
        auto picked = ui::run_model_picker(screen_, **keys, choices, style_);
        screen_.set_frame({});
        set_picking(false);
        return picked;
    }

    void set_picking(bool on) {
        const std::scoped_lock lock(mutex_);
        picking_ = on;
    }

    static std::string typed(const ui::Input& input) {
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

    void work(const std::stop_token& stop) {
        for (;;) {
            std::string line;
            {
                std::unique_lock lock(mutex_);
                // The stop_token overload: a stop requested between the predicate check and the
                // sleep still wakes it (a bare notify there would be lost).
                if (!wake_.wait(lock, stop, [&] { return !lines_.empty(); }) ||
                    stop.stop_requested()) {
                    return;
                }
                line = std::move(lines_.front());
                lines_.pop_front();
                goal_ = std::string{agent::first_line(session_.scrubber().scrub(line), 80)};
                started_ = std::chrono::steady_clock::now();
            }
            show(TitleState{.repo = session_.cwd().filename().string(),
                            .state = RunState::working,
                            .stage = {},
                            .percent = std::nullopt,
                            .eta_s = std::nullopt,
                            .prs_left = 0,
                            .reason = {}});
            log::info("repl: run starts");
            auto outcome = session_.run_line(line);
            outcome.report = session_.scrubber().scrub(outcome.report);
            log::info("repl: run ended, exit {}", code(outcome.exit));
            out_.end_run();
            const auto state = outcome.exit == Exit::done ? RunState::done : RunState::stopped;
            show(TitleState{.repo = session_.cwd().filename().string(),
                            .state = state,
                            .stage = {},
                            .percent = std::nullopt,
                            .eta_s = std::nullopt,
                            .prs_left = 0,
                            .reason = outcome.exit == Exit::done ? "" : outcome.report});
            if (outcome.exit != Exit::done && !outcome.report.empty()) {
                out_.say(std::string{agent::first_line(outcome.report)});
            }
            finish_run();
        }
    }

    // A run ended. Lines queued for it that it never read become the next run, in the order
    // typed, so nothing the user entered is dropped; otherwise the REPL goes idle. Under the
    // same lock submit() decides with.
    void finish_run() {
        const std::scoped_lock lock(mutex_);
        std::deque<std::string> unread;
        while (auto text = session_.recall()) {
            unread.push_front(std::move(*text));
        }
        typed_.clear();
        if (unread.empty()) {
            busy_ = false;
            return;
        }
        log::info("repl: {} queued line(s) the run did not read start the next run", unread.size());
        std::string next;
        for (auto& text : unread) {
            next += (next.empty() ? "" : "\n\n") + text;
        }
        lines_.push_back(std::move(next));
        wake_.notify_all();
    }

    // Terminal title, and the bell on done/blocked/stopped (18-fleet): through the Screen, which
    // owns the terminal.
    void show(const TitleState& state) {
        screen_.set_title(title_text(state));
        if (rings_bell(last_, state.state)) {
            if (auto ok = screen_.bell(); !ok) {
                log::warn("bell: {}", ok.error().message);
            }
        }
        last_ = state.state;
    }

    Session& session_;
    ScreenObserver& out_;
    ui::Screen& screen_;
    ui::Style style_;
    RunState last_ = RunState::idle;
    mutable std::mutex mutex_;
    bool picking_ = false; // a picker is open (guarded by mutex_)
    std::condition_variable_any wake_;
    std::deque<std::string> lines_;
    std::vector<std::string> typed_; // queued while busy, as typed: for recall()
    std::string goal_;
    std::chrono::steady_clock::time_point started_{};
    std::atomic<bool> busy_{false};
    std::jthread worker_; // last: stops and joins before the rest goes
};

// A bare `lol -r` with a choice to make: the `/resume` picker, newest first.
std::expected<std::size_t, Error>
pick_session(ui::Screen& screen, const ui::Style& style, std::span<const store::Session> sessions) {
    const auto now = std::chrono::system_clock::now();
    std::vector<ui::SessionSummary> summaries;
    summaries.reserve(sessions.size());
    for (const auto& s : sessions) {
        const auto spent = s.tokens.in + s.tokens.out + s.tokens.cached + s.tokens_subs;
        summaries.push_back(
            {.age = std::chrono::duration_cast<std::chrono::seconds>(now - s.updated_at),
             .title = s.title.empty() ? s.model : s.title,
             .status = s.status,
             .tokens = static_cast<std::uint64_t>(std::max<std::int64_t>(spent, 0))});
    }
    auto keys = ui::TtyKeys::open(STDIN_FILENO);
    if (!keys) {
        return std::unexpected(
            Error{.exit = Exit::config, .message = keys.error().message, .fix = {}});
    }
    ui::Picker picker{"/resume", ui::resume_rows(summaries, screen.size().cols), true};
    auto picked = ui::run_picker(screen, **keys, picker, style);
    screen.set_frame({});
    if (!picked) {
        return std::unexpected(Error{.exit = Exit::config,
                                     .message = picked.error().message,
                                     .fix = "pick one: lol -r <n>, or start one: lol"});
    }
    return *picked;
}

} // namespace

int run_repl(const cli::Run& run, const std::filesystem::path& cwd) {
    if (::isatty(STDIN_FILENO) == 0 || ::isatty(STDOUT_FILENO) == 0) {
        std::println(stderr, "lol: the REPL needs a terminal");
        std::println(stderr, "fix: lol -p \"<prompt>\" for scripts and pipes");
        return code(Exit::config);
    }
    auto guard = ui::TerminalGuard::install(STDIN_FILENO);
    if (!guard) {
        std::println(stderr, "lol: {}", guard.error().message);
        return code(Exit::config);
    }
    ui::FdSink sink(STDOUT_FILENO);
    const auto size = ui::terminal_size(STDOUT_FILENO).value_or(ui::Size{});
    // --width is the subagent cap (docs/idea/05-subagents.md), the session's business; the
    // render width is the terminal's.
    const auto width = size.cols;
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any thread
    const char* const no_color = std::getenv("NO_COLOR");
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any thread
    const char* const term = std::getenv("TERM");
    const ui::Style style{.color = ui::color_enabled(true, no_color, term)};
    ui::Screen screen(sink,
                      ui::Screen::Options{.size = size,
                                          .style = style,
                                          .prompt_marker = "❯ ",
                                          .sync = true,
                                          .min_frame = std::chrono::milliseconds{100}});
    const auto row = ui::cursor_row(STDIN_FILENO, sink, std::chrono::milliseconds{200});
    if (auto opened = screen.open(row.value_or(size.rows)); !opened) {
        std::println(stderr, "lol: {}", opened.error().message);
        return code(Exit::config);
    }
    ScreenObserver out(screen, style, width);
    const auto pick = [&screen, &style](std::span<const store::Session> sessions) {
        return pick_session(screen, style, sessions);
    };
    auto session = Session::open(Launch{.run = run, .cwd = cwd, .pick = pick}, &out);
    if (!session) {
        if (auto closed = screen.close(); !closed) {
            std::println(stderr, "lol: {}", closed.error().message);
        }
        std::println(stderr, "lol: {}", session.error().message);
        if (!session.error().fix.empty()) {
            std::println(stderr, "fix: {}", session.error().fix);
        }
        return code(session.error().exit);
    }
    out.say((*session)->scrubber().scrub(
        std::format("lol · {} · {}", (*session)->model(), (*session)->cwd().string())));
    // Off the REPL thread: the banner line arrives when the (cached, 24 h) check answers. Its
    // stop token cancels the request in flight, so exit never waits on the network.
    std::jthread update_check([&out](const std::stop_token& stop) {
        if (const auto newer = newer_release(stop)) {
            out.say(update::banner_line(*newer));
        }
    });

    int exit_code = 0;
    {
        Handler handler(**session, out, screen, style);
        auto repl =
            ui::Repl::create(screen,
                             handler,
                             ui::ReplOptions{.history = {},
                                             .history_max = 1000,
                                             .color = style.color,
                                             .quit_window = std::chrono::milliseconds{2000}});
        if (!repl) {
            std::println(stderr, "lol: {}", repl.error().message);
            return code(Exit::config);
        }
        if (!run.prompt.empty()) {
            // `lol "fix the test"`: the prompt from argv is the first line, as if typed.
            out.say("❯ " + (*session)->scrubber().scrub(run.prompt));
            handler.submit(ui::classify(run.prompt, {}));
        }
        Session& live = **session;
        std::jthread ticker([&screen, &handler, &live, style, width](const std::stop_token& stop) {
            auto cols = width;
            while (!stop.stop_requested()) {
                if (ui::TerminalGuard::take_resize()) {
                    if (const auto now_size = ui::terminal_size(STDOUT_FILENO)) {
                        cols = now_size->cols;
                        if (auto ok = screen.resize(*now_size); !ok) {
                            log::warn("resize: {}", ok.error().message);
                        }
                    }
                }
                std::string status;
                if (const auto v = handler.view(); v.busy) {
                    const auto totals = live.ledger().totals();
                    ui::RunView run_view{};
                    run_view.project = live.cwd().filename().string();
                    run_view.goal = v.goal;
                    run_view.models = {live.model()};
                    run_view.elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::steady_clock::now() - v.started);
                    run_view.tokens = static_cast<std::uint64_t>(totals.tokens);
                    run_view.cost.usd = totals.cost_usd;
                    status = ui::status_line(run_view, cols, style);
                }
                handler.set_status(std::move(status));
                if (auto painted = screen.tick(std::chrono::steady_clock::now()); !painted) {
                    log::warn("screen: {}", painted.error().message);
                }
                std::this_thread::sleep_for(kTick);
            }
        });
        if (auto ran = (*repl)->run(); !ran) {
            log::warn("repl: {}", ran.error().message);
            exit_code = code(Exit::stopped);
        }
    }
    update_check.request_stop(); // cancels a check still in flight
    update_check.join();         // its banner line needs the screen still open
    screen.set_title("");
    (*session)->finish_background();
    if (auto closed = screen.close(); !closed) {
        log::warn("screen close: {}", closed.error().message);
    }
    session->reset();
    log::close();
    return exit_code;
}

} // namespace lol::app
