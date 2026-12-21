#include "anthropic_sse.hpp"

#include "../../support/strict_wire.hpp"

#include <boost/json.hpp>

#include <cstdio>
#include <format>

namespace lol::e2e {

namespace {

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

void event(std::string& out, std::string_view type, std::string_view data) {
    out += std::format("event: {}\ndata: {}\n\n", type, data);
}

} // namespace

std::string json_quote(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    out += '"';
    for (const char c : text) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                out += std::format("\\u{:04x}", static_cast<unsigned>(c));
            } else {
                out += c;
            }
        }
    }
    out += '"';
    return out;
}

std::string anthropic_sse(std::span<const Block> blocks,
                          std::string_view model,
                          std::string_view request_body) {
    std::string out;
    event(
        out,
        "message_start",
        std::format(R"({{"type":"message_start","message":{{"id":"msg_e2e","type":"message",)"
                    R"("role":"assistant","model":{},"content":[],"stop_reason":null,)"
                    R"("stop_sequence":null,"usage":{{"input_tokens":120,"output_tokens":1}}}}}})",
                    json_quote(model)));
    bool calls = false;
    std::size_t index = 0;
    boost::json::array before; // the blocks so far, as lol sends them back
    for (const auto& block : blocks) {
        std::visit(
            Overloaded{
                [&](const Say& say) {
                    if (!say.text.empty()) {
                        before.push_back({{"type", "text"}, {"text", say.text}});
                    }
                    event(out,
                          "content_block_start",
                          std::format(R"({{"type":"content_block_start","index":{},)"
                                      R"("content_block":{{"type":"text","text":""}}}})",
                                      index));
                    const auto half = say.text.size() / 2;
                    for (const auto piece : {std::string_view{say.text}.substr(0, half),
                                             std::string_view{say.text}.substr(half)}) {
                        event(out,
                              "content_block_delta",
                              std::format(R"({{"type":"content_block_delta","index":{},)"
                                          R"("delta":{{"type":"text_delta","text":{}}}}})",
                                          index,
                                          json_quote(piece)));
                    }
                },
                [&](const Think& think) {
                    const auto signature =
                        test::strict::sign_thinking(request_body, before, think.text);
                    event(out,
                          "content_block_start",
                          std::format(R"({{"type":"content_block_start","index":{},)"
                                      R"("content_block":{{"type":"thinking","thinking":""}}}})",
                                      index));
                    event(out,
                          "content_block_delta",
                          std::format(R"({{"type":"content_block_delta","index":{},)"
                                      R"("delta":{{"type":"thinking_delta","thinking":{}}}}})",
                                      index,
                                      json_quote(think.text)));
                    event(out,
                          "content_block_delta",
                          std::format(R"({{"type":"content_block_delta","index":{},)"
                                      R"("delta":{{"type":"signature_delta","signature":{}}}}})",
                                      index,
                                      json_quote(signature)));
                    before.push_back(
                        {{"type", "thinking"}, {"thinking", think.text}, {"signature", signature}});
                },
                [&](const Call& call) {
                    calls = true;
                    boost::system::error_code ec;
                    auto input = boost::json::parse(call.input_json, ec);
                    before.push_back({{"type", "tool_use"},
                                      {"id", call.id},
                                      {"name", call.name},
                                      {"input", ec ? boost::json::object{} : std::move(input)}});
                    event(out,
                          "content_block_start",
                          std::format(R"({{"type":"content_block_start","index":{},)"
                                      R"("content_block":{{"type":"tool_use","id":{},"name":{},)"
                                      R"("input":{{}}}}}})",
                                      index,
                                      json_quote(call.id),
                                      json_quote(call.name)));
                    const auto half = call.input_json.size() / 2;
                    for (const auto piece : {std::string_view{call.input_json}.substr(0, half),
                                             std::string_view{call.input_json}.substr(half)}) {
                        event(out,
                              "content_block_delta",
                              std::format(R"({{"type":"content_block_delta","index":{},)"
                                          R"("delta":{{"type":"input_json_delta",)"
                                          R"("partial_json":{}}}}})",
                                          index,
                                          json_quote(piece)));
                    }
                },
            },
            block);
        event(out,
              "content_block_stop",
              std::format(R"({{"type":"content_block_stop","index":{}}})", index));
        ++index;
    }
    event(out,
          "message_delta",
          std::format(R"({{"type":"message_delta","delta":{{"stop_reason":"{}",)"
                      R"("stop_sequence":null}},"usage":{{"output_tokens":42}}}})",
                      calls ? "tool_use" : "end_turn"));
    event(out, "message_stop", R"({"type":"message_stop"})");
    return out;
}

std::string models_json(std::span<const std::string> models,
                        std::optional<double> usd_per_million,
                        std::optional<std::int64_t> context,
                        bool reasoning) {
    std::string pricing;
    if (usd_per_million) { // per token, as strings
        const auto each = std::format("\"{:.10f}\"", *usd_per_million / 1e6);
        pricing = std::format(R"(,"pricing":{{"prompt":{0},"completion":{0}}})", each);
    }
    if (context) {
        pricing += std::format(R"(,"context_length":{})", *context);
    }
    if (reasoning) {
        pricing += R"(,"supported_parameters":["tools","reasoning"])";
    }
    std::string data;
    for (const auto& id : models) {
        if (!data.empty()) {
            data += ',';
        }
        data += std::format(
            R"({{"id":{},"type":"model","display_name":{},"created_at":"2026-12-01T00:00:00Z"{}}})",
            json_quote(id),
            json_quote(id),
            pricing);
    }
    return std::format(R"({{"data":[{}],"has_more":false}})", data);
}

} // namespace lol::e2e
