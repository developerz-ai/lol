// Thinking in the Anthropic format: the form per model (NP1) and the 400s about it (NP2, RT10).

#include "lol/provider/catalog.hpp"
#include "lol/provider/dialect.hpp"
#include "lol/provider/provider.hpp"

#include "support/provider_fakes.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using namespace lol::provider;
using namespace lol::provider::testing;

namespace {

Endpoint anthropic(std::string base = "https://api.anthropic.com") {
    return Endpoint{
        .name = "anthropic", .base_url = base, .key = "k", .dialect = Dialect::anthropic};
}

Request thinking(std::string model, Reasoning reasoning = Reasoning::high) {
    return Request{.model = std::move(model),
                   .messages = {Message{.parts = {Text{"hi"}}}},
                   .max_tokens = 32000,
                   .reasoning = reasoning};
}

boost::json::object body_of(const lol::net::Request& r) {
    return boost::json::parse(r.body).as_object();
}

} // namespace

TEST_CASE("thinking form: by the model's name", "[provider][thinking]") {
    struct Case {
        std::string_view model;
        ThinkingForm form;
    };

    const auto c = GENERATE(Case{"claude-opus-5-5", ThinkingForm::adaptive},
                            Case{"claude-fable-5-2", ThinkingForm::adaptive},
                            Case{"claude-opus-4-7", ThinkingForm::adaptive},
                            Case{"claude-sonnet-4-6", ThinkingForm::adaptive},
                            Case{"anthropic/claude-sonnet-4.6", ThinkingForm::adaptive},
                            Case{"Claude-Opus-4-8-20261001", ThinkingForm::adaptive},
                            Case{"claude-mythos-preview", ThinkingForm::adaptive},
                            Case{"claude-sonnet-4-5", ThinkingForm::budget},
                            Case{"claude-haiku-4-5-20251001", ThinkingForm::budget},
                            Case{"claude-opus-4-20250514", ThinkingForm::budget},
                            Case{"claude-opus-4-1", ThinkingForm::budget},
                            Case{"claude-3-7-sonnet-latest", ThinkingForm::budget},
                            Case{"glm-5.4", ThinkingForm::budget},
                            Case{"deepseek-v4", ThinkingForm::budget});
    INFO(c.model);
    CHECK(thinking_form_for(c.model) == c.form);
}

TEST_CASE("thinking form: golden request for each form, GLM unchanged", "[provider][thinking]") {
    const auto adaptive = body_of(encode_anthropic(anthropic(), thinking("claude-opus-5-5")));
    CHECK(adaptive.at("thinking") == boost::json::parse(R"({"type":"adaptive"})"));
    CHECK(adaptive.at("output_config") == boost::json::parse(R"({"effort":"high"})"));

    const auto budget = body_of(encode_anthropic(anthropic(), thinking("claude-sonnet-4-5")));
    CHECK(budget.at("thinking") ==
          boost::json::parse(R"({"type":"enabled","budget_tokens":24576})"));
    CHECK_FALSE(budget.contains("output_config"));

    const auto glm = body_of(encode_anthropic(anthropic("https://api.z.ai/api/anthropic"),
                                              thinking("glm-5.4", Reasoning::medium)));
    CHECK(glm.at("thinking") == boost::json::parse(R"({"type":"enabled","budget_tokens":8192})"));
    CHECK_FALSE(glm.contains("output_config"));

    // Off sends neither: "disabled" is refused by the models that always think.
    const auto off =
        body_of(encode_anthropic(anthropic(), thinking("claude-opus-5-5", Reasoning::off)));
    CHECK_FALSE(off.contains("thinking"));
    CHECK_FALSE(off.contains("output_config"));

    // To one the list says can think, it is the least there is: said nothing, Claude 5 and later
    // think at their own medium or high, and GLM at its dearest.
    auto pulse = thinking("claude-opus-5-5", Reasoning::off);
    pulse.reasons = true;
    const auto least = body_of(encode_anthropic(anthropic(), pulse));
    CHECK_FALSE(least.contains("thinking"));
    CHECK(least.at("output_config") == boost::json::parse(R"({"effort":"low"})"));
    pulse.model = "glm-5.4";
    CHECK(body_of(encode_anthropic(anthropic(), pulse)).at("thinking") ==
          boost::json::parse(R"({"type":"enabled","budget_tokens":2048})"));
    pulse.model = "claude-haiku-4-5"; // does not think unless asked to
    CHECK_FALSE(body_of(encode_anthropic(anthropic(), pulse)).contains("thinking"));
}

