#pragma once

#include "lol/provider/error.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancellation_signal.hpp>

#include <expected>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace lol::app {

// Asks again for lists and scores that are too old (docs/idea/02 § Everything else), in the
// background: nobody waits for it, and stop() cancels what is still under way, so it never
// delays an exit. A failure is logged, and the old list stays in use.
class ListRefresher {
public:
    using Ask = std::function<boost::asio::awaitable<std::expected<void, provider::Error>>()>;

    // The executor's threads run until stop() has returned.
    explicit ListRefresher(boost::asio::any_io_executor executor)
        : executor_(std::move(executor)) {}

    ListRefresher(const ListRefresher&) = delete;
    ListRefresher& operator=(const ListRefresher&) = delete;
    ListRefresher(ListRefresher&&) = delete;
    ListRefresher& operator=(ListRefresher&&) = delete;

    ~ListRefresher() { stop(); }

    // Any thread. Nothing while `what` is under way already, or after stop().
    void want(const std::string& what, Ask ask);
    void stop();

private:
    struct Job {
        boost::asio::any_io_executor strand;
        std::shared_ptr<boost::asio::cancellation_signal> cancel; // strand only
        std::future<void> done;
    };

    static boost::asio::awaitable<void> refresh(std::string what, Ask ask);

    boost::asio::any_io_executor executor_;
    std::mutex mutex_;
    std::map<std::string, Job> jobs_; // by `what`
    bool stopped_ = false;
};

} // namespace lol::app
