#pragma once

#include "lol/agent/ports.hpp"
#include "lol/ui/pulse.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/strand.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <expected>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace lol::app {

// Writes the progress pulse (10-ui § Progress pulse): one small model call over the run's state,
// beside the run it describes. It goes through the session's model hub like every other call, so
// its cost is in the ledger and counts toward --max-cost.
class Pulser {
public:
    struct Written {
        ui::Pulse pulse;
        ui::PulseSnapshot state; // what it was written from
    };

    // Called once per start() that was not cancelled, on an io thread.
    using Done = std::function<void(std::expected<Written, std::string>)>;

    // `model` and `done`'s captures outlive this; the executor's threads run until it is gone.
    // `session_secret`: the session's, so the pulse goes out under its key (agent `pulse`).
    Pulser(const boost::asio::any_io_executor& executor,
           agent::Model& model,
           std::string session_secret,
           Done done);
    Pulser(const Pulser&) = delete;
    Pulser& operator=(const Pulser&) = delete;
    Pulser(Pulser&&) = delete;
    Pulser& operator=(Pulser&&) = delete;
    // Cancels the call in flight and waits for it to end.
    ~Pulser();

    // False when one is already being written. `pace` bounds the model's estimate.
    [[nodiscard]] bool
    start(std::string model_ref, ui::PulseSnapshot state, std::optional<std::chrono::seconds> pace);

    // The model thought its tokens away twice in a row: the timer asks for no more, as each one is
    // paid in full. Who asks for a pulse (`/status`) still gets a try, and one that works resets
    // it.
    [[nodiscard]] bool hopeless() const;

    // Drops the call in flight, if any: `done` is not called for it. Waits for it to end.
    void cancel();

private:
    boost::asio::strand<boost::asio::any_io_executor> strand_;
    agent::Model& model_;
    std::string session_secret_;
    Done done_;
    std::mutex mutex_;
    std::condition_variable ended_;
    bool running_ = false;
    bool dropped_ = false;
    std::atomic<int> cut_ = 0; // replies in a row that ended at the limit without a pulse
    // strand_ only. Shared: the emit cancel() posts may run after this is gone.
    std::shared_ptr<boost::asio::cancellation_signal> signal_ =
        std::make_shared<boost::asio::cancellation_signal>();
};

// LOL_TEST_CLOCK_SPEED: how much faster waits for a provider go by, for the soak test alone;
// else 1.
[[nodiscard]] int test_clock_speed();

// How often a run pulses: 10 minutes. LOL_TEST_PULSE_S shortens it, for the e2e tests alone.
[[nodiscard]] std::chrono::seconds pulse_interval();

// How often a run without a terminal UI tells its status (`lol -p`): 30 s, LOL_TEST_STATUS_S in
// the e2e tests that wait for one.
[[nodiscard]] int status_interval_s();

// How long a git or gh call the start waits for may take: 10 s, LOL_TEST_PROBE_S in the e2e tests
// that make one hang.
[[nodiscard]] std::chrono::seconds probe_limit();

} // namespace lol::app
