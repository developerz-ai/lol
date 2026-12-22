// What a tool loop costs depends on one thing: that each request repeats the one before it to the
// byte, and that a vendor that caches where it is told is told the right place. A loop of 40 steps
// through every dialect and vendor lol speaks to.

#include "lol/provider/dialect.hpp"

#include "support/provider_fakes.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <format>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::provider;

namespace {

struct Vendor {
    const char* provider;
    const char* base;
    Dialect dialect;
    const char* model;
    bool marks; // its vendor caches where a mark says so
};

Endpoint endpoint_of(const Vendor& v) {
    const auto host = host_of(v.base);
    return Endpoint{.name = v.provider,
                    .base_url = v.base,
                    .key = "k",
                    .dialect = v.dialect,
                    .quirks = quirks_for_model(quirks_for_host(host), host, v.model)};
}

// The signature this vendor's reasoning comes with, as the decoder of its dialect keeps it.
std::string signature(const Vendor& v, int step) {
    if (v.dialect == Dialect::anthropic) {
        return std::format("sig-{}", step);
    }
    if (v.dialect == Dialect::openai_responses) {
        return std::format(
            R"({{"type":"reasoning","id":"rs_{0}","summary":[],"encrypted_content":"sealed-{0}"}})",
            step);
    }
    return std::string_view{v.provider} == "openrouter"
               ? std::format(R"([{{"type":"reasoning.encrypted","data":"sealed-{}"}}])", step)
               : std::string{};
}

// One step of a loop: the model thinks, says a word now and then, calls tools; each is answered.
void add_step(Request& request, const Vendor& v, int step) {
    // More calls at once than the 20 blocks a vendor looks back from a mark.
    const int calls = step == 20 ? 24 : 1 + (step % 3);
    Message assistant{.role = Role::assistant,
                      .parts = {Thinking{.text = std::format("thought {}", step),
                                         .signature = signature(v, step)}},
                      .provider = v.provider};
    if (step % 5 == 0) {
        assistant.parts.emplace_back(Text{std::format("Step {}.", step)});
    }
    Message results{.role = Role::tool};
    for (int i = 0; i < calls; ++i) {
        const auto id = std::format("call_{}_{}", step, i);
        assistant.parts.emplace_back(ToolCall{
            .id = id, .name = "read", .args = {{"path", std::format("src/{}_{}.cpp", step, i)}}});
        results.parts.emplace_back(
            ToolResult{.call_id = id, .content = std::format("int f{}_{}();\n", step, i)});
    }
    request.messages.push_back(std::move(assistant));
    request.messages.push_back(std::move(results));
}

// The body without its cache marks: they move, and are no part of what is cached. A content that
// became an array of one text to carry one reads as the string it was.
boost::json::value unmarked(const boost::json::value& v) {
    if (const auto* a = v.if_array()) {
        boost::json::array out;
        for (const auto& e : *a) {
            out.push_back(unmarked(e));
        }
        return out;
    }
    const auto* o = v.if_object();
    if (o == nullptr) {
        return v;
    }
    boost::json::object out;
    for (const auto& [key, value] : *o) {
        if (key == "cache_control") {
            continue;
        }
        out[key] = unmarked(value);
        const auto* parts = key == "content" ? out[key].if_array() : nullptr;
        if (parts != nullptr && parts->size() == 1 && parts->front().is_object()) {
            const auto& part = parts->front().get_object();
            if (part.size() == 2 && part.contains("text") && part.contains("type")) {
                out[key] = boost::json::value(part.at("text"));
            }
        }
    }
    return out;
}

// Where a list of messages is marked: "<message>.<block>", in order.
std::vector<std::string> marks_of(const boost::json::array& messages) {
    std::vector<std::string> marks;
    for (std::size_t m = 0; m < messages.size(); ++m) {
        const auto* content = messages[m].as_object().if_contains("content");
        const auto* blocks = content != nullptr ? content->if_array() : nullptr;
        for (std::size_t b = 0; blocks != nullptr && b < blocks->size(); ++b) {
            if ((*blocks)[b].as_object().contains("cache_control")) {
                marks.push_back(std::format("{}.{}", m, b));
            }
        }
    }
    return marks;
}

} // namespace

