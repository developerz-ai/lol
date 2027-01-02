#include "lol/provider/endpoint.hpp"
#include "lol/provider/quirks.hpp"

#include "support/provider_fakes.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <format>

using namespace lol::provider;

namespace {

// A request body that sent every parameter a 400 can refuse.
constexpr std::string_view kSentAll =
    R"({"max_tokens":1,"max_completion_tokens":1,"stream_options":{},"role":"developer",)"
    R"("prompt_cache_key":"k","prompt_cache_options":{},"reasoning_effort":"high","reasoning":{},)"
    R"("reasoning_content":"x","prompt_cache_breakpoint":{},)"
    R"("thinking":{},"enable_thinking":true,"cache_control":{}})";

} // namespace

TEST_CASE("learn_from_400 ignores errors that are not about a parameter", "[provider][quirks]") {
    Quirks q = quirks_for_host("api.openai.com");
    const Quirks before = q;
    CHECK_FALSE(learn_from_400("prompt is too long: 210000 tokens > 200000 maximum", kSentAll, q));
    CHECK_FALSE(
        learn_from_400("max_tokens: 100000 > 8192, which is the maximum allowed", kSentAll, q));
    CHECK_FALSE(learn_from_400("", kSentAll, q));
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
    no_cache_key.cache_options = false; // no later request sends one
    auto no_cache_options = openai;
    no_cache_options.cache_options = false;
    auto no_effort = generic;
    no_effort.thinking = ThinkingFormat::none;
    auto no_or_reasoning = openrouter;
    no_or_reasoning.thinking = ThinkingFormat::none;
    auto no_replay = zai;
    no_replay.replay_reasoning = false;
    auto replay = generic;
    replay.replay_reasoning = true;
    auto tools_with_history = generic;
    tools_with_history.tools_with_tool_history = true;
    auto result_name = generic;
    result_name.tool_result_name = true;
    auto bridge = generic;
    bridge.assistant_after_tool_result = true;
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
        Case{"Unknown parameter: 'prompt_cache_options'.", openai, no_cache_options},
        Case{"Unknown parameter: 'input[0].content[0].prompt_cache_breakpoint'.",
             openai,
             no_cache_options},
        Case{"Unrecognized request argument supplied: reasoning_effort", generic, no_effort},
        Case{"reasoning is not supported for this model", openrouter, no_or_reasoning},
        Case{"Invalid request: reasoning_content is not allowed in messages", zai, no_replay},
        Case{"Invalid request: reasoning_content must not be passed back", zai, no_replay},
        Case{"reasoning_content is not allowed when the thinking field is missing", zai, no_replay},
        // A gateway hides the vendor's host; the vendor's own words still ask for the reasoning.
        Case{"The `reasoning_content` in the thinking mode must be passed back to the API.",
             generic,
             replay},
        Case{"thinking is enabled but reasoning_content is missing in assistant tool call message "
             "at index 2",
             generic,
             replay},
        Case{"litellm.UnsupportedParamsError: Anthropic doesn't support tool calling without "
             "`tools=` param specified.",
             generic,
             tools_with_history},
        Case{"The toolConfig field must be defined when using toolUse and toolResult content "
             "blocks.",
             generic,
             tools_with_history},
        Case{"* GenerateContentRequest.contents[2].parts[0].function_response.name: Name cannot "
             "be empty.",
             generic,
             result_name},
        Case{"Unexpected role 'user' after role 'tool'", generic, bridge});
    Quirks q = c.start;
    CAPTURE(c.body);
    CHECK(learn_from_400(c.body, kSentAll, q));
    CHECK(q == c.want);
    // Asked for reasoning that is sent back already: then for the turns without any, once.
    if (c.want.replay_reasoning && !c.start.replay_reasoning) {
        CHECK(learn_from_400(c.body, kSentAll, q));
        CHECK(q.reasoning_on_every_turn);
    }
    CHECK_FALSE(learn_from_400(c.body, kSentAll, q)); // nothing left to learn: no retry loop
}

