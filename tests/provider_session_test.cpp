#include "lol/provider/dialect.hpp"
#include "lol/provider/quirks.hpp"
#include "lol/provider/session_key.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace lol::provider;

namespace {

Endpoint endpoint(Dialect dialect, std::string base) {
    return Endpoint{.name = "p",
                    .base_url = base,
                    .key = "test-key",
                    .dialect = dialect,
                    .quirks = quirks_for_host(host_of(base))};
}

Request asking(std::string model, std::string agent) {
    return Request{.model = std::move(model),
                   .system = "You are lol.",
                   .messages = {Message{.role = Role::user, .parts = {Text{"hi"}}}},
                   .tools = {ToolDef{.name = "read", .schema = {{"type", "object"}}}},
                   .agent = std::move(agent),
                   .session_secret = "s3cret"};
}

std::string header(const lol::net::Request& r, std::string_view name) {
    return std::string{lol::net::find_header(r.headers, name).value_or("")};
}

} // namespace

TEST_CASE("session key: no secret, no key", "[provider][session]") {
    CHECK(session_key("", "api.anthropic.com", "main").empty());
    const auto r = encode(endpoint(Dialect::anthropic, "https://api.anthropic.com"), [] {
        auto q = asking("claude-test", "main");
        q.session_secret.clear();
        return q;
    }());
    CHECK(header(r, "x-session-id").empty());
}

TEST_CASE("session key: HMAC of the host, per agent, never the secret", "[provider][session]") {
    // HMAC-SHA256("s3cret", host), the first 16 bytes in hex.
    CHECK(session_key("s3cret", "api.anthropic.com", "main") ==
          "3360edeae3bfb8dbe0008519ce71e832:main");
    // Any agent but lol's fixed ones goes as HMAC-SHA256("s3cret", host + "\n" + name).
    CHECK(session_key("s3cret", "openrouter.ai", "worker") ==
          "ae913fc8c79e25a318f935e84e14622f:bbc3df9f76da70fa03116d45");
    CHECK(session_key("s3cret", "openrouter.ai", "") == "ae913fc8c79e25a318f935e84e14622f:main");
    CHECK(session_key("other", "openrouter.ai", "main") !=
          session_key("s3cret", "openrouter.ai", "main"));
    CHECK_FALSE(session_key("s3cret", "openrouter.ai", "main").contains("s3cret"));
}

TEST_CASE("session key: a worker's name, a path, never leaves as such", "[provider][session]") {
    // Failure first: `worker:src/net` went out in the header, the repo's layout with it.
    const auto key = session_key("s3cret", "openrouter.ai", "worker:src/net");
    CHECK_FALSE(key.contains("src"));
    CHECK_FALSE(key.contains("worker"));
    CHECK(key.size() == 32 + 1 + 24);
    CHECK(key == session_key("s3cret", "openrouter.ai", "worker:src/net")); // stable
    CHECK(key != session_key("s3cret", "openrouter.ai", "worker:src/ui"));  // one per agent
    CHECK(key.substr(33) != session_key("s3cret", "api.z.ai", "worker:src/net").substr(33));
    CHECK(session_key("s3cret", "openrouter.ai", "pulse").ends_with(":pulse"));
}

TEST_CASE("session key: every dialect sends x-session-id, the same on every step",
          "[provider][session]") {
    const auto anthropic = endpoint(Dialect::anthropic, "https://api.anthropic.com");
    const auto first = encode(anthropic, asking("claude-test", "main"));
    auto later = asking("claude-test", "main");
    later.messages.push_back(Message{.role = Role::assistant, .parts = {Text{"hello"}}});
    later.messages.push_back(Message{.role = Role::user, .parts = {Text{"more"}}});
    CHECK(header(first, "x-session-id") == "3360edeae3bfb8dbe0008519ce71e832:main");
    CHECK(header(encode(anthropic, later), "x-session-id") == header(first, "x-session-id"));
    CHECK(header(encode(anthropic, asking("claude-test", "judge")), "x-session-id") ==
          "3360edeae3bfb8dbe0008519ce71e832:judge");

    const auto chat = encode(endpoint(Dialect::openai_chat, "https://openrouter.ai/api/v1"),
                             asking("anthropic/claude-test", "main"));
    CHECK(header(chat, "x-session-id") == "ae913fc8c79e25a318f935e84e14622f:main");
    const auto responses = encode(endpoint(Dialect::openai_responses, "https://api.openai.com/v1"),
                                  asking("gpt-test", "main"));
    CHECK(header(responses, "x-session-id") == "5d87f453769cd530caf0f856cae3c5ce:main");
    CHECK(boost::json::parse(responses.body).at("prompt_cache_key") ==
          "5d87f453769cd530caf0f856cae3c5ce:main");
}

TEST_CASE("cache off: a one-shot request carries no cache mark", "[provider][session]") {
    auto once = asking("claude-test", "judge");
    once.cache = false;
    const auto anthropic = encode(endpoint(Dialect::anthropic, "https://api.anthropic.com"), once);
    CHECK_FALSE(anthropic.body.contains("cache_control"));
    once.model = "anthropic/claude-test";
    const auto chat = encode(endpoint(Dialect::openai_chat, "https://openrouter.ai/api/v1"), once);
    CHECK_FALSE(chat.body.contains("cache_control"));

    CHECK(encode(endpoint(Dialect::anthropic, "https://api.anthropic.com"),
                 asking("claude-test", "main"))
              .body.contains("cache_control"));
}

