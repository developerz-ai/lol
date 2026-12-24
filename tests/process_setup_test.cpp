#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <csignal>
#include <cstdint>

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

namespace {

// As lol starts (app::harden_process): a write to a program or a peer that is gone is an error
// code. Else it ends the whole shard, whose other cases then never ran.
class AsLolStarts : public Catch::EventListenerBase {
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting(const Catch::TestRunInfo& /*run*/) override {
        (void)std::signal(SIGPIPE, SIG_IGN);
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

CATCH_REGISTER_LISTENER(AsLolStarts)
