#include "lol/app/error.hpp"
#include "lol/app/run.hpp"
#include "lol/app/startup.hpp"
#include "lol/cli.hpp"
#include "lol/version.hpp"

#include <poll.h>
#include <unistd.h>

#include <filesystem>
#include <print>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

namespace {

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

// stdout is a pipe nobody reads any more.
bool stdout_widowed() {
    pollfd out{.fd = STDOUT_FILENO, .events = 0, .revents = 0};
    return ::poll(&out, 1, 0) == 1 && (out.revents & POLLERR) != 0;
}

int run(const lol::cli::Command& command, const std::filesystem::path& cwd) {
    return std::visit(Overloaded{
                          [](const lol::cli::Help& h) {
                              std::print("{}", lol::cli::help_text(h.topic));
                              return 0;
                          },
                          [](const lol::cli::Version&) {
                              std::println("lol {}", lol::kVersion);
                              return 0;
                          },
                          [](const lol::cli::Update& u) { return lol::app::run_update(u); },
                          [](const lol::cli::Init&) { return lol::app::run_init_command(); },
                          [](const lol::cli::Models& m) { return lol::app::run_models(m); },
                          [&cwd](const lol::cli::Bug& b) { return lol::app::run_bug(b, cwd); },
                          [&cwd](const lol::cli::Run& run) {
                              return run.headless ? lol::app::run_headless(run, cwd)
                                                  : lol::app::run_repl(run, cwd);
                          },
                      },
                      command);
}

} // namespace

int main(int argc, char** argv) {
    // First: a write to a dead MCP server or pipe must be an error, never a kill.
    lol::app::harden_process();
    const std::vector<std::string_view> args(argv + 1, argv + argc);
    const auto command = lol::cli::parse(args);
    if (!command) {
        std::println(stderr, "lol: {}", command.error().message);
        return 2;
    }
    std::error_code ec;
    const auto cwd = std::filesystem::current_path(ec);
    // A bug report is for when lol does not start, so it needs none.
    if (ec && !std::holds_alternative<lol::cli::Bug>(*command)) {
        std::println(stderr, "lol: cannot read the working directory: {}", ec.message());
        return 2;
    }
    try {
        return run(*command, cwd);
    } catch (const std::system_error& e) {
        // `lol models | head`: with SIGPIPE ignored, printing to the closed pipe throws (EPIPE, or
        // EIO from libstdc++). An end the reader chose, so quiet, and no abort that leaves a core
        // dump. A full disk (`lol models > /dev/full`) is no such end: said, and exit 1.
        if (stdout_widowed()) {
            return lol::app::kClosedPipe;
        }
        std::println(stderr, "lol: {}", e.what());
        return lol::app::code(lol::app::Exit::stopped);
    }
}
