#include "lol/tools/tasks.hpp"

#include "lol/config/scrub.hpp"
#include "lol/tools/listening.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/regex.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <array>
#include <csignal>
#include <format>
#include <future>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace lol::tools {

namespace asio = boost::asio;
using std::chrono::duration_cast;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

namespace {

constexpr std::size_t kReadChunk = 64UZ * 1024;
constexpr std::size_t kKeepSettled = 64;
constexpr std::size_t kReminderLines = 20;
constexpr std::size_t kReminderBytes = 3000;
constexpr std::size_t kReminderFailures = 10; // error lines ahead of those, of a task that failed
constexpr milliseconds kLineQuiet{500};       // then a line without its break is offered to `until`
constexpr milliseconds kClaimWait{100};       // kill_sync: for the strand to pick the ladder up
constexpr milliseconds kInQueue{2'000};       // behind another queue: then the user is told
// Printed between two looks with nothing new in it, it is a loop gone wild, not a sign of work.
constexpr std::uint64_t kFlood = 1U << 20U;

// A timer in a waiter list for as long as it lives, however the frame that owns it ends.
class Registered {
public:
    Registered(std::vector<asio::steady_timer*>& list, asio::steady_timer* timer)
        : list_(list), timer_(timer) {
        list_.push_back(timer_);
    }

    ~Registered() { std::erase(list_, timer_); }

    Registered(const Registered&) = delete;
    Registered& operator=(const Registered&) = delete;
    Registered(Registered&&) = delete;
    Registered& operator=(Registered&&) = delete;

private:
    std::vector<asio::steady_timer*>& list_;
    asio::steady_timer* timer_;
};

milliseconds watch_period(milliseconds silence) {
    return std::clamp(silence / 4, milliseconds(10), milliseconds(1000));
}

// Each look reads /proc once: four in the minute that a server is given.
milliseconds slot_period(milliseconds idle) {
    return std::clamp(idle / 4, milliseconds(10), milliseconds(15'000));
}

// CI=1 alone ends no `jest --watch`: it keeps a script such as react-scripts from adding the flag.
constexpr std::string_view kWatchMode =
    ". It looks like a watch mode, which ends only when it is stopped: run it once, without its "
    "--watch flag, or as `CI=1 <command>` where a script adds the flag itself (react-scripts)";

// A command, or what it printed: a watch flag, react-scripts' test runner, or a program's own word
// that it waits for an edit.
bool watches(std::string_view text) {
    static const boost::regex kSigns(R"(--watch(?:All)?(?:=true)?(?![\w=-])|\breact-scripts test\b)"
                                     R"(|\b(?:watching|waiting) for (?:file )?changes\b)",
                                     boost::regex::perl | boost::regex::icase);
    return boost::regex_search(text.begin(), text.end(), kSigns);
}

} // namespace

Job::Job(Strand strand, std::unique_ptr<Child> child, JobSpec spec)
    : strand_(std::move(strand))
    , child_(std::move(child))
    , pgid_(child_->pid())
    , spec_(std::move(spec))
    , output_(spec_.log, OutputCapture::Limits{.always_spill = spec_.log_always, .fresh_log = true})
    , started_(spec_.clock())
    , last_output_(started_)
    , begun_(!spec_.begun)
    , drain_signal_(strand_)
    , watch_timer_(strand_)
    , line_timer_(strand_)
    , queue_timer_(strand_) {
    child_->set_grace(spec_.grace);
    output_.scrub_with(spec_.scrubber);
    if (spec_.until) {
        // on the strand: the capture is fed by read_loop
        output_.on_line([this](std::string_view line) { offer(line); });
    }
}

void Job::offer(std::string_view line) {
    if (matched_ || !spec_.until(line)) {
        return;
    }
    const auto& matched = matched_.emplace(output_.in_key() ? config::kRedacted : line);
    if (!spec_.silence_after_match) {
        spec_.silence = milliseconds(0); // ready: a quiet server from here on is fine
    }
    wake_waiters();
    for (auto& fn : std::exchange(on_matched_, {})) {
        fn(matched);
    }
}

// `Listening on 3000` with no line break, or with a `\r`, is all there will be: the program waits
// for what comes next. Not at once, as half a line may match what the whole one would not.
void Job::offer_once_quiet() {
    if (matched_ || output_.unfinished().empty()) {
        return;
    }
    line_timer_.expires_after(kLineQuiet); // and the wait before this one is over
    line_timer_.async_wait([self = shared_from_this(),
                            seen = output_.raw_bytes()](const boost::system::error_code& ec) {
        if (!ec && !self->settled_ && !self->killing_ && self->output_.raw_bytes() == seen) {
            self->offer(self->output_.unfinished());
        }
    });
}

Job::~Job() = default; // child_'s destructor runs the ladder if the job never settled

std::expected<std::shared_ptr<Job>, std::string> Job::start(const asio::any_io_executor& executor,
                                                            JobSpec spec) {
    auto child = Child::spawn(executor, spec.spawn);
    if (!child) {
        return std::unexpected(child.error());
    }
    std::shared_ptr<Job> job(
        new Job(asio::make_strand(executor), std::move(*child), std::move(spec)));
    // the frame owns a reference before it is scheduled: dropping the returned pointer at once
    // must not leave supervise() to resume on a destroyed Job
    asio::co_spawn(
        job->strand_,
        [](std::shared_ptr<Job> self) -> asio::awaitable<void> { co_await self->supervise(); }(job),
        asio::detached);
    return job;
}

asio::awaitable<void> Job::read_loop() {
    auto self = shared_from_this();
    std::array<char, kReadChunk> buf{};
    for (;;) {
        auto awaited = co_await child_->out().async_read_some(asio::buffer(buf),
                                                              asio::as_tuple(asio::use_awaitable));
        auto& [ec, n] = awaited;
        if (n > 0 && output_.feed(std::string_view(buf.data(), n))) {
            last_output_ = spec_.clock();
        }
        if (n > 0 && spec_.until) {
            offer_once_quiet();
        }
        if (ec) {
            break; // EOF, or the pipe closed by supervise after the drain window
        }
    }
    reading_ = false;
    drain_signal_.cancel();
}

asio::awaitable<void> Job::watch_silence() {
    auto self = shared_from_this();
    if (spec_.silence.count() <= 0) {
        co_return;
    }

    // A look at what the command has used so far, half a window into its silence, then every half
    // window: one that prints costs no look at all.
    struct Look {
        steady_clock::time_point at;
        Used used;
        std::uint64_t printed = 0;
    };

    std::optional<Look> before;
    const auto period = watch_period(spec_.silence);
    while (!settled_ && !killing_) {
        watch_timer_.expires_after(period);
        co_await watch_timer_.async_wait(asio::as_tuple(asio::use_awaitable));
        if (settled_ || killing_) {
            break;
        }
        if (spec_.silence.count() <= 0) {
            break; // `until` matched: no silence kill from here on
        }
        if (!begun_) {
            continue;
        }
        const auto now = spec_.clock();
        const auto quiet = now - last_output_;
        if (quiet < spec_.silence / 2) {
            continue;
        }
        if (child_->reaped()) {
            break; // its number may be another's now; supervise() ends what it left
        }
        if (!before || before->at <= last_output_) {
            before = Look{.at = now, .used = used_by(pgid_), .printed = output_.raw_bytes()};
            continue;
        }
        const auto apart = duration_cast<milliseconds>(now - before->at);
        if (quiet < spec_.silence || apart < spec_.silence / 2) {
            continue;
        }
        const Look look{.at = now, .used = used_by(pgid_), .printed = output_.raw_bytes()};
        const bool flood = look.printed - before->printed >= kFlood;
        const bool works = !flood && worked(before->used, look.used, apart);
        // Another machine, or a server on this one, works for it.
        const auto server = flood ? std::string() : look.used.client;
        if ((works || !server.empty()) && quiet < spec_.silence * kWorkingSilences) {
            before = look;
            continue;
        }
        const auto seconds = [](auto time) { return std::chrono::duration<double>(time).count(); };
        auto reason =
            works ? std::format("silence {} s without new output, at work all along: a loop that "
                                "never ends, or a larger silence_ms is needed",
                                seconds(spec_.silence * kWorkingSilences))
            : !server.empty()
                ? std::format("silence {} s without new output: {} waited for an answer all along",
                              seconds(spec_.silence * kWorkingSilences),
                              server)
                : std::format("silence {} s without new output, and idle: stuck, or waiting "
                              "longer than silence_ms allows",
                              seconds(spec_.silence));
        if (watches(spec_.command) || watches(output_.render())) {
            reason += kWatchMode;
        }
        co_await do_kill(std::move(reason));
    }
}

// The command stands in the queue of a program in front of it, which says nothing and does nothing
// there: two minutes of that were taken for a command that is stuck, and killed.
asio::awaitable<void> Job::await_begin() {
    auto self = shared_from_this();
    const auto put_in = steady_clock::now();
    bool told = false;
    while (!settled_ && !killing_ && !begun_) {
        const auto now = spec_.clock();
        const auto ran = spec_.begun();
        queued_ = duration_cast<milliseconds>(now - started_) - ran.value_or(milliseconds(0));
        if (ran) {
            started_ = now - *ran;
            last_output_ = now;
            begun_ = true;
            break;
        }
        if (!told && spec_.on_queue && queued_.load() >= kInQueue) {
            told = true;
            spec_.on_queue(true, false);
        }
        queue_timer_.expires_after(next_look(steady_clock::now() - put_in));
        co_await queue_timer_.async_wait(asio::as_tuple(asio::use_awaitable));
    }
    if (told) {
        spec_.on_queue(false, !begun_);
    }
    spec_.begun = {}; // and the file it looks at goes
}

bool Job::serves() const {
    return matched_ || watches(spec_.command) || watches(output_.render()) ||
           !listening_on(pgid_).empty();
}

asio::awaitable<void> Job::watch_slot() {
    auto self = shared_from_this();
    std::optional<Used> before;
    steady_clock::time_point looked;
    steady_clock::time_point idle_since;
    while (spec_.heavy && !settled_ && !killing_) {
        queue_timer_.expires_after(slot_period(spec_.slot_idle));
        co_await queue_timer_.async_wait(asio::as_tuple(asio::use_awaitable));
        if (settled_ || killing_ || child_->reaped()) {
            break; // settle() gives it back
        }
        auto used = used_by(pgid_);
        const auto now = spec_.clock();
        // What a daemon outside does for a client (`docker`) shows nowhere. Behind a ready line the
        // client of a server waits for no build.
        const bool works = !before || !used.seen || (!used.client.empty() && !matched_) ||
                           worked(*before, used, duration_cast<milliseconds>(now - looked));
        before = std::move(used);
        looked = now;
        if (works) {
            idle_since = now;
        } else if (now - idle_since >= spec_.slot_idle && serves()) {
            spec_.heavy.reset();
        }
    }
}

asio::awaitable<void> Job::supervise() {
    auto self = shared_from_this();
    asio::co_spawn(strand_, read_loop(), asio::detached);
    asio::co_spawn(strand_, watch_silence(), asio::detached);
    if (!begun_) {
        asio::co_spawn(strand_, await_begin(), asio::detached);
    }
    (void)co_await child_->wait();
    // What ends together with it, a helper of git's or the last of a pipe, gets a moment to.
    asio::steady_timer moment(strand_);
    for (int i = 0; i < 20 && !child_->gone(); ++i) {
        moment.expires_after(milliseconds(5));
        co_await moment.async_wait(asio::as_tuple(asio::use_awaitable));
    }
    // The leader is gone; anything still in its session is a leftover (`cmd &`, `timeout 60 cmd
    // &`). It dies with it: a run leaves nothing behind. Servers belong in background:true.
    if (!child_->gone()) {
        const auto outcome = co_await child_->kill_tree(spec_.grace);
        if (outcome == KillOutcome::survived) {
            result_.output_note = "[processes of this command's group survived SIGKILL]";
        } else if (result_.kill_reason.empty()) {
            result_.output_note =
                "[lol stopped processes this command left running in its group; use "
                "background:true for servers]";
        }
    }
    if (reading_) {
        drain_signal_.expires_after(spec_.pipe_drain);
        co_await drain_signal_.async_wait(asio::as_tuple(asio::use_awaitable));
    }
    if (reading_) {
        boost::system::error_code ignored; // closing to stop the reader; the note says why
        child_->out().close(ignored);
        result_.output_note +=
            "[output cut: a process outside the command's group still holds stdout]";
        while (reading_) {
            asio::steady_timer t(strand_, milliseconds(1));
            co_await t.async_wait(asio::as_tuple(asio::use_awaitable));
        }
    }
    settle();
}

asio::awaitable<void> Job::do_kill(std::string reason) {
    if (killing_ || settled_) {
        co_return;
    }
    killing_ = true;
    result_.kill_reason = std::move(reason);
    (void)co_await child_->kill_tree(spec_.grace);
}

void Job::kill(std::string reason) {
    asio::co_spawn(
        strand_,
        // parameters, not captures: the coroutine frame owns them (the lambda dies first)
        [](std::shared_ptr<Job> self, std::string why) -> asio::awaitable<void> {
            co_await self->do_kill(std::move(why));
        }(shared_from_this(), std::move(reason)),
        asio::detached);
}

void Job::stop_now(const std::string& reason) noexcept {
    if (settled_) {
        return; // a reaped leader is not enough: its group may still be in the TERM grace
    }
    if (result_.kill_reason.empty()) {
        result_.kill_reason = reason;
    }
    killing_ = true;
    (void)child_->kill_tree_sync(spec_.grace); // returns at once when the group is already gone
}

void Job::kill_sync(std::string reason) noexcept {
    try {
        if (strand_.running_in_this_thread()) {
            stop_now(reason);
            return;
        }
        // The ladder runs on the strand, so it never races the supervisor over the job and the
        // child. If the strand has not picked it up within kClaimWait (the executor is busy, or
        // no longer runs), the group is taken down from here by signals alone: that touches no
        // job or child state, so it cannot race the strand when it resumes. The posted handler
        // still records the reason and reaps when it runs; ~Child reaps otherwise.
        auto started = std::make_shared<std::promise<void>>();
        auto done = std::make_shared<std::promise<void>>();
        auto on_strand = started->get_future();
        auto finished = done->get_future();
        asio::post(strand_, [self = shared_from_this(), started, done, reason] {
            started->set_value();
            self->stop_now(reason);
            done->set_value();
        });
        if (on_strand.wait_for(kClaimWait) == std::future_status::ready) {
            finished.wait();
            return;
        }
        (void)child_->signal_tree_sync(spec_.grace);
    } catch (const std::exception&) {
        // posting failed (allocation): take the group down without touching strand-owned state
        (void)child_->signal_tree_sync(spec_.grace);
    }
}

void Job::settle() {
    result_.exit_code = child_->exit_code().value_or(128);
    result_.term_signal = child_->term_signal();
    result_.killed_by_lol = child_->killed_by_us() && !result_.kill_reason.empty();
    const auto now = spec_.clock();
    if (!begun_) { // the queue never ran it, or nobody has looked since it did
        const auto ran = spec_.begun ? spec_.begun().value_or(milliseconds(0)) : milliseconds(0);
        queued_ = duration_cast<milliseconds>(now - started_) - ran;
        started_ = now - ran;
    }
    result_.elapsed = duration_cast<milliseconds>(now - started_);
    result_.cwd = child_->reported_cwd();
    output_.finish();
    boost::system::error_code ignored; // read to its end: a settled job holds no descriptor
    child_->out().close(ignored);
    spec_.heavy.reset(); // the slot is free the moment the command is done
    settled_ = true;
    watch_timer_.cancel();
    line_timer_.cancel();
    queue_timer_.cancel();
    wake_waiters();
    on_matched_.clear(); // settled without a match: never called
    for (auto& fn : std::exchange(on_settled_, {})) {
        fn(*this);
    }
}

void Job::on_settled(std::function<void(const Job&)> fn) {
    asio::dispatch(strand_, [self = shared_from_this(), fn = std::move(fn)]() mutable {
        if (self->settled_) {
            fn(*self);
        } else {
            self->on_settled_.push_back(std::move(fn));
        }
    });
}

void Job::on_matched(std::function<void(std::string_view)> fn) {
    asio::dispatch(strand_, [self = shared_from_this(), fn = std::move(fn)]() mutable {
        if (self->matched_) {
            fn(*self->matched_);
        } else if (!self->settled_) {
            self->on_matched_.push_back(std::move(fn));
        }
    });
}

void Job::wake_waiters() {
    for (auto* w : waiters_) {
        w->cancel();
    }
}

void Job::look_again() {
    asio::post(strand_, [self = shared_from_this()] { self->wake_waiters(); });
}

asio::awaitable<Job::Waited> Job::wait_for(milliseconds limit, std::function<bool()> call_off) {
    co_return co_await asio::co_spawn(
        strand_,
        [](std::shared_ptr<Job> self,
           milliseconds window,
           std::function<bool()> off) -> asio::awaitable<Waited> {
            const auto deadline = steady_clock::now() + window;
            bool called_off = false;
            while (!self->settled_ && !self->matched_) {
                called_off = off && off();
                const auto now = steady_clock::now();
                if (called_off || now >= deadline) {
                    break;
                }
                asio::steady_timer t(self->strand_, deadline - now);
                // settle(), a match and look_again() cancel it; registered only while it lives,
                // however this frame ends (a destroyed frame never resumes past the wait)
                const Registered registered(self->waiters_, &t);
                (void)co_await t.async_wait(asio::as_tuple(asio::use_awaitable));
                const auto cs = co_await asio::this_coro::cancellation_state;
                if (cs.cancelled() != asio::cancellation_type::none) {
                    throw boost::system::system_error(asio::error::operation_aborted);
                }
            }
            co_return Waited{
                .settled = self->settled_, .matched = self->matched_, .called_off = called_off};
        }(shared_from_this(), limit, std::move(call_off)),
        asio::use_awaitable);
}

std::string render_job(const Job& job) {
    const auto& r = job.result();
    std::string out = std::format("exit={} ({} ms)", r.exit_code, r.elapsed.count());
    const auto text = job.output().render(r.exit_code != 0);
    if (!text.empty()) {
        out += '\n';
        out += text;
    }
    if (!r.output_note.empty()) {
        out += '\n';
        out += r.output_note;
    }
    if (r.killed_by_lol) {
        out += std::format("\n[killed by lol: {}]", r.kill_reason);
    } else if (r.term_signal == SIGKILL) {
        out += "\n(killed by SIGKILL; not by lol: likely the OOM killer)";
    } else if (r.term_signal != 0) {
        out += std::format("\n(killed by signal {})", r.term_signal);
    }
    return out;
}

TaskTable::~TaskTable() {
    kill_all();
}

std::string TaskTable::next_id() {
    const std::scoped_lock lock(mutex_);
    return std::format("bg_{}", ++seq_);
}

void Job::keep_log() {
    asio::post(strand_, [self = shared_from_this()] { self->output_.start_spill(); });
}

void Job::allow_silence() {
    asio::post(strand_, [self = shared_from_this()] {
        self->spec_.silence = {};
        self->watch_timer_.cancel();
    });
}

void Job::share_slot() {
    asio::post(strand_, [self = shared_from_this()] {
        if (self->spec_.heavy && !self->settled_) {
            asio::co_spawn(self->strand_, self->watch_slot(), asio::detached);
        }
    });
}

TaskTable::Place::~Place() {
    if (table_ != nullptr) {
        const std::scoped_lock lock(table_->mutex_);
        --table_->reserved_;
    }
}

std::size_t TaskTable::live() const {
    return static_cast<std::size_t>(std::ranges::count_if(tasks_, [](const auto& kv) {
        return !kv.second.job->settled() && kv.second.job->begun();
    }));
}

std::expected<TaskTable::Place, std::string> TaskTable::reserve() {
    const std::scoped_lock lock(mutex_);
    const auto taken = live() + reserved_;
    if (taken >= max_running_) {
        return std::unexpected(std::format("not started: {} background tasks are running (the "
                                           "cap). Nothing of this call ran. Stop one first: kill "
                                           "-TERM -<pgid>",
                                           taken));
    }
    ++reserved_;
    return Place{*this};
}

std::expected<void, std::string> TaskTable::adopt(std::string id,
                                                  std::shared_ptr<Job> job,
                                                  std::string description,
                                                  std::shared_ptr<Reminders> notify,
                                                  std::optional<Place> place) {
    {
        const std::scoped_lock lock(mutex_);
        while (tasks_.size() >= kKeepSettled) {
            const auto it = std::ranges::find_if(
                tasks_, [](const auto& kv) { return kv.second.job->settled(); });
            if (it == tasks_.end()) {
                break;
            }
            tasks_.erase(it);
        }
        if (tasks_.contains(id)) {
            return std::unexpected(std::format("task id {} is already in use", id));
        }
        tasks_.emplace(id, Entry{.job = job, .description = description});
        if (place && std::exchange(place->table_, nullptr) != nullptr) {
            --reserved_; // the task counts from here on
        }
    }
    job->keep_log(); // before the reminder below names the log
    job->share_slot();
    auto held = Reminders::expect(notify, false); // let go with the callback, after its push
    job->on_settled([id, description, notify, held = std::move(held), told = told_](const Job& j) {
        if (told) {
            told(id, j);
        }
        const auto& r = j.result();
        std::string text = std::format("task {}{} exited={} ({} ms)",
                                       id,
                                       description.empty() ? "" : " (" + description + ")",
                                       r.exit_code,
                                       r.elapsed.count());
        if (r.killed_by_lol) {
            text += std::format(" [killed by lol: {}]", r.kill_reason);
        }
        const auto tail = j.output().tail_text(kReminderLines, kReminderBytes);
        if (r.exit_code != 0) { // why, when its last lines do not say it
            const auto shown = std::ranges::count(tail, '\n') + (tail.empty() ? 0 : 1);
            if (const auto why =
                    j.output().failures_before(static_cast<std::size_t>(shown), kReminderFailures);
                !why.empty()) {
                text +=
                    "\nearlier lines of the log that tell of a failure:\n" + why + "last lines:";
            }
        }
        if (!tail.empty()) {
            text += "\n" + tail;
        }
        text += "\n" + j.output().log_note();
        notify->push(std::move(text));
    });
    return {};
}

std::vector<TaskInfo> TaskTable::list() const {
    const std::scoped_lock lock(mutex_);
    std::vector<TaskInfo> out;
    for (const auto& [id, e] : tasks_) {
        const bool ended = e.job->settled();
        out.push_back(TaskInfo{.id = id,
                               .description = e.description,
                               .pgid = e.job->pgid(),
                               .running = !ended,
                               .log = e.job->log_path(),
                               .exit_code = ended ? e.job->result().exit_code : 0});
    }
    return out;
}

std::string TaskTable::output_of(const std::string& id) const {
    const std::scoped_lock lock(mutex_);
    const auto it = tasks_.find(id);
    if (it == tasks_.end() || !it->second.job->settled()) {
        return {};
    }
    const auto& job = *it->second.job;
    return job.output().render(job.result().exit_code != 0);
}

std::size_t TaskTable::running() const {
    const std::scoped_lock lock(mutex_);
    return static_cast<std::size_t>(
        std::ranges::count_if(tasks_, [](const auto& kv) { return !kv.second.job->settled(); }));
}

void TaskTable::kill_all() noexcept {
    decltype(tasks_) tasks;
    {
        const std::scoped_lock lock(mutex_);
        tasks.swap(tasks_);
    }
    // Side by side: each may take its whole grace to end, and the exit waits for the slowest, not
    // for the sum.
    std::vector<std::jthread> ladders;
    for (auto& [id, e] : tasks) {
        if (e.job->settled()) {
            continue;
        }
        try {
            ladders.emplace_back([job = e.job.get()] { job->kill_sync("session exit"); });
        } catch (const std::exception&) { // no thread or memory to spare: this one in turn
            e.job->kill_sync("session exit");
        }
    }
}

} // namespace lol::tools
