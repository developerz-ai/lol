// M0 keeps tests dependency-free; Catch2 arrives with the vcpkg manifest in M1.
#include "lol/cli.hpp"

#include <print>
#include <string_view>
#include <vector>

namespace {

int failures = 0;

void check(bool ok, std::string_view what) {
    if (!ok) {
        ++failures;
        std::println(stderr, "FAIL: {}", what);
    }
}

lol::cli::Run run_of(std::vector<std::string_view> args) {
    auto parsed = lol::cli::parse(args);
    return parsed ? std::get<lol::cli::Run>(*parsed) : lol::cli::Run{};
}

} // namespace

int main() {
    using namespace lol::cli;

    check(!parse(std::vector<std::string_view>{"--nope"}).has_value(), "unknown flag is an error");
    check(!parse(std::vector<std::string_view>{"-m"}).has_value(),
          "-m without a value is an error");
    check(!parse(std::vector<std::string_view>{"--json", "hi"}).has_value(),
          "--json without -p is an error");

    check(std::holds_alternative<Version>(*parse(std::vector<std::string_view>{"-v"})),
          "-v is Version");
    check(std::holds_alternative<Help>(*parse(std::vector<std::string_view>{"-h"})), "-h is Help");
    check(std::holds_alternative<Init>(*parse(std::vector<std::string_view>{"init"})), "init");
    check(std::holds_alternative<Update>(*parse(std::vector<std::string_view>{"update"})),
          "update");

    const auto models = parse(std::vector<std::string_view>{"models", "work"});
    check(models && std::get<Models>(*models).profile == "work", "models takes a profile");

    const auto run = run_of({"-p", "-m", "kimi", "fix", "the", "flaky", "test"});
    check(run.headless, "-p is headless");
    check(run.model == "kimi", "-m sets the model");
    check(run.prompt == "fix the flaky test", "positional words join into one prompt");

    check(run_of({"-c"}).resume == "last", "-c resumes the last session");
    check(run_of({"--", "-v", "is", "a", "word"}).prompt == "-v is a word", "-- ends flags");
    check(run_of({"-w", "wt1"}).worktree == "wt1", "-w sets the worktree");
    check(run_of({"-r"}).resume == "pick", "-r alone opens the picker");
    check(run_of({"-r", "2"}).resume == "2", "-r 2 picks the second latest");
    const auto resumed = run_of({"-r", "add", "tests"});
    check(resumed.resume == "pick" && resumed.prompt == "add tests",
          "-r does not eat a prompt word");

    if (failures == 0) {
        std::println("cli: all checks passed");
    }
    return failures == 0 ? 0 : 1;
}
