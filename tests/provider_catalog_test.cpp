#include "lol/provider/catalog.hpp"
#include "lol/provider/fuel.hpp"
#include "lol/provider/probe.hpp"

#include "support/provider_fakes.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

using namespace lol::provider;
using namespace lol::provider::testing;

namespace {

// Shapes as the providers document them, trimmed to the fields lol reads plus some it ignores.
constexpr std::string_view kOpenAiList = R"json({"object":"list","data":[
  {"id":"gpt-test","object":"model","created":1790000000,"owned_by":"openai"}]})json";

constexpr std::string_view kOpenRouterList = R"json({"data":[
  {"id":"anthropic/claude-test","name":"Anthropic: Claude Test","created":1790000000,
   "context_length":200000,
   "pricing":{"prompt":"0.000003","completion":"0.000015","input_cache_read":"0.0000003",
              "input_cache_write":"0.00000375"},
   "top_provider":{"context_length":200000,"max_completion_tokens":64000,"is_moderated":true},
   "supported_parameters":["tools","tool_choice","reasoning","max_tokens"]},
  {"id":"z-ai/glm-test:free","name":"GLM Test (free)","context_length":131072,
   "pricing":{"prompt":"0","completion":"0"},"supported_parameters":["max_tokens"]}]})json";

constexpr std::string_view kAnthropicPage1 = R"json({"data":[
  {"type":"model","id":"claude-test","display_name":"Claude Test","created_at":"2026-11-01T00:00:00Z",
   "max_input_tokens":1000000,"max_tokens":128000}],
  "has_more":true,"first_id":"claude-test","last_id":"claude-test"})json";

constexpr std::string_view kAnthropicPage2 = R"json({"data":[
  {"type":"model","id":"claude-old","display_name":"Claude Old","created_at":"2025-01-01T00:00:00Z"}],
  "has_more":false,"first_id":"claude-old","last_id":"claude-old"})json";

constexpr std::string_view kModelsDev = R"json({
  "openrouter":{"id":"openrouter","models":{
    "openai/gpt-test":{"id":"openai/gpt-test","name":"Reseller copy","limit":{"context":1,"output":1}}}},
  "openai":{"id":"openai","models":{
    "gpt-test":{"id":"gpt-test","name":"GPT Test","tool_call":true,"reasoning":true,
                "release_date":"2026-10-01","limit":{"context":400000,"output":128000},
                "cost":{"input":1.25,"output":10,"cache_read":0.125}}}},
  "broken":{"id":"broken"}})json";

Endpoint ep(std::string name, std::string base, Dialect d = Dialect::openai_chat) {
    return Endpoint{.name = std::move(name), .base_url = std::move(base), .key = "k", .dialect = d};
}

lol::net::Response ok(std::string_view body) {
    return response(200, std::string{body});
}

std::vector<ModelInfo> rows_of(std::string_view list) {
    auto rows = parse_model_list(list);
    REQUIRE(rows.has_value());
    return *std::move(rows);
}

} // namespace

TEST_CASE("parse_model_list refuses what is not a list", "[provider][catalog]") {
    CHECK_FALSE(parse_model_list("<html>").has_value());
    CHECK_FALSE(parse_model_list(R"({"error":"nope"})").has_value());
    CHECK(parse_model_list(R"({"data":[{"object":"model"}]})")
              ->empty()); // entries without id skipped
    CHECK_FALSE(parse_models_dev("[]").has_value());
}

TEST_CASE("parse_model_list reads every source's shape", "[provider][catalog]") {
    const auto openai = parse_model_list(kOpenAiList);
    REQUIRE(openai.has_value());
    REQUIRE(openai->size() == 1);
    CHECK((*openai)[0] == ModelInfo{.id = "gpt-test", .created = 1790000000});

    const auto openrouter = parse_model_list(kOpenRouterList);
    REQUIRE(openrouter->size() == 2);
    const auto& claude = (*openrouter)[0];
    CHECK(claude.context == 200000);
    CHECK(claude.max_output == 64000);
    CHECK(claude.tools == true);
    CHECK(claude.reasoning == true);
    REQUIRE(claude.pricing.has_value());
    CHECK_THAT(must(claude.pricing).in, Catch::Matchers::WithinAbs(3.0, 1e-9));
    CHECK_THAT(must(claude.pricing).out, Catch::Matchers::WithinAbs(15.0, 1e-9));
    CHECK_THAT(must(must(claude.pricing).cache_write), Catch::Matchers::WithinAbs(3.75, 1e-9));
    CHECK((*openrouter)[1].tools == false);
    CHECK((*openrouter)[1].pricing == Pricing{}); // free is a price: $0, not unknown

    const auto anthropic = parse_model_list(kAnthropicPage1);
    const auto& c = (*anthropic)[0];
    CHECK(c.name == "Claude Test");
    CHECK(c.context == 1000000);
    CHECK(c.max_output == 128000);
    CHECK(c.created == 1793491200);

    // Failure first: vLLM's window went unread, so its first overflow was how lol learned of it.
    const auto vllm = rows_of(
        R"({"object":"list","data":[{"id":"qwen","object":"model","created":1790000000,"owned_by":"vllm","root":"qwen","parent":null,"max_model_len":32768,"permission":[]}]})");
    CHECK(vllm.at(0).context == 32768);
    CHECK(vllm.at(0).max_output == 0); // of both together
    CHECK(
        rows_of(R"({"object":"list","data":[{"id":"lora","max_model_len":null}]})").at(0).context ==
        0);
}

TEST_CASE("models.dev: first-party entry wins, enrich fills only unknowns", "[provider][catalog]") {
    const auto dev = parse_models_dev(kModelsDev);
    REQUIRE(dev.has_value());
    REQUIRE(dev->contains("openai/gpt-test"));
    REQUIRE(dev->contains("openrouter/openai/gpt-test"));
    CHECK(dev->at("openai/gpt-test").name == "GPT Test");

    auto models = *parse_model_list(kOpenAiList);
    models.push_back(ModelInfo{.id = "openai/GPT-Test:beta", .context = 5});
    enrich(models, *dev, "openai");
    CHECK(models[0].context == 400000);
    CHECK(models[0].max_output == 128000);
    CHECK(models[0].tools == true);
    CHECK(models[0].pricing == Pricing{.in = 1.25, .out = 10, .cache_read = 0.125});
    CHECK(models[0].created == 1790000000); // the provider's own value stays
    CHECK(models[1].context == 5);
    CHECK(models[1].name == "GPT Test");

    CHECK(normalize_id("openai/GPT-5.5:free") == "gpt-5.5");
    CHECK(normalize_id("claude-test") == "claude-test");
}

TEST_CASE("context limits from overflow errors", "[provider][catalog]") {
    CHECK_FALSE(context_limit_from_error("rate limited").has_value());
    CHECK(context_limit_from_error(
              "This model's maximum context length is 131072 tokens. However, you "
              "requested 140000 tokens") == 131072);
    CHECK(context_limit_from_error("prompt is too long: 210000 tokens > 200000 maximum") == 200000);
    CHECK(context_limit_from_error("input exceeds the context window of 128000 tokens") == 128000);
    CHECK(context_limit_from_error("input length and `max_tokens` exceed context limit: 188240 + "
                                   "21333 > 200000, decrease input length or `max_tokens` and try "
                                   "again") == 200000);
}

TEST_CASE("context overflow: with or without a number, never another 400", "[provider][catalog]") {
    struct Case {
        int status;
        std::string_view body;
        bool overflow;
    };

    const auto c = GENERATE(
        Case{400,
             R"({"error":{"message":"prompt is too long: 210000 tokens > 200000 maximum"}})",
             true},
        Case{
            400,
            R"({"type":"error","error":{"type":"invalid_request_error","message":"input length and `max_tokens` exceed context limit: 188240 + 21333 > 200000, decrease input length or `max_tokens` and try again"}})",
            true},
        // A Claude subscription through multi-ai-router: no number, the gateway's signal.
        Case{
            400,
            R"({"type":"error","error":{"type":"invalid_request_error","message":"the prompt exceeds the model's context window; compact and try again","router":{"wall":"request","retryable":false,"signal":"claude-sdk:prompt-too-long"}}})",
            true},
        // Codex behind it: the code alone.
        Case{
            400,
            R"({"error":{"message":"Your input is too large.","type":"invalid_request_error","param":null,"code":"context_length_exceeded"}})",
            true},
        Case{413, R"({"error":{"message":"prompt is too long"}})", true},
        Case{400, R"({"error":{"message":"Unsupported parameter: 'max_tokens'"}})", false},
        Case{429, R"({"error":{"message":"context_length_exceeded"}})", false},
        Case{400, R"({"error":{"message":"invalid signature in thinking block"}})", false});
    INFO(c.body);
    const Error error{.kind = ErrorKind::http, .status = c.status, .body = std::string{c.body}};
    CHECK(is_context_overflow(error) == c.overflow);
}

TEST_CASE("a request with too many bytes is told from one that is too long",
          "[provider][catalog]") {
    struct Case {
        int status;
        std::string_view body;
        bool bytes;
    };

    const auto c = GENERATE(
        // Anthropic (platform.claude.com, API errors), nginx, a server without a word, Gemini.
        Case{
            413,
            R"({"type":"error","error":{"type":"request_too_large","message":"Request exceeds the maximum allowed number of bytes"}})",
            true},
        Case{413, "<html><head><title>413 Request Entity Too Large</title></head></html>", true},
        Case{413, "", true},
        Case{
            400,
            R"({"error":{"code":400,"message":"Request payload size exceeds the limit: 20971520 bytes.","status":"INVALID_ARGUMENT"}})",
            true},
        Case{413, R"({"error":{"message":"prompt is too long"}})", false},
        // Groq: more tokens than the key may send in a minute.
        Case{
            413,
            R"({"error":{"message":"Request too large for model `gpt-oss` on tokens per minute (TPM): Limit 8000, Requested 9000","type":"tokens","code":"rate_limit_exceeded"}})",
            false},
        Case{400, R"({"error":{"message":"Unsupported parameter: 'max_tokens'"}})", false},
        Case{429, "", false});
    INFO(c.body);
    const Error error{.kind = ErrorKind::http, .status = c.status, .body = std::string{c.body}};
    CHECK(over_size(error) == c.bytes);
}

