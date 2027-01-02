#pragma once

#include "lol/agent/ports.hpp"
#include "lol/app/error.hpp"
#include "lol/app/link_events.hpp"
#include "lol/app/observers.hpp"
#include "lol/app/redact.hpp"
#include "lol/os/fd.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

namespace lol::app {

// LOL_LINK, where whoever started this lol wants its second window; empty when it is not set. Takes
// it out of the environment, so that no program lol starts gets it: call it before any thread runs.
[[nodiscard]] std::filesystem::path take_link_dir();

// The second window on a lol (decision 030, contracts § 14): events.jsonl and state.json tell what
// goes on, `in` takes what somebody there enters. Its host is the REPL's desk, or HeadlessLink for
// a `lol -p`: it says what now() is, and takes what came. The link outlives the host's sessions and
// hears each of them as its observer. Nothing that fails here after open() stops a run. Any thread.
class Link final : public agent::Observer {
public:
    // How long what is told may wait. Tests set their own.
    struct Pace {
        std::chrono::milliseconds text{250};    // text that streams
        std::chrono::milliseconds state{1000};  // between two writes of state.json
        std::chrono::milliseconds status{5000}; // between two `status` events of a run
        std::chrono::milliseconds beat{10000};  // state.json of a run in which nothing changes
    };

    // Makes `dir` when it is missing. `cwd`: where lol was started, for a relative `dir` too.
    [[nodiscard]] static std::expected<std::unique_ptr<Link>, Error>
    open(const std::filesystem::path& dir, const std::filesystem::path& cwd);
    [[nodiscard]] static std::expected<std::unique_ptr<Link>, Error>
    open(const std::filesystem::path& dir, const std::filesystem::path& cwd, Pace pace);

    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;
    Link(Link&&) = delete;
    Link& operator=(Link&&) = delete;
    ~Link() override;

    // What takes the keys out of every text from now on. Before the session it belongs to goes.
    void scrub_with(Scrub scrub);
    // The user works in this one from now on.
    void session(std::int64_t id, const JsonEvents::Staff& staff);

    // What the desk knows now: what changed of it is told. `elapsed`: how long the run has worked.
    void now(LinkNow now, std::chrono::seconds elapsed);
    void say(std::string_view text);
    void answered(const std::vector<agent::Decision>& decisions);
    void pulse(const JsonEvents::Pulse& pulse);
    // A run or a plain line is over; now() first.
    void ended(RunState state, std::string_view report, const ui::Report* measured);
    // lol leaves because its user did, or could not begin: its last word, after which nothing is
    // told.
    void bye();
    // The user did not leave, lol was taken away and may be started again: no `bye`, and state.json
    // stays what now() said last, whatever the end of the session makes of its run. One of the two,
    // before the session whose keys scrub_with() has is gone.
    void cut();

    // One line of `in`.
    struct Line {
        std::string text;
    };

    struct Esc {};

    struct Answer {
        std::vector<std::size_t> picks;
    };

    // It is none of them; `why` tells the user. `line` waits there for take(), which quotes it.
    struct Refused {
        std::string why;
        std::string line{};
    };

    using Input = std::variant<Line, Esc, Answer, Refused>;

    // The oldest nobody took yet, in the order written.
    [[nodiscard]] std::optional<Input> take();
    [[nodiscard]] bool waiting() const;

    // How a host hears that something waits. A prompt sleeps on this one: readable while it does.
    [[nodiscard]] int waiting_fd() const { return files_.waits.read.get(); }

    // A host without one is called, on the link's own thread, when something came and again now and
    // then until all of it is taken. Once on_waiting({}) is back, no call runs and none comes.
    void on_waiting(std::function<void()> heard);

    // One model call's bill, from the ledger.
    void on_spent(const provider::UsageRecord& record);

