#pragma once

#include <chrono>
#include <ctime>

namespace lol::test {

// The CPU time this thread has used: what a bound on its work is measured with. On a busy machine
// the wall clock also counts the time others had the CPU, and the test fails without a cause.
// Not for a wait: it stands still while the thread sleeps.
struct ThreadCpuClock {
    using duration = std::chrono::nanoseconds;
    using rep = duration::rep;
    using period = duration::period;
    using time_point = std::chrono::time_point<ThreadCpuClock>;
    static constexpr bool is_steady = true;

    static time_point now() {
        timespec used{};
        ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &used);
        return time_point{std::chrono::seconds{used.tv_sec} +
                          std::chrono::nanoseconds{used.tv_nsec}};
    }
};

} // namespace lol::test