TEST_CASE("thinking form: a 400 wins over the list, the list over the name",
          "[provider][thinking]") {
    auto request = thinking("router-alias");
    CHECK(thinking_form(anthropic(), request) == ThinkingForm::budget);
    request.thinking_form = ThinkingForm::adaptive;
    CHECK(thinking_form(anthropic(), request) == ThinkingForm::adaptive);
    auto learned = anthropic();
    learned.thinking = ThinkingForm::budget;
    CHECK(thinking_form(learned, request) == ThinkingForm::budget);
}

TEST_CASE("thinking form: a 400 naming the other form re-sends once, remembered per model",
          "[provider][thinking]") {
    // The list was wrong about the model; the vendor's 400 (the strict fake's, its real words)
    // names the form it takes.
    struct Case {
        std::string_view model;
        ThinkingForm listed;
        const char* resent;
    };

    const auto c = GENERATE(Case{"claude-opus-4-7", ThinkingForm::budget, "adaptive"},
                            Case{"claude-sonnet-4-5", ThinkingForm::adaptive, "enabled"});
    INFO(c.model);
    FakeTransport transport;
    MemoryKv kv;
    transport.push_fixture("anthropic/text.sse");
    Provider p(anthropic(), {.transport = transport, .cache = &kv});
    auto request = thinking(std::string{c.model});
    request.thinking_form = c.listed;
    RecordingSink sink;
    const auto r = run(p.stream(request, sink));
    REQUIRE(r.has_value());
    REQUIRE(transport.requests.size() == 2);
    CHECK(body_of(transport.requests[1]).at("thinking").at("type") == c.resent);

    // The next Provider for this host sends the learned form at once; another model is untouched.
    FakeTransport later;
    later.push_fixture("anthropic/text.sse");
    later.push_fixture("anthropic/text.sse");
    Provider again(anthropic(), {.transport = later, .cache = &kv});
    REQUIRE(run(again.stream(request, sink)).has_value()); // the learned form beats the list
    CHECK(body_of(later.requests[0]).at("thinking").at("type") == c.resent);
    REQUIRE(run(again.stream(thinking("claude-opus-4-1"), sink)).has_value());
    CHECK(body_of(later.requests[1]).at("thinking").at("type") == "enabled");
}

TEST_CASE("thinking form: the vendors' 400s name the other form", "[provider][thinking]") {
    const auto body = [](std::string_view name) { return fixture(name).body; };
    CHECK(thinking_form_from_400(body("anthropic/400-thinking-enabled.http"),
                                 ThinkingForm::budget) == ThinkingForm::adaptive);
    CHECK(thinking_form_from_400(body("anthropic/400-thinking-adaptive.http"),
                                 ThinkingForm::adaptive) == ThinkingForm::budget);
    CHECK_FALSE(thinking_form_from_400(body("anthropic/400-thinking-enabled.http"),
                                       ThinkingForm::adaptive));
    CHECK_FALSE(
        thinking_form_from_400(body("anthropic/400-thinking-bound.http"), ThinkingForm::adaptive));
}

