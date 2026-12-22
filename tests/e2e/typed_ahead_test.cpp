// What is typed before lol's prompt is there belongs to lol.
#include "support/lol.hpp"
#include "support/repl.hpp"

#include <catch2/catch_test_macros.hpp>

#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

// lol behind a shell that lets go of the terminal only once `keys` are in it.
std::expected<Child, std::string> with_keys_waiting(Repl& repl, std::string_view keys) {
    auto child = Child::spawn(
        {.argv = {"/bin/sh",
                  "-c",
                  std::format("echo SHELL-READY; while [ ! -e go ]; do sleep 0.05; done; exec '{}'",
                              lol_binary().string())},
         .cwd = repl.root(),
         .env = repl.world().env(/*terminal=*/true),
         .stdin_data = {},
         .pty = true});
    if (child && child->wait_for_output("SHELL-READY", 60s) && child->write(keys)) {
        // What the terminal echoes, it has.
        const auto last = keys.substr(keys.find_last_of("\r ") + 1);
        (void)child->wait_for_output(last.substr(0, last.find('\t')), 60s);
    }
    std::ofstream(repl.root() / "go") << "";
    return child;
}

} // namespace

TEST_CASE("e2e: a line entered before lol took the terminal is sent, and the next one kept",
          "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Say{report("BUILT")}}, {Say{report("BUILT-ON")}}});
    model.judge({ScriptedModel::met(), ScriptedModel::met()});
    Repl repl{model};
    auto child = with_keys_waiting(repl, "FIRST-LINE fix it\rSECOND-LI");
    REQUIRE(child.has_value());
    REQUIRE(child->wait_for_output("\x1b]2;✓ lol", 60s));
    INFO(child->out());
    REQUIRE_FALSE(repl.asked().empty());
    CHECK(repl.asked_with("FIRST-LINE fix it") > 0);
    CHECK(repl.asked_with("SECOND-LI") == 0); // still on the prompt: nobody sent it
    REQUIRE(child->write("NE\r"));
    CHECK(child->wait_for_output("BUILT-ON", 60s));
    CHECK(repl.asked_with("SECOND-LINE") > 0);
}

TEST_CASE("e2e: a Tab typed before the prompt completes", "[e2e]") {
    Repl repl{ScriptedModel{"claude-e2e-1"}};
    std::ofstream(repl.root() / "alpha-notes.txt") << "";
    auto child = with_keys_waiting(repl, "read @alpha\t");
    REQUIRE(child.has_value());
    const bool completed = child->wait_for_output("alpha-notes.txt", 60s);
    INFO(child->out());
    CHECK(completed);
}
