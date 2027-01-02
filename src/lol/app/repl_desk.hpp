#pragma once

#include "lol/app/error.hpp"
#include "lol/app/help.hpp"
#include "lol/app/link.hpp"
#include "lol/app/model_choices.hpp"
#include "lol/app/picks_screen.hpp"
#include "lol/app/pulser.hpp"
#include "lol/app/run_board.hpp"
#include "lol/app/screen_observer.hpp"
#include "lol/app/session.hpp"
#include "lol/app/title.hpp"
#include "lol/ui/choice.hpp"
#include "lol/ui/picker.hpp"
#include "lol/ui/pulse.hpp"
#include "lol/ui/repl.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/style.hpp"
#include "lol/ui/suggest.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace lol::app {

// The session to go on in: a stored one, or (no id) a new one.
using OpenSession = std::function<std::expected<std::unique_ptr<Session>, Error>(
    std::optional<std::int64_t> id, cli::Run run)>;

// The app's side of the REPL for one session. Lines become runs on a worker thread, so input
// stays live; what is typed while a run works waits in the queue shown under the prompt; Esc
// pauses the run. Housekeeping commands are answered here and never reach a model.
class ReplDesk final : public ui::ReplHandler {
public:
    struct Deps {
        Session& session;
        RunBoard& board; // already among the session's observers
        ScreenObserver& out;
        ui::Screen& screen;
        ui::Style style;
        cli::Run flags;
        OpenSession open;
        std::function<void(ui::CompletionSource)> completions;
        std::filesystem::path launched_in; // where the user stands; `lol -w` works elsewhere
        Link* link = nullptr;              // LOL_LINK; already among the session's observers
    };

    explicit ReplDesk(Deps deps);
    // Stops the run, the `!cmd` and the pulse in flight, and waits for them.
    ~ReplDesk() override;
    ReplDesk(const ReplDesk&) = delete;
    ReplDesk& operator=(const ReplDesk&) = delete;
    ReplDesk(ReplDesk&&) = delete;
    ReplDesk& operator=(ReplDesk&&) = delete;

    // The session is open and on screen: runs `prompt` when there is one, else goes on with a run
    // that was cut short, or says that a paused one waits.
    void begin(const std::string& prompt);

    void submit(ui::Input input) override;
    void interrupt() override;
    void key(ui::ReplKey key) override;
    [[nodiscard]] std::optional<std::string> recall() override;

    [[nodiscard]] std::vector<std::vector<ui::Pastes::Piece>> earlier() override {
        return session_.typed_before();
    }

    [[nodiscard]] bool busy() const override;

    [[nodiscard]] bool pick(ui::PicksKey key) override { return picks_.key(key); }

    void typing(std::string_view input) override {
        picks_.typing(input);
        if (!input.empty() && !busy()) {
            session_.typing();
        }
    }

    // What came through LOL_LINK: an Esc and an answer are done with here.
    [[nodiscard]] std::optional<std::string> sent() override;

    // A /resume or /clear goes on elsewhere, or /exit quits.
    [[nodiscard]] bool leaving() const override { return next_ != nullptr || quit_; }

    // Ends what this session still does and waits for it, then keeps what the user typed and no
    // run read: it is said, and lines are stored for `lol -c`. Once the REPL returned.
    void leave();

    // Where /resume or /clear goes on: the session, and the flags as they now are (--max-cost is
    // what is left of it).
    struct Next {
        std::unique_ptr<Session> session;
        cli::Run flags;
    };

    // nullptr after /exit, and unless leaving(); take it once the REPL returned.
    [[nodiscard]] std::unique_ptr<Next> take_next() { return std::move(next_); }

    // The live rows, the title, the 10-minute pulse and what the prompt offers: called by the
    // ticker.
    void tick();
    // Blocks the ticker until the next tick is due: 10 Hz while something moves or the screen has
    // something to paint (`owed`), slow otherwise.
    void wait_tick(const std::stop_token& stop, bool owed);

private:
    // Tells the prompt what it can offer: lol's commands with the words they know, those of files_,
    // and agents_.
    void offer_locked();

    // A line that waits. `sent`: main's mailbox has it, for its next tool boundary.
    struct Queued {
        enum class Kind : std::uint8_t {
            line,    // plain text: mail to the run in flight
            command, // a run of its own, after this one
            note,    // a `!cmd`'s output: context, never a reason to run
        };
        Kind kind = Kind::line;
        std::string text;  // what the agent gets
        std::string typed; // as the user typed it
        bool sent = false;
    };

