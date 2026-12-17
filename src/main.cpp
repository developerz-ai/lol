#include "lol/app/run.hpp"
#include "lol/app/startup.hpp"
#include "lol/cli.hpp"
#include "lol/version.hpp"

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
    return std::visit(Overloaded{
                          [](const lol::cli::Help&) {
                              std::print("{}", lol::cli::help_text());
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
                      *command);
}
