#pragma once

#include "lol/app/thread.hpp"

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>

#include <cstddef>
#include <functional>
#include <thread>
#include <utility>
#include <vector>

namespace lol::app {

// A context that can let go of its coroutines before it goes itself: a frame still suspended when
// the threads have ended holds the client, the caches and the tools, which its owner destroys
// first.
struct IoContext : boost::asio::io_context { // not final: asio derives from it

    void drop_pending() { shutdown(); }
};

// The threads that run a context. When the system refuses one (a user or a container at its limit
// of processes), those there are end and NoThread is thrown: boost::asio::thread_pool waits for
// them in its constructor, for ever.
class Runners {
public:
    using Start = std::function<std::jthread(std::function<void()> run)>;

    Runners(
        boost::asio::io_context& io,
        std::size_t threads,
        const Start& start = [](std::function<void()> run) { return start_thread(std::move(run)); })
        : io_(io), work_(boost::asio::make_work_guard(io)) {
        try {
            threads_.reserve(threads);
            while (threads_.size() < threads) {
                threads_.push_back(start([&io] { io.run(); }));
            }
        } catch (...) {
            stop();
            throw;
        }
    }

    Runners(const Runners&) = delete;
    Runners& operator=(const Runners&) = delete;
    Runners(Runners&&) = delete;
    Runners& operator=(Runners&&) = delete;

    ~Runners() { stop(); }

    // Ends them after what each is at; what waits in the context stays there.
    void stop() {
        io_.stop();
        join();
    }

    // Ends them once there is nothing left to do.
    void join() {
        work_.reset();
        threads_.clear();
    }

private:
    boost::asio::io_context& io_;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work_;
    std::vector<std::jthread> threads_;
};

} // namespace lol::app