    struct Job {
        enum class Kind : std::uint8_t { line, go_on, wake, compact };
        Kind kind = Kind::line;
        std::string line{};
        std::string command{}; // the slash command's name, empty for plain text
    };

    // The REPL thread's use of the session between two runs: no run starts while it lives.
    class Claim {
    public:
        explicit Claim(ReplDesk& desk) : desk_(desk) {}

        ~Claim() { desk_.release(); }

        Claim(const Claim&) = delete;
        Claim& operator=(const Claim&) = delete;
        Claim(Claim&&) = delete;
        Claim& operator=(Claim&&) = delete;

    private:
        ReplDesk& desk_;
    };

    // A picker has the frame rows for as long as this lives; then they are the ticker's again.
    class Picking {
    public:
        explicit Picking(ReplDesk& desk) : desk_(desk) { desk_.set_picking(true); }

        ~Picking() {
            desk_.screen_.set_frame({});
            desk_.set_picking(false);
        }

        Picking(const Picking&) = delete;
        Picking& operator=(const Picking&) = delete;
        Picking(Picking&&) = delete;
        Picking& operator=(Picking&&) = delete;

    private:
        ReplDesk& desk_;
    };

    // nullptr, and says so, while a run works.
    [[nodiscard]] std::unique_ptr<Claim> claim(std::string_view command);
    void release();

    void work(const std::stop_token& stop);
    void run(const Job& job);
    void compact();
    void say_end(const Job& job, const Outcome& outcome);
    // LOL_LINK: where the REPL is now, and that a run or a plain line is over.
    void tell_link_locked();
    void tell_link_end(const Job& job, const Outcome& outcome);
    void say_paused(const std::string& goal);
    void finish_run();
    void start_locked(Job job);
    void enqueue(const ui::Input& input);
    void decided(const std::vector<agent::Decision>& decisions);
    void deliver_locked();
    void sync_locked();
    void take_back_locked();
    void add_note_locked(std::string text);
    void poke_locked();

    [[nodiscard]] bool has_run_locked() const { return running_ || !jobs_.empty(); }

    // True when `name` was a housekeeping command, answered here.
    bool housekeeping(const std::string& name, const std::string& args);
    void choose_model(const std::string& text);
    [[nodiscard]] std::string staff_text() const;
    std::expected<ui::ModelChoice, ui::Error> pick_model(ModelListing listing);
    // `scores` outlives the facts.
    [[nodiscard]] ModelListFacts list_facts(const provider::ScoreIndex& scores) const;
    void resume(const std::string& args);
    void clear();
    void switch_to(std::optional<std::int64_t> id, std::string model);
    [[nodiscard]] std::string way_on(std::string_view lol, std::optional<std::int64_t> id);
    void effort(const std::string& typed);
    void autocompact(const std::string& typed);
    // What they take, and what each word comes to here.
    // `auto`, then the levels main's model takes, `off` first.
    [[nodiscard]] std::vector<ui::Command::Word> effort_words() const;
    [[nodiscard]] std::string compacts(std::string_view policy) const;
    // One of a few words, picked with the arrows in the frame rows; nullopt: left as it is.
    [[nodiscard]] std::optional<std::size_t> choose(std::string title,
                                                    ui::Choice::Ends ends,
                                                    std::vector<ui::Choice::Option> options,
                                                    std::size_t now);
    void help();
    void usage();
    void status();
    void mcp(const std::string& args);
    void bug(const std::string& text);
    void shell(const std::string& command);
    void run_shell(const std::stop_token& stop, const std::string& command);
    void mail(const std::string& to, const std::string& text);

    bool start_pulse_locked();
    void pulse_written(std::expected<Pulser::Written, std::string> written);
    void show_title_locked(const TitleState& state);
    [[nodiscard]] TitleState title_locked(const ui::RunView& view) const;
    // The rows under the prompt. `running`: `view` is of the run at work; `held`: how many of the
    // first rows are a question's.
    [[nodiscard]] std::vector<std::string>
    frame_locked(const ui::RunView& view, bool running, std::size_t& held);
    [[nodiscard]] std::filesystem::path attach_root() const;