TEST_CASE("learn_from_400 learns nothing from a parameter lol did not send", "[provider][quirks]") {
    struct Case {
        std::string_view body;
        std::string_view sent;
    };

    const auto c = GENERATE(
        // A gateway's 400 about its own upstream's parameter, which lol never sent.
        Case{"Unsupported parameter: 'max_tokens' is not supported with this model.",
             R"({"max_completion_tokens":1})"},
        Case{"extra fields not permitted: stream_options", R"({"max_tokens":1})"},
        Case{"Unknown parameter: 'prompt_cache_key'.", R"({"model":"m"})"},
        Case{"Unrecognized request argument supplied: reasoning_effort", R"({"model":"m"})"},
        Case{"cache_control is not supported on this model", R"({"model":"m"})"},
        Case{"Invalid value: 'developer'.", R"({"role":"system"})"});
    INFO(c.body);
    for (Quirks q :
         {Quirks{}, quirks_for_host("api.openai.com"), quirks_for_host("openrouter.ai")}) {
        const Quirks before = q;
        CHECK_FALSE(learn_from_400(c.body, c.sent, q));
        CHECK(q == before);
    }
}

TEST_CASE("learn_from_400 never turns replay off when the body asks for the reasoning",
          "[provider][quirks]") {
    Quirks q = quirks_for_host("api.deepseek.com");
    const Quirks before = q;
    CHECK_FALSE(learn_from_400(
        R"({"error":{"message":"The `reasoning_content` in the thinking mode must be passed back )"
        R"(to the API.","type":"invalid_request_error"}})",
        kSentAll,
        q));
    CHECK(q == before);
}

TEST_CASE("the GPT models that charge for what they write to the cache", "[provider][quirks]") {
    for (const auto* model :
         {"gpt-5.6", "gpt-5.6-sol", "openai/gpt-6-luna", "gpt-6.2-sol", "gpt-10"}) {
        CAPTURE(model);
        CHECK(pays_to_cache(model));
    }
    for (const auto* model : {"gpt-5",
                              "gpt-5.4",
                              "gpt-4o",
                              "openai/gpt-oss-120b",
                              "gpt-",
                              "claude-opus-5-5",
                              "o3",
                              ""}) {
        CAPTURE(model);
        CHECK_FALSE(pays_to_cache(model));
    }
}

TEST_CASE("host defaults", "[provider][quirks]") {
    const Quirks generic;
    CHECK(quirks_for_host("llm.example.com") == generic);

    const auto openai = quirks_for_host("api.openai.com");
    CHECK(openai.max_tokens_field == MaxTokensField::max_completion_tokens);
    CHECK(openai.developer_role);
    CHECK(openai.prompt_cache_key);

    // Only there is it documented that a request without a reply keeps the cache.
    CHECK(quirks_for_host("api.anthropic.com").keep_warm);
    CHECK_FALSE(generic.keep_warm);

    const auto openrouter = quirks_for_host("openrouter.ai");
    CHECK_FALSE(openrouter.keep_warm);
    CHECK(openrouter.thinking == ThinkingFormat::openrouter);
    CHECK(openrouter.require_parameters);
    CHECK(openrouter.cache_marks);
    CHECK(openrouter.reasoning_details);
    CHECK(openrouter.billed_cost);
    CHECK_FALSE(generic.billed_cost); // `cost` elsewhere is in a unit nobody documented

    for (const auto* host : {"api.z.ai", "open.bigmodel.cn", "api.deepseek.com"}) {
        CAPTURE(host);
        const auto q = quirks_for_host(host);
        CHECK(q.thinking == ThinkingFormat::thinking_object);
        CHECK(q.efforts == Efforts::low_high);
        CHECK(q.replay_reasoning);
    }
    CHECK(quirks_for_host("api.z.ai").keep_thinking);
    CHECK_FALSE(quirks_for_host("api.deepseek.com").keep_thinking); // z.ai's own parameter
    CHECK(quirks_for_host("api.deepseek.com").reasoning_on_every_turn);
    const auto kimi = quirks_for_host("api.moonshot.ai");
    CHECK(kimi.replay_reasoning);
    CHECK(kimi.thinking == ThinkingFormat::openai); // unsaid, Kimi thinks at its dearest
    CHECK(kimi.efforts == Efforts::low_high);
    CHECK(quirks_for_host("dashscope-intl.aliyuncs.com").thinking == ThinkingFormat::qwen);
    CHECK(quirks_for_host("dashscope-intl.aliyuncs.com").cache_marks);
    for (const auto* host : {"localhost", "127.0.0.1", "::1"}) {
        CAPTURE(host);
        const auto q = quirks_for_host(host);
        CHECK_FALSE(q.mid_convo_system);
        CHECK(q.thinking == ThinkingFormat::none);
    }
    // A look-alike suffix is not the host.
    CHECK(quirks_for_host("notopenrouter.ai") == generic);
}

