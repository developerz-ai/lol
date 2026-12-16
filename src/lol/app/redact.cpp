#include "lol/app/redact.hpp"

#include "lol/ui/text.hpp"

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>

#include <format>
#include <functional>
#include <utility>
#include <variant>

namespace lol::app {

namespace json = boost::json;

std::string scrub_text(const config::Scrubber& scrubber, std::string_view text) {
    auto out = scrubber.scrub(text);
    if (out.contains('\x1b')) {
        const auto plain = ui::text::sanitize(out);
        if (auto again = scrubber.scrub(plain); again != plain) {
            return again;
        }
    }
    return out;
}

json::value scrub_json(const json::value& v, const Scrub& scrub) {
    switch (v.kind()) {
    case json::kind::string:
        return json::value(scrub(v.get_string()));
    case json::kind::array: {
        json::array out;
        out.reserve(v.get_array().size());
        for (const auto& item : v.get_array()) {
            out.push_back(scrub_json(item, scrub));
        }
        return out;
    }
    case json::kind::object: {
        json::object out;
        for (const auto& [k, item] : v.get_object()) {
            const std::string base = scrub(k);
            std::string key = base;
            for (int n = 2; out.contains(key); ++n) {
                key = std::format("{}#{}", base, n);
            }
            out[key] = scrub_json(item, scrub);
        }
        return out;
    }
    case json::kind::null:
    case json::kind::bool_:
    case json::kind::int64:
    case json::kind::uint64:
    case json::kind::double_:
        return v;
    }
    return v;
}

namespace {

// A call id that holds a key, replaced by one derived from it: the call and its result, which may
// be scrubbed in different messages, still match, and providers accept its characters.
std::string scrub_id(const std::string& id, const Scrub& scrub) {
    return scrub(id) == id ? id : std::format("redacted-{:016x}", std::hash<std::string>{}(id));
}

} // namespace

void scrub_args(provider::ToolCall& call, const Scrub& scrub) {
    auto args = scrub_json(json::value(call.args), scrub).as_object();
    // In the raw text an escape code is spelled out (`\\u001b`), so a key it splits hides there.
    call.raw_args =
        args == call.args || call.raw_args.empty() ? scrub(call.raw_args) : json::serialize(args);
    call.args = std::move(args);
}

provider::Message scrub_message(provider::Message message, const config::Scrubber& scrubber) {
    const Scrub scrub = [&scrubber](std::string_view s) { return scrub_text(scrubber, s); };
    std::erase_if(message.parts, [&](const provider::Part& part) {
        const auto* thinking = std::get_if<provider::Thinking>(&part);
        return thinking != nullptr && scrub(thinking->text) != thinking->text;
    });
    for (auto& part : message.parts) {
        if (auto* text = std::get_if<provider::Text>(&part)) {
            text->text = scrub(text->text);
        } else if (auto* call = std::get_if<provider::ToolCall>(&part)) {
            call->id = scrub_id(call->id, scrub);
            call->name = scrub(call->name);
            scrub_args(*call, scrub);
        } else if (auto* result = std::get_if<provider::ToolResult>(&part)) {
            result->call_id = scrub_id(result->call_id, scrub);
            result->content = scrub(result->content);
        }
    }
    return message;
}

} // namespace lol::app
