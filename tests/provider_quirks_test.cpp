#include "lol/provider/endpoint.hpp"
#include "lol/provider/quirks.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using namespace lol::provider;

TEST_CASE("learn_from_400 ignores errors that are not about a parameter", "[provider][quirks]") {
    Quirks q = quirks_for_host("api.openai.com");
    const Quirks before = q;
    CHECK_FALSE(learn_from_400("prompt is too long: 210000 tokens > 200000 maximum", q));
    CHECK_FALSE(learn_from_400("max_tokens: 100000 > 8192, which is the maximum allowed", q));
    CHECK_FALSE(learn_from_400("", q));
    CHECK(q == before);
}

TEST_CASE("learn_from_400 flips the flag the body names", "[provider][quirks]") {
    struct Case {
        const char* body;
        Quirks start;
        Quirks want;
    };

    Quirks generic;
    Quirks openai = quirks_for_host("api.openai.com");
    Quirks openrouter = quirks_for_host("openrouter.ai");
    Quirks zai = quirks_for_host("api.z.ai");

    auto max_completion = generic;
    max_completion.max_tokens_field = MaxTokensField::max_completion_tokens;
    auto no_stream_usage = generic;
    no_stream_usage.usage_in_streaming = false;
    auto no_developer = openai;
    no_developer.developer_role = false;
    auto no_cache_key = openai;
    no_cache_key.prompt_cache_key = false;
    auto no_effort = generic;
    no_effort.thinking = ThinkingFormat::none;
    auto no_or_reasoning = openrouter;
    no_or_reasoning.thinking = ThinkingFormat::none;
    auto no_replay = zai;
    no_replay.replay_reasoning = false;
    auto back_to_max_tokens = openai;
    back_to_max_tokens.max_tokens_field = MaxTokensField::max_tokens;

    const auto c = GENERATE_COPY(
        Case{"Unsupported parameter: 'max_tokens' is not supported with this model. Use "
             "'max_completion_tokens' instead.",
             generic,
             max_completion},
        Case{"Unrecognized request argument supplied: max_completion_tokens",
             openai,
             back_to_max_tokens},
        Case{"extra fields not permitted: stream_options", generic, no_stream_usage},
        Case{"Invalid value: 'developer'. Supported values are: 'system', 'user'",
             openai,
             no_developer},
        Case{"Unknown parameter: 'prompt_cache_key'.", openai, no_cache_key},
        Case{"Unrecognized request argument supplied: reasoning_effort", generic, no_effort},
        Case{"reasoning is not supported for this model", openrouter, no_or_reasoning},
        Case{"Invalid request: reasoning_content is not allowed in messages", zai, no_replay});
    Quirks q = c.start;
    CAPTURE(c.body);
    CHECK(learn_from_400(c.body, q));
    CHECK(q == c.want);
    CHECK_FALSE(learn_from_400(c.body, q)); // a second time changes nothing: no retry loop
}

TEST_CASE("host defaults", "[provider][quirks]") {
    const Quirks generic;
    CHECK(quirks_for_host("llm.example.com") == generic);

    const auto openai = quirks_for_host("api.openai.com");
    CHECK(openai.max_tokens_field == MaxTokensField::max_completion_tokens);
    CHECK(openai.developer_role);
    CHECK(openai.prompt_cache_key);

    const auto openrouter = quirks_for_host("openrouter.ai");
    CHECK(openrouter.thinking == ThinkingFormat::openrouter);
    CHECK(openrouter.require_parameters);
    CHECK(openrouter.claude_cache_control);

    for (const auto* host : {"api.z.ai", "open.bigmodel.cn", "api.deepseek.com"}) {
        CAPTURE(host);
        const auto q = quirks_for_host(host);
        CHECK(q.thinking == ThinkingFormat::thinking_object);
        CHECK(q.replay_reasoning);
    }
    CHECK(quirks_for_host("api.moonshot.ai").replay_reasoning);
    CHECK(quirks_for_host("dashscope-intl.aliyuncs.com").thinking == ThinkingFormat::qwen);
    for (const auto* host : {"localhost", "127.0.0.1", "::1"}) {
        CAPTURE(host);
        const auto q = quirks_for_host(host);
        CHECK_FALSE(q.mid_convo_system);
        CHECK(q.thinking == ThinkingFormat::none);
    }
    // A look-alike suffix is not the host.
    CHECK(quirks_for_host("notopenrouter.ai") == generic);
}