TEST_CASE("context overflow: every server's own words, and the window they name",
          "[provider][catalog]") {
    // Failure first: where these were not known, the run ended with a 400 that a compaction cures
    // (or, at LM Studio, waited for a 500 to pass). Each as its server sends it; read 2026-12-31.
    struct Case {
        std::string_view who; // and where the words are from
        int status;
        std::string_view body;
        std::int64_t window = 0; // 0: it names none
    };

    const auto c = GENERATE(Case{"llama.cpp, tools/server/server-context.cpp",
                                 400,
                                 R"({"error":{"code":400,"message":"request (45012 tokens) exceeds the available context size (32768 tokens), try increasing it","type":"exceed_context_size_error","n_prompt_tokens":45012,"n_ctx":32768}})",
                                 32768},
                            Case{
                                "llama.cpp of 2025, OtohaCo/SwiftAgent#69",
                                400,
                                R"({"error":{"code":400,"message":"the request exceeds the available context size, try increasing it","type":"exceed_context_size_error"}})"},
                            Case{
                                "xAI, microsoft/data-formulator#595",
                                400,
                                R"({"code":"Client specified an invalid argument","error":"This model's maximum prompt length is 131072 but the request contains 136973 tokens."})",
                                131072},
                            Case{
                                "Gemini, omnigent-ai/omnigent#17361",
                                400,
                                R"([{"error":{"code":400,"message":"The input token count exceeds the maximum number of tokens allowed (1048576); input token count: 1051200.","status":"INVALID_ARGUMENT"}}])",
                                1048576},
                            Case{
                                "Gemini, NousResearch/hermes-agent#152938",
                                400,
                                R"([{"error":{"code":400,"message":"The input token count (135538) exceeds the maximum number of tokens allowed (131072).","status":"INVALID_ARGUMENT"}}])",
                                131072},
                            Case{
                                "LM Studio, OtohaCo/SwiftAgent#69",
                                500,
                                R"({"error":{"message":"The number of tokens to keep from the initial prompt is greater than the context length. Try to load the model with a larger context length, or provide a shorter input","type":"internal_error","param":null,"code":"unknown"}})"},
                            Case{
                                "LM Studio until 2026, lmstudio-ai/lmstudio-bug-tracker#237",
                                400,
                                R"({"error":"Trying to keep the first 15857 tokens when context the overflows. However, the model is loaded with context length of only 4096 tokens, which is not enough. Try to load the model with a larger context length"})",
                                4096},
                            Case{
                                "vLLM, vllm/renderers/params.py",
                                400,
                                R"({"error":{"message":"This model's maximum context length is 32768 tokens. However, your prompt contains 45012 input tokens, which exceeds this limit even without any output tokens. Please reduce the length of the input prompt.","type":"BadRequestError","param":"input_tokens","code":400}})",
                                32768},
                            Case{
                                "vLLM, vllm/entrypoints/serve/utils/api_utils.py",
                                400,
                                R"({"error":{"message":"Input length (265330) exceeds model's maximum context length (262144).","type":"BadRequestError","param":null,"code":400}})",
                                262144},
                            Case{
                                "vLLM until 2026, MODSetter/SurfSense#2568",
                                400,
                                R"({"object":"error","message":"The decoder prompt (length 40000) is longer than the maximum model length of 32768.","type":"BadRequestError","param":null,"code":400})",
                                32768},
                            Case{
                                "SGLang, srt/managers/tokenizer_manager.py",
                                400,
                                R"({"object":"error","message":"Requested token count exceeds the model's maximum context length. This model's maximum context length is 32768 tokens on this server. You requested a total of 45012 tokens: 37012 tokens from the input messages and 8000 tokens for the completion.","type":"BadRequestError","param":null,"code":400})",
                                32768},
                            Case{
                                "LiteLLM, earendil-works/pi overflow.ts, like the next four",
                                400,
                                R"({"error":{"message":"Requested token count exceeds the model's maximum context length of 131072 tokens.","type":"None","param":"None","code":"400"}})",
                                131072},
                            Case{
                                "LiteLLM, before it asks anybody",
                                400,
                                R"({"error":{"message":"litellm.ContextWindowExceededError: Context Window exceeded for given call.","type":"None","param":"None","code":"400"}})"},
                            Case{
                                "Together AI",
                                422,
                                R"({"error":{"message":"The input (45012 tokens) is longer than the model's context length (32768 tokens).","type":"invalid_request_error"}})",
                                32768},
                            Case{
                                "Poolside, by way of OpenRouter",
                                400,
                                R"({"error":{"message":"Input length 140000 exceeds the maximum allowed input length of 131040 tokens.","code":400}})",
                                131040},
                            Case{
                                "Mistral",
                                400,
                                R"({"object":"error","message":"Prompt contains 40000 tokens and 0 draft tokens, too large for model with 32768 maximum context length","type":"invalid_request_prompt","code":"3051"})",
                                32768},
                            Case{"text-generation-inference, router/src/validation.rs", 422, R"({"error":"Input validation error: `inputs` tokens + `max_new_tokens` must be <= 4096. Given: 4000 `inputs` tokens and 1000 `max_new_tokens`","error_type":"validation"})", 4096},
                            Case{
                                "text-generation-inference, the same file",
                                422,
                                R"({"error":"Input validation error: `inputs` must have less than 4095 tokens. Given: 5000","error_type":"validation"})",
                                4095},
                            Case{
                                "Alibaba, proma-ai/Proma#1045",
                                400,
                                R"({"error":{"message":"<400> InternalError.Algo.InvalidParameter: Range of input length should be [1, 202752]","type":"invalid_request_error","param":null,"code":"invalid_parameter_error"}})",
                                202752},
                            Case{
                                "MiniMax, MiniMax-AI/minimax-code#539",
                                400,
                                R"j({"type":"error","error":{"type":"invalid_request_error","message":"invalid params, context window exceeds limit (2013)"},"request_id":"072b"})j"},
                            Case{
                                "z.ai in China, earendil-works/pi overflow.ts",
                                400,
                                R"({"error":{"code":"1261","message":"Prompt exceeds max length"}})"},
                            Case{
                                "Ollama, server/routes.go",
                                400,
                                R"({"error":{"message":"the input length exceeds the context length","type":"invalid_request_error","param":null,"code":null}})"},
                            Case{
                                "Ollama's cloud, MODSetter/SurfSense#2568: by how much, not the "
                                "window",
                                400,
                                R"({"error":"prompt too long; exceeded max context length by 668997 tokens"})"},
                            Case{"Amazon Bedrock, earendil-works/pi overflow.ts",
                                 400,
                                 R"({"message":"Input is too long for requested model."})"},
                            Case{
                                "OpenAI",
                                400,
                                R"({"error":{"message":"Your input exceeds the context window of this model. Please adjust your input and try again.","type":"invalid_request_error","param":"input","code":"context_length_exceeded"}})"});
    CAPTURE(c.who);
    for (const auto kind : {ErrorKind::http, ErrorKind::stream}) {
        const Error error{.kind = kind, .status = c.status, .body = std::string{c.body}};
        CHECK(is_context_overflow(error));
        CHECK_FALSE(is_retryable(error)); // no wait makes it shorter
    }
    CHECK(context_limit_from_error(c.body).value_or(0) == c.window);
}

TEST_CASE("context overflow: a 400 about anything else is none", "[provider][catalog]") {
    // A compaction would throw the conversation's detail away and the same 400 would come again.
    const std::string_view body = GENERATE(
        // About the reply's length or another number of the request.
        R"({"type":"error","error":{"type":"invalid_request_error","message":"max_tokens: 64000 > 32000, which is the maximum allowed number of output tokens for claude-opus-4-1"}})",
        R"({"error":{"message":"max_tokens is too large: 200000. This model supports at most 128000 completion tokens, whereas you provided 200000.","type":"invalid_request_error","param":"max_tokens","code":"invalid_value"}})",
        R"({"error":{"message":"Range of max_tokens should be [1, 8192]","type":"invalid_request_error","param":null,"code":"invalid_parameter_error"}})",
        R"({"error":"Input validation error: `max_new_tokens` must be <= 512. Given: 1000","error_type":"validation"})",
        // About a part of it.
        R"({"type":"error","error":{"type":"invalid_request_error","message":"messages.3.content.0.image.source.base64: image exceeds 5 MB maximum: 6291456 bytes > 5242880 bytes"}})",
        R"({"type":"error","error":{"type":"invalid_request_error","message":"A maximum of 4 blocks with cache_control may be provided. Found 5."}})",
        R"({"error":{"message":"Invalid 'tools': array too long. Expected an array with maximum length 128, but got an array with length 129 instead.","type":"invalid_request_error","param":"tools","code":"array_above_max_length"}})",
        R"({"error":{"message":"Invalid 'prompt_cache_key': string too long. Expected a string with maximum length 64, but got a string with length 65 instead.","type":"invalid_request_error","param":"prompt_cache_key","code":"string_above_max_length"}})",
        // Made up: a number before "maximum" was enough once.
        R"({"error":{"message":"too many pictures: 101 > 100 maximum","type":"invalid_request_error"}})",
        // About its form.
        R"({"error":{"code":500,"message":"Failed to parse tool call arguments as JSON: unexpected end of input","type":"server_error"}})",
        R"({"type":"error","error":{"type":"invalid_request_error","message":"messages.1.content.0.tool_use.id: String should match pattern '^[a-zA-Z0-9_-]+$'"}})",
        R"({"error":{"message":"Unsupported parameter: 'max_tokens' is not supported with this model. Use 'max_completion_tokens' instead.","type":"invalid_request_error","param":"max_tokens","code":"unsupported_parameter"}})",
        // llama.cpp, of one question and its batch.
        R"j({"error":{"code":400,"message":"the question and its options (900 tokens) are too large to process. increase the batch size (current batch size: 512)","type":"invalid_request_error"}})j");
    CAPTURE(body);
    for (const int status : {400, 413, 422, 500}) {
        CHECK_FALSE(is_context_overflow(
            Error{.kind = ErrorKind::http, .status = status, .body = std::string{body}}));
    }
    CHECK_FALSE(context_limit_from_error(body).has_value());
}

TEST_CASE("context overflow: a limit on requests is none, whatever it says",
          "[provider][catalog]") {
    for (const int status : {401, 402, 403, 404, 429, 502, 503, 529}) {
        CHECK_FALSE(is_context_overflow(Error{.kind = ErrorKind::http,
                                              .status = status,
                                              .body = R"({"error":"prompt is too long"})"}));
    }
}

TEST_CASE("catalog: a failed list is an error; models.dev failure is reported, not fatal",
          "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    t.push(response(401, "bad key"));
    const auto refused = run(catalog.models(ep("zai", "https://api.z.ai/api/coding/paas/v4")));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().status == 401);

    t.push(ok(kOpenAiList));
    t.push(net_error(lol::net::Code::resolve, "no dns"));
    const auto partial = run(catalog.models(ep("openai", "https://api.openai.com/v1")));
    REQUIRE(partial.has_value());
    CHECK(partial->models.size() == 1);
    REQUIRE(partial->metadata_error.has_value());
    CHECK(must(partial->metadata_error).provider == "models.dev");
}

TEST_CASE("catalog: fetch, enrich, cache 6 h, learn limits", "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    const auto openai = ep("openai", "https://api.openai.com/v1");

    t.push(ok(kOpenAiList));
    t.push(ok(kModelsDev));
    const auto first = run(catalog.models(openai));
    REQUIRE(first.has_value());
    CHECK(first->models[0].context == 400000);
    CHECK(t.requests[0].url == "https://api.openai.com/v1/models");
    CHECK(lol::net::find_header(t.requests[0].headers, "authorization") == "Bearer k");
    CHECK(t.requests[1].url == Catalog::kModelsDevUrl);

    clock.advance(Catalog::kTtl - std::chrono::minutes{1});
    const auto cached = run(catalog.models(openai));
    REQUIRE(cached.has_value());
    CHECK(cached->models == first->models);
    CHECK_FALSE(cached->stale);
    CHECK(t.requests.size() == 2); // no network

    catalog.learn_context(openai, "gpt-test", 272000);
    CHECK(must(catalog.find("openai", "gpt-test")).context == 272000);
    CHECK_FALSE(catalog.find("other", "gpt-test").has_value());

    clock.advance(std::chrono::hours{24 * 6}); // long expired: the old list at once, no request
    const auto old = run(catalog.models(openai));
    REQUIRE(old.has_value());
    CHECK(old->stale);
    CHECK(old->models.size() == 1);
    CHECK(t.requests.size() == 2);

    t.push(ok(kOpenAiList));
    t.push(ok(kModelsDev));
    REQUIRE(run(catalog.refresh(openai)).has_value());
    const auto fresh = run(catalog.models(openai));
    REQUIRE(fresh.has_value());
    CHECK_FALSE(fresh->stale);
    CHECK(fresh->fetched == clock.now());
    CHECK(t.requests.size() == 4);
    // The learned limit outlives the list cache: that server's list names none, and what models.dev
    // says is no word of the server's.
    CHECK(fresh->models[0].context == 272000);
    CHECK(must(catalog.find("openai", "gpt-test")).context == 272000);
    CHECK_FALSE(catalog.find("openai", "nope").has_value());
}