TEST_CASE("cache words: GPT-5.6 and later share one key per session, and a one-shot writes nothing",
          "[provider][session]") {
    // Measured on openai/gpt-6-luna, 2026-12-23: with a key of its own each new agent wrote the
    // same 3,400 tokens again at 1.25x; with one key the second read them.
    const auto wire = [](Dialect dialect, std::string url, std::string model, std::string agent) {
        return boost::json::parse(encode(endpoint(dialect, std::move(url)),
                                         asking(std::move(model), std::move(agent)))
                                      .body)
            .as_object();
    };

    struct Host {
        Dialect dialect;
        const char* url;
        const char* prefix;
    };

    for (const auto& host :
         {Host{Dialect::openai_responses, "https://api.openai.com/v1", ""},
          Host{Dialect::openai_chat, "https://api.openai.com/v1", ""},
          Host{Dialect::openai_chat, "https://openrouter.ai/api/v1", "openai/"},
          Host{Dialect::openai_responses, "https://openrouter.ai/api/v1", "openai/"}}) {
        CAPTURE(host.url, static_cast<int>(host.dialect));
        const auto id = session_group("s3cret", host_of(host.url));
        const auto model = std::string{host.prefix} + "gpt-6-luna";
        const auto main = wire(host.dialect, host.url, model, "main");
        const auto worker = wire(host.dialect, host.url, model, "worker:src/net");
        CHECK(main.at("prompt_cache_key").as_string() == id);
        CHECK(worker.at("prompt_cache_key").as_string() == id);
        CHECK_FALSE(main.contains("prompt_cache_options"));

        auto once = asking(model, "judge");
        once.cache = false;
        const auto sent =
            boost::json::parse(encode(endpoint(host.dialect, host.url), once).body).as_object();
        CHECK(sent.at("prompt_cache_options") == boost::json::parse(R"({"mode":"explicit"})"));
        CHECK_FALSE(sent.contains("prompt_cache_key"));
    }
    // An older one is found again by its own key, writes for nothing and knows no options.
    auto older = asking("gpt-5.4", "main");
    older.cache = false;
    const auto sent =
        boost::json::parse(
            encode(endpoint(Dialect::openai_responses, "https://api.openai.com/v1"), older).body)
            .as_object();
    CHECK(sent.at("prompt_cache_key").as_string() ==
          session_key("s3cret", "api.openai.com", "main"));
    CHECK_FALSE(sent.contains("prompt_cache_options"));
    // No other seller's model behind OpenRouter, and no unknown host, is told any of it.
    CHECK_FALSE(wire(Dialect::openai_chat, "https://openrouter.ai/api/v1", "z-ai/glm-5.4", "main")
                    .contains("prompt_cache_key"));
    CHECK_FALSE(wire(Dialect::openai_chat, "https://llm.example.com/v1", "gpt-6-luna", "main")
                    .contains("prompt_cache_key"));
}

TEST_CASE("encoder: bytes that are no UTF-8 reach the wire as U+FFFD", "[provider][session]") {
    for (const auto dialect :
         {Dialect::anthropic, Dialect::openai_chat, Dialect::openai_responses}) {
        auto req = asking("model-x", "main");
        req.system = "caf\xe9 rules";
        req.messages.push_back(Message{
            .role = Role::tool, .parts = {ToolResult{.call_id = "c", .content = "bad\xff\xfe"}}});
        const auto r = encode(endpoint(dialect, "https://example.test/v1"), req);
        INFO(r.body);
        boost::system::error_code ec;
        const auto body = boost::json::parse(r.body, ec);
        REQUIRE_FALSE(ec);
        CHECK(r.body.contains("caf\xef\xbf\xbd rules"));
        CHECK(r.body.contains("bad\xef\xbf\xbd\xef\xbf\xbd"));
    }
}

TEST_CASE("system tail: after the cached part, unmarked", "[provider][session]") {
    auto req = asking("claude-test", "main");
    req.system_tail = "date: today";
    const auto anthropic = boost::json::parse(
        encode(endpoint(Dialect::anthropic, "https://api.anthropic.com"), req).body);
    CHECK(anthropic.at("system") == boost::json::parse(R"([
      {"type": "text", "text": "You are lol.", "cache_control": {"type": "ephemeral"}},
      {"type": "text", "text": "date: today"}])"));

    req.model = "anthropic/claude-test";
    const auto chat = boost::json::parse(
        encode(endpoint(Dialect::openai_chat, "https://openrouter.ai/api/v1"), req).body);
    CHECK(chat.at("messages").at(0).at("content") == boost::json::parse(R"([
      {"type": "text", "text": "You are lol.", "cache_control": {"type": "ephemeral"}},
      {"type": "text", "text": "date: today"}])"));

    req.model = "gpt-test";
    const auto plain = boost::json::parse(
        encode(endpoint(Dialect::openai_chat, "https://llm.example.test/v1"), req).body);
    CHECK(plain.at("messages").at(0).at("content") == "You are lol.\n\ndate: today");
    const auto responses = boost::json::parse(
        encode(endpoint(Dialect::openai_responses, "https://api.openai.com/v1"), req).body);
    // `instructions` go after the input and are billed in full each time (GPT-6.2 on).
    CHECK_FALSE(responses.as_object().contains("instructions"));
    const auto& input = responses.at("input").as_array();
    CHECK(input.at(0).at("content").at(0).at("text") == "You are lol.");
    CHECK(input.at(1).at("content").at(0).at("text") == "date: today");
}
