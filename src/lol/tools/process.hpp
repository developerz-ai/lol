#pragma once

// A child process owned by an object (16 § Processes): its own process group, stdin /dev/null
// unless asked, non-inherited fds, nice, PR_SET_PDEATHSIG, and one verified kill ladder
// (SIGTERM the group → grace → SIGKILL → confirm gone) that the destructor runs when the owner
// never reaped it. Shared by bash, background tasks and MCP stdio servers.

#include "lol/config/said.hpp"
#include "lol/os/fd.hpp"

#include <sys/types.h>

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/readable_pipe.hpp>
#include <boost/asio/writable_pipe.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools {

// Tells the app about every process group lol starts, so a restart after lol itself was SIGKILLed
// can take down what it left (pdeathsig only reaches the leader). Both must not throw.
struct SpawnHooks {
    // Before the program runs: the group id (the leader's pid) and the executable's name (never the
    // arguments: they may carry a credential); returns a token. The program starts only once this
    // has returned, and never when lol dies before: nothing it leaves is unknown.
    std::function<std::uint64_t(pid_t pgid, std::string_view cmd)> on_spawn{};
    // Once, with that token: the leader is reaped and no process of the group is left, or the
    // program could not be started.
    std::function<void(std::uint64_t token)> on_exit{};
};

struct SpawnSpec {
    std::vector<std::string> argv{}; // argv[0] is looked up on PATH when it has no '/'
    std::filesystem::path cwd{};
    std::vector<std::string> env{}; // the complete environment, KEY=VALUE
    int nice = 0;
    bool stdin_pipe = false;      // false: /dev/null (prompting commands fail fast)
    bool separate_stderr = false; // false: stderr goes to the stdout pipe
    bool report_cwd = false;      // fd 3 is a pipe the command may write its final cwd to
    SpawnHooks hooks{};
};

enum class KillOutcome : std::uint8_t {
    gone,     // nothing was left to kill
    killed,   // SIGTERM or SIGKILL took the group down
    survived, // still present after SIGKILL: reported, never assumed dead
};

[[nodiscard]] std::string_view to_string(KillOutcome k) noexcept;

class Child {
public:
    [[nodiscard]] static std::expected<std::unique_ptr<Child>, std::string>
    spawn(const boost::asio::any_io_executor& executor, const SpawnSpec& spec);

    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
    Child(Child&&) = delete;
    Child& operator=(Child&&) = delete;
    // Not reaped yet → the kill ladder runs here (blocking, bounded by the grace) and the leader is
    // reaped: an owner that forgets, throws or is cancelled still leaves nothing behind.
    ~Child();

    [[nodiscard]] pid_t pid() const noexcept { return pid_; }

    [[nodiscard]] boost::asio::readable_pipe& out() noexcept { return out_; }

    [[nodiscard]] boost::asio::readable_pipe* err() noexcept { return err_ ? &*err_ : nullptr; }

    [[nodiscard]] boost::asio::writable_pipe* in() noexcept { return in_ ? &*in_ : nullptr; }

    // Waits for the leader to exit and reaps it. Shell-style code: the exit status, or 128 +
    // signal.
    [[nodiscard]] boost::asio::awaitable<int> wait();

    [[nodiscard]] bool reaped() const noexcept { return exit_code_.has_value(); }

    [[nodiscard]] std::optional<int> exit_code() const noexcept { return exit_code_; }

    // The signal that ended the leader, 0 for a normal exit.
    [[nodiscard]] int term_signal() const noexcept { return term_signal_; }

    // The final cwd the command wrote to fd 3 (report_cwd), read once after exit.
    [[nodiscard]] std::optional<std::filesystem::path> reported_cwd();

    // The ladder without blocking a thread: SIGTERM the group, poll every 50 ms up to grace,
    // SIGKILL survivors, confirm. Also reaps the leader.
    [[nodiscard]] boost::asio::awaitable<KillOutcome> kill_tree(std::chrono::milliseconds grace);
    // Same ladder, blocking (destructors and shutdown).
    KillOutcome kill_tree_sync(std::chrono::milliseconds grace) noexcept;
    // The same ladder by signals alone: never reaps and writes no state, so it is safe to call from
    // another thread while the owner's strand may still be running (reaping stays the owner's).
    [[nodiscard]] KillOutcome signal_tree_sync(std::chrono::milliseconds grace) const noexcept;

    void set_grace(std::chrono::milliseconds grace) noexcept { grace_ = grace; }

    [[nodiscard]] bool killed_by_us() const noexcept { return killed_by_us_; }

    // Nothing the command started is left: neither its group nor another group of its session.
    [[nodiscard]] bool gone() noexcept { return group_gone(); }

private:
    Child(const boost::asio::any_io_executor& executor, pid_t pid);
    bool try_reap() noexcept;
    // True when no live process of the group, nor of others_, is left; then reports the exit once
    // (hooks.on_exit). Latched once the leader is reaped too: the numeric id may be reused by an
    // unrelated group afterwards, so it is never probed or signalled again.
    bool group_gone(bool scan = true) noexcept; // scan: also read /proc (zombies are not alive)
    void record_status(int status) noexcept;

