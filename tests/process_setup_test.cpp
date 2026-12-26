#include "support/process_state.hpp"
#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#if defined(__SANITIZE_ADDRESS__)
#define LOL_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define LOL_ASAN 1
#endif
#endif

#ifdef LOL_ASAN
// Part of the sanitizers' interface; GCC ships no header that declares it.
extern "C" void __sanitizer_purge_allocator(); // NOLINT(bugprone-reserved-identifier)
#endif

extern char** environ;

namespace {

// The same git for everybody: not the hooks, signing or ignore file of who runs the tests, not the
// GIT_DIR of a git that runs them (a hook, `git bisect run`), and no repository above the temp
// directory (with TMPDIR in a checkout, that checkout got a test's worktree).
void git_of_nobody() {
    const auto temp = std::filesystem::canonical(std::filesystem::temp_directory_path());
    std::vector<std::string> names;
    for (char** e = environ; *e != nullptr; ++e) {
        if (const std::string_view entry{*e}; entry.starts_with("GIT_")) {
            names.emplace_back(entry.substr(0, entry.find('=')));
        }
    }
    // NOLINTBEGIN(concurrency-mt-unsafe): no test runs yet, so no thread
    for (const auto& name : names) {
        ::unsetenv(name.c_str());
    }
    ::setenv("GIT_CONFIG_GLOBAL", "/dev/null", 1);
    ::setenv("GIT_CONFIG_NOSYSTEM", "1", 1);
    ::setenv("GIT_CEILING_DIRECTORIES", temp.c_str(), 1);
    // NOLINTEND(concurrency-mt-unsafe)
}

class SetUp : public Catch::EventListenerBase {
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting(const Catch::TestRunInfo& /*run*/) override {
        // As lol starts (app::harden_process): a write to a program or a peer that is gone is an
        // error code. Else it ends the whole shard, whose other cases then never ran.
        (void)std::signal(SIGPIPE, SIG_IGN);
        git_of_nobody();
    }

#ifdef LOL_ASAN
    // ASan keeps up to 256 MB of freed blocks to find a late use of one, and fork() copies the page
    // tables of them all. The gate runs a hundred cases in one process: soon each of the thousands
    // of git runs took 100 ms to start, and not 20. A case still gets the whole 256 MB, as in a
    // process of its own; what it no longer pays for is what the cases before it freed.
    void testCasePartialEnded(const Catch::TestCaseStats& /*stats*/,
                              std::uint64_t /*part*/) override {
        __sanitizer_purge_allocator();
    }
#endif
};

} // namespace

CATCH_REGISTER_LISTENER(SetUp)

TEST_CASE("tests: git is the same whoever runs them, and wherever", "[os]") {
    const lol::test::TempDir dir;
    // By the environment: an apostrophe in the path would end the quotes of a command line.
    const lol::test::ScopedEnv here{{"HERE", dir.path().c_str()}};
    const auto said = [&dir](const std::string& command) {
        const auto line = std::format("cd \"$HERE\" && {{ {}; }} > said 2>&1", command);
        REQUIRE(std::system(line.c_str()) == 0); // NOLINT(concurrency-mt-unsafe): one thread here
        std::ifstream in(dir / "said");
        return std::string{std::istreambuf_iterator<char>(in), {}};
    };
    CHECK(said("git config --list").empty());
    CHECK(said("env | grep '^GIT_' | sort") ==
          std::format("GIT_CEILING_DIRECTORIES={}\nGIT_CONFIG_GLOBAL=/dev/null\n"
                      "GIT_CONFIG_NOSYSTEM=1\n",
                      dir.path().parent_path().string()));
}