TEST_CASE("catalog: a warm start never reads models.dev; the enriched list expires with it",
          "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    const auto openai = ep("openai", "https://api.openai.com/v1");
    const auto second = ep("second", "https://api.openai.com/v1");
    {
        Catalog catalog(t, kv, clock);
        t.push(ok(kOpenAiList));
        t.push(ok(kModelsDev));
        REQUIRE(run(catalog.models(openai)).has_value());
    }
    clock.advance(std::chrono::hours{5});
    Catalog catalog(t, kv, clock);
    t.push(ok(kOpenAiList)); // a list fetched 5 h after the models.dev that enriches it
    REQUIRE(run(catalog.models(second)).has_value());
    REQUIRE(t.requests.size() == 3);

    const auto dev = kv.values.extract("models.dev:v5"); // reading it now would mean a fetch
    REQUIRE_FALSE(dev.empty());
    Catalog restarted(t, kv, clock);
    const auto warm = run(restarted.models(second));
    REQUIRE(warm.has_value());
    CHECK(warm->models[0].context == 400000);
    CHECK(must(restarted.find("second", "gpt-test")).context == 400000);
    CHECK(t.requests.size() == 3);

    clock.advance(std::chrono::hours{2}); // models.dev is 7 h old, the list 2 h
    CHECK(run(restarted.models(second))->stale);
    CHECK(t.requests.size() == 3);
    t.push(ok(kOpenAiList));
    t.push(ok(kModelsDev));
    REQUIRE(run(restarted.refresh(second)).has_value());
    REQUIRE(t.requests.size() == 5);
    CHECK(t.requests[4].url == Catalog::kModelsDevUrl);
    CHECK_FALSE(run(restarted.models(second))->stale);
}

namespace {

boost::asio::awaitable<bool> warmed(Catalog& catalog) {
    co_await catalog.warm();
    co_return true;
}

} // namespace

TEST_CASE("catalog: warmed before the first list, models.dev is not waited for",
          "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    t.push(net_error(lol::net::Code::resolve, "no dns")); // silent: the list says so if it lasts
    CHECK(run(warmed(catalog)));
    t.push(ok(kModelsDev));
    CHECK(run(warmed(catalog)));
    CHECK(run(warmed(catalog)));
    CHECK(t.requests.size() == 2);
    t.push(ok(kOpenAiList));
    const auto listed = run(catalog.models(ep("openai", "https://api.openai.com/v1")));
    REQUIRE(listed.has_value());
    CHECK(listed->models[0].context == 400000);
    CHECK(t.requests.size() == 3);
}

TEST_CASE("catalog: a refresh without a network keeps the old list and tries again later",
          "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    const auto openai = ep("openai", "https://api.openai.com/v1");
    t.push(ok(kOpenAiList));
    t.push(ok(kModelsDev));
    REQUIRE(run(catalog.models(openai)).has_value());
    clock.advance(std::chrono::hours{100});

    t.push(net_error(lol::net::Code::resolve, "no dns"));
    CHECK_FALSE(run(catalog.refresh(openai)).has_value());
    const auto old = run(catalog.models(openai));
    REQUIRE(old.has_value());
    CHECK(old->stale);
    CHECK(must(catalog.find("openai", "gpt-test")).pricing.has_value());

    // Not again at once: nothing is asked until the claim runs out.
    REQUIRE(run(catalog.refresh(openai)).has_value());
    CHECK(t.requests.size() == 3);
    clock.advance(std::chrono::minutes{2});
    t.push(ok(kOpenAiList));
    t.push(response(304, "")); // the fake has no ETag stored: a 304 is then no answer
    REQUIRE(run(catalog.refresh(openai)).has_value());
    CHECK(t.requests.size() == 5);
    CHECK(must(catalog.find("openai", "gpt-test")).context == 400000); // the old models.dev
}

TEST_CASE("catalog: of two lol processes one refreshes, and the other takes its list",
          "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog one(t, kv, clock);
    Catalog two(t, kv, clock);
    const auto openai = ep("openai", "https://api.openai.com/v1");
    t.push(ok(kOpenAiList));
    t.push(ok(kModelsDev));
    REQUIRE(run(one.models(openai)).has_value());
    REQUIRE(run(two.models(openai)).has_value());
    clock.advance(Catalog::kTtl);
    CHECK(one.stale("openai"));
    CHECK(two.stale("openai"));

    t.push(ok(R"({"data":[{"id":"gpt-test"},{"id":"gpt-new"}]})"));
    t.push(ok(kModelsDev));
    REQUIRE(run(one.refresh(openai)).has_value());
    REQUIRE(run(two.refresh(openai)).has_value());
    CHECK(t.requests.size() == 4);
    CHECK(two.find("openai", "gpt-new").has_value());
    CHECK_FALSE(two.stale("openai"));
    CHECK_FALSE(two.stale("never listed"));
}

TEST_CASE("catalog: a run keeps the prices it started with; a cap counts the dearer ones",
          "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    const auto router = ep("r", "https://models.example.test/v1");
    const auto list = [](std::string_view in, std::string_view cached) {
        return ok(std::format(R"({{"data":[{{"id":"acme/m","pricing":{{"prompt":"{}",)"
                              R"("completion":"0.000002","input_cache_read":"{}"}}}}]}})",
                              in,
                              cached));
    };
    CHECK_FALSE(catalog.run_price("r", "acme/m").has_value());
    t.push(list("0.000001", "0.0000001"));
    t.push(ok(kModelsDev));
    REQUIRE(run(catalog.models(router)).has_value());
    CHECK(must(catalog.run_price("r", "acme/m")).shown ==
          must(catalog.run_price("r", "acme/m")).cap);

    clock.advance(Catalog::kTtl);
    t.push(list("0.000005", "0.00000005"));
    t.push(ok(kModelsDev));
    REQUIRE(run(catalog.refresh(router)).has_value());
    const auto mid = must(catalog.run_price("r", "acme/m"));
    CHECK_THAT(mid.shown.in, Catch::Matchers::WithinAbs(1.0, 1e-9));
    CHECK_THAT(mid.cap.in, Catch::Matchers::WithinAbs(5.0, 1e-9));
    CHECK_THAT(mid.cap.out, Catch::Matchers::WithinAbs(2.0, 1e-9));
    CHECK_THAT(must(mid.cap.cache_read), Catch::Matchers::WithinAbs(0.1, 1e-9)); // never the lower

    catalog.begin_run();
    CHECK_THAT(must(catalog.run_price("r", "acme/m")).shown.in,
               Catch::Matchers::WithinAbs(5.0, 1e-9));

    // A long prompt's price that appears during the run counts for the cap from its threshold.
    clock.advance(Catalog::kTtl);
    t.push(ok(R"({"data":[{"id":"acme/m","pricing":{"prompt":"0.000001","completion":"0.000002",)"
              R"("overrides":[{"min_prompt_tokens":1000,"prompt":"0.000009",)"
              R"("completion":"0.000001"}]}}]})"));
    t.push(ok(kModelsDev));
    REQUIRE(run(catalog.refresh(router)).has_value());
    const auto cap = must(catalog.run_price("r", "acme/m")).cap;
    CHECK_THAT(cap.at(999).in, Catch::Matchers::WithinAbs(5.0, 1e-9));
    CHECK_THAT(cap.at(1000).in, Catch::Matchers::WithinAbs(9.0, 1e-9));
    CHECK_THAT(cap.at(1000).out, Catch::Matchers::WithinAbs(2.0, 1e-9));
}

TEST_CASE("catalog: a price by the hour counts in the hours it holds", "[provider][catalog]") {
    // Failure first: the hours were ignored, so lol showed $0.30 where $0.60 was due, and a cap
    // let a run go to twice its limit.
    FakeTransport t;
    MemoryKv kv;
    using namespace std::chrono_literals;
    const auto monday = SystemTime{std::chrono::sys_days{std::chrono::year{2026} / 12 / 14}};
    FakeClock clock(monday + 30min);
    Catalog catalog(t, kv, clock);
    const auto router = ep("r", "https://models.example.test/v1");
    t.push(ok(R"({"data":[
      {"id":"acme/peak","pricing":{"prompt":"0.00000015","completion":"0.0000006","overrides":[
        {"utc_days":["monday","tuesday","wednesday","thursday","friday"],"utc_start":100,
         "utc_end":400,"prompt":"0.0000003","completion":"0.0000012"},
        {"utc_days":["monday","tuesday","wednesday","thursday","friday"],"utc_start":1000,
         "utc_end":0,"prompt":"0.00000015","completion":"0.0000006"}]}},
      {"id":"acme/night","pricing":{"prompt":"0.000002","completion":"0.000002","overrides":[
        {"utc_start":1500,"utc_end":130,"prompt":"0.000001","completion":"0.000001"}]}},
      {"id":"acme/friday","pricing":{"prompt":"0.000001","completion":"0.000001","overrides":[
        {"utc_days":["friday"],"utc_start":2200,"utc_end":200,"prompt":"0.000004",
         "completion":"0.000001"},
        {"utc_days":["saturday"],"prompt":"0.000003","completion":"0.000003"},
        {"utc_days":["someday"],"prompt":"0.000009","completion":"0.000009"},
        {"utc_start":2570,"prompt":"0.000009","completion":"0.000009"}]}}]})"));
    t.push(ok(kModelsDev));
    REQUIRE(run(catalog.models(router)).has_value());
    const auto at = [&](std::chrono::minutes since_monday, std::string_view model) {
        FakeClock then(monday + since_monday);
        Catalog later(t, kv, then); // from the cache: the hours are kept with the list
        REQUIRE(run(later.models(router)).has_value());
        const auto price = must(later.run_price("r", model));
        CHECK(price.shown == price.cap);
        CHECK(price.shown.hours.empty());
        return price.cap;
    };
    const auto costs = [&](std::chrono::minutes when, std::string_view model, double in) {
        INFO(model << " at " << when.count() << " min");
        CHECK_THAT(at(when, model).in, Catch::Matchers::WithinAbs(in, 1e-9));
    };
    costs(59min, "acme/peak", 0.15);
    costs(1h, "acme/peak", 0.3);
    costs(3h + 59min, "acme/peak", 0.3);
    costs(4h, "acme/peak", 0.15);
    CHECK_THAT(at(2h, "acme/peak").out, Catch::Matchers::WithinAbs(1.2, 1e-9));
    // Past midnight, every day.
    costs(1h + 29min, "acme/night", 1);
    costs(1h + 30min, "acme/night", 2);
    costs(5h + 15h, "acme/night", 1);
    // Friday's night is over on Saturday, and of two that hold at once the dearer counts.
    constexpr auto kFriday = 4 * 24h;
    costs(kFriday + 1h, "acme/friday", 1);
    costs(kFriday + 22h, "acme/friday", 4);
    costs(kFriday + 25h, "acme/friday", 4);
    CHECK_THAT(at(kFriday + 25h, "acme/friday").out, Catch::Matchers::WithinAbs(3, 1e-9));
    costs(kFriday + 27h, "acme/friday", 3);
    costs(kFriday + 48h, "acme/friday", 1);

    // One run goes through the hours: what it shows is that of the hour, too.
    CHECK_THAT(must(catalog.run_price("r", "acme/peak")).shown.in,
               Catch::Matchers::WithinAbs(0.15, 1e-9));
    clock.advance(1h);
    CHECK_THAT(must(catalog.run_price("r", "acme/peak")).shown.in,
               Catch::Matchers::WithinAbs(0.3, 1e-9));
}

