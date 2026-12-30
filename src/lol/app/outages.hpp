#pragma once

#include "lol/agent/ports.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>

namespace lol::app {

// The gap before try `n` (from 0) at a provider that is down: 15 s growing to 5 minutes, up to a
// fifth shorter or longer by `roll` (0 to 1), so that many agents don't come back at once.
[[nodiscard]] std::chrono::milliseconds outage_gap(std::size_t n, double roll);

// Which providers answer, and which are down with agents waiting for them: told to the observer
// once per outage. Any thread.
class Outages {
public:
    // One call that waits for a provider. The outage ends with the last of them, or when the
    // provider answers.
    class Wait {
    public:
        Wait(Outages& outages,
             std::string provider,
             std::chrono::system_clock::time_point since,
             std::string_view why);

        Wait(const Wait&) = delete;
        Wait& operator=(const Wait&) = delete;
        Wait(Wait&&) = delete;
        Wait& operator=(Wait&&) = delete;
        ~Wait();

        [[nodiscard]] const std::string& provider() const { return provider_; }

        // The provider answered another call meanwhile: what fails now is a new outage.
        [[nodiscard]] bool over() const;

    private:
        Outages& outages_;
        std::string provider_;
        std::uint64_t outage_ = 0;
    };

    explicit Outages(agent::Observer* observer) : observer_(observer) {}

    void answered(std::string_view provider);
    // It replied in this process.
    [[nodiscard]] bool has_answered(std::string_view provider) const;
    // Any provider did.
    [[nodiscard]] bool any_answered() const;

private:
    struct Open {
        std::uint64_t id = 0;
        std::size_t waiting = 0;
    };

    agent::Observer* observer_;
    mutable std::mutex mutex_; // held while the observer is told: start and end stay in order
    std::set<std::string, std::less<>> answered_;
    std::map<std::string, Open, std::less<>> open_;
    std::uint64_t last_id_ = 0;
};

} // namespace lol::app
