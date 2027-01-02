#pragma once

#include <sys/types.h>

#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::e2e {

struct SpawnOptions {
    std::vector<std::string> argv;
    std::filesystem::path cwd;
    std::vector<std::string> env; // the whole environment: nothing is inherited
    std::string stdin_data;       // pipe mode: written, then stdin is closed
    bool pty = false;             // the child gets a terminal (REPL); stdout+stderr both read it
    int pty_cols = 100;
    int pty_rows = 30;
};

struct Exit {
    int code = -1;  // exit status, or -1 when killed by a signal
    int signal = 0; // the signal that killed it, else 0
};

// One child process in its own session (setsid), so it and everything it starts share a
// session id the leftovers test can scan for. What it writes is read from its start, whatever the
// test waits for: a program stands still once its terminal or pipe is full, and a Mac's terminal
// is full after a screenful. The destructor SIGKILLs the whole process group and reaps the child,
// so a failing assertion never leaks a process.
class Child {
public:
    [[nodiscard]] static std::expected<Child, std::string> spawn(const SpawnOptions& options);

    ~Child();
    Child(Child&& other) noexcept;
    Child& operator=(Child&& other) noexcept;
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    [[nodiscard]] pid_t pid() const;

    // What it has written, as of the last call that waited or read.
    [[nodiscard]] const std::string& out() const;
    [[nodiscard]] const std::string& err() const;

    // Until `needle` is `times` times on stdout (or the terminal): false when the child's output
    // ended or `timeout` passed first.
    [[nodiscard]] bool wait_for_output(std::string_view needle,
                                       std::chrono::milliseconds timeout,
                                       std::size_t times = 1);

    // Until `done` holds or `limit` passed; its last answer. Asked again whenever output came, and
    // every 20 ms for what shows up elsewhere (a file, a request).
    [[nodiscard]] bool read_until(std::chrono::milliseconds limit,
                                  const std::function<bool()>& done);

    // Reads all output and reaps the child. Empty when the timeout passed first (the child is
    // left running; the destructor kills it).
    [[nodiscard]] std::optional<Exit> wait(std::chrono::milliseconds timeout);

    // Writes to the child's stdin (pipe mode) or terminal (pty mode).
    [[nodiscard]] bool write(std::string_view bytes);

    // Pty mode: the child reads keys itself now, all of them (lol echoes nothing from its start, so
    // that says nothing). What is typed before that can be dropped when it switches.
    [[nodiscard]] bool raw_terminal() const;

    // Pty mode: the child has read every key written so far.
    [[nodiscard]] bool input_read() const;

    // Pty mode: the terminal edits and echoes lines, as a shell gets it.
    [[nodiscard]] bool cooked_terminal() const;

    // Sends `sig` to the child only (not its group), like a user's kill.
    void signal(int sig) const;

private:
    class Process;
    explicit Child(std::unique_ptr<Process> process);

    std::unique_ptr<Process> process_;
};

// Runs a command to completion; stdout and stderr captured. For git and fixture setup.
struct Captured {
    Exit exit;
    std::string out;
    std::string err;
    std::string log; // the end of lol's own, which alone has the why of what it left out
};

[[nodiscard]] std::expected<Captured, std::string>
run_capture(std::vector<std::string> argv,
            const std::filesystem::path& cwd,
            std::vector<std::string> env,
            std::chrono::milliseconds timeout = std::chrono::seconds{60});

// The test process's own environment as `KEY=value` strings.
[[nodiscard]] std::vector<std::string> inherited_env();

} // namespace lol::e2e