TEST_CASE("catalog: a long prompt's prices are read from every list that has them",
          "[provider][catalog]") {
    // Failure first: they were ignored, so a 150k prompt to Claude Haiku showed, and counted for
    // --max-cost, a fifth of its price.
    const auto check = [](const std::optional<Pricing>& pricing) {
        const auto& list = must(pricing);
        const auto near = [](double v) { return Catch::Matchers::WithinAbs(v, 1e-9); };
        CHECK_THAT(list.at(99'999).in, near(0.1));
        const auto dear = list.at(100'000);
        CHECK_THAT(dear.in, near(0.5));
        CHECK_THAT(dear.out, near(2.5));
        CHECK_THAT(must(dear.cache_read), near(0.05));
        CHECK_THAT(must(dear.cache_write), near(0.625));
    };
    const auto listed = parse_model_list(R"json({"data":[{"id":"anthropic/claude-h","pricing":{
      "prompt":"0.0000001","completion":"0.0000005","input_cache_read":"0.00000001",
      "input_cache_write":"0.000000125","overrides":[{"min_prompt_tokens":100000,
      "prompt":"0.0000005","completion":"0.0000025","input_cache_read":"0.00000005",
      "input_cache_write":"0.000000625"}]}}]})json");
    REQUIRE(listed.has_value());
    check(listed->front().pricing);

    const auto dev = parse_models_dev(R"json({"anthropic":{"models":{"claude-h":{"cost":{
      "input":0.1,"output":0.5,"cache_read":0.01,"cache_write":0.125,"tiers":[
      {"input":0.5,"output":2.5,"cache_read":0.05,"cache_write":0.625,
       "tier":{"type":"context","size":100000}}]}}}}})json");
    REQUIRE(dev.has_value());
    check(dev->at("anthropic/claude-h").pricing);
    // The cached copy too.
    check(must(model_from_json(to_json(dev->at("anthropic/claude-h")))).pricing);

    std::vector<ModelInfo> models{ModelInfo{.id = "claude-h"}};
    apply_gateway_catalog(R"json({"data":[{"id":"claude-h","pricing":{"input_per_mtok":0.1,
      "output_per_mtok":0.5,"cache_read_per_mtok":0.01,"cache_write_per_mtok":0.125,
      "long_context":{"from_prompt_tokens":100000,"input_per_mtok":0.5,"output_per_mtok":2.5,
      "cache_read_per_mtok":0.05,"cache_write_per_mtok":0.625}}}]})json",
                          models);
    check(models.front().pricing);
}

TEST_CASE("catalog: a price below zero is none", "[provider][catalog]") {
    // OpenRouter lists its routers (openrouter/auto and eight more, 2026-12-22) at "-1": what they
    // cost depends on who answers. Failure first: a cut reply of one counted as minus thousands of
    // dollars, and --max-cost never tripped again.
    const auto listed = parse_model_list(
        R"json({"data":[{"id":"openrouter/auto","pricing":{"prompt":"-1","completion":"-1"}},
          {"id":"a/half","pricing":{"prompt":"0.000001","completion":"-1"}},
          {"id":"a/cached","pricing":{"prompt":"0.000001","completion":"0.000002",
           "input_cache_read":"-1","input_cache_write":"-0.5"}},
          {"id":"a/free","pricing":{"prompt":"0","completion":"0"}}]})json");
    REQUIRE(listed.has_value());
    REQUIRE(listed->size() == 4);
    CHECK_FALSE(listed->at(0).pricing.has_value());
    CHECK_FALSE(listed->at(1).pricing.has_value());
    CHECK(must(listed->at(2).pricing) == Pricing{.in = 1, .out = 2}); // the cache's is unknown
    CHECK(must(listed->at(3).pricing) == Pricing{});                  // 0 is a price

    // Nor from the copy an earlier build stored.
    const auto stored = model_from_json(
        boost::json::parse(R"({"id":"m","pricing":{"in":-1000000,"out":-1000000}})"));
    CHECK_FALSE(must(stored).pricing.has_value());
}

TEST_CASE("catalog: a price that depends on who answers is not filled in from elsewhere",
          "[provider][catalog]") {
    // Failure first: models.dev's number for it became the price, and --max-cost let it run.
    const auto dev = parse_models_dev(R"json({"openrouter":{"id":"openrouter","models":{
      "openrouter/auto":{"id":"openrouter/auto","cost":{"input":1,"output":2},"limit":{"context":7}},
      "a/new":{"id":"a/new","cost":{"input":1,"output":2}}}}})json");
    REQUIRE(dev.has_value());
    const auto listed = parse_model_list(
        R"json({"data":[{"id":"openrouter/auto","pricing":{"prompt":"-1","completion":"-1"}},
          {"id":"a/new"}]})json");
    REQUIRE(listed.has_value());
    std::vector<ModelInfo> models;
    for (const auto& model : *listed) { // the list is kept in the cache before it is enriched
        models.push_back(must(model_from_json(to_json(model))));
    }
    enrich(models, *dev, "openrouter");
    CHECK_FALSE(models.at(0).pricing.has_value());
    CHECK(models.at(0).context == 7);
    CHECK(models.at(1).pricing == Pricing{.in = 1, .out = 2}); // not said is filled in
}

TEST_CASE("catalog: a list an earlier build cached is fetched again", "[provider][catalog]") {
    // Failure first: it did not say that a price varies, and its made-up one let --max-cost run;
    // a v3 one does not say whose accounts serve a model, a v5 one not what it costs at which hour.
    const std::string version = GENERATE("catalog:v2", "catalog:v3", "catalog:v5");
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    const auto router = ep("openrouter", "https://openrouter.ai/api/v1");
    const auto list = [](std::string_view price) {
        return ok(std::format(
            R"({{"data":[{{"id":"openrouter/auto","pricing":{{"prompt":"{0}","completion":"{0}"}}}}]}})",
            price));
    };
    {
        Catalog earlier(t, kv, clock);
        t.push(list("0.000001"));
        t.push(ok("{}")); // models.dev
        REQUIRE(run(earlier.models(router)).has_value());
    }
    MemoryKv old;
    for (const auto& [key, value] : kv.values) {
        const auto at = key.find("catalog:v");
        old.put(at == std::string::npos ? key : key.substr(0, at) + version + key.substr(at + 10),
                value);
    }
    REQUIRE(std::ranges::any_of(old.values, [&](const auto& row) {
        return row.first.starts_with("enriched:" + version + ":");
    }));
    Catalog catalog(t, old, clock);
    t.push(list("-1"));
    REQUIRE(run(catalog.models(router)).has_value());
    CHECK(t.requests.back().url == "https://openrouter.ai/api/v1/models");
    CHECK_FALSE(must(catalog.find("openrouter", "openrouter/auto")).pricing.has_value());
}

TEST_CASE("catalog: a learned window of an earlier build is learned again", "[provider][catalog]") {
    // Builds of this branch stored a key's tokens per minute under it.
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    const auto openai = ep("openai", "https://api.openai.com/v1");
    kv.put("context:openai:" + endpoint_identity(openai.base_url), R"({"gpt-test":12000})");
    // And those until 1.16.3 did not say since when it held.
    kv.put("context:v2:openai:" + endpoint_identity(openai.base_url), R"({"gpt-test":8192})");
    Catalog catalog(t, kv, clock);
    t.push(ok(kOpenAiList));
    t.push(ok(kModelsDev));
    REQUIRE(run(catalog.models(openai)).has_value());
    CHECK(must(catalog.find("openai", "gpt-test")).context == 400000);
}

TEST_CASE("catalog: a learned window holds for a week, and no longer than the server's own list",
          "[provider][catalog]") {
    // Failure first: it was kept for ever, also against what the server's list said later.
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    const auto local = ep("local", "http://localhost:8080/v1");
    // llama-server's list (tools/server/server-context.cpp): what it runs with, and what the model
    // was trained on.
    const auto list = [](int window) {
        return ok(std::format(
            R"({{"object":"list","data":[{{"id":"qwen","object":"model","owned_by":"llamacpp",)"
            R"("meta":{{"n_vocab":151936,"n_ctx":{},"n_ctx_train":262144}}}}]}})",
            window));
    };
    Catalog catalog(t, kv, clock);
    const auto window = [&] { return must(catalog.find("local", "qwen")).context; };
    t.push(list(131072));
    t.push(ok(kModelsDev));
    REQUIRE(run(catalog.models(local)).has_value());
    CHECK(window() == 131072);

    // Started anew with -c 8192: the list in the cache is older than what the server says now.
    clock.advance(std::chrono::minutes{1});
    catalog.learn_context(local, "qwen", 8192);
    CHECK(window() == 8192);
    REQUIRE(run(catalog.models(local)).has_value());
    CHECK(window() == 8192);

    SECTION("a list read since says how it is by now") {
        clock.advance(Catalog::kTtl);
        t.push(list(65536));
        t.push(ok(kModelsDev));
        REQUIRE(run(catalog.refresh(local)).has_value());
        CHECK(window() == 65536);
        Catalog later(t, kv, clock);
        REQUIRE(run(later.models(local)).has_value());
        CHECK(must(later.find("local", "qwen")).context == 65536);
    }
    SECTION("no list was read since: a week") {
        clock.advance(std::chrono::hours{24 * 7} - std::chrono::minutes{1});
        CHECK(window() == 8192);
        clock.advance(std::chrono::minutes{1});
        CHECK(window() == 131072);
        Catalog later(t, kv, clock);
        REQUIRE(run(later.models(local)).has_value());
        CHECK(must(later.find("local", "qwen")).context == 131072);
    }
}

TEST_CASE("models.dev: what is kept answers as the whole document does", "[provider][catalog]") {
    constexpr std::string_view kMany = R"json({
      "zz-shop":{"models":{"acme/rare":{"id":"acme/rare","limit":{"context":7,"output":1}},
                           "gpt-test":{"id":"gpt-test","limit":{"context":9,"output":1}}}},
      "aa-shop":{"models":{"acme/rare":{"id":"acme/rare","limit":{"context":5,"output":1}}}},
      "openai":{"models":{"gpt-test":{"id":"gpt-test","limit":{"context":400000,"output":1},
                                      "cost":{"input":1,"output":2}}}}})json";
    const auto all = parse_models_dev(kMany);
    REQUIRE(all.has_value());
    const auto kept = needed_of(*all);
    CHECK(kept.size() < all->size());
    for (const std::string_view seller : {"openai", ""}) {
        std::vector<ModelInfo> a{ModelInfo{.id = "gpt-test"}, ModelInfo{.id = "x/rare"}};
        auto b = a;
        enrich(a, *all, seller);
        enrich(b, kept, seller);
        CHECK(a == b);
    }
}

TEST_CASE("catalog: another base URL, dialect or API key never gets the cached list",
          "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    auto endpoint = ep("p", "https://one.example.test/v1");
    endpoint.key = "sk-old-account";
    t.push(ok(kOpenAiList));
    t.push(ok(kModelsDev));
    REQUIRE(run(catalog.models(endpoint)).has_value());

    const auto changed = GENERATE(0, 1, 2);
    if (changed == 0) {
        endpoint.base_url = "https://two.example.test/v1";
    } else if (changed == 1) {
        endpoint.key = "sk-new-account";
    } else {
        endpoint.dialect = Dialect::anthropic;
    }
    t.push(ok(R"({"data":[{"id":"other-model"}]})"));
    const auto other = run(catalog.models(endpoint));
    REQUIRE(other.has_value());
    REQUIRE(other->models.size() == 1);
    CHECK(other->models[0].id == "other-model");
    CHECK(t.requests.size() == 3);
    for (const auto& [key, value] : kv.values) {
        CHECK_FALSE((key + value).contains("-account")); // only a digest of the API key is kept
    }
}

