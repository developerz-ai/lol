#include "lol/tools/mcp/gateway.hpp"

#include "lol/tools/mcp/client.hpp"
#include "lol/tools/mcp/ids.hpp"
#include "lol/tools/mcp/manager.hpp"
#include "lol/tools/state.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools::mcp {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

constexpr std::size_t kPreview = 2UZ * 1024;
constexpr std::size_t kOutline = 1024;
// One page of a kept result. Under the executor's 50 KB result cap with room for the header and
// notes: a page over that cap would be saved to a file instead of shown.
constexpr std::size_t kChunk = 48UZ * 1024;
constexpr std::size_t kOneLine = 120;
constexpr std::int64_t kDefaultLimit = 200;
constexpr int kCallWarn = 3;    // the same call a 3rd time in one turn: a warning
constexpr int kCallRefuse = 5;  // a 5th: refused
constexpr int kPageWarn = 20;   // pages of one handle in one turn past this: a warning
constexpr int kPageRefuse = 40; // past this: refused

constexpr std::string_view kListSchema = R"json({
  "type": "object",
  "properties": {
    "query": {"type": "string"},
    "server": {"type": "string"},
    "limit": {"type": "integer"}
  },
  "additionalProperties": false
})json";

constexpr std::string_view kDescribeSchema = R"json({
  "type": "object",
  "properties": {
    "tools": {
      "type": "array",
      "items": {
        "type": "object",
        "properties": {"server": {"type": "string"}, "tool": {"type": "string"}},
        "required": ["server", "tool"],
        "additionalProperties": false
      },
      "minItems": 1,
      "maxItems": 20
    }
  },
  "required": ["tools"],
  "additionalProperties": false
})json";

constexpr std::string_view kCallSchema = R"json({
  "type": "object",
  "properties": {
    "server": {"type": "string"},
    "tool": {"type": "string"},
    "args": {"type": "object"}
  },
  "required": ["server", "tool"],
  "additionalProperties": false
})json";

constexpr std::string_view kFetchSchema = R"json({
  "type": "object",
  "properties": {
    "handle": {"type": "string"},
    "chunk": {"type": "integer"},
    "path": {"type": "string"},
    "where": {"type": "object"},
    "fields": {"type": "array", "items": {"type": "string"}},
    "offset": {"type": "integer"},
    "limit": {"type": "integer"}
  },
  "required": ["handle"],
  "additionalProperties": false
})json";

struct Gateway {
    Manager& manager;
    Tier tier = Tier::main;
    std::mutex mu; // one step may run several gateway calls in parallel

    // The count of `key` this turn for this agent, including this one. The counts live in the
    // agent's own state, so they are per agent and freed with it.
    int bump(AgentState& agent, bool page, const std::string& key) {
        const std::scoped_lock lock(mu);
        auto& t = agent.turn_counts;
        if (t.turn != agent.turn) {
            t = AgentState::TurnCounts{.turn = agent.turn, .seen = {}};
        }
        return ++t.seen[(page ? "page:" : "call:") + key];
    }
};

std::optional<std::string> text_arg(const Args& args, std::string_view key) {
    const auto* v = args.if_contains(key);
    if (v == nullptr || v->is_null() || !v->is_string()) {
        return std::nullopt;
    }
    return std::string(v->as_string());
}

std::optional<std::int64_t> int_arg(const Args& args, std::string_view key) {
    const auto* v = args.if_contains(key);
    if (v == nullptr || !v->is_int64()) {
        return std::nullopt;
    }
    return v->as_int64();
}

std::string lowered(std::string_view s) {
    std::string out(s);
    std::ranges::transform(out, out.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    return out;
}

std::string first_sentence(std::string_view text) {
    auto line = text.substr(0, text.find('\n'));
    if (const auto dot = line.find(". "); dot != std::string_view::npos) {
        line = line.substr(0, dot + 1);
    }
    if (line.size() > kOneLine) {
        auto cut = kOneLine; // never inside a UTF-8 character
        while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xC0U) == 0x80U) {
            --cut;
        }
        return std::string(line.substr(0, cut)) + "…";
    }
    return std::string(line);
}

