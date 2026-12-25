// What a tool loop costs depends on one thing: that each request repeats the one before it to the
// byte, and that a vendor that caches where it is told is told the right place. A loop of 40 steps
// through every dialect and vendor lol speaks to.

#include "lol/provider/dialect.hpp"

#include "support/provider_fakes.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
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

TEST_CASE("cache_life: how long the vendor keeps what a reply says it cached",
          "[provider][cache]") {
    using std::chrono::minutes;
    constexpr std::string_view kClaude = "anthropic/claude-opus-5.5";
    CHECK(cache_life(kClaude, {.cache_read = 900, .cache_write = 100}) == minutes{5});
    CHECK(cache_life(kClaude, {.cache_write = 100, .cache_write_hour = 100}) == minutes{60});
    CHECK(cache_life(kClaude, {.cache_write = 100, .cache_write_hour = 60}) == minutes{5});
    CHECK(cache_life("openai/gpt-6.2", {.cache_read = 900}) == minutes{30});
    CHECK(cache_life("deepseek-v5", {.cache_read = 900}) == minutes{60}); // it does not say
    CHECK(cache_life("deepseek-v5", {.in = 900}) == minutes{5});          // nothing cached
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

namespace {

// A Chat reply as `v`'s server streams it, decoded: what the history of a real run holds.
Message decoded(const Vendor& v, std::string_view thought, std::string_view text, int calls) {
    static int next_call = 0;
    const bool openrouter = std::string_view{v.provider} == "openrouter";
    auto decoder = make_decoder(Dialect::openai_chat);
    Assembler assembler;
    const auto send = [&](boost::json::object delta, const char* finish) {
        boost::json::object choice{{"index", 0}, {"delta", std::move(delta)}};
        if (finish != nullptr) {
            choice["finish_reason"] = finish;
        }
        boost::json::array choices;
        choices.push_back(std::move(choice));
        decoder->on_event(
            "", boost::json::serialize(boost::json::object{{"choices", choices}}), assembler);
    };
    // In two pieces, as tokens come.
    for (const auto piece :
         {thought.substr(0, thought.size() / 2), thought.substr(thought.size() / 2)}) {
        if (piece.empty()) {
            continue;
        }
        if (!openrouter) {
            send({{"reasoning_content", piece}}, nullptr);
            continue;
        }
        boost::json::object detail{
            {"type", "reasoning.text"}, {"text", piece}, {"format", "unknown"}, {"index", 0}};
        boost::json::array details;
        details.push_back(std::move(detail));
        send({{"reasoning", piece}, {"reasoning_details", details}}, nullptr);
    }
    if (!text.empty()) {
        send({{"content", text}}, nullptr);
    }
    for (int i = 0; i < calls; ++i) {
        const boost::json::object function{
            {"name", "read"}, {"arguments", std::format(R"({{"path": "f{}.cpp"}})", i)}};
        boost::json::array list;
        list.push_back(boost::json::object{
            {"index", i}, {"id", std::format("call_{}", next_call++)}, {"function", function}});
        send({{"tool_calls", list}}, nullptr);
    }
    send({}, calls > 0 ? "tool_calls" : "stop");
    auto reply = assembler.take();
    reply.provider = v.provider;
    reply.model = v.model;
    return reply;
}

Message answered(const Message& reply) {
    Message results{.role = Role::tool};
    for (const auto& part : reply.parts) {
        if (const auto* call = std::get_if<ToolCall>(&part)) {
            results.parts.emplace_back(ToolResult{.call_id = call->id, .content = "int f();\n"});
        }
    }
    return results;
}

// The request's bytes up to where its list of messages ends.
std::string up_to_its_end(const Endpoint& endpoint, const Request& request) {
    const auto body = encode(endpoint, request).body;
    const auto messages = boost::json::serialize(boost::json::parse(body).at("messages"));
    const auto at = body.find(messages);
    REQUIRE(at != std::string::npos);
    return body.substr(0, at + messages.size() - 1);
}

} // namespace

TEST_CASE("each step of a DeepSeek and a GLM loop starts with the bytes of the one before",
          "[provider][cache]") {
    // Steps with 0 cached were seen live once reasoning went back. The vendor caches a prefix, so
    // a byte that moved would be ours to answer for; none does, and the host is OpenRouter's pick.
    const auto v = GENERATE(
        Vendor{"openrouter",
               "https://openrouter.ai/api/v1",
               Dialect::openai_chat,
               "deepseek/deepseek-v4.1-flash",
               false},
        Vendor{"openrouter",
               "https://openrouter.ai/api/v1",
               Dialect::openai_chat,
               "z-ai/glm-5.3-flash",
               false},
        Vendor{"ds", "https://api.deepseek.com", Dialect::openai_chat, "deepseek-flash", false},
        Vendor{"mar", "https://router.example.com", Dialect::openai_chat, "deepseek-flash", false},
        Vendor{"zai", "https://api.z.ai/api/paas/v4", Dialect::openai_chat, "glm-5.3", false},
        Vendor{"mar", "https://router.example.com", Dialect::openai_chat, "glm-5.3", false});
    CAPTURE(v.base, v.model);
    const auto endpoint = endpoint_of(v);
    Request request{.model = v.model,
                    .system = "You are lol.",
                    .system_tail = "Today is Monday.",
                    .messages = {Message{.role = Role::user, .parts = {Text{"fix the bug"}}}},
                    .tools = {ToolDef{.name = "read",
                                      .description = "Read a file",
                                      .schema = {{"type", "object"}}}},
                    .max_tokens = 32000,
                    .reasoning = Reasoning::medium,
                    .agent = "main",
                    .session_secret = "s3cret"};

    struct Step {
        const char* thought;
        const char* text;
        int calls;
    };

    auto before = up_to_its_end(endpoint, request);
    for (const auto& step : {Step{"Look at the file first.", "Reading it.", 1},
                             Step{"", "", 1}, // no reasoning: " " where the vendor wants the field
                             Step{"Two more, \"quoted\" and \u00e9.", "", 2},
                             Step{"", "Now the test.", 1},
                             Step{"It fails for a reason.", "", 1}}) {
        CAPTURE(step.thought, step.text);
        const auto reply = decoded(v, step.thought, step.text, step.calls);
        request.messages.push_back(reply);
        request.messages.push_back(answered(reply));
        const auto now = up_to_its_end(endpoint, request);
        REQUIRE(now.starts_with(before));
        REQUIRE(now.size() > before.size());
        before = now;
    }
    // The reasoning is in it: this is no loop that merely drops what would differ.
    CHECK(before.contains("It fails for a reason."));

    // `lol -c`: the stored history sends the same bytes.
    auto resumed = request;
    resumed.messages.clear();
    for (const auto& message : request.messages) {
        const auto stored = message_from_json(to_json(message));
        REQUIRE(stored.has_value());
        resumed.messages.push_back(*stored);
    }
    CHECK(up_to_its_end(endpoint, resumed) == before);
}

TEST_CASE("the prompt that agents of one role share is marked for a model that pays to cache",
          "[provider][cache]") {
    // Failure first: such a model writes and looks only where messages end, and the first end was
    // that of the agent's own block, so each worker wrote prompt and tools anew at 1.25 times the
    // price, where reading them costs a tenth.
    const auto wire = [](const Vendor& v, bool cache) {
        const Request request{.model = v.model,
                              .system = "You are a worker.",
                              .system_tail = "Your files: src/net",
                              .messages = {Message{.parts = {Text{"go"}}}},
                              .cache = cache};
        return encode(endpoint_of(v), request).body;
    };
    const auto marks = [](std::string_view body) {
        std::size_t n = 0;
        for (auto at = body.find("prompt_cache_breakpoint"); at != std::string_view::npos;
             at = body.find("prompt_cache_breakpoint", at + 1)) {
            ++n;
        }
        return n;
    };
    constexpr const char* kOpenAi = "https://api.openai.com/v1";
    constexpr const char* kOpenRouter = "https://openrouter.ai/api/v1";
    const auto v = GENERATE_COPY(
        Vendor{"openai", kOpenAi, Dialect::openai_responses, "gpt-6-luna", false},
        Vendor{"openai", kOpenAi, Dialect::openai_chat, "gpt-6-luna", false},
        Vendor{"openrouter", kOpenRouter, Dialect::openai_chat, "openai/gpt-6-luna", false},
        Vendor{"openrouter", kOpenRouter, Dialect::openai_responses, "openai/gpt-6-luna", false});
    CAPTURE(v.base, static_cast<int>(v.dialect));
    const auto body = boost::json::parse(wire(v, true));
    const bool chat = v.dialect == Dialect::openai_chat;
    const auto& block = body.at(chat ? "messages" : "input").at(0).at("content").at(0);
    CHECK(block.at("text") == "You are a worker.");
    CHECK(block.at("prompt_cache_breakpoint") == boost::json::parse(R"({"mode":"explicit"})"));
    CHECK(marks(wire(v, true)) == 1);
    CHECK(marks(wire(v, false)) == 0); // a one-shot call pays for no writing

    auto older = v; // it caches by itself and writes for nothing
    older.model =
        chat && std::string_view{v.provider} == "openrouter" ? "openai/gpt-5.4" : "gpt-5.4";
    CHECK(marks(wire(older, true)) == 0);
    const Vendor gateway{"mar", "https://router.example.com/v1", v.dialect, "gpt-6-luna", false};
    CHECK(marks(wire(gateway, true)) == 0); // it may refuse a field it does not know
}