TEST_CASE("catalog: a model the cached list lacks is looked up at once, with its price",
          "[provider][catalog]") {
    constexpr std::string_view kNewList =
        R"json({"data":[{"id":"gpt-test"},{"id":"gpt-new"}]})json";
    constexpr std::string_view kNewDev = R"json({"openai":{"models":{
        "gpt-test":{"id":"gpt-test","cost":{"input":1.5,"output":12}},
        "gpt-new":{"id":"gpt-new","limit":{"context":500000,"output":1000},
                   "cost":{"input":2,"output":20}}}}})json";
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    const auto openai = ep("openai", "https://api.openai.com/v1");
    {
        Catalog catalog(t, kv, clock);
        t.push(ok(kOpenAiList));
        t.push(ok(kModelsDev));
        REQUIRE(run(catalog.models(openai)).has_value());
    }
    clock.advance(std::chrono::hours{1}); // the caches are fresh, and older than gpt-new
    Catalog catalog(t, kv, clock);

    SECTION("find, models, find: how the app prices a model for --max-cost") {
        CHECK_FALSE(catalog.find("openai", "gpt-new").has_value());
        t.push(ok(kNewList));
        t.push(ok(kNewDev));
        REQUIRE(run(catalog.models(openai)).has_value());
        const auto found = must(catalog.find("openai", "gpt-new"));
        CHECK(found.pricing == Pricing{.in = 2, .out = 20});
        CHECK(found.context == 500000);
        CHECK(t.requests.size() == 4);
        Catalog restarted(t, kv, clock);
        REQUIRE(run(restarted.models(openai)).has_value());
        CHECK(must(restarted.find("openai", "gpt-new")).pricing == Pricing{.in = 2, .out = 20});
        // Today's models.dev prices every model, not only the one that was missing.
        CHECK(must(restarted.find("openai", "gpt-test")).pricing == Pricing{.in = 1.5, .out = 12});
        CHECK(t.requests.size() == 4); // cached again
    }
    SECTION("models.dev is down: reported, not cached, asked again") {
        CHECK_FALSE(catalog.find("openai", "gpt-new").has_value());
        t.push(ok(kNewList));
        t.push(net_error(lol::net::Code::resolve, "no dns"));
        const auto down = run(catalog.models(openai));
        REQUIRE(down.has_value());
        CHECK(down->metadata_error.has_value());
        CHECK(down->models.size() == 2);
        t.push(ok(kNewDev));
        const auto up = run(catalog.models(openai));
        REQUIRE(up.has_value());
        CHECK_FALSE(up->metadata_error.has_value());
        CHECK(must(catalog.find("openai", "gpt-new")).pricing == Pricing{.in = 2, .out = 20});
        CHECK(t.requests.size() == 5);
    }
    SECTION("a miss the cache can answer costs no request") {
        CHECK_FALSE(catalog.find("openai", "gpt-test").has_value()); // nothing loaded yet
        REQUIRE(run(catalog.models(openai)).has_value());
        CHECK(must(catalog.find("openai", "gpt-test")).pricing.has_value());
        CHECK(t.requests.size() == 2);
    }
    SECTION("a model nobody lists costs one request per miss, not one per listing") {
        CHECK_FALSE(catalog.find("openai", "typo").has_value());
        t.push(ok(kOpenAiList));
        REQUIRE(run(catalog.models(openai)).has_value());
        REQUIRE(run(catalog.models(openai)).has_value());
        CHECK(t.requests.size() == 3);
        CHECK_FALSE(catalog.find("openai", "typo").has_value());
    }
    SECTION("the same wrong name again within a minute costs no request, another name does") {
        CHECK_FALSE(catalog.find("openai", "typo").has_value());
        t.push(ok(kOpenAiList));
        REQUIRE(run(catalog.models(openai)).has_value());
        CHECK_FALSE(catalog.find("openai", "typo").has_value());
        REQUIRE(run(catalog.models(openai)).has_value());
        CHECK(t.requests.size() == 3);

        // Two wrong names in turn: one request each.
        t.push(ok(kOpenAiList));
        for (const auto* name : {"typo-2", "typo", "typo-2"}) {
            CHECK_FALSE(catalog.find("openai", name).has_value());
            REQUIRE(run(catalog.models(openai)).has_value());
        }
        CHECK(t.requests.size() == 4);

        CHECK_FALSE(catalog.find("openai", "gpt-new").has_value());
        t.push(ok(kNewList));
        t.push(ok(kNewDev));
        REQUIRE(run(catalog.models(openai)).has_value());
        CHECK(must(catalog.find("openai", "gpt-new")).pricing.has_value());

        clock.advance(std::chrono::minutes{1});
        CHECK_FALSE(catalog.find("openai", "typo").has_value());
        t.push(ok(kNewList));
        REQUIRE(run(catalog.models(openai)).has_value());
        CHECK(t.requests.size() == 7);
    }
    SECTION("the list cannot be refetched: an error, and the cached list stays") {
        CHECK_FALSE(catalog.find("openai", "gpt-new").has_value());
        t.push(net_error(lol::net::Code::resolve, "no dns"));
        CHECK_FALSE(run(catalog.models(openai)).has_value());
        REQUIRE(run(catalog.models(openai)).has_value());
        CHECK(t.requests.size() == 3);
    }
}

TEST_CASE("catalog: a model cached without a price gets one once models.dev has it",
          "[provider][catalog]") {
    constexpr std::string_view kPriced =
        R"json({"openai":{"models":{"gpt-test":{"id":"gpt-test","cost":{"input":2,"output":20}}}}})json";
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    const auto openai = ep("openai", "https://api.openai.com/v1");
    Catalog catalog(t, kv, clock);
    t.push(ok(kOpenAiList));
    t.push(ok(R"({"openai":{"models":{}}})"));
    REQUIRE(run(catalog.models(openai)).has_value());
    CHECK_FALSE(must(catalog.find("openai", "gpt-test")).pricing.has_value());

    clock.advance(std::chrono::minutes{59}); // asked less than an hour ago: no download
    REQUIRE(run(catalog.models(openai)).has_value());
    CHECK_FALSE(must(catalog.find("openai", "gpt-test")).pricing.has_value());
    CHECK(t.requests.size() == 2);

    clock.advance(std::chrono::minutes{1});
    t.push(ok(kPriced));
    REQUIRE(run(catalog.models(openai)).has_value());
    CHECK(must(catalog.find("openai", "gpt-test")).pricing == Pricing{.in = 2, .out = 20});
    CHECK(t.requests.size() == 3);
}

TEST_CASE("catalog: a price its own provider adds later is found, asking at most hourly",
          "[provider][catalog]") {
    constexpr std::string_view kFree = R"({"data":[{"id":"acme/m"}]})";
    constexpr std::string_view kPriced =
        R"({"data":[{"id":"acme/m","pricing":{"prompt":"0.000001","completion":"0.000002"}}]})";
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    const auto local =
        ep("local", "https://models.example.test/v1"); // models.dev has no such seller
    {
        Catalog catalog(t, kv, clock);
        t.push(ok(kFree));
        t.push(ok(kModelsDev));
        REQUIRE(run(catalog.models(local)).has_value());
    }
    // A new process, as `lol --max-cost` is: it looks the model up before any list is loaded.
    Catalog catalog(t, kv, clock);
    const auto price = [&] {
        (void)catalog.find("local", "acme/m");
        REQUIRE(run(catalog.models(local)).has_value());
        return must(catalog.find("local", "acme/m")).pricing;
    };
    clock.advance(std::chrono::minutes{59});
    CHECK_FALSE(price().has_value());
    CHECK(t.requests.size() == 2);

    clock.advance(std::chrono::minutes{1});
    SECTION("the list has it now") {
        t.push(ok(kPriced));
        CHECK(price() == Pricing{.in = 1, .out = 2});
        CHECK(t.requests.size() == 3);
        CHECK(price().has_value());
        CHECK(t.requests.size() == 3);
    }
    SECTION("still none: the next hour costs nothing") {
        t.push(ok(kFree));
        CHECK_FALSE(price().has_value());
        CHECK_FALSE(price().has_value());
        CHECK(t.requests.size() == 3);
    }
    SECTION("the provider is down: the cached list answers, and it is asked again in an hour") {
        t.push(net_error(lol::net::Code::resolve, "no dns"));
        CHECK_FALSE(price().has_value());
        CHECK_FALSE(price().has_value());
        Catalog restarted(t, kv, clock);
        CHECK_FALSE(restarted.find("local", "acme/m").has_value());
        REQUIRE(run(restarted.models(local)).has_value());
        CHECK(t.requests.size() == 3);

        clock.advance(std::chrono::hours{1});
        t.push(ok(kPriced));
        CHECK(price() == Pricing{.in = 1, .out = 2});
    }
}

TEST_CASE("catalog: finding a listed model without a price does not forget the absent one",
          "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    const auto openai = ep("openai", "https://api.openai.com/v1");
    Catalog catalog(t, kv, clock);
    t.push(ok(kOpenAiList));
    t.push(ok(R"({"openai":{"models":{}}})"));
    REQUIRE(run(catalog.models(openai)).has_value());
    clock.advance(std::chrono::minutes{1});

    CHECK_FALSE(catalog.find("openai", "gpt-new").has_value());
    CHECK_FALSE(must(catalog.find("openai", "gpt-test")).pricing.has_value());
    t.push(ok(R"({"data":[{"id":"gpt-test"},{"id":"gpt-new"}]})"));
    t.push(ok(R"({"openai":{"models":{"gpt-test":{"id":"gpt-test","cost":{"input":1,"output":2}},
                                      "gpt-new":{"id":"gpt-new","cost":{"input":3,"output":4}}}}})"));
    REQUIRE(run(catalog.models(openai)).has_value());
    CHECK(must(catalog.find("openai", "gpt-new")).pricing == Pricing{.in = 3, .out = 4});
    CHECK(must(catalog.find("openai", "gpt-test")).pricing == Pricing{.in = 1, .out = 2});
    CHECK(t.requests.size() == 4);
}

TEST_CASE("catalog: an ambiguous alias is looked up again, at most hourly", "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    const auto local = ep("local", "https://models.example.test/v1");
    Catalog catalog(t, kv, clock);
    t.push(ok(R"({"data":[{"id":"openai/acme/m"},{"id":"anthropic/acme/m"}]})"));
    t.push(ok(kModelsDev));
    for (int i = 0; i < 3; ++i) {
        CHECK_FALSE(catalog.find("local", "acme/m").has_value());
        REQUIRE(run(catalog.models(local)).has_value());
    }
    CHECK(t.requests.size() == 2);

    clock.advance(std::chrono::hours{1}); // the provider lists the exact id by now
    CHECK_FALSE(catalog.find("local", "acme/m").has_value());
    t.push(ok(R"({"data":[{"id":"openai/acme/m"},{"id":"anthropic/acme/m"},{"id":"acme/m"}]})"));
    REQUIRE(run(catalog.models(local)).has_value());
    CHECK(must(catalog.find("local", "acme/m")).id == "acme/m");
    CHECK(t.requests.size() == 3);
}

TEST_CASE("catalog: Anthropic lists are paged", "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    t.push(ok(kAnthropicPage1));
    t.push(ok(kAnthropicPage2));
    t.push(ok("{}"));
    const auto r =
        run(catalog.models(ep("anthropic", "https://api.anthropic.com", Dialect::anthropic)));
    REQUIRE(r.has_value());
    REQUIRE(r->models.size() == 2);
    CHECK(t.requests[0].url == "https://api.anthropic.com/v1/models?limit=1000");
    CHECK(t.requests[1].url ==
          "https://api.anthropic.com/v1/models?limit=1000&after_id=claude-test");
    CHECK(lol::net::find_header(t.requests[0].headers, "x-api-key") == "k");
}

TEST_CASE("probe: list shapes and dialect choice", "[provider][probe]") {
    CHECK(model_list_shape("nope") == ListShape::unknown);
    CHECK(model_list_shape(kOpenAiList) == ListShape::openai);
    CHECK(model_list_shape(kOpenRouterList) == ListShape::openai);
    CHECK(model_list_shape(kAnthropicPage1) == ListShape::anthropic);

    const Capabilities both{.anthropic = true, .openai_chat = true};
    CHECK(pick_dialect(both, "claude-opus-test") == Dialect::anthropic);
    CHECK(pick_dialect(both, "glm-test") == Dialect::openai_chat);
    CHECK(pick_dialect({.anthropic = true}, "glm-test") == Dialect::anthropic);
    CHECK(pick_dialect({.openai_chat = true, .openai_responses = true}, "gpt-test") ==
          Dialect::openai_responses);
    CHECK(pick_dialect({}, "x") == Dialect::openai_chat);
    // What a gateway says of the model itself beats the guess from its name, never what the host
    // speaks at all.
    CHECK(pick_dialect(both, "gpt-test", Dialect::anthropic) == Dialect::anthropic);
    CHECK(pick_dialect(both, "claude-opus-test", Dialect::openai_chat) == Dialect::openai_chat);
}

TEST_CASE("probe: a refused key is an error and is not cached", "[provider][probe]") {
    FakeTransport t;
    MemoryKv kv;
    const auto router = ep("mar", "https://router.example.test");
    t.push(response(401, "invalid key"));
    t.push(response(401, "invalid x-api-key"));
    const auto r = run(probe(t, kv, router));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().status == 401);
    CHECK(kv.values.empty());

    t.push(response(401, "invalid key")); // and no list at all the Anthropic way: still refused
    t.push(response(404, "not found"));
    const auto again = run(probe(t, kv, router));
    REQUIRE_FALSE(again.has_value());
    CHECK(again.error().status == 401);
    CHECK(kv.values.empty());
}

