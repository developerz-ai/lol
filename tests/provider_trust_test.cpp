// What this machine says about certificates: a failure that no wait cures, and one that may pass.

#include "lol/provider/router.hpp"

#include "support/provider_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>
#include <vector>

using namespace lol::provider;
using namespace lol::provider::testing;
using lol::net::Code;

namespace {

const lol::net::Error kNoCa{.code = Code::trust,
                            .message = "cannot load CA certificates from '/no/ca.pem': No such "
                                       "file or directory",
                            .fix = "correct SSL_CERT_FILE, or unset it"};
const lol::net::Error kUnknown{.code = Code::tls,
                               .message = "TLS certificate of zai.example rejected: self-signed "
                                          "certificate",
                               .fix = "set SSL_CERT_FILE to the CA that signed it"};

Endpoint endpoint(std::string name) {
    return Endpoint{.name = std::move(name),
                    .base_url = "https://llm.example.test/v1",
                    .key = "k",
                    .dialect = Dialect::openai_chat};
}

struct World {
    FakeTransport transport;
    FakeClock clock;
    FuelGauge gauge;
    Provider zai{endpoint("zai"), {.transport = transport}};
    Provider spare{endpoint("spare"), {.transport = transport}};
    RecordingSink sink;

    std::expected<Message, Error> ask(std::vector<Target> targets) {
        auto router = Router::create(std::move(targets), {.clock = clock, .gauge = gauge});
        REQUIRE(router.has_value());
        return run(router->stream({.messages = {Message{.parts = {Text{"hi"}}}}}, sink));
    }
};

} // namespace

TEST_CASE("trust: what this machine rules out is asked once, and the error says what to do",
          "[provider][router]") {
    World w;
    w.transport.push(kNoCa);
    const auto r = w.ask({{&w.zai, "glm"}});
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::trust);
    CHECK(w.transport.requests.size() == 1);
    CHECK(w.clock.sleeps.empty());
    CHECK_FALSE(is_retryable(r.error())); // else a run whose provider worked waits for ever
    CHECK_FALSE(is_cut_off(r.error()));
    CHECK(fails_for_good(r.error()));
    CHECK(describe(r.error()) ==
          "zai/glm: cannot load CA certificates from '/no/ca.pem': No such file or directory "
          "(fix: correct SSL_CERT_FILE, or unset it)");
}

TEST_CASE("trust: a certificate nobody vouches for may be a login page, and is waited out",
          "[provider][router]") {
    World w;
    for (int i = 0; i < 5; ++i) {
        w.transport.push(kUnknown);
    }
    const auto r = w.ask({{&w.zai, "glm"}});
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::transport);
    CHECK(w.transport.requests.size() == 5);
    CHECK(is_retryable(r.error()));
    CHECK_FALSE(fails_for_good(r.error()));
    CHECK(describe(r.error()).ends_with("(fix: set SSL_CERT_FILE to the CA that signed it)"));
    CHECK(in_brief(r.error()) == kUnknown.message); // a wait's line: the reason alone
}

TEST_CASE("trust: a fallback at another host answers in the place of one that is ruled out",
          "[provider][router]") {
    World w;
    w.transport.push(kNoCa);
    w.transport.push_fixture("openrouter/text.sse");
    const auto r = w.ask({{&w.zai, "glm"}, {&w.spare, "glm"}});
    REQUIRE(r.has_value());
    CHECK(r->provider == "spare");
    CHECK(w.transport.requests.size() == 2);
    CHECK(w.clock.sleeps.empty());
}

TEST_CASE("trust: a fallback that is ruled out is no reason to give up on who may be back",
          "[provider][router]") {
    World w;
    for (int i = 0; i < 5; ++i) {
        w.transport.push(response(503, "busy"));
    }
    w.transport.push(kNoCa);
    const auto r = w.ask({{&w.zai, "glm"}, {&w.spare, "glm"}});
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().provider == "zai");
    CHECK(is_retryable(r.error()));
    REQUIRE(r.error().no_help.size() == 1);
    CHECK(r.error().no_help.front().fix == kNoCa.fix);
}

TEST_CASE("trust: when no host can be asked, what to do is said once", "[provider][router]") {
    World w;
    w.transport.push(kNoCa);
    w.transport.push(kNoCa);
    const auto r = w.ask({{&w.zai, "glm"}, {&w.spare, "glm"}});
    REQUIRE_FALSE(r.has_value());
    CHECK_FALSE(is_retryable(r.error()));
    CHECK(describe(r.error()) ==
          "zai/glm: " + kNoCa.message + " (fix: " + kNoCa.fix + "); spare/glm: " + kNoCa.message);
}
