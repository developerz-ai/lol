#pragma once

#include "lol/agent/ports.hpp"
#include "lol/app/command.hpp"
#include "lol/guards/guards.hpp"

#include <boost/asio/any_io_executor.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::app {

// A diff scan has no wall-clock limit (a 100k-line change is read in full); git is killed only
// after this long without output.
inline constexpr std::chrono::milliseconds kScanSilence{std::chrono::minutes{2}};

// agent::Shell for the harness's own short commands (git status, gh pr list, a command file's
// `!cmd`): `sh -c` through run_command (own process group, stdin from /dev/null, killed on
// timeout or at a stop request), on a blocking pool so the agent strand never waits on a child.
class ProcessShell final : public agent::Shell {
public:
    explicit ProcessShell(boost::asio::any_io_executor blocking,
                          std::chrono::milliseconds timeout = kCommandTimeout,
                          CommandOwner owner = {})
        : blocking_(std::move(blocking)), timeout_(timeout), owner_(std::move(owner)) {}

    boost::asio::awaitable<std::expected<agent::ShellResult, std::string>>
    run(std::string command, std::filesystem::path cwd) override;

    struct Scan {
        std::vector<guards::Loosening> rows{};
        std::vector<guards::FloorMove> floors{}; // coverage floors it moves, up or down
    };

    // The checks `git diff -U0 <commit>` loosens (09 § No gate loosening) in the working tree, or
    // in the commit `to`; file by file, streamed through tools::stream_command: no output cap,
    // constant memory, no pool thread held, killed by the caller's cancellation. Files git does
    // not track are not in it.
    boost::asio::awaitable<std::expected<Scan, std::string>>
    loosened(std::string commit, std::filesystem::path cwd, std::string to = {});

    // A command of git's whose output is read as it comes, however long, the same way. Any exit but
    // 0 is an error.
    boost::asio::awaitable<std::expected<void, std::string>>
    stream(std::vector<std::string> argv,
           std::filesystem::path cwd,
           std::function<void(std::string_view)> on_out);

private:
    boost::asio::any_io_executor blocking_;
    std::chrono::milliseconds timeout_;
    CommandOwner owner_;
};

// Feeds a unified diff through a guards::LooseningScanner as it streams: one file at a time, and a
// file in pieces of at most kScanPiece bytes (each with its file header and a hunk header that
// keeps the line numbers). Memory stays bounded however large the diff or one file of it is.
class DiffScanner {
public:
    static constexpr std::size_t kScanPiece = std::size_t{1} << 20U;
    static constexpr std::size_t kLineMax = std::size_t{1} << 20U; // longer: reported unscanned

    void feed(std::string_view chunk);
    [[nodiscard]] std::vector<guards::Loosening> finish();

    [[nodiscard]] std::vector<guards::FloorMove> floors() const { return scan_.floors(); }

    // How many pieces went through the guard: a test can see that a big file was split.
    [[nodiscard]] std::size_t pieces() const { return pieces_; }

private:
    void line(std::string_view text);
    void flush();
    // A Loosening that says the added line being cut was not scanned whole.
    void unscanned();

    std::string partial_;
    bool dropping_ = false; // inside a line past kLineMax
    std::string header_;    // `diff --git …` up to the first hunk of the current file
    bool in_header_ = false;
    std::string body_;  // hunk lines since the last flush
    std::string piece_; // what goes to the guard, reused
    std::uint64_t old_line_ = 0;
    std::uint64_t new_line_ = 0;
    std::uint64_t body_old_ = 0; // where body_ starts
    std::uint64_t body_new_ = 0;
    std::uint64_t olds_ = 0; // lines of the old and new side in body_
    std::uint64_t news_ = 0;
    std::size_t pieces_ = 0;
    guards::LooseningScanner scan_;
    std::vector<guards::Loosening> out_; // the lines not scanned whole
};

} // namespace lol::app
