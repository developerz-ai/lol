#pragma once

// Where a bash call commits or pushes, its shell stops and asks lol first (09 § What is committed
// was scanned). The prelude makes a shell function of each word that runs `git commit` or `git
// push` on the line (guards::git_stops). The function tells lol where it stands and the words as
// the shell expanded them, through files and FIFOs in a directory of its own, and waits. lol reads
// what is staged, the message, or what the push would send, and answers: go, or stop, which ends
// the whole call there. No answer is a stop, too, within a bound. Bash 3.2 (macOS) will do.

#include "lol/guards/guards.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/process.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/strand.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::tools {

class Job;
class Reminders;

class GitStop : public std::enable_shared_from_this<GitStop> {
public:
    struct Spec {
        std::filesystem::path dir{};    // a directory of its own is made in here
        std::vector<std::string> env{}; // of the call, for lol's own git commands
        SpawnHooks hooks{};
        std::function<const config::Scrubber*()> scrubber{};
        // A push is read back to here, in seconds since the epoch: what was committed before is the
        // user's own, and maybe years of it.
        std::int64_t since = 0;
        std::chrono::milliseconds longest{600'000}; // that one answer may take
        bool pushes = true; // false: an entrant of a race, whose commits stay here
    };

    [[nodiscard]] static std::expected<std::shared_ptr<GitStop>, std::string>
    open(const boost::asio::any_io_executor& executor, Spec spec);

    GitStop(const GitStop&) = delete;
    GitStop& operator=(const GitStop&) = delete;
    GitStop(GitStop&&) = delete;
    GitStop& operator=(GitStop&&) = delete;
    ~GitStop(); // takes its directory along

    // What stands before the command, on one line.
    [[nodiscard]] std::string prelude(const guards::GitStops& stops) const;

    // Answers the shell of `job` until that has settled.
    void serve(Job& job);

    // Why it stopped the call; empty: it did not.
    [[nodiscard]] std::string refusal() const;

    // The call returns before its command has ended: a refusal goes to `notify`, once.
    void remind(std::shared_ptr<Reminders> notify, std::string task);

private:
    struct Answer {
        std::string word{}; // for the shell: `go`, `input` or `stop`
        std::string why{};  // of a stop
    };

    GitStop(const boost::asio::any_io_executor& executor, Spec spec, std::filesystem::path dir);
    boost::asio::awaitable<void> listen();
    boost::asio::awaitable<Answer> answer(std::filesystem::path at);
    boost::asio::awaitable<std::string> read_commit(const guards::GitAsk& ask,
                                                    const std::filesystem::path& cwd,
                                                    const std::vector<std::string>& env,
                                                    std::string message);
    boost::asio::awaitable<std::string> read_push(const guards::GitAsk& ask,
                                                  const std::filesystem::path& cwd,
                                                  const std::vector<std::string>& env);
    boost::asio::awaitable<std::expected<std::vector<guards::SecretHit>, std::string>>
    scan(std::vector<std::string> argv,
         const std::filesystem::path& cwd,
         const std::vector<std::string>& env);
    boost::asio::awaitable<std::expected<CommandOutput, std::string>>
    ask_git(std::vector<std::string> argv,
            const std::filesystem::path& cwd,
            const std::vector<std::string>& env,
            std::size_t most);
    [[nodiscard]] const config::Scrubber* known() const;
    void asking(bool now);
    void refuse(std::string why);
    void close();

    Spec spec_;
    std::filesystem::path dir_;
    boost::asio::strand<boost::asio::any_io_executor> strand_;
    boost::asio::posix::stream_descriptor asked_; // the FIFO `ask`
    UniqueFd writer_; // of the same: without a writer it would end when nobody asks
    boost::asio::cancellation_signal stop_;
    mutable std::mutex mutex_;
    bool asking_ = false; // a question is not answered yet
    std::string refusal_;
    std::shared_ptr<Reminders> notify_;
    std::string task_;
};

} // namespace lol::tools