TEST_CASE("behind a gateway the quirks are those of the vendor that serves the model",
          "[provider][quirks]") {
    struct Case {
        const char* model;
        Efforts efforts;
        bool replays;
        bool every_turn;
        bool marks;
    };

    const auto c = GENERATE(
        Case{"glm-5.4", Efforts::low_high, true, false, false},
        Case{"zai/GLM-5.3", Efforts::low_high, true, false, false},
        Case{"deepseek-flash", Efforts::low_high, true, true, false},
        Case{"moonshotai/kimi-k3.1-pro", Efforts::low_high, true, true, false},
        Case{"MiniMax-M4", Efforts::low_medium_high, true, false, false},
        Case{"claude-sonnet-5-5", Efforts::low_medium_high, false, false, true},
        Case{"qwen3.8-max", Efforts::low_medium_high, false, false, true},
        Case{"gpt-6.2-sol", Efforts::low_medium_high, false, false, false}); // the generic set
    CAPTURE(c.model);
    const auto q = quirks_for_model({}, "router.example.com", c.model);
    CHECK(q.efforts == c.efforts);
    CHECK(q.replay_reasoning == c.replays);
    CHECK(q.reasoning_on_every_turn == c.every_turn);
    CHECK(q.cache_marks == c.marks);
    CHECK(q.thinking == ThinkingFormat::openai); // the one spelling every relay knows
}

TEST_CASE("a GLM that always thinks is told its least level for off, on any host",
          "[provider][quirks]") {
    for (const auto* host : {"api.z.ai", "openrouter.ai", "router.example.com"}) {
        CAPTURE(host);
        for (const auto* model : {"glm-5.4", "z-ai/GLM-5.3-Flash"}) {
            CAPTURE(model);
            const auto q = quirks_for_model(quirks_for_host(host), host, model);
            CHECK_FALSE(q.thinking_off);
            CHECK_FALSE(q.effort_none);
        }
        CHECK(quirks_for_model(quirks_for_host(host), host, "glm-5.2").thinking_off);
    }
}

TEST_CASE("a host of one vendor, OpenRouter and a local server keep their own quirks",
          "[provider][quirks]") {
    for (const auto* host :
         {"api.openai.com", "openrouter.ai", "api.z.ai", "api.deepseek.com", "localhost"}) {
        CAPTURE(host);
        CHECK(quirks_for_model(quirks_for_host(host), host, "deepseek-flash") ==
              quirks_for_host(host));
    }
}