TEST_CASE("a 40-step tool loop repeats its prefix to the byte and marks where it ends",
          "[provider][cache]") {
    const auto v = GENERATE(
        Vendor{"anthropic", "https://api.anthropic.com", Dialect::anthropic, "claude-t-5-5", true},
        Vendor{"mar", "https://router.example.com", Dialect::anthropic, "claude-t-5-5", true},
        Vendor{"mar", "https://router.example.com", Dialect::anthropic, "MiniMax-M4", true},
        Vendor{"mar", "https://router.example.com", Dialect::openai_chat, "glm-5.4", false},
        Vendor{"mar", "https://router.example.com", Dialect::openai_chat, "claude-t-5-5", true},
        Vendor{"zai", "https://api.z.ai/api/paas/v4", Dialect::openai_chat, "glm-5.4", false},
        Vendor{"ds", "https://api.deepseek.com", Dialect::openai_chat, "deepseek-flash", false},
        Vendor{"kimi", "https://api.moonshot.ai/v1", Dialect::openai_chat, "kimi-k3", false},
        Vendor{"qwen",
               "https://dashscope-intl.aliyuncs.com/compatible-mode/v1",
               Dialect::openai_chat,
               "qwen3.8-max",
               true},
        Vendor{"openrouter",
               "https://openrouter.ai/api/v1",
               Dialect::openai_chat,
               "anthropic/claude-t",
               true},
        Vendor{"openrouter",
               "https://openrouter.ai/api/v1",
               Dialect::openai_chat,
               "openai/gpt-6.2-sol",
               false},
        Vendor{"openai", "https://api.openai.com/v1", Dialect::openai_responses, "gpt-6.2", false},
        Vendor{"local", "http://localhost:8000/v1", Dialect::openai_chat, "glm-5.4", false});
    CAPTURE(v.base, v.model, to_string(v.dialect));
    const auto endpoint = endpoint_of(v);
    const auto* const list = v.dialect == Dialect::openai_responses ? "input" : "messages";

    Request request{.model = v.model,
                    .system = "You are lol.",
                    .system_tail = "Today is Monday.",
                    .messages = {Message{.role = Role::user, .parts = {Text{"fix the bug"}}}},
                    .tools = {ToolDef{.name = "read",
                                      .description = "Read a file",
                                      .schema = {{"type", "object"}}}},
                    .max_tokens = 32000,
                    .reasoning = Reasoning::low,
                    .agent = "main",
                    .session_secret = "s3cret"};

    std::string messages_before;
    std::string rest_before;
    std::string last_mark;
    for (int step = 1; step <= 40; ++step) {
        CAPTURE(step);
        add_step(request, v, step);
        const auto call = encode(endpoint, request);
        const auto& sent = call.body;
        const auto wire = lol::test::strict::wire_of("POST", call.url);
        REQUIRE_FALSE(lol::test::strict::check(lol::provider::testing::must(wire), sent));
        const auto body = boost::json::parse(sent).as_object();
        const auto& messages = body.at(list).as_array();

        // Everything but the messages stays as it was: tools, system, effort, cache key.
        auto rest = body;
        rest.erase(list);
        const auto rest_now = boost::json::serialize(rest);
        // The messages only grow: the old list, less its closing bracket, starts the new one.
        const auto now = boost::json::serialize(unmarked(messages));
        if (step > 1) {
            REQUIRE(rest_now == rest_before);
            REQUIRE(now.starts_with(messages_before));
        }
        rest_before = rest_now;
        messages_before = now.substr(0, now.size() - 1);

        const auto marks = marks_of(messages);
        if (!v.marks) {
            REQUIRE(marks.empty());
            continue;
        }
        // The newest message is marked at its end, and the place the last request wrote its cache
        // entry at is marked again, so it is found however much this step added.
        const auto last = messages.size() - 1;
        const auto blocks = messages[last].at("content").as_array().size();
        REQUIRE(marks.size() >= 2);
        REQUIRE(marks.back() == std::format("{}.{}", last, blocks - 1));
        if (step > 1) {
            REQUIRE(marks[marks.size() - 2] == last_mark);
        }
        last_mark = marks.back();
    }

    // What the vendor needs back is there on every turn of the loop.
    const auto body = encode(endpoint, request).body;
    const auto turns = [&](std::string_view needle) {
        std::size_t n = 0;
        for (auto at = body.find(needle); at != std::string::npos; at = body.find(needle, at + 1)) {
            ++n;
        }
        return n;
    };
    if (v.dialect == Dialect::anthropic) {
        CHECK(turns(R"("signature":)") == 40);
    } else if (v.dialect == Dialect::openai_responses) {
        CHECK(turns(R"("encrypted_content":)") == 40);
        CHECK_FALSE(body.contains(R"("instructions")")); // billed in full on every request
    } else if (endpoint.quirks.reasoning_details) {
        CHECK(turns(R"("reasoning_details":)") == 40);
    } else {
        CHECK(turns(R"("reasoning_content":)") == (endpoint.quirks.replay_reasoning ? 40 : 0));
    }
}

TEST_CASE("one-shot requests carry no cache mark in any dialect", "[provider][cache]") {
    for (const auto dialect : {Dialect::anthropic, Dialect::openai_chat}) {
        const Vendor v{"mar", "https://router.example.com", dialect, "claude-t-5-5", true};
        const Request judge{.model = v.model,
                            .system = "Judge.",
                            .messages = {Message{.parts = {Text{"met?"}}}},
                            .max_tokens = 100,
                            .cache = false};
        CHECK_FALSE(encode(endpoint_of(v), judge).body.contains("cache_control"));
    }
}