std::string required_params(const json::object& schema) {
    std::string out;
    if (const auto* req = schema.if_contains("required"); req != nullptr && req->is_array()) {
        for (const auto& r : req->as_array()) {
            if (r.is_string()) {
                out += out.empty() ? "" : ", ";
                out += r.as_string();
            }
        }
    }
    return out;
}

// A byte index moved back onto the start of a UTF-8 character.
std::size_t char_start(std::string_view text, std::size_t pos) {
    pos = std::min(pos, text.size());
    while (pos > 0 && pos < text.size() &&
           (static_cast<unsigned char>(text[pos]) & 0xC0U) == 0x80U) {
        --pos;
    }
    return pos;
}

std::string summary_of(const std::vector<Manager::Listed>& listed) {
    std::string out;
    for (const auto& l : listed) {
        out += out.empty() ? "" : ", ";
        out += std::format("{} ({} tools)", l.id, l.tools.size());
    }
    return out;
}

std::string not_found(std::string_view tool, std::string_view server) {
    return std::format("no tool `{}` on `{}`; `mcp_list_tools {{server: \"{}\"}}` lists them{}",
                       tool,
                       server,
                       server,
                       split_hint(tool));
}

// Why `tool` is not on `server`: a lol tool or a placeholder has its own repair.
std::string missing(std::string_view tool, std::string_view server) {
    const auto name = check_tool_name(tool);
    return name ? not_found(tool, server) : name.error();
}

// What a kept result looks like, so the agent can pick a projection without reading it all.
std::string outline(std::string_view text) {
    boost::system::error_code ec;
    const auto v = json::parse(text, ec);
    if (ec) {
        return std::format("text, {} lines",
                           std::ranges::count(text, '\n') + (text.ends_with('\n') ? 0 : 1));
    }
    if (v.is_object()) {
        std::string keys;
        std::size_t n = 0;
        for (const auto& [k, _] : v.as_object()) {
            if (++n <= 30) {
                keys += keys.empty() ? "" : ", ";
                keys += k;
            }
        }
        return std::format("JSON object, {} keys: {}{}", n, keys, n > 30 ? ", …" : "");
    }
    if (v.is_array()) {
        std::set<std::string> fields;
        std::size_t seen = 0;
        for (const auto& e : v.as_array()) {
            if (++seen > 20) {
                break;
            }
            if (e.is_object()) {
                for (const auto& [k, _] : e.as_object()) {
                    fields.emplace(k);
                }
            }
        }
        std::string names;
        for (const auto& f : fields) {
            names += names.empty() ? "" : ", ";
            names += f;
        }
        return std::format("JSON array of {}{}",
                           v.as_array().size(),
                           names.empty() ? std::string() : "; element fields: " + names);
    }
    return std::format("JSON {}", json::to_string(v.kind()));
}

// ---- mcp_list_tools ----------------------------------------------------------------------------

asio::awaitable<ToolResult> run_list(std::shared_ptr<Gateway> g, Args args) {
    const auto refs = g->manager.servers();
    if (refs.empty()) {
        co_return ok("no MCP servers are configured (.mcp.json, ~/.lol/mcp.json)");
    }
    std::vector<std::string> ids;
    if (const auto server = text_arg(args, "server")) {
        auto id = resolve_server(*server, refs);
        if (!id) {
            co_return fail(id.error());
        }
        ids.push_back(std::move(*id));
    }
    const auto query = lowered(text_arg(args, "query").value_or(""));
    const auto limit = int_arg(args, "limit").value_or(kDefaultLimit);
    if (limit < 1) {
        co_return fail(std::format("limit must be at least 1 (got {})", limit));
    }
    const auto listed = co_await g->manager.list(ids);
    std::string out;
    std::int64_t shown = 0;
    std::int64_t matched = 0;
    for (const auto& l : listed) {
        std::string lines;
        std::int64_t here = 0;
        for (const auto& t : l.tools) {
            if (!query.empty() && lowered(t.name).find(query) == std::string::npos &&
                lowered(t.description).find(query) == std::string::npos) {
                continue;
            }
            ++here;
            ++matched;
            if (shown >= limit) {
                continue;
            }
            ++shown;
            lines += std::format(
                "  {} — {} ({}){}\n",
                t.name,
                first_sentence(t.description),
                required_params(t.input_schema),
                g->tier == Tier::read_only && !t.read_only ? " · not read-only: main only" : "");
        }
        if (!query.empty() && here == 0) {
            continue;
        }
        out += std::format("{} ({}, {} tools)\n{}", l.id, l.state, l.tools.size(), lines);
    }
    if (!query.empty() && matched == 0) {
        co_return ok(std::format("no tool matches `{}`; connected: {}",
                                 text_arg(args, "query").value_or(""),
                                 summary_of(listed)));
    }
    if (matched > shown) {
        out += std::format("… {} more; narrow with query or server\n", matched - shown);
    }
    co_return ok(std::move(out));
}

