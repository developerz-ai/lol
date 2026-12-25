#pragma once

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace lol::e2e {

// Polls `done` until it holds or `limit` passed; its last answer.
[[nodiscard]] bool within(std::chrono::milliseconds limit, const std::function<bool()>& done);

// Writes a line to a fifo a command reads, which lets that command go on. False when nobody read
// it within `limit`: a plain open would wait for ever for a command that has died.
[[nodiscard]] bool release_fifo(const std::filesystem::path& fifo,
                                std::chrono::milliseconds limit = std::chrono::seconds{20});

// A shell command that holds a run at one point: `command()` tells the test it started and then
// waits to be let go, so no test depends on how fast anything is.
class Gate {
public:
    Gate(std::filesystem::path dir, std::string name);

    // `then` runs once the gate is open.
    [[nodiscard]] std::string command(std::string_view then = "true") const;
    // The JSON input of a bash call running command().
    [[nodiscard]] std::string bash(std::string_view then = "true") const;

    // The file that is there once the command waits.
    [[nodiscard]] std::filesystem::path reached() const { return dir_ / (name_ + ".reached"); }

    void open() const;

private:
    std::filesystem::path dir_;
    std::string name_;
};

} // namespace lol::e2e