TEST_CASE("learn_from_400: a level the model does not take, a mark a server cannot read",
          "[provider][quirks]") {
    Quirks q;
    const std::string_view medium = R"({"model":"m","reasoning_effort":"medium"})";
    const auto effort = lol::provider::testing::fixture("router/400-effort.http").body;
    CHECK(learn_from_400(effort, medium, q));
    CHECK(q.efforts == Efforts::low_high);
    CHECK(q.thinking == ThinkingFormat::openai); // still told how much to think

    // The list named a level that whoever answers does not take: high is the most from then on.
    Quirks top;
    const std::string_view refusal =
        R"({"error":{"message":"Unsupported value: 'xhigh' is not supported with this model."}})";
    CHECK_FALSE(learn_from_400(refusal, medium, top)); // not what was sent
    // Failure first: a context that is full switched `max` off, by its "maximum" and "max_tokens".
    const std::string_view most = R"({"model":"m","reasoning_effort":"max","max_tokens":9})";
    for (const std::string_view full :
         {R"({"error":{"message":"This endpoint's maximum context length is 200000 tokens"}})",
          R"({"error":{"message":"the request is too long: lower max_tokens"}})"}) {
        CHECK_FALSE(refuses_level(full, most));
        (void)learn_from_400(full, most, top);
        CHECK(top.over_high);
    }
    CHECK(
        refuses_level(R"({"error":{"message":"effort: \"max\" is not one of low, high"}})", most));
    CHECK(refuses_level(R"({"error":{"message":"output_config.effort: 'max' is not supported"}})",
                        R"({"output_config":{"effort":"max"}})"));
    CHECK(learn_from_400(refusal, R"({"model":"m","reasoning_effort":"xhigh"})", top));
    CHECK_FALSE(top.over_high);
    CHECK(top.thinking == ThinkingFormat::openai);

    // The parameter itself, refused by an older GLM: only thinking on or off is left.
    auto zai = quirks_for_host("api.z.ai");
    CHECK(learn_from_400(R"({"error":{"message":"Unknown parameter: reasoning_effort"}})",
                         R"({"thinking":{"type":"enabled"},"reasoning_effort":"low"})",
                         zai));
    CHECK(zai.efforts == Efforts::none);
    CHECK(zai.thinking == ThinkingFormat::thinking_object);

    Quirks marked{.cache_marks = true};
    const auto only_strings =
        lol::provider::testing::fixture("router/400-content-string.http").body;
    const std::string_view parts =
        R"({"messages":[{"role":"system","content":[{"type":"text","text":"x",)"
        R"("cache_control":{"type":"ephemeral"}}]}]})";
    CHECK(learn_from_400(only_strings, parts, marked));
    CHECK_FALSE(marked.cache_marks);
    Quirks plain{.cache_marks = true}; // no mark was sent: the complaint is about something else
    CHECK_FALSE(learn_from_400(
        only_strings, R"({"messages":[{"role":"user","content":[{"type":"text"}]}]})", plain));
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
    CHECK(api_root("https://v1") == "https://v1/v1"); // a host, not a version
    CHECK(api_root("https://llm.example.test/v1beta/openai/") ==
          "https://llm.example.test/v1beta/openai"); // an explicit root is kept

    CHECK(dialect_from_string("openai-responses") == Dialect::openai_responses);
    CHECK_FALSE(dialect_from_string("gemini").has_value());
    CHECK(to_string(Dialect::anthropic) == "anthropic");

    const auto a = auth_headers(Dialect::anthropic, "k");
    REQUIRE(a.size() == 2);
    CHECK(a[0].name == "x-api-key");
    CHECK(a[1].value == "2023-06-01");
    CHECK(auth_headers(Dialect::openai_chat, "k").front().value == "Bearer k");
}

TEST_CASE("endpoint: a keyless provider gets no credential header", "[provider][endpoint]") {
    // A free gateway refuses `Authorization: Bearer ` with an empty token as invalid.
    CHECK(auth_headers(Dialect::openai_chat, "").empty());
    const auto a = auth_headers(Dialect::anthropic, "", true);
    REQUIRE(a.size() == 1);
    CHECK(a[0].name == "anthropic-version");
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
    CHECK_FALSE(at("http://127.0.0.1.example.test/v1").has_value()); // a name, not an address
    CHECK_FALSE(at("http://127.evil.example.test/v1").has_value());
}

