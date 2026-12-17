#include "lol/app/list_refresher.hpp"

#include "lol/app/log.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_future.hpp>

#include <chrono>
#include <exception>
#include <utility>

namespace lol::app {

namespace asio = boost::asio;

asio::awaitable<void> ListRefresher::refresh(std::string what, Ask ask) {
    try {
        if (auto ok = co_await ask(); !ok) {
            log::info("{} not refreshed: {}", what, ok.error().message);
        }
    } catch (const std::exception& e) { // cancelled
        log::info("{} not refreshed: {}", what, e.what());
    }
}

void ListRefresher::want(const std::string& what, Ask ask) {
    const std::scoped_lock lock(mutex_);
    if (stopped_) {
        return;
    }
    if (const auto it = jobs_.find(what);
        it != jobs_.end() &&
        it->second.done.wait_for(std::chrono::seconds{0}) != std::future_status::ready) {
        return;
    }
    const asio::any_io_executor strand = asio::make_strand(executor_);
    auto cancel = std::make_shared<asio::cancellation_signal>();
    auto done = asio::co_spawn(strand,
                               refresh(what, std::move(ask)),
                               asio::bind_cancellation_slot(cancel->slot(), asio::use_future));
    jobs_.insert_or_assign(
        what, Job{.strand = strand, .cancel = std::move(cancel), .done = std::move(done)});
}

void ListRefresher::stop() {
    std::map<std::string, Job> jobs;
    {
        const std::scoped_lock lock(mutex_);
        stopped_ = true;
        jobs.swap(jobs_);
    }
    for (auto& [what, job] : jobs) {
        asio::post(job.strand,
                   [cancel = job.cancel] { cancel->emit(asio::cancellation_type::terminal); });
    }
    for (auto& [what, job] : jobs) {
        job.done.wait();
    }
}

} // namespace lol::app
