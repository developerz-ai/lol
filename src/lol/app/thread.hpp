#pragma once

#include <stdexcept>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

namespace lol::app {

// The system starts no thread more: the user, or the container, is at its limit of processes.
class NoThread : public std::runtime_error {
public:
    static constexpr std::string_view kFix =
        "end some, or raise it (ulimit -u, docker's --pids-limit)";

    NoThread()
        : std::runtime_error(
              "cannot start a thread: this user or container is at its limit of processes") {}
};

// std::jthread's own error says only "Resource temporarily unavailable", as a write that would wait
// does: here it is known what it was for.
template <class F>
[[nodiscard]] std::jthread start_thread(F&& f) {
    try {
        return std::jthread(std::forward<F>(f));
    } catch (const std::system_error& e) {
        if (e.code() == std::errc::resource_unavailable_try_again) {
            throw NoThread{};
        }
        throw;
    }
}

} // namespace lol::app
