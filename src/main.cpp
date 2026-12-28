#include "lol/app/error.hpp"
#include "lol/app/link.hpp"
#include "lol/app/observers.hpp"
#include "lol/app/run.hpp"
#include "lol/app/startup.hpp"
#include "lol/cli.hpp"
#include "lol/version.hpp"

#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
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

int run(const lol::cli::Command& command,
        const std::filesystem::path& cwd,
        const std::filesystem::path& link) {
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
                          [](const lol::cli::Init& i) { return lol::app::run_init_command(i); },
                          [](const lol::cli::Models& m) { return lol::app::run_models(m); },
                          [](const lol::cli::Use& u) { return lol::app::run_use(u); },
                          [&cwd](const lol::cli::Bug& b) { return lol::app::run_bug(b, cwd); },
                          [&cwd, &link](const lol::cli::Run& run) {
                              return run.headless ? lol::app::run_headless(run, cwd, link)
                                                  : lol::app::run_repl(run, cwd, link);
                          },
                      },
                      command);
}

} // namespace

int main(int argc, char** argv) {
    // First: a write to a dead MCP server or pipe must be an error, never a kill.
    lol::app::harden_process();
    // Whatever the command is: no program lol starts may take the variable for its own.
    const auto link = lol::app::take_link_dir();
    const std::vector<std::string_view> args(argv + 1, argv + argc);
    const auto command = lol::cli::parse(args);
    if (!command) {
        lol::app::tell_stderr(std::format("lol: {}\n", command.error().message));
        return 2;
    }
    std::error_code ec;
    const auto cwd = std::filesystem::current_path(ec);
    // A bug report is for when lol does not start, so it needs none.
    if (ec && !std::holds_alternative<lol::cli::Bug>(*command)) {
        lol::app::tell_stderr(
            std::format("lol: cannot read the working directory: {}\n", ec.message()));
        return 2;
    }
    const auto stopped = lol::app::code(lol::app::Exit::stopped);
    if (const auto* r = std::get_if<lol::cli::Run>(&*command); r != nullptr && !r->notice.empty()) {
        lol::app::tell_stderr(std::format("lol: {}\n", r->notice));
    }
    try {
        const int status = run(*command, cwd, link);
        // What is still buffered for stdout (`lol --version > /dev/full`) fails only here.
        if (std::fflush(stdout) != 0) {
            if (lol::app::stdout_widowed()) {
                return lol::app::kClosedPipe;
            }
            lol::app::tell_stderr("lol: stdout could not be written\n");
            return status == 0 ? stopped : status;
        }
        return status;
    } catch (const std::system_error& e) {
        // `lol models | head`: with SIGPIPE ignored, printing to the closed pipe throws (EPIPE, or
        // EIO from libstdc++). An end the reader chose, so quiet, and no abort that leaves a core
        // dump. A full disk (`lol models > /dev/full`) is no such end: said, and exit 1.
        if (lol::app::stdout_widowed()) {
            return lol::app::kClosedPipe;
        }
        // Not std::println: it throws when stderr is full as well, and then nothing catches it.
        lol::app::tell_stderr(std::format("lol: {}\n", e.what()));
        return stopped;
    } catch (const std::exception& e) {
        // A bug: said with the way to report it, never an abort that leaves a core dump.
        lol::app::tell_stderr(std::format(
            "lol: internal error: {}\nfix: lol bug writes a report to attach to an issue\n",
            e.what()));
        return stopped;
    }
}