    [[nodiscard]] std::size_t width() const { return screen_.size().cols; }

    // What the user typed, a model wrote or a provider answered, safe to show: no escape codes,
    // and then no keys, for a code inside a key would hide it. Before any cut: half a key is no
    // longer one the scrubber knows.
    [[nodiscard]] std::string clean(std::string_view text) const;
    // The first line of it, and `…` when there is more.
    [[nodiscard]] std::string brief(std::string_view text) const;

    // Plain text only: a styled line goes to out_ with its parts cleaned.
    // The short checklist, when the list was made or a PR of it was finished (10-ui § Checklist).
    void say_checklist_news();

    void say(std::string_view line) { out_.say(clean(line)); }

    // Somebody at LOL_LINK waits for this thread: a picker gives way.
    [[nodiscard]] bool wanted_elsewhere() const { return link_ != nullptr && link_->waiting(); }

    void set_picking(bool on);

    Session& session_;
    RunBoard& board_;
    ScreenObserver& out_;
    ui::Screen& screen_;
    ui::Style style_;
    cli::Run flags_;
    OpenSession open_;
    std::function<void(ui::CompletionSource)> completions_;
    std::filesystem::path launched_in_;
    Link* link_;
    std::unique_ptr<Next> next_;
    bool quit_ = false; // /exit: the REPL thread's own, like next_

    struct Line {
        explicit Line(ReplDesk* to) : desk(to) {}

        std::mutex mutex;
        ReplDesk* desk; // nullptr once it is gone
    };

    std::shared_ptr<Line> line_;
    PicksScreen picks_; // has a lock of its own, taken under mutex_ and never the other way round

    // Set without mutex_: the session may call back while this thread is inside it.
    std::atomic<bool> woken_{false}; // something for main arrived and no run is there to read it
    mutable std::mutex mutex_;       // everything down to the threads
    std::condition_variable_any wake_;
    std::condition_variable_any tick_;
    std::deque<Job> jobs_;           // accepted, the worker has not taken it yet
    std::deque<Queued> queued_;      // typed while a run works
    std::deque<Queued> read_;        // taken by that run; an Esc can make it put some back
    std::vector<std::string> notes_; // `!cmd` output that came while the session was claimed
    bool running_ = false;
    bool on_board_ = false;   // a run works, and the board is its own
    bool pulses_ = false;     // and a pulse of it may start
    bool compacting_ = false; // what runs is a /compact
    bool claimed_ = false;
    bool leaving_ = false;              // no run starts here any more
    bool quiet_ = false;                // Esc: news waits for the user's next line
    bool picking_ = false;              // a picker owns the frame rows
    bool poked_ = false;                // something changed: the next tick is due now
    std::optional<std::string> paused_; // the goal Esc paused
    std::optional<std::pair<std::string, std::chrono::steady_clock::time_point>> shell_command_;
    RunState state_ = RunState::idle;
    std::string state_reason_;
    std::string goal_; // the line the last run was started with, and when that was
    std::optional<std::chrono::system_clock::time_point> goal_at_;
    RunState rung_ = RunState::idle;  // the state the bell last rang for
    std::vector<std::string> agents_; // as last offered at the prompt
    std::vector<FileCommand> files_;  // the same
    std::optional<std::chrono::steady_clock::time_point> files_looked_; // the ticker's
    ui::PulseSchedule schedule_;

    bool board_unfinished_ = false; // worker thread: board_ holds the run that can go on

    Pulser pulser_;
    std::jthread shell_;
    std::jthread worker_; // last: stops and joins before the rest goes
};

// What the row of `session` says in the list of `/resume` and `lol -r`. How far its work got is in
// run_json, which another lol, older or newer, may have written: what does not parse is not said.
// `locks`: where a lol holds the session it has open (store::SessionLock). One at work that nobody
// holds was cut off.
[[nodiscard]] ui::SessionSummary
summary_of(const store::Session& session, store::TimePoint now, const std::filesystem::path& locks);

// Which of `sessions` to resume, newest first, as picked in the frame rows; its index. None once
// `leaves` says that somebody wants the thread.
[[nodiscard]] std::expected<std::size_t, Error>
pick_session(ui::Screen& screen,
             const ui::Style& style,
             std::span<const store::Session> sessions,
             std::string typed = {},
             std::function<bool()> leaves = {});

} // namespace lol::app
