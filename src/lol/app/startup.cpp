#include "lol/app/startup.hpp"

#include <sys/resource.h>

#include <csignal>
#include <utility>

namespace lol::app {

void harden_process() {
    std::signal(SIGPIPE, SIG_IGN);
    rlimit limit{};
    if (::getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur < limit.rlim_max) {
        limit.rlim_cur = limit.rlim_max;
        // Best effort by design: the soft limit stays as it was when the kernel refuses.
        (void)::setrlimit(RLIMIT_NOFILE, &limit);
    }
}

BackgroundTasks::BackgroundTasks(Report report) : report_(std::move(report)) {
}

BackgroundTasks::~BackgroundTasks() {
    const std::scoped_lock lock(mutex_);
    for (auto& t : threads_) {
        t.request_stop();
    }
    threads_.clear(); // jthread joins
}

void BackgroundTasks::start(std::string name, Task task) {
    const std::scoped_lock lock(mutex_);
    threads_.emplace_back(
        [this, name = std::move(name), task = std::move(task)](const std::stop_token& stop) {
            const auto error = task(stop);
            if (!error.empty()) {
                report_(name, error);
            }
        });
}

void BackgroundTasks::join() {
    std::vector<std::jthread> done;
    {
        const std::scoped_lock lock(mutex_);
        done.swap(threads_);
    }
    // join() before destruction: a jthread's destructor would request stop first, and a task
    // that honours its token would return before finishing the work join() waits for.
    for (auto& t : done) {
        if (t.joinable()) {
            t.join();
        }
    }
}

} // namespace lol::app