    boost::asio::any_io_executor executor_;
    pid_t pid_ = -1;
    boost::asio::readable_pipe out_;
    std::optional<boost::asio::readable_pipe> err_;
    std::optional<boost::asio::writable_pipe> in_;
    os::Fd cwd_; // what report_cwd is read from
    std::optional<int> exit_code_;
    int term_signal_ = 0;
    bool killed_by_us_ = false;
    std::chrono::milliseconds grace_{2000};
    std::function<void(std::uint64_t)> on_exit_;
    std::optional<std::uint64_t> token_;
    bool group_done_ = false;
    // The session's other groups (`timeout` makes one), as of the leader's exit or the last signal.
    std::vector<pid_t> others_;
};

// When a child of which no descriptor tells that it exited is looked at again, after `waited`: soon
// at first, and once a second for one that runs for as long as lol does.
[[nodiscard]] std::chrono::milliseconds next_look(std::chrono::steady_clock::duration waited);

// Adds to what is held of a stream whose end counts: its last `kept` bytes at least. For an end cut
// through no key (config::last_bytes) that is the end and config::longest_secret() in front of it.
void keep_end(std::string& end, std::string_view more, std::size_t kept);

struct CommandOutput {
    int exit_code = 0;
    std::string out{};  // stdout as it is, whole up to the cap, and cut through no key
    config::Said err{}; // the last 8 KiB of stderr
    bool truncated = false;
};

// Runs a short helper command lol itself needs (git diff, gh, rg, pdftotext) and collects its
// output. The child is killed if this coroutine is cancelled or the deadline passes. `input`, when
// given, is written to its stdin, then closed. `known`: whose keys (Services::known()); null: the
// key shapes alone. No default, for whoever would forget it.
[[nodiscard]] boost::asio::awaitable<std::expected<CommandOutput, std::string>>
run_command(SpawnSpec spec,
            const config::Scrubber* known,
            std::size_t max_out,
            std::chrono::milliseconds deadline,
            std::string input = {});

// Why a program did not do what lol asked of it.
struct Failed {
    std::string why;     // to be shown
    config::Said said{}; // for who has to know which failure it was
};

struct StreamEnd {
    int exit_code = 0;
    config::Said err{};   // as CommandOutput::err
    bool stopped = false; // on_out returned false: the command was killed on purpose
};

// A helper whose output is consumed as it comes and never held whole (rg, a large git diff):
// on_out gets each chunk of stdout and returns false once it has enough, which kills the command.
// No wall-clock limit: killed only after `silence` without new output or work (an error then).
[[nodiscard]] boost::asio::awaitable<std::expected<StreamEnd, std::string>>
stream_command(SpawnSpec spec,
               const config::Scrubber* known,
               std::function<bool(std::string_view)> on_out,
               std::chrono::milliseconds silence);

// The processes of a command: those of the session `leader` leads (a Child's pid), as `timeout`
// makes a group of its own, and every descendant of one. `leader` is not reaped yet: after that its
// number may be another's.
[[nodiscard]] std::vector<pid_t> processes_of(pid_t leader);

// What a command has used so far.
struct Used {
    std::chrono::milliseconds cpu{0};
    std::uint64_t written = 0; // bytes, to files, pipes and sockets
    std::string client{};      // one of them that waits for a server's answer: "ssh", "psql"
    bool seen = false;         // the leader is among them: without /proc nobody is, and all is 0
};

// By every one of processes_of(leader), from /proc. A child its parent has waited for is in the
// parent's numbers, so one that came and went between two looks counts.
[[nodiscard]] Used used_by(pid_t leader);
// Whether a command that says nothing is at work, by two looks `apart` from each other: a slow
// script, a loop of test runs, a download. One that waits (a sleep, a prompt, a poll loop) is not.
[[nodiscard]] bool
worked(const Used& before, const Used& now, std::chrono::milliseconds apart) noexcept;
// A silent command at work is let live for this many silence windows: a loop that never ends works
// too.
inline constexpr int kWorkingSilences = 15;

// Living (non-zombie) pids whose process group is pgid, from /proc: what a test or the reaper
// checks for survivors.
[[nodiscard]] std::vector<pid_t> group_members(pid_t pgid);
// Zombies (state Z) among the direct children of this process.
[[nodiscard]] std::vector<pid_t> zombie_children();

// The environment for every tool child (16 § FS and process essentials): the parent's env minus
// lol's own secrets and GUI plumbing, then the forced non-interactive set applied last.
struct ChildEnv {
    std::vector<std::string> strip{}; // extra names to drop (configured provider key vars)
    std::vector<std::string> set{};   // KEY=VALUE added after the forced set (LOL_TOOL_CALL_ID…)
};

[[nodiscard]] std::vector<std::string> child_environment(const ChildEnv& spec);

// argv[0] resolved on PATH (empty when not found).
[[nodiscard]] std::filesystem::path find_program(std::string_view name);

} // namespace lol::tools
