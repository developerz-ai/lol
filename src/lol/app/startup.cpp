#include "lol/app/startup.hpp"

#include "lol/app/command.hpp"
#include "lol/app/data_copies.hpp"
#include "lol/app/log.hpp"
#include "lol/app/thread.hpp"
#include "lol/app/worktree.hpp"
#include "lol/net/https_client.hpp"
#include "lol/os/process.hpp"
#include "lol/proc/spawn.hpp"
#include "lol/store/db.hpp"
#include "lol/store/maintenance.hpp"
#include "lol/store/sessions.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/process.hpp"

#include <sys/resource.h>
#include <unistd.h>

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <span>
#include <system_error>
#include <utility>

namespace lol::app {

namespace asio = boost::asio;
namespace fs = std::filesystem;

void harden_process() {
    std::signal(SIGPIPE, SIG_IGN);
    rlimit limit{};
    if (::getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur < limit.rlim_max) {
        proc::set_open_files(limit.rlim_cur); // the programs it starts keep the user's
        limit.rlim_cur = limit.rlim_max;
        // Best effort by design: the soft limit stays as it was when the kernel refuses.
        (void)::setrlimit(RLIMIT_NOFILE, &limit);
    }
}

std::optional<std::string> head_branch(const fs::path& root) {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): lol never calls setenv
    if (std::getenv("GIT_DIR") != nullptr) {
        return std::nullopt;
    }
    constexpr std::size_t kLongest = 8192; // both files hold one line: a path, a ref or an id
    const auto line_of = [](const fs::path& file) -> std::optional<std::string> {
        auto text = tools::read_file(file, kLongest);
        if (!text) {
            return std::nullopt;
        }
        text->resize(std::min(text->find('\n'), text->size()));
        return std::move(*text);
    };
    fs::path dir = root / ".git";
    std::error_code ec;
    if (fs::is_regular_file(dir, ec)) { // a linked worktree, a submodule
        constexpr std::string_view kDir = "gitdir: ";
        const auto line = line_of(dir);
        if (!line || !line->starts_with(kDir)) {
            return std::nullopt;
        }
        dir = root / line->substr(kDir.size()); // an absolute one replaces root
    }
    const auto head = line_of(dir / "HEAD");
    if (!head) {
        return std::nullopt;
    }
    constexpr std::string_view kBranch = "ref: refs/heads/";
    if (head->starts_with(kBranch)) {
        auto name = head->substr(kBranch.size());
        // What a repository whose refs are no files (reftable) keeps in HEAD.
        return name == ".invalid" ? std::nullopt : std::optional{std::move(name)};
    }
    constexpr std::string_view kHex = "0123456789abcdef";
    const bool commit = head->size() >= 40 && head->find_first_not_of(kHex) == std::string::npos;
    return commit ? std::optional{std::string{}} : std::nullopt;
}

BackgroundTasks::BackgroundTasks(Report report) : report_(std::move(report)) {
}

BackgroundTasks::~BackgroundTasks() {
    const std::scoped_lock lock(mutex_);
    for (auto& t : threads_) {
        t.thread.request_stop();
    }
    threads_.clear(); // jthread joins
}

void BackgroundTasks::start(std::string name, Task task) {
    const std::scoped_lock lock(mutex_);
    threads_.push_back(
        Running{.thread = start_thread([this, name = std::move(name), task = std::move(task)](
                                           const std::stop_token& stop) {
                    const auto error = task(stop);
                    if (!error.empty()) {
                        report_(name, error);
                    }
                }),
                .periodic = false});
}

void BackgroundTasks::start_periodic(std::string name,
                                     std::chrono::milliseconds every,
                                     Task task,
                                     std::chrono::milliseconds first) {
    const std::scoped_lock lock(mutex_);
    threads_.push_back(Running{
        .thread = start_thread([this, every, first, name = std::move(name), task = std::move(task)](
                                   const std::stop_token& stop) {
            std::mutex mutex;
            std::condition_variable_any wait;
            const auto stopped_in = [&](std::chrono::milliseconds pause) {
                std::unique_lock held(mutex);
                return wait.wait_for(held, stop, pause, [] { return false; }) ||
                       stop.stop_requested();
            };
            for (auto pause = first; !stopped_in(pause); pause = every) {
                const auto error = task(stop);
                if (!error.empty() && !stop.stop_requested()) {
                    report_(name, error);
                }
            }
        }),
        .periodic = true});
}

