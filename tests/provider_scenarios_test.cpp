// Done-when of slice 05: every recorded stream of one scenario decodes to the same internal
// Message, whatever the dialect or provider, and whatever the read chunking.

#include "lol/provider/provider.hpp"

#include "support/provider_fakes.hpp"

#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <map>

using namespace lol::provider;
using namespace lol::provider::testing;

namespace {

struct Source {
    const char* dir;
    Dialect dialect;
};

constexpr std::array<Source, 6> kSources{{{"anthropic", Dialect::anthropic},
                                          {"openrouter", Dialect::openai_chat},
                                          {"zai", Dialect::openai_chat},
                                          {"deepseek", Dialect::openai_chat},
                                          {"vllm", Dialect::openai_chat},
                                          {"openai", Dialect::openai_responses}}};

// Ids, signatures and the producing endpoint legitimately differ per provider: map ids to their
// order of appearance and clear the rest before comparing.
Message normalized(Message m) {
    std::map<std::string, std::string> ids;
    for (auto& part : m.parts) {
        if (auto* call = std::get_if<ToolCall>(&part)) {
            call->id = ids.emplace(call->id, std::to_string(ids.size())).first->second;
        } else if (auto* thinking = std::get_if<Thinking>(&part)) {
            thinking->signature.clear();
        }
    }
    m.provider.clear();
    return m;
}

Message expected(std::string_view scenario) {
    if (scenario == "text") {
        return Message{.role = Role::assistant,
                       .parts = {Text{"Hello from lol."}},
                       .usage = {.in = 12, .out = 5, .cache_read = 100},
                       .stop = StopReason::end_turn};
    }
    if (scenario == "tool_call") {
        return Message{
            .role = Role::assistant,
            .parts = {Text{"Reading it."},
                      ToolCall{.id = "0", .name = "read", .args = {{"path", "src/main.cpp"}}}},
            .usage = {.in = 20, .out = 15},
            .stop = StopReason::tool_use};
    }
    if (scenario == "parallel_tool_calls") {
        return Message{
            .role = Role::assistant,
            .parts = {ToolCall{.id = "0", .name = "read", .args = {{"path", "a.txt"}}},
                      ToolCall{.id = "1", .name = "grep", .args = {{"pattern", "TODO"}}}},
            .usage = {.in = 30, .out = 25},
            .stop = StopReason::tool_use};
    }
    return Message{.role = Role::assistant,
                   .parts = {Thinking{.text = "Plan: answer briefly."}, Text{"42"}},
                   .usage = {.in = 10, .out = 8},
                   .stop = StopReason::end_turn};
}

} // namespace

TEST_CASE("every fixture of a scenario decodes to the same Message", "[provider][scenarios]") {
    const std::string scenario = GENERATE("text", "tool_call", "parallel_tool_calls", "thinking");
    const std::size_t chunk = GENERATE(Catch::Generators::as<std::size_t>{}, 1, 7, 64, 1 << 16);
    for (const auto& source : kSources) {
        CAPTURE(scenario, chunk, source.dir);
        FakeTransport transport;
        transport.chunk_size = chunk;
        transport.push_fixture(std::string{source.dir} + "/" + scenario + ".sse");
        Provider provider(Endpoint{.name = source.dir,
                                   .base_url = "https://example.test/v1",
                                   .key = "k",
                                   .dialect = source.dialect},
                          ProviderDeps{.transport = transport});
        RecordingSink sink;
        const auto got = run(provider.stream(
            Request{.model = "test-model", .messages = {Message{.parts = {Text{"hi"}}}}}, sink));
        REQUIRE(got.has_value());
        CHECK(got->provider == source.dir);
        CHECK(got->model == "test-model");
        auto want = expected(scenario);
        want.model = "test-model";
        const auto norm = normalized(*got);
        INFO(boost::json::serialize(to_json(norm)));
        CHECK(norm == want);
        CHECK_FALSE(sink.lines.empty());
    }
}