TEST_CASE("endpoint: without a key plain http goes to one's own network, and no further",
          "[provider][endpoint]") {
    const auto sent = [](std::string base, std::string key = {}) {
        return check_request(
                   Endpoint{.name = "p", .base_url = std::move(base), .key = std::move(key)})
            .has_value();
    };
    for (const auto* near : {"192.168.1.20",
                             "10.0.0.1",
                             "172.16.0.1",
                             "172.31.255.254",
                             "169.254.7.7",
                             "[fc00::1]",
                             "[fd12:3456::1]",
                             "[fe80::1]",
                             "host.docker.internal",
                             "HOST.Docker.Internal",
                             "nas.local",
                             "NAS.LOCAL"}) {
        CAPTURE(near);
        const auto url = std::format("http://{}:11434/v1", near);
        CHECK(sent(url));
        CHECK_FALSE(sent(url, "k")); // a key that is set later brings the refusal back
        CHECK_FALSE(sent(url, "$KEY"));
        CHECK_FALSE(check_endpoint({.base_url = url}).has_value()); // it is no place for one
        // Nor for a secret in another part of the url.
        CHECK_FALSE(sent(std::format("http://me:pass@{}:11434/v1", near)));
        CHECK_FALSE(sent(std::format("http://token@{}:11434/v1", near)));
        CHECK_FALSE(sent(std::format("http://{}:11434/v1?api_key=abc", near)));
        // A value there may be a credential, whatever its name is and however short it is.
        for (const auto* query :
             {"x=0123456789", "x=abc", "x=7", "x=&y=7", "x==", "=7", "abc", "abc&x="}) {
            CAPTURE(query);
            CHECK_FALSE(sent(std::format("http://{}:11434/v1?{}", near, query)));
        }
        CHECK(sent(std::format("http://{}:11434/v1?x=&", near)));
        CHECK_FALSE(sent(std::format("ftp://{}:11434/v1", near)));
    }
    for (const auto* far : {"llm.example.test",
                            "8.8.8.8",
                            "172.15.0.1",
                            "172.32.0.1",
                            "192.169.1.1",
                            "11.0.0.1",
                            "100.64.0.1",
                            "0.0.0.0",
                            // Where clouds keep a machine's credentials.
                            "169.254.169.254",
                            "169.254.170.2",
                            "169.254.170.23",
                            "169.254.0.23",
                            "169.254.42.42",
                            "100.100.100.200",
                            "168.63.129.16",
                            "[fd00:ec2::254]",
                            "[FD00:EC2:0:0::254]",
                            "[fd00:ec2::23]",
                            "[fd00:c1::a9fe:a9fe]",
                            "[fd00:a9fe:a9fe::1]",
                            "[fd00:42::42]",
                            "[fd20:ce::254]",
                            "[fe80::a9fe:a9fe]",
                            "[fe80::a9fe:a9fe%25eth0]",
                            "[fe80::a9fe:a9fe%252]",
                            "[fe80::a9fe:a9fe%2]",
                            "metadata.google.internal",
                            // Names and spellings that only look like one of those above.
                            "192.168.1.20.evil.example",
                            "192.168.1.20.",
                            "3232235796",
                            "0xc0a80114",
                            "0300.0250.01.024",
                            "192.168.276",
                            "192.168.1.020",
                            "010.0.0.1",
                            "[::ffff:192.168.1.20]",
                            "[::ffff:169.254.169.254]",
                            "[::ffff:8.8.8.8]",
                            "[::192.168.1.20]",
                            "[2001:db8::1]",
                            "192.168.1.20@evil.example",
                            "nas.local.evil.example",
                            "nas.local.",
                            "evil-local",
                            ".local",
                            "local",
                            "host.docker.internal.evil.example",
                            "host.docker.internal.",
                            "evil.example#.local",
                            "evil.example?.local",
                            "evil.example/.local",
                            "evil.example\\@192.168.1.20"}) {
        CAPTURE(far);
        CHECK_FALSE(sent(std::format("http://{}", far)));
        CHECK_FALSE(sent(std::format("http://{}:11434/v1", far)));
    }
    // What was good stays so, with a key and without.
    for (const auto* url :
         {"https://llm.example.test/v1", "http://localhost:8000", "http://[::1]:8000"}) {
        CHECK(sent(url));
        CHECK(sent(url, "k"));
    }
}

TEST_CASE("endpoint: a refusal of plain http says what helps", "[provider][endpoint]") {
    const auto fix = [](std::string base) {
        const auto refused = check_request({.name = "p", .base_url = std::move(base), .key = "k"});
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().kind == ErrorKind::config);
        CHECK(refused.error().message.contains("the key is never sent in clear text"));
        return refused.error().fix;
    };
    CHECK(fix("http://192.168.1.20:11434/v1") ==
          "use https://, or a tunnel: ssh -L 11434:localhost:11434 192.168.1.20, then "
          "http://localhost:11434/v1 as the url");
    // Nobody but root listens at 80; a login in the url stays out of it.
    CHECK(fix("http://me:hunter2@llm.example.test/?code=hunter3") ==
          "use https://, or a tunnel: ssh -L 8080:localhost:80 llm.example.test, then "
          "http://localhost:8080 as the url");
    CHECK(fix("ftp://llm.example.test") == "use https://");
}

