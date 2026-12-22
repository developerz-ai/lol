#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <csignal>

namespace {

// As lol starts (app::harden_process): a write to a program or a peer that is gone is an error
// code. Else it ends the whole shard, whose other cases then never ran.
class AsLolStarts : public Catch::EventListenerBase {
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting(const Catch::TestRunInfo& /*run*/) override {
        (void)std::signal(SIGPIPE, SIG_IGN);
    }
};

} // namespace

CATCH_REGISTER_LISTENER(AsLolStarts)
