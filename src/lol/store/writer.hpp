#pragma once

#include "lol/store/db.hpp"
#include "lol/store/error.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

namespace lol::store {

// The one writer strand (docs/idea/16-systems-tricks.md § SQLite, § Concurrency): every agent and
// subagent posts its writes here; a dedicated thread with its own connection runs whatever
// arrived within a 250 ms window in one transaction. One fsync instead of hundreds, and no
// SQLITE_BUSY storms between subagents of one process.
//
// Each job runs in its own savepoint: a failing job is rolled back alone, its error kept for the
// next flush(), and the rest of the batch commits.
class Writer {
public:
    using Job = std::move_only_function<Result<void>(Db&)>;

    static constexpr std::chrono::milliseconds kBatchWindow{250};

    [[nodiscard]] static Result<std::unique_ptr<Writer>>
    open(const std::filesystem::path& db_path, std::chrono::milliseconds window = kBatchWindow);

    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;
    Writer(Writer&&) = delete;
    Writer& operator=(Writer&&) = delete;
    ~Writer(); // commits everything posted, then stops the thread

    void post(Job job);

    // Blocks until every job posted before the call is committed. Returns the first error since
    // the previous flush (a job's own, or the batch's commit).
    [[nodiscard]] Result<void> flush();

    // Transactions committed so far (tests assert batching).
    [[nodiscard]] std::uint64_t batches() const;

    explicit Writer(Db db, std::chrono::milliseconds window);

private:
    void run(const std::stop_token& stop);
    void commit_batch(std::deque<Job>& jobs);

    Db db_;
    std::chrono::milliseconds window_;
    mutable std::mutex mutex_;
    std::condition_variable_any wake_;
    std::condition_variable done_;
    std::deque<Job> queue_;
    std::uint64_t posted_ = 0;
    std::uint64_t committed_ = 0;
    std::uint64_t batches_ = 0;
    int flushing_ = 0; // threads blocked in flush(): end the batch window now
    std::optional<Error> error_;
    std::jthread thread_; // last: starts after every member above exists, joins first
};

} // namespace lol::store
