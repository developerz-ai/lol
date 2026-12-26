#include "lol/tools/mcp/client.hpp"

#include "lol/version.hpp"

#include <boost/json/serialize.hpp>

#include <algorithm>
#include <format>
#include <set>
#include <utility>

namespace lol::tools::mcp {

namespace json = boost::json;

std::vector<ToolDef> parse_tools(const json::array& tools, std::vector<std::string>& dropped) {
    std::vector<ToolDef> out;
    for (const auto& t : tools) {
        if (!t.is_object()) {
            dropped.emplace_back("a listed tool is not an object");
            continue;
        }
        const auto& o = t.get_object();
        const auto* name = o.if_contains("name");
        if (name == nullptr || !name->is_string() || name->get_string().empty()) {
            dropped.emplace_back("a listed tool has no name");
            continue;
        }
        ToolDef d;
        d.name = std::string(name->get_string());
        if (const auto* desc = o.if_contains("description"); desc != nullptr && desc->is_string()) {
            d.description = std::string(desc->get_string());
        }
        const auto* schema = o.if_contains("inputSchema");
        if (schema == nullptr || schema->is_null()) {
            d.input_schema = json::object{{"type", "object"}};
        } else if (schema->is_object()) {
            d.input_schema = schema->get_object();
            if (!d.input_schema.contains("type")) {
                d.input_schema["type"] = "object";
            }
        } else {
            dropped.push_back(std::format("{}: inputSchema is not an object", d.name));
            continue;
        }
        if (const auto* ann = o.if_contains("annotations"); ann != nullptr && ann->is_object()) {
            if (const auto* ro = ann->get_object().if_contains("readOnlyHint");
                ro != nullptr && ro->is_bool()) {
                d.read_only = ro->get_bool();
            }
        }
        out.push_back(std::move(d));
    }
    return out;
}

std::string serialize_tools(const std::vector<ToolDef>& tools) {
    json::array a;
    for (const auto& t : tools) {
        a.push_back(json::object{{"name", t.name},
                                 {"description", t.description},
                                 {"inputSchema", t.input_schema},
                                 {"annotations", json::object{{"readOnlyHint", t.read_only}}}});
    }
    return json::serialize(a);
}

std::expected<std::vector<ToolDef>, std::string> deserialize_tools(std::string_view json_text) {
    const auto v = parse_json(json_text);
    if (!v || !v->is_array()) {
        return std::unexpected(std::string("cached tool list is not a JSON array"));
    }
    std::vector<std::string> dropped;
    return parse_tools(v->get_array(), dropped);
}

namespace {

// `text` is `value`: the same JSON, however laid out, or a string's own characters.
bool says(std::string_view text, const json::value& value) {
    if (const auto* s = value.if_string(); s != nullptr && text == std::string_view(*s)) {
        return true;
    }
    const auto v = parse_json(text);
    return v && *v == value;
}

// The text parts hold all that `structured` does. FastMCP puts what is no object into one of one
// key, `result`, and writes a list as one text per element.
bool says_all(const std::vector<std::string_view>& texts, const json::value& structured) {
    const auto one_says = [&texts](const json::value& v) {
        return std::ranges::any_of(texts, [&v](std::string_view t) { return says(t, v); });
    };
    if (one_says(structured)) {
        return true;
    }
    const auto* o = structured.if_object();
    const auto* result = o != nullptr && o->size() == 1 ? o->if_contains("result") : nullptr;
    if (result == nullptr) {
        return false;
    }
    const auto* items = result->if_array();
    return one_says(*result) ||
           (items != nullptr && !items->empty() && std::ranges::equal(texts, *items, says));
}

} // namespace

ToolResult convert_result(const json::value& result, std::vector<Image>* more) {
    ToolResult r;
    if (!result.is_object()) {
        r.content = json::serialize(result);
        return r;
    }
    const auto& o = result.get_object();
    if (const auto* e = o.if_contains("isError"); e != nullptr && e->is_bool()) {
        r.is_error = e->get_bool();
    }
    std::string text;
    auto add = [&text](std::string_view s) {
        if (!text.empty()) {
            text.push_back('\n');
        }
        text.append(s);
    };
    const auto* structured = o.if_contains("structuredContent");
    std::vector<std::string_view> texts;
    const auto* content = o.if_contains("content");
    if (content != nullptr && content->is_array()) {
        for (const auto& part : content->get_array()) {
            if (!part.is_object()) {
                continue;
            }
            const auto& p = part.get_object();
            const auto* type = p.if_contains("type");
            const std::string_view kind =
                (type != nullptr && type->is_string()) ? std::string_view(type->get_string()) : "";
            if (kind == "text") {
                if (const auto* t = p.if_contains("text"); t != nullptr && t->is_string()) {
                    add(t->get_string());
                    texts.emplace_back(t->get_string());
                }
            } else if (kind == "image") {
                const auto* data = p.if_contains("data");
                const auto* mime = p.if_contains("mimeType");
                if (data == nullptr || !data->is_string()) {
                    add("[image omitted: no data]");
                    continue;
                }
                // Every image is expensive context: one goes on, as given (no double decode).
                auto image = Image{.media_type = (mime != nullptr && mime->is_string())
                                                     ? std::string(mime->get_string())
                                                     : std::string("image/png"),
                                   .base64 = std::string(data->get_string())};
                if (image.media_type == "image/jpg") { // no registered type, and often written
                    image.media_type = "image/jpeg";
                }
                if (!r.image) {
                    r.image = std::move(image);
                } else if (more != nullptr) {
                    more->push_back(std::move(image));
                } else {
                    add("[image omitted: one image per result]");
                }
            } else if (kind == "audio") {
                add("[audio omitted]");
            } else if (kind == "resource") {
                if (const auto* res = p.if_contains("resource");
                    res != nullptr && res->is_object()) {
                    if (const auto* t = res->get_object().if_contains("text");
                        t != nullptr && t->is_string()) {
                        add(t->get_string());
                    } else if (const auto* u = res->get_object().if_contains("uri");
                               u != nullptr && u->is_string()) {
                        add(std::format("[resource {}]", std::string_view(u->get_string())));
                    }
                }
            } else if (kind == "resource_link") {
                if (const auto* u = p.if_contains("uri"); u != nullptr && u->is_string()) {
                    add(std::format("[resource {}]", std::string_view(u->get_string())));
                }
            } else {
                add(std::format("[{} omitted]", kind.empty() ? "a part of no type" : kind));
            }
        }
    }
    if (structured != nullptr && !structured->is_null() && !says_all(texts, *structured)) {
        add(json::serialize(*structured));
    }
    if (content == nullptr && structured == nullptr && !o.empty()) {
        add(json::serialize(o)); // of an older protocol, or no protocol's: as it came
    }
    r.content = std::move(text);
    return r;
}

boost::asio::awaitable<std::expected<void, RpcError>>
Client::initialize(Clock::time_point deadline) {
    json::object params{{"protocolVersion", kProtocol},
                        {"capabilities", json::object{}},
                        {"clientInfo", json::object{{"name", "lol"}, {"version", kVersion}}}};
    auto init = co_await transport_->request("initialize", std::move(params), deadline);
    if (!init) {
        co_return std::unexpected(init.error());
    }
    // The result must say which version it speaks: never assume one (nor keep the last one on a
    // re-initialize) before notifications/initialized commits to it.
    const json::value* pv =
        init->is_object() ? init->get_object().if_contains("protocolVersion") : nullptr;
    if (pv == nullptr || !pv->is_string()) {
        co_return std::unexpected(
            RpcError{.kind = RpcError::Kind::transport,
                     .message = "initialize: the result has no protocolVersion string"});
    }
    {
        const auto& o = init->get_object();
        protocol_ = std::string(pv->get_string());
        if (std::ranges::find(kSupportedProtocols, protocol_) == kSupportedProtocols.end() &&
            !(protocol_ == kFirstProtocol && transport_->speaks_first_protocol())) {
            co_return std::unexpected(RpcError{
                .kind = RpcError::Kind::transport,
                .message = std::format("initialize: the server answered protocol version \"{}\"; "
                                       "lol speaks {} and {}",
                                       protocol_,
                                       kSupportedProtocols[0],
                                       kSupportedProtocols[1])});
        }
        transport_->use_protocol(protocol_);
        if (const auto* si = o.if_contains("serverInfo"); si != nullptr && si->is_object()) {
            if (const auto* n = si->get_object().if_contains("name");
                n != nullptr && n->is_string()) {
                server_name_ = std::string(n->get_string());
            }
        }
    }
    co_return co_await transport_->notify("notifications/initialized", nullptr, deadline);
}

boost::asio::awaitable<std::expected<Handshake, RpcError>>
Client::list_pages(Clock::time_point deadline) {
    Handshake h;
    std::set<std::string> cursors;
    std::string cursor;
    for (;;) {
        json::value params = nullptr;
        if (!cursor.empty()) {
            params = json::object{{"cursor", cursor}};
        }
        // Always listed, even when capabilities.tools is {}: an empty object is valid and has
        // tools.
        auto page = co_await transport_->request("tools/list", std::move(params), deadline);
        constexpr std::int64_t kNoSuchMethod = -32601;
        if (!page && page.error().kind == RpcError::Kind::server &&
            page.error().code == kNoSuchMethod && cursors.empty()) {
            break;
        }
        if (!page) {
            co_return std::unexpected(page.error());
        }
        if (!page->is_object()) {
            co_return std::unexpected(RpcError{.kind = RpcError::Kind::transport,
                                               .message = "tools/list: result is not an object"});
        }
        const auto& o = page->get_object();
        // A malformed page is an error, never a successful end with a partial catalog.
        const auto* tools = o.if_contains("tools");
        if (tools == nullptr || !tools->is_array()) {
            co_return std::unexpected(
                RpcError{.kind = RpcError::Kind::transport,
                         .message = "tools/list: the page has no tools array"});
        }
        auto defs = parse_tools(tools->get_array(), h.dropped);
        h.tools.insert(h.tools.end(),
                       std::make_move_iterator(defs.begin()),
                       std::make_move_iterator(defs.end()));
        const auto* next = o.if_contains("nextCursor");
        if (next != nullptr && !next->is_null() && !next->is_string()) {
            co_return std::unexpected(
                RpcError{.kind = RpcError::Kind::transport,
                         .message = "tools/list: nextCursor is neither a string nor null"});
        }
        if (next == nullptr || next->is_null() || next->get_string().empty()) {
            break;
        }
        cursor = std::string(next->get_string());
        if (!cursors.insert(cursor).second) {
            co_return std::unexpected(
                RpcError{.kind = RpcError::Kind::transport,
                         .message = std::format("tools/list: cursor {} repeated (pagination cycle)",
                                                cursor)});
        }
    }
    h.server_name = server_name_;
    h.protocol = protocol_;
    co_return h;
}

boost::asio::awaitable<std::expected<Handshake, RpcError>>
Client::handshake(Clock::time_point deadline) {
    if (auto init = co_await initialize(deadline); !init) {
        co_return std::unexpected(init.error());
    }
    co_return co_await list_pages(deadline);
}

boost::asio::awaitable<std::expected<Handshake, RpcError>>
Client::list_tools(Clock::time_point deadline) {
    auto r = co_await list_pages(deadline);
    if (!r && r.error().kind == RpcError::Kind::session_expired) {
        transport_->reset_session();
        if (auto init = co_await initialize(deadline); !init) {
            co_return std::unexpected(init.error());
        }
        r = co_await list_pages(deadline);
    }
    co_return r;
}

boost::asio::awaitable<std::expected<json::value, RpcError>>
Client::call(std::string_view tool, json::object args, Clock::time_point deadline) {
    co_return co_await transport_->request(
        "tools/call", json::object{{"name", tool}, {"arguments", std::move(args)}}, deadline);
}

} // namespace lol::tools::mcp
