// A context overflow the provider reports inside a 2xx stream, not as a 400: the real decoder's
// error reaches the agent loop, which compacts and sends the request again.

#include "lol/agent/compact.hpp"
#include "lol/agent/loop.hpp"
#include "lol/provider/provider.hpp"

#include "support/agent_fakes.hpp"
#include "support/provider_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
namespace provider = lol::provider;

// The agent's Model over one real provider::Provider: what the hub does, without routing.
class OneProvider final : public Model {
public:
    explicit OneProvider(provider::Provider& p) : provider_(p) {}

    boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
    stream(const provider::Request& request, provider::EventSink& sink) override {
        co_return co_await provider_.stream(request, sink);
    }

private:
    provider::Provider& provider_;
};

} // namespace

TEST_CASE("overflow in-stream: the loop compacts and sends the request again",
          "[provider][agent][compact]") {
    provider::testing::FakeTransport transport;
    transport.push_fixture("anthropic/overflow.sse"); // the turn: too long, said mid-stream
    transport.push_fixture("anthropic/text.sse");     // the summary
    transport.push_fixture("anthropic/text.sse");     // the turn again, now it fits
    provider::Provider anthropic(provider::Endpoint{.name = "a",
                                                    .base_url = "https://api.anthropic.com",
                                                    .key = "k",
                                                    .dialect = provider::Dialect::anthropic},
                                 {.transport = transport});
    OneProvider model(anthropic);
    Compactor compactor{model, "claude-test", "Summarise the session."};
    FakeTools tools;
    RecordingObserver observer;
    TempDir dir;

    AgentSpec spec;
    spec.name = "main";
    spec.models = {"claude-test"};
    spec.system = "system";
    Services services{.model = model,
                      .tools = tools,
                      .observer = observer,
                      .cwd = dir.path(),
                      .scratch_dir = dir.path() / "tmp/lol",
                      .inbox = {},
                      .compactor = &compactor};
    const auto end = run_async([&](auto ex) {
        return [](auto ex2, AgentSpec s, Services with) -> boost::asio::awaitable<TurnEnd> {
            Agent agent(ex2, std::move(s), std::move(with));
            co_return co_await agent.run("hi");
        }(ex, spec, services);
    });
    CHECK(end.status == TurnEnd::Status::end_turn);
    CHECK(end.text == "Hello from lol.");
    REQUIRE(transport.requests.size() == 3); // the turn, the summary, the turn again
    CHECK(transport.requests[0].body.contains("\"hi\""));
    CHECK(transport.requests[1].body.contains("Summarise the session."));
}