// ---- mcp_describe_tools ------------------------------------------------------------------------

asio::awaitable<ToolResult> run_describe(std::shared_ptr<Gateway> g, Args args) {
    const auto* tools = args.if_contains("tools");
    if (tools == nullptr || !tools->is_array() || tools->as_array().empty()) {
        co_return fail("tools: give 1–20 {server, tool} pairs, copied from mcp_list_tools");
    }
    const auto refs = g->manager.servers();

    struct Want {
        std::string server;
        std::string tool;
        std::string error;
    };

    std::vector<Want> wants;
    std::vector<std::string> ids;
    for (const auto& e : tools->as_array()) {
        Want w;
        const auto* o = e.if_object();
        const auto server = o != nullptr ? text_arg(*o, "server") : std::nullopt;
        const auto tool = o != nullptr ? text_arg(*o, "tool") : std::nullopt;
        if (!server || !tool) {
            w.error = "each entry needs server and tool, copied from mcp_list_tools";
        } else if (auto id = resolve_server(*server, refs); !id) {
            w.server = *server;
            w.tool = *tool;
            w.error = id.error();
        } else {
            w.server = *id;
            w.tool = *tool;
            if (!std::ranges::contains(ids, *id)) {
                ids.push_back(*id);
            }
        }
        wants.push_back(std::move(w));
    }
    const auto listed =
        ids.empty() ? std::vector<Manager::Listed>{} : co_await g->manager.list(ids);
    std::string out;
    std::size_t failed = 0;
    for (auto& w : wants) {
        if (w.error.empty()) {
            const auto l = std::ranges::find(listed, w.server, &Manager::Listed::id);
            const auto* def = [&]() -> const ToolDef* {
                if (l == listed.end()) {
                    return nullptr;
                }
                const auto t = std::ranges::find(l->tools, w.tool, &ToolDef::name);
                return t == l->tools.end() ? nullptr : &*t;
            }();
            if (def != nullptr) {
                out += std::format("## {} · {}\n{}\ninput schema: {}\n\n",
                                   w.server,
                                   w.tool,
                                   def->description,
                                   json::serialize(def->input_schema));
                continue;
            }
            w.error = l != listed.end() && l->state != "ready" && l->tools.empty()
                          ? std::format("server `{}` is {}", w.server, l->state)
                          : missing(w.tool, w.server);
        }
        ++failed;
        out += std::format("## {} · {}\nerror: {}\n\n", w.server, w.tool, w.error);
    }
    if (failed == wants.size()) {
        co_return fail(std::move(out));
    }
    co_return ok(std::move(out));
}

// ---- mcp_call ----------------------------------------------------------------------------------

