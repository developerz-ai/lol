#pragma once

// A tmux server of the test's own, as the real terminal at the other end: its socket is in the
// test's own directory, it reads no configuration, and it ends with the object.

#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdio>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>

namespace lol::ui::test {

// What a shell line prints.
inline std::string run(const std::string& command) {
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> pipe{::popen(command.c_str(), "r"),
                                                               ::pclose};
    REQUIRE(pipe);
    std::string out;
    std::array<char, 4096> buf{};
    while (const auto n = std::fread(buf.data(), 1, buf.size(), pipe.get())) {
        out.append(buf.data(), n);
    }
    return out;
}

inline bool has_tmux() {
    return !run("command -v tmux").empty();
}

class Tmux {
public:
    Tmux() = default;
    Tmux(const Tmux&) = delete;
    Tmux& operator=(const Tmux&) = delete;
    Tmux(Tmux&&) = delete;
    Tmux& operator=(Tmux&&) = delete;

    ~Tmux() { ask("kill-server"); }

    // What tmux says to a command line of its own, or to several with ` \; ` between them.
    std::string ask(const std::string& command) const {
        return run(std::format("env -u TMUX TMUX_TMPDIR='{}' SHELL=/bin/sh LC_ALL=C.UTF-8 "
                               "TERM=xterm-256color tmux -u -L lol-test -f /dev/null {} 2>&1",
                               home(),
                               command));
    }

    // Runs the shell line `program` in a session of its own.
    void start(std::string_view session,
               std::size_t rows,
               std::size_t cols,
               std::string_view program) const {
        ask(std::format("new-session -d -s {} -x {} -y {} \"{}\"", session, cols, rows, program));
    }

    // A directory for the programs, too.
    [[nodiscard]] std::string home() const { return dir_.path().string(); }

    void write(std::string_view name, std::string_view bytes) const {
        std::ofstream{dir_ / name, std::ios::binary} << bytes;
    }

private:
    lol::test::TempDir dir_;
};

} // namespace lol::ui::test