    void on_text(std::string_view agent, std::string_view delta) override;
    void on_lines_below(std::string_view text) override;
    void on_tool(std::string_view agent, const provider::ToolCall& call) override;
    void on_tool_result(std::string_view agent, const provider::ToolResult& result) override;
    void on_agent(std::string_view name,
                  std::string_view role,
                  agent::AgentPhase state,
                  std::string_view model,
                  const std::vector<std::string>& files) override;
    void
    on_usage(std::string_view agent, std::string_view model, const provider::Usage& usage) override;
    void on_judge(const agent::Verdict& verdict) override;
    void on_compact(std::string_view agent, std::int64_t before, std::int64_t after) override;
    void on_park(const provider::Park& park) override;
    void on_wait(std::string_view provider,
                 std::chrono::system_clock::time_point since,
                 std::string_view why) override;
    void on_wait_over(std::string_view provider, bool answered) override;
    void on_queue(std::string_view agent,
                  std::string_view command,
                  const tools::HeavyWait& wait,
                  bool waits) override;
    void on_restart(std::string_view agent) override;
    void on_notice(std::string_view text) override;

private:
    using Clock = std::chrono::steady_clock;

    struct Pipe {
        os::Fd read;
        os::Fd write;
    };

    // The files, opened.
    struct Files {
        std::filesystem::path dir;
        os::Fd events;
        bool torn = false; // events.jsonl ends in the middle of a line
        os::Fd in;
        os::Fd in_kept; // the other end of it: a writer that leaves is no end of input
        Pipe waits;     // holds a byte while the inbox holds something
        Pipe nudge;     // ends the thread's sleep
    };

    // Text of an agent that is not written yet.
    struct Gathered {
        std::string text;
        Clock::time_point since;
    };

    Link(Files files, const std::filesystem::path& cwd, Pace pace);
    [[nodiscard]] static std::expected<Files, Error> open_files(const std::filesystem::path& dir);

    // The link's own thread: it reads `in`, and writes what became due.
    void work(const std::stop_token& stop);
    void read_in();
    void take_bytes(std::string_view bytes);
    void push(Input input);
    void tell_host();

    // When something has to be written next; max() when nothing has.
    [[nodiscard]] Clock::time_point due_locked() const;
    [[nodiscard]] Clock::time_point state_due_locked() const; // of it, state.json
    void write_due_locked(Clock::time_point now);
    // Wakes the thread when it sleeps past what is due.
    void nudge_locked();
    void flush_locked(std::string_view agent);
    void flush_all_locked();
    [[nodiscard]] bool append_locked(std::string_view line);
    void write_state_locked();
    void failed_locked(std::string_view what, int error);

    // Runs `tell` with all that was gathered written before, unless lol said bye.
    template <class Tell>
    void after_all(Tell tell);
    // The same with only what `agent` said.
    template <class Tell>
    void after_text_of(std::string_view agent, Tell tell);

    Files files_;
    Pace pace_;

    mutable std::mutex mutex_; // down to closed_; a leaf: nothing is called with it held
    Scrub scrub_;
    LinkEvents events_;
    JsonObserver json_;
    std::map<std::string, Gathered, std::less<>> gathered_; // by agent
    std::string session_;
    LinkNow now_;
    std::chrono::seconds elapsed_{};
    std::chrono::system_clock::time_point changed_at_;
    bool told_ = false;                            // now_ is what the desk said of this session
    bool dirty_ = false;                           // state.json does not say now_
    std::optional<Clock::time_point> wrote_state_; // tried to
    JsonEvents::Status status_;                    // as last told
    Clock::time_point told_status_;
    Clock::time_point sleeps_until_ = Clock::time_point::max();
    bool failed_ = false; // a write did, and the log has it
    bool closed_ = false;

    mutable std::mutex in_mutex_; // inbox_
    std::deque<Input> inbox_;

    std::mutex host_mutex_; // heard_, and held while it runs; taken before every other one here
    std::function<void()> heard_;
    // The thread's own.
    std::string part_; // of a line whose end has not come
    bool too_long_ = false;

    std::jthread thread_; // last: it ends before the rest goes
};

} // namespace lol::app
