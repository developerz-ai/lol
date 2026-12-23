#include "live_session.hpp"

#include "../../support/platform.hpp"
#include "child.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <span>
#include <utility>

namespace lol::e2e {

namespace {

void replace_env(std::span<const std::string> env) {
    test::clear_environment(); // before and after the Session's threads
    for (const auto& kv : env) {
        const auto eq = kv.find('=');
        // NOLINTNEXTLINE(concurrency-mt-unsafe): as above
        ::setenv(kv.substr(0, eq).c_str(), kv.substr(eq + 1).c_str(), 1);
    }
}

} // namespace

SealedEnv::SealedEnv(const LolWorld& world) : old_(inherited_env()) {
    replace_env(world.env());
}

SealedEnv::~SealedEnv() {
    replace_env(old_);
}

std::unique_ptr<app::Session>
open_session(const std::filesystem::path& cwd, agent::Observer* ui, cli::Run run) {
    auto session = app::Session::open(
        app::Launch{.run = std::move(run), .cwd = cwd, .pick = {}, .resume_id = {}}, ui);
    INFO((session ? std::string{} : session.error().message));
    REQUIRE(session.has_value());
    return std::move(*session);
}

} // namespace lol::e2e