TEST_CASE("endpoint: a server in clear text on one's own network sends lol nowhere else",
          "[provider][endpoint]") {
    // The list is a GET, which goes along with a redirect: to any host, a cloud's metadata too.
    CHECK_FALSE(http_get("http://192.168.1.20:11434/v1/models", {}).follow_redirects);
    CHECK_FALSE(http_get("http://nas.local/v1/models", {}).follow_redirects);
    CHECK(http_get("http://localhost:11434/v1/models", {}).follow_redirects);
    CHECK(http_get("https://llm.example.test/v1/models", {}).follow_redirects);
}

TEST_CASE("endpoint: API paths keep the base query; cache identities drop credentials",
          "[provider][endpoint]") {
    CHECK(api_url("https://x.example.test/v1?api-version=1", "/chat/completions") ==
          "https://x.example.test/v1/chat/completions?api-version=1");
    CHECK(api_url("https://x.example.test/openai#frag", "/models") ==
          "https://x.example.test/openai/v1/models");
    CHECK(api_url("https://x.example.test/v1/", "/models") == "https://x.example.test/v1/models");

    CHECK(api_url("https://x.example.test/v1?tenant=work", "/models?limit=1000") ==
          "https://x.example.test/v1/models?limit=1000&tenant=work");

    const auto keyed = endpoint_identity("https://user:secret@example.com/v1/?key=secret#f");
    CHECK(keyed.starts_with("https://example.com/v1?#"));
    CHECK(keyed.size() == std::string_view{"https://example.com/v1?#"}.size() + 16);
    CHECK(keyed.find("secret") == std::string::npos);
    CHECK(endpoint_identity("https://x.example.test") == "https://x.example.test");
    // A tenant tells two endpoints apart; no query value shows, whatever its name or spelling.
    CHECK(endpoint_identity("https://x.example.test/v1?tenant=work") !=
          endpoint_identity("https://x.example.test/v1?tenant=home"));
    for (const auto* url : {"https://x.example.test/v1?client_secret=abc123",
                            "https://x.example.test/v1?%74oken=abc123"}) {
        CAPTURE(url);
        CHECK(endpoint_identity(url).find("abc123") == std::string::npos);
    }
    // A credential's value is not even hashed: two tokens give the same identity, so the digest
    // cannot be brute-forced back to a short token.
    CHECK(endpoint_identity("https://x.example.test/v1?tenant=a&token=1234") ==
          endpoint_identity("https://x.example.test/v1?tenant=a&token=9876"));
    // Long non-secret values still separate tenants.
    CHECK(endpoint_identity("https://x.example.test/v1?tenant=workspace-a") !=
          endpoint_identity("https://x.example.test/v1?tenant=workspace-b"));
    CHECK(endpoint_identity("https://x.example.test/v1?namespace=team-a") !=
          endpoint_identity("https://x.example.test/v1?namespace=team-b"));
    // An unknown parameter (a login code) adds its name only: its value is not even hashed.
    CHECK(endpoint_identity("https://x.example.test/v1?code=12345678") ==
          endpoint_identity("https://x.example.test/v1?code=87654321"));
    // A credential-like name hides its value, whatever its length.
    CHECK(endpoint_identity("https://x.example.test/v1?client_secret=abc") ==
          endpoint_identity("https://x.example.test/v1?client_secret=xyz"));
}