void BackgroundTasks::join() {
    std::vector<Running> done;
    {
        const std::scoped_lock lock(mutex_);
        done.swap(threads_);
    }
    // Periodic tasks never finish by themselves: stopped first, so their round in flight ends
    // while the others are waited for.
    for (auto& t : done) {
        if (t.periodic) {
            t.thread.request_stop();
        }
    }
    // join() before destruction: a jthread's destructor would request stop first, and a task
    // that honours its token would return before finishing the work join() waits for.
    for (auto& t : done) {
        if (t.thread.joinable()) {
            t.thread.join();
        }
    }
}

bool run_at_low_priority() {
    // Last in line, never starved: that would hold lol.db's write lock for seconds (the session's
    // own writes wait) and keep an exit waiting for this thread to see its stop.
    return os::lower_thread_priority(kLowestNice);
}

namespace {

// `job` goes last in line for the CPU and the disk.
void quietly(const std::function<void()>& job) {
    std::jthread apart;
    try {
        apart = std::jthread([&job] {
            (void)run_at_low_priority(); // a refusal only costs the user some CPU share
            job();
        });
    } catch (const std::system_error&) { // at the limit of processes: then here, at this priority
        job();
    }
}

} // namespace

BackgroundTasks::Task maintenance_task(store::Paths paths,
                                       store::Now now,
                                       std::function<const config::Scrubber*()> scrubber) {
    return [paths = std::move(paths), now = std::move(now), scrubber = std::move(scrubber)](
               const std::stop_token& stop) {
        auto db = store::Db::open(paths.db());
        if (!db && db.error().code == store::Code::newer_schema) {
            log::info("maintenance: left to the newer lol: {}", db.error().message);
            return std::string{};
        }
        if (!db) {
            return db.error().message;
        }
        store::Maintenance maintenance(*db, paths, now);
        auto claimed = maintenance.claim();
        if (!claimed) {
            return claimed.error().message;
        }
        if (!*claimed) {
            return std::string{}; // another lol ran it in the last 24 h
        }
        std::string errors;
        for (const auto& job : maintenance.run(stop, quietly)) {
            // A stop is lol exiting: nothing to tell.
            if (job.error && job.error->code != store::Code::interrupted) {
                errors += std::format("{}: {}; ", job.job, job.error->message);
            } else if (!job.error) {
                log::info("maintenance {}: {}", job.job, job.summary); // what it did, or left
            }
        }
        if (!stop.stop_requested()) {
            quietly([&] { // reads lol.db
                errors += prune_merged_worktrees(*db, paths, stop, scrubber);
            });
            quietly([&] {
                prune_data_copies(data_copies_dir(paths.lol_dir()),
                                  std::filesystem::file_time_type::clock::now());
            });
        }
        if (stop.stop_requested()) {
            // Cut short (a `-p` run that ended first): the next start runs the day's jobs, not
            // the one 24 h from now. Every job is idempotent.
            if (auto given = maintenance.unclaim(); !given) {
                errors += std::format("maintenance stamp: {}; ", given.error().message);
            }
        }
        return errors;
    };
}

std::string prune_merged_worktrees(store::Db& db,
                                   const store::Paths& paths,
                                   const std::stop_token& stop,
                                   std::function<const config::Scrubber*()> scrubber) {
    if (tools::find_program("git").empty()) {
        return {}; // the session says so, once; here it would be a failure per project
    }
    auto roots = store::sessions::repo_roots(db);
    if (!roots) {
        return std::format("worktrees: {}; ", roots.error().message);
    }
    auto live = store::sessions::held(db, paths.locks());
    if (!live) {
        return std::format("worktrees: {}; ", live.error().message);
    }
    // A worktree a live session works in (a `lol -w` window) stays.
    const auto in_use = [&live](const fs::path& tree) {
        const auto inside = [&tree](const store::Session& s) {
            const auto rel = fs::path(s.cwd).lexically_relative(tree);
            return !rel.empty() && *rel.begin() != "..";
        };
        return std::ranges::any_of(*live, inside);
    };
    // git's list of a big repo's files: all of it, or nothing of a worktree is touched.
    constexpr std::size_t kListCap = 64UZ * 1024 * 1024;
    const CommandOwner owner{.stop = stop, .out_cap = kListCap, .scrubber = std::move(scrubber)};
    const RunCommand run = [&owner](std::span<const std::string> argv, const fs::path& cwd) {
        return run_command(argv, cwd, kCommandTimeout, owner);
    };
    std::string errors;
    for (const auto& root : *roots) {
        std::error_code ec;
        if (stop.stop_requested() || !fs::is_directory(root, ec)) {
            continue;
        }
        auto pruned = prune_worktrees(root, PruneOptions{.in_use = in_use, .stop = stop}, run);
        if (!pruned) {
            errors += std::format("worktrees of {}: {}; ", root, pruned.error().message);
        }
    }
    return errors;
}