asio::awaitable<ToolResult> run_call(std::shared_ptr<Gateway> g, Args args, Ctx& ctx) {
    const auto server = text_arg(args, "server");
    const auto tool = text_arg(args, "tool");
    if (!server || !tool) {
        co_return fail("mcp_call needs server and tool, copied from mcp_list_tools");
    }
    auto id = resolve_server(*server, g->manager.servers());
    if (!id) {
        co_return fail(id.error());
    }
    json::object call_args;
    if (const auto* a = args.if_contains("args"); a != nullptr && !a->is_null()) {
        if (!a->is_object()) {
            co_return fail("args must be an object holding the tool's own arguments");
        }
        call_args = a->as_object();
    }
    const auto found = co_await g->manager.find(*id, *tool);
    if (!found.def) {
        co_return fail(!found.any_tools && found.state != "ready"
                           ? std::format("server `{}` is {}", *id, found.state)
                           : missing(*tool, *id));
    }
    const bool read_only = found.def->read_only;
    if (g->tier == Tier::read_only && !read_only) {
        co_return fail(std::format("`{}` on `{}` is not marked read-only (readOnlyHint), and this "
                                   "agent may only read: report it to the main agent to run",
                                   *tool,
                                   *id));
    }
    const auto seen = g->bump(
        ctx.agent, false, std::format("{}\n{}\n{}", *id, *tool, json::serialize(call_args)));
    if (seen >= kCallRefuse) {
        co_return fail(
            std::format("refused: `{}` on `{}` already ran {} times this turn with these "
                        "arguments; change the arguments, or stop and report what you "
                        "found",
                        *tool,
                        *id,
                        seen - 1));
    }
    const auto label = std::format("[mcp {} · {}]", *id, *tool);
    auto raw = co_await g->manager.call(*id, *tool, std::move(call_args), g->tier);
    if (!raw) {
        co_return fail(std::format("{} {}", label, raw.error()));
    }
    auto r = convert_result(*raw);
    const auto cap = g->manager.result_cap();
    std::string notes;
    if (seen >= kCallWarn) {
        notes += std::format("\nnote: this exact call ran {} times this turn; the {}th is refused",
                             seen,
                             kCallRefuse);
    }
    // One cap for the whole result: an image that does not fit beside the text is dropped, since it
    // cannot be cut or paged, and the result says so.
    const auto size_now = [&] { return label.size() + 1 + r.content.size() + notes.size(); };
    const auto omit_image = [&] {
        if (r.image && size_now() + r.image->base64.size() > cap) {
            notes += std::format("\n[image omitted: {} ({} bytes base64): text and image together "
                                 "are over the {}-byte cap]",
                                 std::string_view(r.image->media_type).substr(0, 64),
                                 r.image->base64.size(),
                                 cap);
            r.image.reset();
        }
    };
    // A text too long by itself is kept under a handle below, and an image may fit its preview.
    if (size_now() <= cap) {
        omit_image();
    }
    if (size_now() > cap) {
        const auto size = r.content.size();
        const auto full = outline(r.content);
        const auto shape = full.substr(0, char_start(full, std::min(kOutline, cap / 4)));
        // The preview leaves most of the cap to the handle line and the paging hint.
        const auto preview =
            r.content.substr(0, char_start(r.content, std::min(kPreview, cap / 4)));
        const auto handle = g->manager.keep(ctx.scratch_dir / "mcp", r.content);
        if (!handle) {
            co_return fail(std::format("{} the result ({} bytes) is too large to show and could "
                                       "not be kept: {}{}",
                                       label,
                                       size,
                                       handle.error(),
                                       read_only ? "" : "; the call already ran"));
        }
        r.content = std::format("result kept as {} ({} bytes): {}\npreview:\n{}\n…\npage it: "
                                "mcp_fetch_result {{handle: \"{}\"}} with chunk, or path / where / "
                                "fields / offset / limit for JSON{}",
                                *handle,
                                size,
                                shape,
                                preview,
                                *handle,
                                read_only ? ""
                                          : "; this already ran: do not call it again to "
                                            "see the rest");
    }
    omit_image();
    r.content = std::format("{}\n{}{}", label, r.content, notes);
    co_return r;
}

// ---- mcp_fetch_result --------------------------------------------------------------------------

std::expected<json::value, std::string> at_path(json::value v, std::string_view path) {
    std::string walked;
    while (!path.empty()) {
        const auto dot = path.find('.');
        const auto seg = path.substr(0, dot);
        path = dot == std::string_view::npos ? std::string_view{} : path.substr(dot + 1);
        const auto where = walked.empty() ? std::string("the top") : "`" + walked + "`";
        if (v.is_object()) {
            auto& o = v.as_object();
            const auto* next = o.if_contains(seg);
            if (next == nullptr) {
                std::string keys;
                for (const auto& [k, _] : o) {
                    keys += keys.empty() ? "" : ", ";
                    keys += k;
                }
                return std::unexpected(
                    std::format("path: no key `{}` at {}; keys: {}", seg, where, keys));
            }
            json::value copy = *next;
            v = std::move(copy);
        } else if (v.is_array()) {
            std::size_t i = 0;
            const auto parsed = std::from_chars(seg.data(), seg.data() + seg.size(), i);
            if (parsed.ec != std::errc{} || parsed.ptr != seg.data() + seg.size() ||
                i >= v.as_array().size()) {
                return std::unexpected(
                    std::format("path: `{}` is not an index of the array at {} (0–{})",
                                seg,
                                where,
                                v.as_array().empty() ? 0 : v.as_array().size() - 1));
            }
            json::value copy = v.as_array()[i];
            v = std::move(copy);
        } else {
            return std::unexpected(std::format(
                "path: {} is a JSON {}, it has no `{}`", where, json::to_string(v.kind()), seg));
        }
        walked += walked.empty() ? "" : ".";
        walked += seg;
    }
    return v;
}

