#include "lol/store/writer.hpp"

#include "lol/store/sql.hpp"

namespace lol::store {

Result<std::unique_ptr<Writer>> Writer::open(const std::filesystem::path& db_path,
                                             std::chrono::milliseconds window) {
    auto db = Db::open(db_path);
    if (!db) {
        return std::unexpected(db.error());
    }
    return std::make_unique<Writer>(std::move(*db), window);
}

Writer::Writer(Db db, std::chrono::milliseconds window)
    : db_(std::move(db))
    , window_(window)
    , thread_([this](const std::stop_token& stop) { run(stop); }) {
}

Writer::~Writer() {
    thread_.request_stop();
    wake_.notify_all();
    thread_.join();
}

void Writer::post(Job job) {
    {
        const std::scoped_lock lock(mutex_);
        queue_.push_back(std::move(job));
        ++posted_;
    }
    wake_.notify_all();
}

Result<void> Writer::flush() {
    std::unique_lock lock(mutex_);
    const std::uint64_t target = posted_;
    ++flushing_;
    wake_.notify_all();
    done_.wait(lock, [&] { return committed_ >= target; });
    --flushing_;
    if (error_) {
        Error error = std::move(*error_);
        error_.reset();
        return std::unexpected(std::move(error));
    }
    return {};
}

std::uint64_t Writer::batches() const {
    const std::scoped_lock lock(mutex_);
    return batches_;
}

void Writer::run(const std::stop_token& stop) {
    for (;;) {
        std::deque<Job> jobs;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, stop, [&] { return !queue_.empty(); });
            if (queue_.empty()) {
                return; // stop requested and nothing left to write
            }
            // Gather for one window unless someone waits on flush() or we are shutting down.
            wake_.wait_for(lock, stop, window_, [&] { return flushing_ > 0; });
            jobs.swap(queue_);
        }
        commit_batch(jobs);
    }
}

void Writer::commit_batch(std::deque<Job>& jobs) {
    std::optional<Error> first_error;
    const auto count = jobs.size();
    auto txn = Txn::begin(db_);
    if (!txn) {
        first_error = txn.error();
    } else {
        for (Job& job : jobs) {
            auto savepoint = Txn::begin(db_);
            Result<void> done =
                savepoint ? job(db_) : Result<void>(std::unexpected(savepoint.error()));
            if (done && savepoint) {
                done = savepoint->commit();
            }
            if (!done && !first_error) {
                first_error = done.error();
            }
        }
        if (auto committed = txn->commit(); !committed && !first_error) {
            first_error = committed.error();
        }
    }
    {
        const std::scoped_lock lock(mutex_);
        committed_ += count;
        ++batches_;
        if (first_error && !error_) {
            error_ = std::move(first_error);
        }
    }
    done_.notify_all();
}

} // namespace lol::store