TEST_CASE("redaction: every secret an endpoint carries, short keys as whole tokens",
          "[provider][endpoint]") {
    const Endpoint e{.name = "p",
                     .base_url = "https://user:pa55word@example.com/v1?sig=abcdefghij",
                     .key = "short7k"};
    CHECK(redact("bad key short7k, sig abcdefghij, pw pa55word", e) ==
          "bad key [redacted], sig [redacted], pw [redacted]");
    CHECK(redact("ashort7kb stays", e) == "ashort7kb stays"); // inside a word: not the key
    CHECK(redact("anything", std::string_view{}) == "anything");

    // Decoded and JSON-escaped spellings, and a long value under any parameter name.
    const Endpoint encoded{
        .name = "p",
        .base_url = "https://example.com/v1?access_token=a%2Bb%2Fc12345&client_secret=xyzxyzxyz1",
        .key = R"(k\ey"0123456)"};
    CHECK(redact("token a+b/c12345 and a%2Bb%2Fc12345, secret xyzxyzxyz1", encoded) ==
          "token [redacted] and [redacted], secret [redacted]");
    CHECK(redact(R"({"error":"bad key k\\ey\"0123456"})", encoded) ==
          R"({"error":"bad key [redacted]"})");
    // A whole userinfo is a credential too; "code" is a credential name at any length.
    const Endpoint bare{
        .name = "p", .base_url = "https://tok3nvalue@example.com/v1?code=abc", .key = "k"};
    CHECK(redact("bad tok3nvalue, code abc", bare) == "bad [redacted], code [redacted]");
    // Any query value of 4+ characters stays out of diagnostics, whatever it is called.
    const Endpoint six{
        .name = "p", .base_url = "https://example.com/v1?client_id=abc123", .key = "k"};
    CHECK(redact("unknown client abc123", six) == "unknown client [redacted]");
    // Unicode escapes in a JSON body are decoded before matching.
    CHECK(redact(R"({"error":"key \u0073hort7k"})", e) == R"({"error":"key [redacted]"})");
    // Linear in the number of matches.
    std::string many{};
    for (int i = 0; i < 20000; ++i) {
        many += "k ";
    }
    CHECK(redact(many, "k").starts_with("[redacted] [redacted]"));

    const auto kept = decision_headers({{"Retry-After", "3"},
                                        {"x-ratelimit-reset-tokens", "1s"},
                                        {"x-echo-key", "short7k"},
                                        {"x-ratelimit-short7k", "1"}, // the key in a name
                                        {"set-cookie", "a=b"}},
                                       e);
    REQUIRE(kept.size() == 2);
    CHECK(kept[0].name == "Retry-After");
    CHECK(kept[1].name == "x-ratelimit-reset-tokens");
}

TEST_CASE("quirks: a refused active field switches even without the other name",
          "[provider][quirks]") {
    Quirks q{.max_tokens_field = MaxTokensField::max_tokens};
    CHECK(
        learn_from_400(R"({"error":{"message":"Unknown parameter: 'max_tokens'."}})", kSentAll, q));
    CHECK(q.max_tokens_field == MaxTokensField::max_completion_tokens);
    CHECK(learn_from_400(
        R"({"error":{"message":"Unsupported parameter: 'max_completion_tokens'."}})", kSentAll, q));
    CHECK(q.max_tokens_field == MaxTokensField::max_tokens);

    Quirks r{.thinking = ThinkingFormat::openai};
    CHECK(learn_from_400(
        R"({"error":{"message":"Unsupported parameter: 'reasoning'."}})", kSentAll, r));
    CHECK(r.thinking == ThinkingFormat::none);
}

TEST_CASE("quirks: a value error never switches the token field; require_parameters stays",
          "[provider][quirks]") {
    auto openai = quirks_for_host("api.openai.com");
    const auto before = openai;
    CHECK_FALSE(learn_from_400(R"({"error":{"message":"Invalid value for 'max_completion_tokens': )"
                               R"(must be at least 1","type":"invalid_request_error"}})",
                               kSentAll,
                               openai));
    CHECK(openai == before);

    auto openrouter = quirks_for_host("openrouter.ai");
    // Sent, and refused: still never learned away.
    CHECK_FALSE(learn_from_400("unsupported parameter: require_parameters",
                               R"({"model":"m","provider":{"require_parameters":true}})",
                               openrouter));
    CHECK(openrouter.require_parameters);
}

