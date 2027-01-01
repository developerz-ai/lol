#pragma once

// A running command (Job) and the table of background tasks. A Job owns its Child, reads its
// output into a bounded capture, kills it after silence_ms without new output or work (process.hpp,
// worked), and settles once: exit + output drained. The TaskTable owns background jobs and kills
// every one of them when it is destroyed (session exit), so no dev server outlives lol.

#include "lol/tools/heavy.hpp"
#include "lol/tools/output.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/state.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools {

struct JobSpec {
    SpawnSpec spawn{};
    std::string command{};       // as the model wrote it: argv holds lol's own line around it
    std::filesystem::path log{}; // the full-output file (written on overflow, or always)
    bool log_always = false;     // background: the model can read it while it runs
    // An explicit silence_ms: an `until` match keeps it (else a ready, quiet server is fine).
    bool silence_after_match = false;
    std::chrono::milliseconds silence{120'000}; // zero: never killed for silence (a quiet server)
    // What the silence and the run's length are measured with (a test's own moves when told).
    std::function<std::chrono::steady_clock::time_point()> clock = std::chrono::steady_clock::now;
    // `until`: the first cleaned output line it accepts wakes whoever waits (bash `until`). A line
    // without its break counts as far as it goes, once nothing has come for half a second.
    std::function<bool(std::string_view line)> until{};
    std::chrono::milliseconds grace{2'000};
    std::chrono::milliseconds pipe_drain{2'000};
    std::unique_ptr<HeavyLease> heavy{};         // held until the job settles, or share_slot() says
    std::chrono::milliseconds slot_idle{60'000}; // share_slot(): so long without work
    // Behind a queue that is no lease (an external `heavy` in front of it): how long ago the
    // command itself has begun. Until it has, no silence counts and no time of its own passes.
    // Empty: it begins at once.
    std::function<std::optional<std::chrono::milliseconds>()> begun{};
    // That it waits there, two seconds after it was put in; then `waits` false, once that is over,
    // and whether it gave up: it ended and had not begun.
    std::function<void(bool waits, bool gave_up)> on_queue{};
    std::function<const config::Scrubber*()> scrubber{}; // Services::scrubber, for its output
};

struct JobResult {
    int exit_code = 0;
    int term_signal = 0;
    bool killed_by_lol = false;
    std::string kill_reason{}; // "silence 120s", "cancelled", "session exit"; empty when none
    std::chrono::milliseconds elapsed{0};
    std::optional<std::filesystem::path> cwd{};
    std::string output_note{}; // e.g. a pipe still held by a process outside the group
};

class Job : public std::enable_shared_from_this<Job> {
public:
    using Strand = boost::asio::strand<boost::asio::any_io_executor>;

    [[nodiscard]] static std::expected<std::shared_ptr<Job>, std::string>
    start(const boost::asio::any_io_executor& executor, JobSpec spec);

    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;
    Job(Job&&) = delete;
    Job& operator=(Job&&) = delete;
    ~Job();

    struct Waited {
        bool settled = false;
        // The line `until` accepted, once it has; a mark where a key goes on in it from the lines
        // around it.
        std::optional<std::string> matched{};
        bool called_off = false; // `call_off` said so
    };

    // Resumes on the caller's executor once the job settled, `until` matched, `limit` passed, or
    // `call_off` says so. It is asked on the job's strand, right before each sleep: with a
    // look_again() after its answer changed, no change is missed.
    [[nodiscard]] boost::asio::awaitable<Waited> wait_for(std::chrono::milliseconds limit,
                                                          std::function<bool()> call_off = {});
    // Whoever waits asks its `call_off` again. From any thread.
    void look_again();
    // Asks the job to die (ladder on its strand); settles normally afterwards.
    void kill(std::string reason);
    // Blocking ladder, for owners that are going away (TaskTable destructor). Callable from any
    // thread: it runs on the job's strand (or right here when the executor no longer runs), so it
    // never races the supervisor reaping the child.
    void kill_sync(std::string reason) noexcept;

    // Starts the full log (on the job's strand) when the job was not logging yet: a job adopted
    // as a background task promises its log path.
    void keep_log();
    // From here on the job may stay quiet as long as it likes: it turned out to be a server.
    void allow_silence();
    // From here on it holds its slot of the heavy queue no longer than it builds. A server behind a
    // build (`make dev`, `mvn spring-boot:run`, `tsc --watch`) held it until somebody stopped it,
    // and every other build of the machine waited. Two things have to be so, as each alone is so of
    // a build, too. It serves: `until` has matched, one of its processes listens on a port, or it
    // says that it watches. And for slot_idle its processes did no work (process.hpp, worked): a
    // compiler that says nothing has its CPU, a build's server that listens has a build beside it.
    void share_slot();

    // How long the command has stood in the queue of JobSpec::begun, so far; and whether it has
    // left it. From any thread.
    [[nodiscard]] std::chrono::milliseconds queued() const noexcept { return queued_.load(); }

    [[nodiscard]] bool begun() const noexcept { return begun_; }

    // Callbacks run on the job's strand once it settles (registered before or after).
    void on_settled(std::function<void(const Job&)> fn);
    // Runs on the job's strand with the line `until` accepted (at once when it already did); never
    // when the job settles without a match.
    void on_matched(std::function<void(std::string_view line)> fn);

    // Valid once settled; the capture is safe to read once settled.
    [[nodiscard]] bool settled() const noexcept { return settled_; }

    [[nodiscard]] const JobResult& result() const noexcept { return result_; }

    [[nodiscard]] const OutputCapture& output() const noexcept { return output_; }

    [[nodiscard]] pid_t pgid() const noexcept { return pgid_; }

    [[nodiscard]] const std::filesystem::path& log_path() const noexcept {
        return output_.spill_path();
    }

    [[nodiscard]] const Strand& strand() const noexcept { return strand_; }

private:
    Job(Strand strand, std::unique_ptr<Child> child, JobSpec spec);
    boost::asio::awaitable<void> read_loop();
    boost::asio::awaitable<void> watch_silence();
    boost::asio::awaitable<void> await_begin();
    boost::asio::awaitable<void> watch_slot();
    [[nodiscard]] bool serves() const;
    boost::asio::awaitable<void> supervise();
    boost::asio::awaitable<void> do_kill(std::string reason);
    void stop_now(const std::string& reason) noexcept; // the ladder itself; strand or idle only
    void settle();
    void wake_waiters();               // on the strand
    void offer(std::string_view line); // to `until`
    void offer_once_quiet();

    Strand strand_;
    std::unique_ptr<Child> child_;
    pid_t pgid_;
    JobSpec spec_;
    OutputCapture output_;
    std::chrono::steady_clock::time_point started_;
    std::chrono::steady_clock::time_point last_output_;
    bool reading_ = true;
    bool killing_ = false;
    std::atomic<bool> settled_ = false; // read by owners on other strands
    std::atomic<bool> begun_;
    std::atomic<std::chrono::milliseconds> queued_{std::chrono::milliseconds(0)};
    JobResult result_;
    boost::asio::steady_timer drain_signal_; // cancelled when the reader hits EOF
    boost::asio::steady_timer watch_timer_;  // the silence watchdog; cancelled on settle
    boost::asio::steady_timer line_timer_;   // offer_once_quiet(); cancelled on settle
    boost::asio::steady_timer queue_timer_;  // await_begin() or watch_slot(); cancelled on settle
    std::vector<boost::asio::steady_timer*> waiters_; // wait_for() timers, cancelled to wake it
    std::vector<std::function<void(const Job&)>> on_settled_;
    std::optional<std::string> matched_;
    std::vector<std::function<void(std::string_view)>> on_matched_;
};

struct TaskInfo {
    std::string id{};
    std::string description{};
    pid_t pgid = 0;
    bool running = true;
    std::filesystem::path log{};
    int exit_code = 0; // once it has ended
};

class TaskTable {
public:
    explicit TaskTable(std::size_t max_running = 16) noexcept : max_running_(max_running) {}

    TaskTable(const TaskTable&) = delete;
    TaskTable& operator=(const TaskTable&) = delete;
    TaskTable(TaskTable&&) = delete;
    TaskTable& operator=(TaskTable&&) = delete;
    // Kills every task still running (session exit).
    ~TaskTable();

    // Reserves the next id (bg_1, bg_2, …): ids never carry command text (it may hold a secret).
    [[nodiscard]] std::string next_id();

    // A place under the running cap, free again when it is dropped.
    class Place {
    public:
        Place(Place&& other) noexcept : table_(std::exchange(other.table_, nullptr)) {}

        Place& operator=(Place&&) = delete;
        Place(const Place&) = delete;
        Place& operator=(const Place&) = delete;
        ~Place();

    private:
        friend class TaskTable;

        explicit Place(TaskTable& table) noexcept : table_(&table) {}

        TaskTable* table_;
    };

    // For a command that is to start in the background: taken before it starts, as one that is
    // refused must not have run. The error is for the model.
    [[nodiscard]] std::expected<Place, std::string> reserve();
    // Takes ownership; on settle a reminder with the exit code and output tail goes to `notify`.
    // Without a place: a foreground command that moves to the background is always taken, as
    // refusing it would kill work in progress.
    [[nodiscard]] std::expected<void, std::string> adopt(std::string id,
                                                         std::shared_ptr<Job> job,
                                                         std::string description,
                                                         std::shared_ptr<Reminders> notify,
                                                         std::optional<Place> place = std::nullopt);

    // Told of every task that ends, on its strand and before `notify` is. Before the first adopt().
    void on_end(std::function<void(const std::string& id, const Job& job)> told) {
        told_ = std::move(told);
    }

    [[nodiscard]] std::vector<TaskInfo> list() const; // the oldest first
    // What a task that has ended printed; empty for one that runs or is not known.
    [[nodiscard]] std::string output_of(const std::string& id) const;
    [[nodiscard]] std::size_t running() const;
    // Every task still running, side by side; returns once all of them are gone.
    void kill_all() noexcept;

private:
    // Those that count for the cap: one that waits in the queue of an external `heavy` takes no
    // place from a server. Under mutex_.
    [[nodiscard]] std::size_t live() const;

    struct Entry {
        std::shared_ptr<Job> job;
        std::string description;
    };

    // bg_9 before bg_10: the order they were started in.
    struct Oldest {
        bool operator()(const std::string& a, const std::string& b) const {
            return a.size() != b.size() ? a.size() < b.size() : a < b;
        }
    };

    mutable std::mutex mutex_;
    std::map<std::string, Entry, Oldest> tasks_;
    std::size_t max_running_;
    std::size_t reserved_ = 0; // places nobody has adopted a task in yet
    std::size_t seq_ = 0;
    std::function<void(const std::string& id, const Job& job)> told_;
};

// "exit=<n> (<ms> ms)\n<output>" plus why lol killed it, or why the OS did.
[[nodiscard]] std::string render_job(const Job& job);

} // namespace lol::tools