TEST_CASE("probe: a router listing Claude models is asked one token in Anthropic format",
          "[provider][probe]") {
    FakeTransport t;
    MemoryKv kv;
    const auto router = ep("mar", "https://router.example.test");
    t.push(ok(kOpenRouterList));
    t.push(ok(R"({"type":"message","content":[{"type":"text","text":"h"}]})"));
    const auto r = run(probe(t, kv, router));
    REQUIRE(r.has_value());
    CHECK(*r == Capabilities{.anthropic = true, .openai_chat = true});
    REQUIRE(t.requests.size() == 2);
    CHECK(t.requests[0].url == "https://router.example.test/v1/models");
    CHECK(t.requests[1].url == "https://router.example.test/v1/messages");
    CHECK(boost::json::parse(t.requests[1].body).at("max_tokens") == 1);

    // Cached: the second probe makes no request.
    const auto again = run(probe(t, kv, router));
    CHECK(*again == *r);
    CHECK(t.requests.size() == 2);
}

TEST_CASE("probe: multi-ai-router's list says that it speaks Anthropic: no test request",
          "[provider][probe]") {
    FakeTransport t;
    MemoryKv kv;
    t.push(ok(R"({"data":[{"id":"gpt-6.2-sol","owned_by":"openai-oauth",)"
              R"("billing_class":"subscription"}]})"));
    const auto r = run(probe(t, kv, ep("mar", "https://router.example.test")));
    REQUIRE(r.has_value());
    CHECK(*r == Capabilities{.anthropic = true, .openai_chat = true});
    CHECK(t.requests.size() == 1);
}

TEST_CASE("probe: Anthropic itself, OpenAI itself, and a list that is missing",
          "[provider][probe]") {
    FakeTransport t;
    MemoryKv kv;
    t.push(response(401, R"({"type":"error","error":{"type":"authentication_error"}})"));
    t.push(ok(kAnthropicPage2));
    CHECK(*run(probe(t, kv, ep("anthropic", "https://api.anthropic.com"))) ==
          Capabilities{.anthropic = true});
    // One way at a time: a router that speaks both answers in the shape the headers ask for.
    REQUIRE(t.requests.size() == 2);
    const auto has = [](const lol::net::Request& q, std::string_view name) {
        return std::ranges::any_of(q.headers, [&](const auto& h) { return h.name == name; });
    };
    CHECK(has(t.requests[0], "authorization"));
    CHECK_FALSE(has(t.requests[0], "anthropic-version"));
    CHECK_FALSE(has(t.requests[0], "x-api-key"));
    CHECK(has(t.requests[1], "anthropic-version"));
    CHECK_FALSE(has(t.requests[1], "authorization"));

    t.push(ok(kOpenAiList));
    CHECK(*run(probe(t, kv, ep("openai", "https://api.openai.com/v1"))) ==
          Capabilities{.openai_chat = true, .openai_responses = true});

    t.push(response(404, "not found")); // no list
    t.push(response(404, "not found")); // and no Messages API
    CHECK(*run(probe(t, kv, ep("local", "http://localhost:8000/v1"))) ==
          Capabilities{.openai_chat = true});
    CHECK(*run(probe(t, kv, ep("local", "http://localhost:8000/v1"))) ==
          Capabilities{.openai_chat = true});
    CHECK(t.requests.size() == 5); // remembered
}

TEST_CASE("probe: a gateway without a list is asked in Anthropic's format before Chat is assumed",
          "[provider][probe]") {
    // Failure first: taken for OpenAI's format, and for good: every request was a 404.
    struct Case {
        const char* who;
        lol::net::Response messages; // to one token in Anthropic's format
        lol::net::Response chat;     // then in Chat's, when it has the first
        Capabilities found;
        bool kept = true; // the answer is remembered
    };

    const auto missing = response(404, R"({"detail":"Not Found"})");
    const std::vector<Case> cases{
        {"it answers", ok(R"({"type":"message","content":[]})"), missing, {.anthropic = true}},
        {"it knows no such model",
         response(
             404,
             R"({"type":"error","error":{"type":"not_found_error","message":"model: claude"}})"),
         response(404,
                  R"({"type":"error","error":{"type":"not_found_error","message":"Not found"}})"),
         {.anthropic = true}},
        {"nor does this one, in words of its own",
         response(404, R"({"error":{"message":"Unknown model, please check the model code."}})"),
         missing,
         {.anthropic = true}},
        {"it refuses the request",
         response(400, R"({"error":{"code":"1211","message":"Unknown model"}})"),
         missing,
         {.anthropic = true}},
        {"it refuses the key, in Anthropic's words",
         response(401, R"({"type":"error","error":{"type":"authentication_error","message":"x"}})"),
         missing,
         {.anthropic = true}},
        {"it has both",
         ok(R"({"type":"message","content":[]})"),
         response(400, R"({"error":{"message":"no such model"}})"),
         {.anthropic = true, .openai_chat = true}},
        {"it has neither path", missing, missing, {.openai_chat = true}},
        {"the key comes before the path",
         response(401, R"({"error":"Unauthorized"})"),
         missing,
         {.openai_chat = true},
         false},
        {"it is down", response(503, "busy"), missing, {.openai_chat = true}, false},
        {"a page", ok("<html>welcome</html>"), missing, {.openai_chat = true}, false},
    };
    for (const auto& c : cases) {
        CAPTURE(c.who);
        for (const unsigned no_list : {404U, 405U}) {
            FakeTransport t;
            MemoryKv kv;
            t.push(response(no_list, "404 page not found"));
            t.push(c.messages);
            t.push(c.chat);
            auto gateway = ep("env", "https://gateway.example.test");
            gateway.bearer = true; // ANTHROPIC_AUTH_TOKEN
            CHECK(*run(probe(t, kv, gateway)) == c.found);
            CHECK(kv.values.size() == (c.kept ? 1U : 0U));
            REQUIRE(t.requests.size() == (c.found.anthropic ? 3U : 2U));
            CHECK(t.requests[1].url == "https://gateway.example.test/v1/messages");
            const auto asked = boost::json::parse(t.requests[1].body);
            CHECK(asked.at("max_tokens") == 1);
            CHECK(lol::net::find_header(t.requests[1].headers, "authorization") == "Bearer k");
            if (c.found.anthropic) {
                CHECK(t.requests[2].url == "https://gateway.example.test/v1/chat/completions");
            }
            CHECK(pick_dialect(c.found, "claude-opus-test") ==
                  (c.found.anthropic ? Dialect::anthropic : Dialect::openai_chat));
        }
    }
}

TEST_CASE("probe: a gateway's Messages are used when its Chat says nothing, and it is asked again",
          "[provider][probe]") {
    // Failure first: a busy moment was remembered as "no Chat", so every model that is no Claude
    // went to Messages for good; and a timeout kept the Messages it had found from being used.
    const auto gateway = ep("env", "https://gateway.example.test");
    const auto message = ok(R"({"type":"message","content":[]})");
    const auto read = response(400, R"({"error":{"message":"no such model"}})");
    for (const unsigned status : {503U, 429U, 200U, 0U}) {
        CAPTURE(status); // 0: no answer at all
        FakeTransport t;
        MemoryKv kv;
        t.push(response(404, "not found"));
        t.push(message);
        if (status == 0) {
            t.push(net_error(lol::net::Code::timeout, "no byte for 120 s"));
        } else {
            t.push(response(status, "busy"));
        }
        const auto now = run(probe(t, kv, gateway));
        REQUIRE(now.has_value());
        CHECK(*now == Capabilities{.anthropic = true});
        CHECK(kv.values.empty());

        t.push(response(404, "not found"));
        t.push(message);
        t.push(read);
        CHECK(*run(probe(t, kv, gateway)) == Capabilities{.anthropic = true, .openai_chat = true});
        CHECK(kv.values.size() == 1);
    }

    // A key that is refused says nothing of the next one: what is kept is the endpoint's.
    for (const unsigned status : {401U, 403U}) {
        CAPTURE(status);
        FakeTransport t;
        MemoryKv kv;
        t.push(response(404, "not found"));
        t.push(message);
        t.push(response(status, "not for this key"));
        CHECK(*run(probe(t, kv, gateway)) == Capabilities{.anthropic = true});
        CHECK(kv.values.empty());
        t.push(response(404, "not found"));
        t.push(message);
        t.push(read);
        auto other = gateway;
        other.key = "another";
        CHECK(run(probe(t, kv, other))->openai_chat);
    }

    // An Esc is no answer either, and nobody goes on after it.
    FakeTransport t;
    MemoryKv kv;
    t.push(response(404, "not found"));
    t.push(message);
    t.push(net_error(lol::net::Code::cancelled, "cancelled"));
    const auto stopped = run(probe(t, kv, gateway));
    REQUIRE_FALSE(stopped.has_value());
    CHECK(stopped.error().kind == ErrorKind::cancelled);
}

TEST_CASE("probe: what an older lol remembered of a gateway without a list is asked again",
          "[provider][probe]") {
    FakeTransport t;
    MemoryKv kv;
    const auto gateway = ep("env", "https://gateway.example.test");
    auto old = probe_cache_key(gateway.name, gateway.base_url);
    REQUIRE(old.starts_with("probe:v3:"));
    old.replace(0, 9, "probe:v2:");
    kv.put(old, R"({"anthropic":false,"openai_chat":true,"openai_responses":false})");
    t.push(response(404, "not found"));
    t.push(ok(R"({"type":"message","content":[]})"));
    t.push(response(404, "not found"));
    CHECK(*run(probe(t, kv, gateway)) == Capabilities{.anthropic = true});
}

TEST_CASE("probe: a transient failure is not cached as an answer", "[provider][probe]") {
    FakeTransport t;
    MemoryKv kv;
    const auto router = ep("mar", "https://router.example.test");

    t.push(response(503, "busy")); // /models down: an error, nothing cached
    const auto down = run(probe(t, kv, router));
    REQUIRE_FALSE(down.has_value());
    CHECK(down.error().status == 503);
    CHECK(kv.values.empty());

    t.push(ok(kOpenRouterList)); // /messages busy: answered for now, asked again next time
    t.push(response(503, "busy"));
    CHECK(*run(probe(t, kv, router)) == Capabilities{.openai_chat = true});
    CHECK(kv.values.empty());

    t.push(ok(kOpenRouterList));
    t.push(ok(R"({"type":"message","content":[]})"));
    CHECK(*run(probe(t, kv, router)) == Capabilities{.anthropic = true, .openai_chat = true});
    CHECK(t.requests.size() == 5);
    CHECK(kv.values.size() == 1);
}

TEST_CASE("probe and catalog: credentials in the base URL never reach a cache key",
          "[provider][probe]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    const auto keyed = ep("mar", "https://user:s3cret@example.com/v1?key=s3cret");
    t.push(ok(kOpenAiList));
    REQUIRE(run(probe(t, kv, keyed)).has_value());
    CHECK(t.requests[0].url == "https://user:s3cret@example.com/v1/models?key=s3cret");
    Catalog catalog(t, kv, clock);
    t.push(ok(kOpenAiList));
    t.push(ok(kModelsDev));
    REQUIRE(run(catalog.models(keyed)).has_value());
    catalog.learn_context(keyed, "gpt-test", 1000);
    for (const auto& [key, value] : kv.values) {
        CAPTURE(key);
        CHECK(key.find("s3cret") == std::string::npos);
    }
}

TEST_CASE("catalog: a non-Anthropic list is one page; stalled paging is an error",
          "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    t.push(ok(R"({"data":[{"id":"m"}],"has_more":true,"last_id":"m"})"));
    t.push(ok(kModelsDev));
    const auto one = run(catalog.models(ep("compat", "https://llm.example.test/v1")));
    REQUIRE(one.has_value());
    CHECK(one->models.size() == 1);
    CHECK(t.requests.size() == 2);

    t.push(ok(R"({"data":[{"id":"a"}],"has_more":true,"last_id":"a"})"));
    t.push(ok(R"({"data":[{"id":"a"}],"has_more":true,"last_id":"a"})"));
    const auto stalled =
        run(catalog.models(ep("anthropic", "https://api.anthropic.com", Dialect::anthropic)));
    REQUIRE_FALSE(stalled.has_value());
    CHECK(stalled.error().message == "model list pagination did not advance");
}