TEST_CASE("thinking form: a second refusal is returned, not looped", "[provider][thinking]") {
    FakeTransport transport;
    // A gateway that refuses `enabled` for a 4.5 model, whose vendor refuses `adaptive`.
    transport.push_fixture("anthropic/400-thinking-enabled.http");
    transport.push_fixture("anthropic/text.sse");
    Provider p(anthropic(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(thinking("claude-sonnet-4-5"), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().status == 400);
    CHECK(transport.requests.size() == 2);
}

TEST_CASE("thinking refused: bound or invalid signature is the caller's to strip",
          "[provider][thinking]") {
    for (const auto* fixture :
         {"anthropic/400-thinking-bound.http", "anthropic/400-thinking-signature.http"}) {
        INFO(fixture);
        FakeTransport transport;
        transport.push_fixture(fixture);
        Provider p(anthropic(), {.transport = transport});
        RecordingSink sink;
        const auto r = run(p.stream(thinking("claude-opus-5-5"), sink));
        REQUIRE_FALSE(r.has_value());
        CHECK(transport.requests.size() == 1); // the provider cannot fix the history: no re-send
        CHECK(refuses_thinking(r.error()));
        CHECK_FALSE(can_fail_over(r.error()));
    }
    FakeTransport transport;
    transport.push_fixture("router/400-context.http");
    Provider p(anthropic(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(thinking("claude-opus-5-5"), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK_FALSE(refuses_thinking(r.error()));
    CHECK_FALSE(refuses_thinking(
        Error{.kind = ErrorKind::http, .status = 500, .body = "invalid signature"}));
}

TEST_CASE("model list: Anthropic's capabilities say the thinking form", "[provider][thinking]") {
    const auto list = parse_model_list(R"({"data":[
      {"type":"model","id":"claude-opus-5-5","max_input_tokens":1000000,"max_tokens":128000,
       "capabilities":{"thinking":{"supported":true,"types":{"enabled":{"supported":false},
                                                             "adaptive":{"supported":true}}}}},
      {"type":"model","id":"claude-sonnet-4-5",
       "capabilities":{"thinking":{"supported":true,"types":{"enabled":{"supported":true},
                                                             "adaptive":{"supported":false}}}}},
      {"type":"model","id":"plain"}]})");
    REQUIRE(list);
    REQUIRE(list->size() == 3);
    CHECK((*list)[0].thinking_form == ThinkingForm::adaptive);
    CHECK((*list)[0].reasoning == true);
    CHECK((*list)[1].thinking_form == ThinkingForm::budget);
    CHECK_FALSE((*list)[2].thinking_form);
    // Kept through the catalog's cache.
    CHECK(must(model_from_json(to_json((*list)[0]))).thinking_form == ThinkingForm::adaptive);
}

TEST_CASE("thinking: a level over high that is refused is high from then on",
          "[provider][thinking]") {
    FakeTransport transport;
    transport.push(
        response(400,
                 R"({"type":"error","error":{"type":"invalid_request_error",)"
                 R"("message":"output_config.effort: 'max' is not supported by this model"}})",
                 {{"content-type", "application/json"}}));
    transport.push_fixture("anthropic/text.sse");
    transport.push_fixture("anthropic/text.sse");
    Provider p(anthropic("https://gateway.example.test/anthropic"), {.transport = transport});
    const auto request = thinking("claude-opus-5-5", Reasoning::max);
    RecordingSink sink;
    REQUIRE(run(p.stream(request, sink)).has_value());
    REQUIRE(run(p.stream(request, sink)).has_value());
    REQUIRE(transport.requests.size() == 3);
    CHECK(transport.requests[0].body.contains(R"("effort":"max")"));
    CHECK(transport.requests[1].body.contains(R"("effort":"high")"));
    CHECK(transport.requests[2].body.contains(R"("effort":"high")"));
}

TEST_CASE("thinking: as a budget each level is more than the last, with room for the answer",
          "[provider][thinking]") {
    std::int64_t last = 0;
    for (const auto level :
         {Reasoning::low, Reasoning::medium, Reasoning::high, Reasoning::xhigh, Reasoning::max}) {
        auto request = thinking("glm-5.4", level);
        request.max_tokens = 32'000;
        const auto body = boost::json::parse(
            encode_anthropic(anthropic("https://gateway.example.test/anthropic"), request).body);
        const auto budget = body.at("thinking").at("budget_tokens").to_number<std::int64_t>();
        CHECK(budget > last);
        CHECK(budget <= 28'000);
        last = budget;
    }
    // Failure first: of a reply of 16k, `xhigh` was less than `high`.
    for (const std::int64_t reply : {2'048, 8'192, 16'384, 24'000, 30'000, 64'000}) {
        std::int64_t before = 0;
        for (const auto level : {Reasoning::high, Reasoning::xhigh, Reasoning::max}) {
            auto request = thinking("glm-5.4", level);
            request.max_tokens = reply;
            const auto body = boost::json::parse(
                encode_anthropic(anthropic("https://gateway.example.test/anthropic"), request)
                    .body);
            const auto budget = body.at("thinking").at("budget_tokens").to_number<std::int64_t>();
            INFO(reply);
            CHECK(budget >= before);
            CHECK(budget <= reply - 1'024);
            before = budget;
        }
    }
}

TEST_CASE("cache ttl: a host that refuses it gets five-minute marks from then on",
          "[provider][thinking]") {
    FakeTransport transport;
    transport.push(
        response(400,
                 R"({"type":"error","error":{"type":"invalid_request_error",)"
                 R"("message":"system.0.cache_control.ttl: Extra inputs are not permitted"}})",
                 {{"content-type", "application/json"}}));
    transport.push_fixture("anthropic/text.sse");
    transport.push_fixture("anthropic/text.sse");
    Provider p(anthropic("https://gateway.example.test/anthropic"), {.transport = transport});
    auto request = thinking("claude-opus-5-5", Reasoning::off);
    request.system = "You are lol.";
    request.cache_hour = true;
    RecordingSink sink;
    REQUIRE(run(p.stream(request, sink)).has_value());
    REQUIRE(run(p.stream(request, sink)).has_value());
    REQUIRE(transport.requests.size() == 3);
    CHECK(transport.requests[0].body.contains(R"("ttl":"1h")"));
    CHECK_FALSE(transport.requests[1].body.contains("ttl"));
    CHECK_FALSE(transport.requests[2].body.contains("ttl"));
    CHECK(transport.requests[2].body.contains("cache_control"));
}

TEST_CASE("usage: the hour-long part of a cache write is read", "[provider][thinking]") {
    auto decoder = make_decoder(Dialect::anthropic);
    RecordingSink sink;
    Assembler assembler;

    struct Both final : EventSink {
        RecordingSink& a;
        Assembler& b;

        Both(RecordingSink& x, Assembler& y) : a(x), b(y) {}

        void on_event(const StreamEvent& e) override {
            a.on_event(e);
            b.on_event(e);
        }
    } both{sink, assembler};

    decoder->on_event(
        "message_start",
        R"({"type":"message_start","message":{"usage":{"input_tokens":3,"output_tokens":1,)"
        R"("cache_creation_input_tokens":1500,"cache_read_input_tokens":0,)"
        R"("cache_creation":{"ephemeral_5m_input_tokens":500,"ephemeral_1h_input_tokens":1000}}}})",
        both);
    CHECK(assembler.usage().cache_write == 1500);
    CHECK(assembler.usage().cache_write_hour == 1000);
}

TEST_CASE("thinking form: a refusal of `disabled` that recommends adaptive flips nothing",
          "[provider][thinking]") {
    constexpr std::string_view kDisabled =
        R"({"type":"error","error":{"type":"invalid_request_error","message":"\"thinking.type.disabled\" is not supported for this model. Use \"thinking.type.adaptive\" and to minimize thinking, set \"output_config.effort\" to \"low\"."}})";
    CHECK_FALSE(thinking_form_from_400(kDisabled, ThinkingForm::adaptive));
    CHECK_FALSE(thinking_form_from_400(kDisabled, ThinkingForm::budget));
}