json::value only_fields(const json::value& v, const json::array& fields) {
    if (!v.is_object()) {
        return v;
    }
    json::object out;
    for (const auto& f : fields) {
        if (f.is_string()) {
            if (const auto* x = v.as_object().if_contains(f.as_string())) {
                out[f.as_string()] = *x;
            }
        }
    }
    return out;
}

asio::awaitable<ToolResult> run_fetch(std::shared_ptr<Gateway> g, Args args, Ctx& ctx) {
    const auto handle = text_arg(args, "handle");
    if (!handle) {
        co_return fail("handle: copy it from the mcp_call result (r1, r2, …)");
    }
    const auto size = g->manager.kept_size(*handle);
    if (!size) {
        const auto all = g->manager.handles();
        std::string names;
        for (const auto& h : all) {
            names += names.empty() ? "" : ", ";
            names += h;
        }
        co_return fail(std::format("no handle `{}`; handles this session: {}",
                                   *handle,
                                   names.empty() ? std::string("none yet") : names));
    }
    const auto pages = g->bump(ctx.agent, true, *handle);
    if (pages > kPageRefuse) {
        co_return fail(std::format("refused: {} pages of {} this turn; project it instead (path, "
                                   "where, fields) or stop and report",
                                   pages - 1,
                                   *handle));
    }
    const auto note =
        pages > kPageWarn
            ? std::format("\nnote: {} pages of {} this turn; past {} they are refused",
                          pages,
                          *handle,
                          kPageRefuse)
            : std::string();
    const bool project = args.contains("path") || args.contains("where") ||
                         args.contains("fields") || args.contains("offset") ||
                         args.contains("limit");
    const auto chunks = std::max<std::size_t>(1, (*size + kChunk - 1) / kChunk);
    if (!project) {
        const auto chunk = int_arg(args, "chunk").value_or(1);
        if (chunk < 1 || static_cast<std::size_t>(chunk) > chunks) {
            co_return fail(std::format(
                "chunk {}: {} has {} chunks of 48 KB (1–{})", chunk, *handle, chunks, chunks));
        }
        const auto c = static_cast<std::size_t>(chunk);
        // A little more on both sides, so a page starts and ends on a whole UTF-8 character.
        const auto start = (c - 1) * kChunk;
        const auto base = start - std::min<std::size_t>(start, 3);
        const auto text = g->manager.read_kept(*handle, base, kChunk + 4);
        if (!text) {
            co_return fail(text.error());
        }
        const auto from = char_start(*text, start - base);
        const auto to = char_start(*text, start - base + kChunk);
        co_return ok(std::format("{} · chunk {} of {}\n{}{}",
                                 *handle,
                                 c,
                                 chunks,
                                 std::string_view(*text).substr(from, to - from),
                                 note));
    }
    boost::system::error_code ec;
    const auto all = g->manager.read_kept(*handle, 0, *size);
    if (!all) {
        co_return fail(all.error());
    }
    auto v = json::parse(*all, ec);
    if (ec) {
        co_return fail(std::format("{} is text, not JSON: page it with chunk (1–{}) instead of "
                                   "path/where/fields/offset/limit",
                                   *handle,
                                   chunks));
    }
    std::string header = *handle;
    if (const auto path = text_arg(args, "path"); path && !path->empty()) {
        auto sub = at_path(std::move(v), *path);
        if (!sub) {
            co_return fail(sub.error());
        }
        v = std::move(*sub);
        header += " · " + *path;
    }
    if (const auto* where = args.if_contains("where"); where != nullptr && !where->is_null()) {
        if (!where->is_object()) {
            co_return fail("where must be an object of field: value pairs");
        }
        if (!v.is_array()) {
            co_return fail(std::format("where needs an array; this is a JSON {} (set path to one)",
                                       json::to_string(v.kind())));
        }
        json::array kept;
        for (const auto& e : v.as_array()) {
            const bool match =
                e.is_object() && std::ranges::all_of(where->as_object(), [&e](const auto& kv) {
                    const auto* x = e.as_object().if_contains(kv.key());
                    return x != nullptr && *x == kv.value();
                });
            if (match) {
                kept.push_back(e);
            }
        }
        v = std::move(kept);
    }
    if (const auto* fields = args.if_contains("fields"); fields != nullptr && fields->is_array()) {
        if (v.is_array()) {
            for (auto& e : v.as_array()) {
                e = only_fields(e, fields->as_array());
            }
        } else {
            v = only_fields(v, fields->as_array());
        }
    }
    const auto offset = int_arg(args, "offset").value_or(0);
    const auto limit = int_arg(args, "limit");
    if (offset < 0 || (limit && *limit < 1)) {
        co_return fail("offset must be ≥ 0 and limit ≥ 1");
    }
    if (v.is_array()) {
        auto& arr = v.as_array();
        const auto total = arr.size();
        const auto from = std::min(static_cast<std::size_t>(offset), total);
        const auto count =
            limit ? std::min(total - from, static_cast<std::size_t>(*limit)) : total - from;
        // Whole elements only, as many as fit, so the page is valid JSON and the range it names is
        // the range it holds.
        std::string page = "[";
        auto to = from;
        for (; to < from + count; ++to) {
            const auto element = json::serialize(arr[to]);
            if (page.size() + element.size() + 2 > kChunk) {
                break;
            }
            page += page.size() > 1 ? "," : "";
            page += element;
        }
        page += "]";
        if (to == from && count > 0) {
            co_return fail(std::format("element {} alone is over 48 KB: keep only some of its keys "
                                       "with fields, or skip it with offset {}",
                                       from,
                                       from + 1));
        }
        const auto more = to < from + count
                              ? std::format("\n… page full at 48 KB; next: offset {}", to)
                              : std::string();
        co_return ok(std::format(
            "{} · elements {}–{} of {}\n{}{}{}", header, from, to, total, page, more, note));
    }
    if (args.contains("offset") || args.contains("limit")) {
        co_return fail(std::format("offset/limit page an array; this is a JSON {}",
                                   json::to_string(v.kind())));
    }
    auto out = json::serialize(v);
    if (out.size() > kChunk) {
        out.resize(char_start(out, kChunk));
        out += "\n… cut at 48 KB: narrow it with path or fields";
    }
    co_return ok(std::format("{}\n{}{}", header, out, note));
}

} // namespace