TEST_CASE("catalog: enrichment is retried after a models.dev outage; resellers keep their prices",
          "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    const auto openai = ep("openai", "https://api.openai.com/v1");
    t.push(ok(kOpenAiList));
    t.push(net_error(lol::net::Code::resolve, "no dns"));
    const auto bare = run(catalog.models(openai));
    REQUIRE(bare.has_value());
    CHECK(bare->metadata_error.has_value());
    CHECK(bare->models[0].context == 0);

    t.push(ok(kModelsDev)); // the list is cached; only models.dev is asked again
    const auto enriched = run(catalog.models(openai));
    REQUIRE(enriched.has_value());
    CHECK_FALSE(enriched->metadata_error.has_value());
    CHECK(enriched->models[0].context == 400000);
    CHECK(t.requests.size() == 3);

    std::vector<ModelInfo> resold{ModelInfo{.id = "reseller/gpt-test"}};
    enrich(resold, *parse_models_dev(kModelsDev), "openrouter");
    CHECK(resold[0].context == 400000);         // limits carry over
    CHECK_FALSE(resold[0].pricing.has_value()); // the first party's price does not
}

TEST_CASE("enrich prices only from the serving seller's own entry", "[provider][catalog]") {
    const auto parsed = parse_models_dev(kModelsDev);
    REQUIRE(parsed.has_value());
    const auto& dev = *parsed;
    // A local server listing the same id: limits help, OpenAI's price would be a made-up cost.
    std::vector<ModelInfo> local{ModelInfo{.id = "gpt-test"}};
    enrich(local, dev, models_dev_seller(ep("local", "http://localhost:8000/v1")));
    CHECK(local[0].context == 400000);
    CHECK_FALSE(local[0].pricing.has_value());

    std::vector<ModelInfo> direct{ModelInfo{.id = "gpt-test"}};
    enrich(direct, dev, models_dev_seller(ep("openai", "https://api.openai.com/v1")));
    CHECK(direct[0].pricing == Pricing{.in = 1.25, .out = 10, .cache_read = 0.125});

    CHECK(models_dev_seller(ep("zai", "https://api.z.ai/api/coding/paas/v4")) == "zai-coding-plan");
    CHECK(models_dev_seller(ep("or", "https://eu.openrouter.ai/api/v1")) == "openrouter");
    CHECK(models_dev_seller(ep("x", "https://llm.example.com/v1")).empty());
}

TEST_CASE("probe: a 200 that is no model list or no message is not cached", "[provider][probe]") {
    FakeTransport t;
    MemoryKv kv;
    const auto maintenance = ep("m", "https://llm.example.test/v1");
    t.push(ok("<html>maintenance</html>"));
    CHECK(*run(probe(t, kv, maintenance)) == Capabilities{.openai_chat = true});
    CHECK(kv.values.empty());

    const auto router = ep("r", "https://router.example.test");
    t.push(ok(kOpenRouterList));
    t.push(ok("<html>fallback</html>")); // /messages answered by a catch-all page
    CHECK(*run(probe(t, kv, router)) == Capabilities{.openai_chat = true});
    CHECK(kv.values.empty());
}

TEST_CASE("catalog: cancelling the models.dev fetch cancels the call", "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    t.push(ok(kOpenAiList));
    t.push(net_error(lol::net::Code::cancelled, "cancelled"));
    const auto r = run(catalog.models(ep("openai", "https://api.openai.com/v1")));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::cancelled);
}

TEST_CASE("catalog: endpoints that differ by tenant keep separate lists", "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    t.push(ok(kOpenAiList));
    t.push(ok(kModelsDev));
    REQUIRE(run(catalog.models(ep("p", "https://llm.example.test/v1?tenant=work"))).has_value());
    t.push(ok(R"({"data":[{"id":"home-model"}]})"));
    const auto home = run(catalog.models(ep("p", "https://llm.example.test/v1?tenant=home")));
    REQUIRE(home.has_value());
    REQUIRE(home->models.size() == 1);
    CHECK(home->models[0].id == "home-model");
}

TEST_CASE("priced_id drops a dialect prefix in front of vendor/model", "[provider][catalog]") {
    CHECK(priced_id("anthropic/openai/gpt-5") == "openai/gpt-5");
    CHECK(priced_id("anthropic/anthropic/claude-sonnet-4.5") == "anthropic/claude-sonnet-4.5");
    CHECK(priced_id("anthropic/claude-sonnet-4.5") == "anthropic/claude-sonnet-4.5");
    CHECK(priced_id("claude-sonnet-4-5") == "claude-sonnet-4-5");
}

TEST_CASE("OpenRouter's Anthropic-view ids find their price", "[provider][catalog]") {
    // The ids as OpenRouter's Anthropic-compatible view returns them, no price in the list.
    constexpr std::string_view kAnthropicView = R"json({"data":[
      {"type":"model","id":"anthropic/openai/gpt-test","display_name":"GPT Test"}],
      "has_more":false})json";
    constexpr std::string_view kDev = R"json({"openrouter":{"id":"openrouter","models":{
      "openai/gpt-test":{"id":"openai/gpt-test","name":"GPT Test",
                         "cost":{"input":1.25,"output":10}}}}})json";
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    t.push(ok(kAnthropicView));
    t.push(ok(kDev));
    const auto r =
        run(catalog.models(ep("openrouter", "https://openrouter.ai/api", Dialect::anthropic)));
    REQUIRE(r.has_value());
    REQUIRE(r->models.size() == 1);
    CHECK(r->models[0].pricing == Pricing{.in = 1.25, .out = 10});
    // A lookup by either spelling finds it.
    CHECK(catalog.find("openrouter", "openai/gpt-test").has_value());
    CHECK(catalog.find("openrouter", "anthropic/openai/gpt-test").has_value());
}

TEST_CASE("catalog: a model asked for on another host is the listed one", "[provider][catalog]") {
    constexpr std::string_view kList = R"json({"data":[
      {"id":"z-ai/glm-5.4","context_length":200000,"pricing":{"prompt":"0.000001","completion":"0.000004"}},
      {"id":"z-ai/glm-5.4:free","context_length":65536,"pricing":{"prompt":"0","completion":"0"}}]})json";
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    const auto openrouter = ep("openrouter", "https://openrouter.ai/api/v1");
    t.push(ok(kList));
    t.push(ok("{}"));
    REQUIRE(run(catalog.models(openrouter)).has_value());
    // `:turbo` is nobody's ending, and a provider may have a model of that name.
    CHECK_FALSE(catalog.find("openrouter", "z-ai/glm-5.4:turbo").has_value());
    t.push(ok(kList));
    REQUIRE(run(catalog.models(openrouter)).has_value());

    // openrouter.ai/docs, Model Variants: never an entry of their own in the list.
    for (const auto* ending : {":nitro", ":floor", ":exacto", ":online", ":nitro:exacto"}) {
        CAPTURE(ending);
        const auto asked = std::string{"z-ai/glm-5.4"} + ending;
        const auto found = must(catalog.find("openrouter", asked));
        CHECK(found.id == "z-ai/glm-5.4");
        CHECK(found.context == 200000);
        CHECK(must(catalog.run_price("openrouter", asked)).cap == Pricing{.in = 1, .out = 4});
    }
    // Not the paid one, whose window is wider and whose price is no zero.
    CHECK(must(catalog.find("openrouter", "z-ai/glm-5.4:free:nitro")).context == 65536);

    const auto before = t.requests.size();
    REQUIRE(run(catalog.models(openrouter)).has_value());
    CHECK(t.requests.size() == before); // nothing was missed: no list is asked for again

    // The window one host's refusal taught is the model's.
    catalog.learn_context(openrouter, "z-ai/glm-5.4:nitro", 131072);
    CHECK(must(catalog.find("openrouter", "z-ai/glm-5.4")).context == 131072);
    Catalog later(t, kv, clock);
    REQUIRE(run(later.models(openrouter)).has_value());
    CHECK(must(later.find("openrouter", "z-ai/glm-5.4:nitro")).context == 131072);
}

TEST_CASE("alias lookups: exact seller key first, ambiguity is no match", "[provider][catalog]") {
    constexpr std::string_view kDev = R"json({"openrouter":{"id":"openrouter","models":{
      "anthropic/openai/gpt-test":{"id":"anthropic/openai/gpt-test","cost":{"input":2,"output":3}},
      "openai/gpt-test":{"id":"openai/gpt-test","cost":{"input":9,"output":9}}}}})json";
    const auto parsed = parse_models_dev(kDev);
    REQUIRE(parsed.has_value());
    std::vector<ModelInfo> models{ModelInfo{.id = "anthropic/openai/gpt-test"}};
    enrich(models, *parsed, "openrouter");
    CHECK(models[0].pricing == Pricing{.in = 2, .out = 3});

    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    t.push(ok(R"({"data":[{"id":"openai/gpt-test"},{"id":"openai/openai/gpt-test"}]})"));
    t.push(ok("{}"));
    REQUIRE(run(catalog.models(ep("p", "https://llm.example.test/v1"))).has_value());
    CHECK_FALSE(catalog.find("p", "anthropic/openai/gpt-test").has_value());
    CHECK(catalog.find("p", "openai/gpt-test").has_value()); // the exact id still wins
}

TEST_CASE("alias lookups: an unpriced exact entry takes the alias price", "[provider][catalog]") {
    constexpr std::string_view kDev = R"json({"openrouter":{"id":"openrouter","models":{
      "anthropic/openai/gpt-test":{"id":"anthropic/openai/gpt-test","name":"Exact","limit":{"context":7}},
      "openai/gpt-test":{"id":"openai/gpt-test","cost":{"input":2,"output":3}}}}})json";
    const auto parsed = parse_models_dev(kDev);
    REQUIRE(parsed.has_value());
    std::vector<ModelInfo> models{ModelInfo{.id = "anthropic/openai/gpt-test"}};
    enrich(models, *parsed, "openrouter");
    CHECK(models[0].name == "Exact"); // exact metadata kept
    CHECK(models[0].context == 7);
    CHECK(models[0].pricing == Pricing{.in = 2, .out = 3});
}

TEST_CASE("catalog: a gateway's list says output, reasoning and billing", "[provider][catalog]") {
    // multi-ai-router's OpenAI-shaped /v1/models (a Bearer key gets this shape).
    const auto list = parse_model_list(R"({"object":"list","data":[
      {"id":"claude-sonnet-5-5","object":"model","created":1765000000,"owned_by":"anthropic",
       "context_length":200000,"max_completion_tokens":8192,
       "reasoning":{"supported":true,"effort":["low","medium","high"]},
       "billing_class":"subscription","billing_classes":["subscription","metered"]},
      {"id":"glm-5.4","object":"model","created":1765000000,"owned_by":"zai",
       "reasoning":{"supported":false},"billing_class":"metered","billing_classes":["metered"]}]})");
    REQUIRE(list);
    REQUIRE(list->size() == 2);
    const auto& claude = (*list)[0];
    CHECK(claude.context == 200000);
    CHECK(claude.max_output == 8192);
    CHECK(claude.reasoning == true);
    CHECK(claude.billing == "subscription");
    CHECK((*list)[1].reasoning == false);
    CHECK(must(model_from_json(to_json(claude))).billing == "subscription");
}