TEST_CASE("quirks JSON: bad values are refused, missing fields keep the base",
          "[provider][quirks]") {
    const Quirks base = quirks_for_host("openrouter.ai");
    CHECK_FALSE(quirks_from_json(boost::json::parse("[]"), base).has_value());
    CHECK_FALSE(
        quirks_from_json(boost::json::parse(R"({"thinking":"telepathy"})"), base).has_value());
    CHECK(quirks_from_json(boost::json::parse("{}"), base) == base);

    Quirks changed = base;
    changed.usage_in_streaming = false;
    changed.max_tokens_field = MaxTokensField::max_completion_tokens;
    changed.thinking = ThinkingFormat::qwen;
    CHECK(quirks_from_json(to_json(changed), Quirks{}) == changed);
}

TEST_CASE("endpoint URL helpers", "[provider][endpoint]") {
    CHECK(host_of("https://API.Z.ai:443/api/x") == "api.z.ai");
    CHECK(host_of("http://user:pw@localhost:8000/v1") == "localhost");
    CHECK(host_of("http://[::1]:8000/v1") == "::1");
    CHECK(host_of("openrouter.ai/api/v1") == "openrouter.ai");

    CHECK(api_root("https://openrouter.ai/api/v1") == "https://openrouter.ai/api/v1");
    CHECK(api_root("https://api.z.ai/api/coding/paas/v4/") ==
          "https://api.z.ai/api/coding/paas/v4");
    CHECK(api_root("https://router.example.com") == "https://router.example.com/v1");
    CHECK(api_root("https://api.z.ai/api/anthropic") == "https://api.z.ai/api/anthropic/v1");
    CHECK(api_root("https://x.example/vision") == "https://x.example/vision/v1");

    CHECK(dialect_from_string("openai-responses") == Dialect::openai_responses);
    CHECK_FALSE(dialect_from_string("gemini").has_value());
    CHECK(to_string(Dialect::anthropic) == "anthropic");

    const auto a = auth_headers(Dialect::anthropic, "k");
    REQUIRE(a.size() == 2);
    CHECK(a[0].name == "x-api-key");
    CHECK(a[1].value == "2023-06-01");
    CHECK(auth_headers(Dialect::openai_chat, "k").front().value == "Bearer k");
}

TEST_CASE("endpoint: plain http is refused except to a local model", "[provider][endpoint]") {
    const auto at = [](std::string base) {
        return check_endpoint(Endpoint{.name = "p", .base_url = std::move(base), .key = "k"});
    };
    const auto remote = at("http://llm.example.test/v1");
    REQUIRE_FALSE(remote.has_value());
    CHECK(remote.error().kind == ErrorKind::config);
    CHECK_FALSE(at("ftp://llm.example.test").has_value());
    CHECK(at("https://llm.example.test/v1").has_value());
    CHECK(at("http://localhost:8000/v1").has_value());
    CHECK(at("http://127.0.0.1:8000/v1").has_value());
    CHECK(at("http://[::1]:8000/v1").has_value());
}

TEST_CASE("endpoint: API paths keep the base query; cache identities drop credentials",
          "[provider][endpoint]") {
    CHECK(api_url("https://x.example.test/v1?api-version=1", "/chat/completions") ==
          "https://x.example.test/v1/chat/completions?api-version=1");
    CHECK(api_url("https://x.example.test/openai#frag", "/models") ==
          "https://x.example.test/openai/v1/models");
    CHECK(api_url("https://x.example.test/v1/", "/models") == "https://x.example.test/v1/models");

    CHECK(endpoint_identity("https://user:secret@example.com/v1/?key=secret#f") ==
          "https://example.com/v1");
    CHECK(endpoint_identity("https://x.example.test") == "https://x.example.test");
}

TEST_CASE("quirks: a value error never switches the token field; require_parameters stays",
          "[provider][quirks]") {
    auto openai = quirks_for_host("api.openai.com");
    const auto before = openai;
    CHECK_FALSE(learn_from_400(R"({"error":{"message":"Invalid value for 'max_completion_tokens': )"
                               R"(must be at least 1","type":"invalid_request_error"}})",
                               openai));
    CHECK(openai == before);

    auto openrouter = quirks_for_host("openrouter.ai");
    CHECK_FALSE(learn_from_400("unsupported parameter: require_parameters", openrouter));
    CHECK(openrouter.require_parameters);
}