std::vector<Tool> gateway_tools(Manager& manager, Tier tier) {
    auto g = std::make_shared<Gateway>(manager, tier);
    std::vector<Tool> out;
    out.push_back(Tool{
        .name = "mcp_list_tools",
        .description = "List the tools of the connected MCP servers; {} lists all.",
        .schema = schema(kListSchema),
        .run = [g](const Args& args, Ctx&) { return run_list(g, args); },
    });
    out.push_back(Tool{
        .name = "mcp_describe_tools",
        .description = "Full input schemas of MCP tools, by (server, tool) pair.",
        .schema = schema(kDescribeSchema),
        .run = [g](const Args& args, Ctx&) { return run_describe(g, args); },
    });
    out.push_back(Tool{
        .name = "mcp_call",
        .description = "Call one MCP tool: server and tool exactly as mcp_list_tools prints them.",
        .schema = schema(kCallSchema),
        .run = [g](const Args& args, Ctx& ctx) { return run_call(g, args, ctx); },
    });
    out.push_back(Tool{
        .name = "mcp_fetch_result",
        .description = "Page or slice a large MCP result kept under a handle.",
        .schema = schema(kFetchSchema),
        .run = [g](const Args& args, Ctx& ctx) { return run_fetch(g, args, ctx); },
    });
    return out;
}

} // namespace lol::tools::mcp