TEST_CASE("catalog: a gateway's row says what a name stands for and how to ask for it",
          "[provider][catalog]") {
    const auto list = parse_model_list(R"({"object":"list","data":[
      {"id":"fast","owned_by":"zai","resolved_model":"glm-5.4","billing_class":"metered"},
      {"id":"house-model","owned_by":"kimi","billing_class":"subscription"},
      {"id":"gpt-6.2-sol","owned_by":"openai-oauth","billing_class":"subscription"},
      {"id":"gpt-chat","owned_by":"openai-api","billing_class":"metered",
       "preferred_dialect":"openai-chat"},
      {"id":"claude-opus-5-5","owned_by":"anthropic-oauth","billing_class":"subscription",
       "preferred_dialect":"a format of next year"},
      {"id":"nobody","billing_class":"metered","resolved_model":7,"preferred_dialect":null}]})");
    REQUIRE(list);
    REQUIRE(list->size() == 6);
    const auto& rows = *list;
    CHECK(rows[0].stands_for == "glm-5.4");
    CHECK_FALSE(rows[0].dialect);
    CHECK(rows[1].stands_for == "kimi");
    CHECK(rows[2].stands_for.empty()); // its name says it
    CHECK(rows[2].dialect == Dialect::anthropic);
    CHECK(rows[3].dialect == Dialect::openai_chat);
    CHECK_FALSE(rows[4].dialect);
    CHECK(rows[5].stands_for.empty());
    for (const auto& row : rows) {
        const auto back = must(model_from_json(to_json(row)));
        CHECK(back.stands_for == row.stands_for);
        CHECK(back.dialect == row.dialect);
    }

    // Elsewhere `owned_by` is anybody's word: OpenAI's own list says "openai" or a company's name.
    const auto plain = parse_model_list(
        R"({"data":[{"id":"house-model","owned_by":"openai-api","resolved_model":"glm-5.4"}]})");
    REQUIRE(plain);
    CHECK(plain->front().stands_for.empty());
    CHECK_FALSE(plain->front().dialect);
}

TEST_CASE("catalog: a gateway's row says whose accounts serve a model, and whether metered ones do",
          "[provider][catalog]") {
    // multi-ai-router's GET /v1/models: `billing_class` is the class that serves the model now,
    // `billing_classes` every one that may.
    const auto list = rows_of(R"({"object":"list","data":[
      {"id":"gpt-6.2-sol","owned_by":"openai-oauth","billing_class":"subscription",
       "billing_classes":["subscription","metered"]},
      {"id":"glm-5.4","owned_by":"zai","billing_class":"subscription",
       "billing_classes":["subscription"]},
      {"id":"gpt-chat","owned_by":"openai-oauth","billing_class":"metered",
       "billing_classes":["subscription","metered"]},
      {"id":"a/free","owned_by":"kilo","billing_class":"free","billing_classes":["metered","free"]},
      {"id":"b/paid","owned_by":"openrouter","billing_class":"metered",
       "billing_classes":["metered","a class of next year"]},
      {"id":"older","owned_by":"zai","billing_class":"subscription"}]})");
    REQUIRE(list.size() == 6);
    CHECK(list[0].source == "openai-oauth");
    CHECK(list[0].also_metered);
    CHECK(list[1].source == "zai");
    CHECK_FALSE(list[1].also_metered);
    CHECK(list[2].billing == "metered"); // its subscriptions are out: metered ones answer now
    CHECK(list[2].also_metered);
    CHECK(list[3].also_metered);
    CHECK_FALSE(list[4].also_metered); // nothing says that the other is cheaper
    CHECK(list[5].source == "zai");
    CHECK_FALSE(list[5].also_metered);
    for (const auto& row : list) {
        CHECK(must(model_from_json(to_json(row))) == row);
    }

    // Null, missing, another type: not said.
    const auto odd = rows_of(R"({"data":[
      {"id":"a","owned_by":null,"billing_class":"metered","billing_classes":null},
      {"id":"b","billing_class":"metered","billing_classes":"metered"},
      {"id":"c","owned_by":7,"billing_class":"subscription","billing_classes":[7,null,"metered"]},
      {"id":"d","owned_by":"zai","billing_class":7,"billing_classes":["subscription","metered"]},
      {"id":"e","owned_by":"zai","billing_class":null}]})");
    REQUIRE(odd.size() == 5);
    for (const auto& row : odd) {
        CAPTURE(row.id);
        CHECK(row.source.empty());
        CHECK_FALSE(row.also_metered);
    }

    // Elsewhere `owned_by` is no source: OpenAI's list and local servers say "openai", "system".
    CHECK(rows_of(kOpenAiList).at(0).source.empty());

    // The server's words reach the screen: cut, as the pool's (reading_from_router_providers).
    const std::string longest(500, 'x');
    const auto cut = rows_of(std::format(
        R"({{"data":[{{"id":"m","owned_by":"{0}","billing_class":"{0}"}}]}})", longest));
    CHECK(cut.at(0).source == gateway_word(longest));
    CHECK(cut.at(0).source.size() < 100);
    CHECK(cut.at(0).billing == cut.at(0).source);
}

TEST_CASE("catalog: a model's source outlives the cache, models.dev and a learned window",
          "[provider][catalog]") {
    FakeTransport t;
    MemoryKv kv;
    FakeClock clock;
    const auto router = ep("mar", "https://router.example.test");
    t.push(ok(R"({"object":"list","data":[{"id":"gpt-test","owned_by":"openai-oauth",
      "billing_class":"subscription","billing_classes":["subscription","metered"]}]})"));
    t.push(ok(R"({"data":[{"id":"gpt-test","context_length":300000}]})")); // GET /v1/catalog
    t.push(ok(kModelsDev));
    const auto check = [&](Catalog& catalog) {
        const auto listed = run(catalog.models(router));
        REQUIRE(listed.has_value());
        const auto& model = listed->models.at(0);
        CHECK(model.name == "GPT Test"); // models.dev's
        CHECK(model.source == "openai-oauth");
        CHECK(model.also_metered);
        CHECK(must(catalog.find("mar", "gpt-test")).source == "openai-oauth");
    };
    Catalog first(t, kv, clock);
    check(first);
    first.learn_context(router, "gpt-test", 200000);
    const auto asked = t.requests.size();
    Catalog second(t, kv, clock);
    check(second);
    CHECK(t.requests.size() == asked); // from lol.db
}

TEST_CASE("catalog: a gateway's own catalog gives window, output and prices",
          "[provider][catalog]") {
    std::vector<ModelInfo> models{ModelInfo{.id = "claude-sonnet-5-5", .context = 1000000},
                                  ModelInfo{.id = "glm-5.4"}};
    // multi-ai-router's GET /v1/catalog (routes/v1/catalog.ts renderCatalog).
    apply_gateway_catalog(R"({"object":"catalog","context_table_as_of":"2026-12-01","data":[
      {"id":"claude-sonnet-5-5","providers":["claude","anthropic"],"accounts":3,
       "context_length":200000,"max_output_tokens":64000,"context_source":"shipped",
       "pricing":{"currency":"USD","input_per_mtok":2,"output_per_mtok":10,
                  "cache_read_per_mtok":0.1,"cache_write_per_mtok":2.5},
       "offers":[]},
      {"id":"glm-5.4","providers":["zai"],"accounts":1,"context_length":null,
       "max_output_tokens":null,"context_source":null,"pricing":null,"offers":[]},
      {"id":"not-listed","context_length":5}]})",
                          models);
    CHECK(models[0].context == 200000); // the smallest window of the accounts behind it
    CHECK(models[0].max_output == 64000);
    REQUIRE(models[0].pricing);
    CHECK(must(models[0].pricing) ==
          Pricing{.in = 2, .out = 10, .cache_read = 0.1, .cache_write = 2.5});
    CHECK(models[1].context == 0);
    CHECK_FALSE(models[1].pricing);
    CHECK(models.size() == 2); // nobody says whose `not-listed` is
}

TEST_CASE("catalog: what a router passes on to OpenRouter is listed, at OpenRouter's price",
          "[provider][catalog]") {
    // Failure first: an account with $168 left had no model in `/model`, though the router serves
    // every one by name (multi-ai-router keeps them off `/v1/models`).
    auto models = parse_model_list(R"json({"data":[
      {"id":"glm-5.4","owned_by":"zai","billing_class":"subscription"}]})json")
                      .value();
    apply_gateway_catalog(R"json({"object":"catalog","data":[
      {"id":"glm-5.4","providers":["zai"],"context_length":1000000},
      {"id":"z-ai/glm-5.4","providers":["openrouter"],"context_length":1000000,
       "max_output_tokens":131072,"pricing":null,"billing_class":"metered",
       "billing_classes":["metered"],"preferred_dialect":"openai-chat",
       "reasoning":{"supported":true,"effort":["low","high","max"]}},
      {"id":"acme/older-router","providers":["nvidia"]},
      {"id":"acme/nobodys","providers":[]}]})json",
                          models);
    REQUIRE(models.size() == 3);
    CHECK(models[0].source == "zai");
    CHECK(models[0].context == 1000000);
    const auto& passed = models[1];
    CHECK(passed.id == "z-ai/glm-5.4");
    CHECK(passed.source == "openrouter");
    CHECK(passed.billing == "metered");
    CHECK(passed.max_output == 131072);
    CHECK(passed.dialect == Dialect::openai_chat);
    CHECK(passed.efforts == std::vector{Reasoning::low, Reasoning::high, Reasoning::max});
    CHECK(models[2].billing == "metered"); // a router before 2.101 says no more than whose it is

    const auto dev = parse_models_dev(R"json({
      "openrouter":{"models":{"z-ai/glm-5.4":{"cost":{"input":1.4,"output":4.4}}}},
      "nvidia":{"models":{"acme/older-router":{"cost":{"input":9,"output":9}}}},
      "zai":{"models":{"glm-5.4":{"cost":{"input":1.4,"output":4.4}}}}})json")
                         .value();
    enrich(models, dev, "");
    CHECK_FALSE(models[0].pricing); // a plan's, and nobody's price list is asked for it
    CHECK(must(models[1].pricing) == Pricing{.in = 1.4, .out = 4.4});
    CHECK_FALSE(models[2].pricing); // another seller's price is no price

    std::vector<ModelInfo> ending{{.id = "z-ai/glm-5.4:floor", .source = "openrouter"}};
    enrich(ending, dev, ""); // an operator may list one that OpenRouter does not
    CHECK(must(ending[0].pricing) == Pricing{.in = 1.4, .out = 4.4});
}

TEST_CASE("catalog: the levels a model thinks at, as each list says them", "[provider][catalog]") {
    using R = Reasoning;
    const std::vector all{R::low, R::medium, R::high, R::xhigh, R::max};
    const auto listed = parse_model_list(R"json({"data":[
      {"id":"router","reasoning":{"supported":true,"effort":["low","medium","high","xhigh","max"]}},
      {"id":"openrouter","reasoning":{"supported_efforts":["max","high","low","none"]}},
      {"id":"anthropic","capabilities":{"effort":{"supported":true,"low":{"supported":true},
        "medium":{"supported":true},"high":{"supported":true},"xhigh":{"supported":false},
        "max":{"supported":true}},"thinking":{"supported":true}}},
      {"id":"odd","reasoning":{"supported":true,"effort":["minimal",7,"ultra"]}},
      {"id":"unsaid"}]})json")
                            .value();
    REQUIRE(listed.size() == 5);
    CHECK(listed[0].efforts == all);
    CHECK(listed[1].efforts == std::vector{R::low, R::high, R::max});
    CHECK(listed[2].efforts == std::vector{R::low, R::medium, R::high, R::max});
    CHECK(listed[2].reasoning == true);
    CHECK(listed[3].efforts.empty());
    CHECK(listed[4].efforts.empty());
    CHECK(must(model_from_json(to_json(listed[1]))) == listed[1]);

    // A Claude behind a router whose list says nothing: models.dev knows it.
    std::vector<ModelInfo> models{ModelInfo{.id = "claude-opus-5-6"}, listed[1]};
    const auto dev = parse_models_dev(R"json({"anthropic":{"models":{
      "claude-opus-5-6":{"reasoning":true,"reasoning_options":[{"type":"toggle"},
        {"type":"effort","values":["low","medium","high","xhigh","max"]}]},
      "openrouter":{"reasoning_options":[{"type":"effort","values":["low"]}]}}}})json")
                         .value();
    enrich(models, dev, "");
    CHECK(models[0].efforts == all);
    CHECK(models[1].efforts == listed[1].efforts); // its own list wins
}
