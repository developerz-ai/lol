#include "gate.hpp"

#include "lol/os/fd.hpp"

#include "anthropic_sse.hpp"
#include <fcntl.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <thread>
#include <utility>

namespace lol::e2e {

using namespace std::chrono_literals;

bool within(std::chrono::milliseconds limit, const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(20ms);
    }
    return true;
}

bool release_fifo(const std::filesystem::path& fifo, std::chrono::milliseconds limit) {
    os::Fd in;
    const auto opened = [&] { // no reader yet: ENXIO
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open(2)
        in = os::Fd{::open(fifo.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC)};
        return static_cast<bool>(in);
    };
    return within(limit, opened) && ::write(in.get(), "go\n", 3) == 3;
}

Gate::Gate(std::filesystem::path dir, std::string name)
    : dir_(std::move(dir)), name_(std::move(name)) {
}

std::string Gate::command(std::string_view then) const {
    const auto at = (dir_ / name_).string();
    // A fifo, not a sleep loop: lol refuses those.
    return std::format(
        "mkfifo '{0}.open'; touch '{0}.reached'; read -r go < '{0}.open'; {1}", at, then);
}

std::string Gate::bash(std::string_view then) const {
    return std::format(R"({{"command":{}}})", json_quote(command(then)));
}

void Gate::open() const {
    const auto path = dir_ / (name_ + ".open");
    INFO("a command must still wait at " << path);
    REQUIRE(release_fifo(path));
}

} // namespace lol::e2e