struct Prewarm::State {
    State(net::HttpsClient& c,
          asio::io_context& io,
          std::string u,
          std::function<std::chrono::nanoseconds()> clock)
        : client(c)
        , url(std::move(u))
        , since_boot(std::move(clock))
        , strand(asio::make_strand(io)) {}

    net::HttpsClient& client;
    std::string url; // of the last warm, or the one under way
    const std::function<std::chrono::nanoseconds()> since_boot;
    asio::strand<asio::io_context::executor_type> strand;
    asio::cancellation_signal cancel; // touched on the strand only, as the next two and url
    bool over = false;                // cancel() was called
    std::optional<std::chrono::nanoseconds> tried; // when it last had to connect to url
    std::atomic<bool> ended{false};
    std::mutex mutex;
    std::string outcome; // under mutex

    // On the strand.
    static void warm(const std::shared_ptr<State>& state) {
        state->ended = false;
        // The coroutine records the outcome and completes with nothing: a completion carrying the
        // expected<void, net::Error> trips GCC 14's -Wmaybe-uninitialized inside co_spawn.
        // Captureless: its state comes in as a parameter, which the coroutine frame owns.
        constexpr auto warm_into = [](std::shared_ptr<State> s) -> asio::awaitable<void> {
            const auto now = s->since_boot();
            const auto done = co_await s->client.warm(s->url);
            if (!done || *done) {
                s->tried = now;
            }
            const std::scoped_lock lock(s->mutex);
            s->outcome = done ? std::string{} : done.error().message;
        };
        asio::co_spawn(state->strand,
                       warm_into(state),
                       asio::bind_cancellation_slot(
                           state->cancel.slot(), [state](const std::exception_ptr& thrown) {
                               if (thrown) {
                                   const std::scoped_lock lock(state->mutex);
                                   state->outcome = "the pre-warm threw";
                               }
                               state->ended = true;
                           }));
    }
};

Prewarm::Prewarm(net::HttpsClient& client,
                 asio::io_context& io,
                 std::string url,
                 std::function<std::chrono::nanoseconds()> since_boot)
    : state_(std::make_shared<State>(client, io, std::move(url), std::move(since_boot))) {
    asio::post(state_->strand, [state = state_] { State::warm(state); });
}

Prewarm::~Prewarm() {
    cancel();
}

void Prewarm::again(std::string url) {
    static constexpr std::chrono::seconds kApart{10};
    asio::post(state_->strand, [state = state_, url = std::move(url)]() mutable {
        if (state->over || !state->ended) {
            return;
        }
        {
            const std::scoped_lock lock(state->mutex);
            if (url != state->url) { // what came of the other one says nothing of this one
                state->url = std::move(url);
                state->tried.reset();
                state->outcome.clear();
            }
            if (!state->outcome.empty() ||
                (state->tried && state->since_boot() - *state->tried < kApart)) {
                return;
            }
        }
        State::warm(state);
    });
}

void Prewarm::cancel() {
    // On the strand, as the warm's own handlers: a signal is not thread-safe. An io_context that
    // has stopped runs nothing more, and the warm goes with it.
    asio::post(state_->strand, [state = state_] {
        state->over = true;
        state->cancel.emit(asio::cancellation_type::terminal);
    });
}

bool Prewarm::ended() const {
    return state_->ended;
}

std::string Prewarm::outcome() const {
    const std::scoped_lock lock(state_->mutex);
    return state_->outcome;
}

} // namespace lol::app