TEST_CASE("learn_from_400: a tool's schema property is no parameter lol sent",
          "[provider][quirks]") {
    // Failure first: a `reasoning` property in a tool schema read as the reasoning option, and a
    // refusal of the upstream's own `reasoning` turned thinking off for every later call.
    constexpr std::string_view kSent =
        R"({"model":"m","messages":[{"role":"assistant","tool_calls":[{"id":"c","type":"function",)"
        R"("function":{"name":"plan","arguments":"{\"reasoning\":\"x\"}"}}]}],)"
        R"("tools":[{"type":"function","function":{"name":"plan","parameters":{"type":"object",)"
        R"("properties":{"reasoning":{"type":"string"},"cache_control":{"type":"string"}}}}}]})";
    for (Quirks q :
         {quirks_for_host("openrouter.ai"), Quirks{.thinking = ThinkingFormat::openai}}) {
        const Quirks before = q;
        CHECK_FALSE(learn_from_400(
            R"({"error":{"message":"Unsupported parameter: 'reasoning'."}})", kSent, q));
        CHECK_FALSE(learn_from_400("cache_control is not supported on this model", kSent, q));
        CHECK(q == before);
    }
    // The same refusal for an Anthropic tool_use input or input_schema: nothing sent either.
    auto openrouter = quirks_for_host("openrouter.ai");
    CHECK_FALSE(learn_from_400(
        "Unsupported parameter: 'reasoning'.",
        R"({"messages":[{"role":"assistant","content":[{"type":"tool_use","id":"t","name":"plan",)"
        R"("input":{"reasoning":"x"}}]}],"tools":[{"name":"plan","input_schema":{"properties":)"
        R"({"reasoning":{}}}}]})",
        openrouter));
    // Sent at the top level: learned.
    CHECK(learn_from_400("Unsupported parameter: 'reasoning'.",
                         R"({"model":"m","reasoning":{"effort":"high"}})",
                         openrouter));
    CHECK(openrouter.thinking == ThinkingFormat::none);
}

TEST_CASE("decision headers keep typed values unredacted and drop leaking ones",
          "[provider][endpoint]") {
    const Endpoint e{
        .name = "p", .base_url = "https://example.com/v1?tenant=3600", .key = "sk-test-0123456789"};
    const auto kept = decision_headers({{"retry-after", "3600"},
                                        {"x-ratelimit-reset-tokens", "sk-test-0123456789"},
                                        {"x-ratelimit-reset-requests", "<html>"}},
                                       e);
    REQUIRE(kept.size() == 1);
    CHECK(kept[0].value == "3600");
}

TEST_CASE("redaction: a userinfo password keeps its literal plus when decoded",
          "[provider][endpoint]") {
    const Endpoint e{.name = "p", .base_url = "https://u:a+b%2Fcdefgh@example.com/v1", .key = "k"};
    CHECK(redact("pw a+b/cdefgh", e) == "pw [redacted]");
}

TEST_CASE("decision headers must have their own format and never echo a key",
          "[provider][endpoint]") {
    const Endpoint e{.name = "p", .base_url = "https://example.com/v1", .key = "1234567"};
    const auto kept =
        decision_headers({{"retry-after", "1234567"},
                          {"retry-after-ms", "abcdefg"},
                          {"anthropic-ratelimit-tokens-reset", "2026-12-14T12:30:00Z"},
                          {"x-ratelimit-reset-tokens", "6m0s"},
                          {"retry-after", "Wed, 21 Oct 2015 07:28:00 GMT"}},
                         e);
    REQUIRE(kept.size() == 3);
    CHECK(kept[0].name == "anthropic-ratelimit-tokens-reset");
    CHECK(kept[1].value == "6m0s");
    CHECK(kept[2].value == "Wed, 21 Oct 2015 07:28:00 GMT");
}

TEST_CASE("decision headers: short query credentials are dropped, header names in any case",
          "[provider][endpoint]") {
    const Endpoint e{
        .name = "p", .base_url = "https://example.com/v1?api_key=1234567&tenant=3600", .key = "k"};
    const auto kept =
        decision_headers({{"Retry-After", "1234567"},
                          {"retry-after-ms", "3600"},
                          {"Anthropic-RateLimit-Tokens-Reset", "2026-12-14T12:30:00Z"}},
                         e);
    REQUIRE(kept.size() == 2);
    CHECK(kept[0].value == "3600");
    CHECK(kept[1].name == "Anthropic-RateLimit-Tokens-Reset");
}

TEST_CASE("decision headers: a credential inside a value drops the header",
          "[provider][endpoint]") {
    const Endpoint e{.name = "p", .base_url = "https://example.com/v1", .key = "1234567"};
    CHECK(decision_headers({{"retry-after-ms", "1234567.0"}}, e).empty());
}

TEST_CASE("decision headers: pwd is a credential name", "[provider][endpoint]") {
    const Endpoint e{.name = "p", .base_url = "https://example.com/v1?pwd=7654321", .key = "k"};
    CHECK(decision_headers({{"retry-after-ms", "7654321.0"}}, e).empty());
}
