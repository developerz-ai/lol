#include "lol/tools/mcp/gateway.hpp"

#include "lol/config/scrub.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/mcp/client.hpp"
#include "lol/tools/mcp/ids.hpp"
#include "lol/tools/mcp/jsonrpc.hpp"
#include "lol/tools/mcp/manager.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"

#include <boost/json/error.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools::mcp {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

constexpr std::string_view kCallAction = "call";
constexpr std::size_t kPreview = 2UZ * 1024;
constexpr std::size_t kOutline = 1024;
// One page of a kept result. Under the executor's 50 KB result cap with room for the header and
// notes: a page over that cap would be saved to a file instead of shown.
constexpr std::size_t kChunk = 48UZ * 1024;
constexpr std::size_t kOneLine = 120;
constexpr std::size_t kDropped = 5; // tools a list names as not callable, per server
constexpr std::int64_t kDefaultLimit = 200;
constexpr int kCallWarn = 3;    // the same call a 3rd time in one turn: a warning
constexpr int kCallRefuse = 5;  // a 5th: refused
constexpr int kPageWarn = 20;   // pages of one handle in one turn past this: a warning
constexpr int kPageRefuse = 40; // past this: refused

// Picture types every vision model takes, and the file extension each is saved under.
constexpr std::array<std::pair<std::string_view, std::string_view>, 4> kPictureTypes{{
    {"image/png", ".png"},
    {"image/jpeg", ".jpg"},
    {"image/gif", ".gif"},
    {"image/webp", ".webp"},
}};

// Strict base64 (RFC 4648, padded): the bytes, or nullopt for anything else.
std::optional<std::string> decode_base64(std::string_view in) {
    if (in.empty() || in.size() % 4 != 0) {
        return std::nullopt;
    }
    const auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') {
            return c - 'A';
        }
        if (c >= 'a' && c <= 'z') {
            return c - 'a' + 26;
        }
        if (c >= '0' && c <= '9') {
            return c - '0' + 52;
        }
        return c == '+' ? 62 : (c == '/' ? 63 : -1);
    };
    const auto pad = in.ends_with("==") ? 2UZ : (in.ends_with('=') ? 1UZ : 0UZ);
    std::string out;
    out.reserve(in.size() / 4 * 3);
    for (std::size_t i = 0; i < in.size(); i += 4) {
        std::uint32_t bits = 0;
        for (std::size_t k = 0; k < 4; ++k) {
            const bool padding = i + 4 == in.size() && k >= 4 - pad;
            const int v = padding ? (in[i + k] == '=' ? 0 : -1) : value(in[i + k]);
            if (v < 0) {
                return std::nullopt;
            }
            bits = (bits << 6U) | static_cast<std::uint32_t>(v);
        }
        out.push_back(static_cast<char>((bits >> 16U) & 0xFFU));
        out.push_back(static_cast<char>((bits >> 8U) & 0xFFU));
        out.push_back(static_cast<char>(bits & 0xFFU));
    }
    out.resize(out.size() - pad);
    return out;
}

// Decides where each picture of a result goes: the first that is a known type, valid and within
// `cap` is shown to the model; every other valid one is saved under the scratch dir and named, so
// `read` can show it. Returns the notes for the result text.
std::string place_pictures(ToolResult& r, std::vector<Image> more, std::size_t cap, Ctx& ctx) {
    std::vector<Image> all;
    if (r.image) {
        all.push_back(std::move(*r.image));
        r.image.reset();
    }
    std::ranges::move(more, std::back_inserter(all));
    std::string notes;
    std::size_t number = 0;
    for (auto& image : all) {
        ++number;
        const auto type = std::string_view(image.media_type).substr(0, 64);
        const auto known = std::ranges::find(
            kPictureTypes, type, &std::pair<std::string_view, std::string_view>::first);
        if (known == kPictureTypes.end()) {
            notes += std::format("\n[image omitted: {} is not a type models take (png, jpeg, gif, "
                                 "webp)]",
                                 type);
            continue;
        }
        auto bytes = decode_base64(image.base64);
        if (!bytes) {
            notes += std::format("\n[image omitted: {} data is not valid base64]", type);
            continue;
        }
        const bool fits = bytes->size() <= cap;
        if (!r.image && fits) {
            r.image = std::move(image);
            continue;
        }
        const auto why = fits ? std::format("is picture {} of this result", number)
                              : std::format("over the {}-byte picture cap", cap);
        const auto path = ctx.scratch_dir / "mcp" / "images" /
                          std::format("{}-{}{}",
                                      safe_stem(ctx.call_id.empty() ? "call" : ctx.call_id),
                                      number,
                                      known->second);
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        if (auto w = ec ? std::expected<void, std::string>(std::unexpected(ec.message()))
                        : write_private(path, *bytes);
            !w) {
            notes += std::format("\n[image {} ({} bytes) {}, and saving it failed: {}]",
                                 type,
                                 bytes->size(),
                                 why,
                                 w.error());
            continue;
        }
        notes += std::format("\n[image {} ({} bytes) {}, saved to {}; read it to see it]",
                             type,
                             bytes->size(),
                             why,
                             path.string());
    }
    return notes;
}

// `call` runs what the server's tool does: only tools marked readOnlyHint in the read-only tier.
constexpr std::array kActions{
    Action{"list"}, Action{"describe"}, Action{kCallAction, false}, Action{"fetch"}};

constexpr std::string_view kSchema = R"json({
  "type": "object",
  "properties": {
    "action": {"type": "string", "description": "default list"},
    "server": {"type": "string"},
    "tool": {"type": "string"},
    "args": {"type": "object", "description": "call: the tool's own arguments"},
    "query": {"type": "string", "description": "list: filter"},
    "handle": {"type": "string", "description": "fetch"},
    "chunk": {"type": "integer"},
    "path": {"type": "string"},
    "where": {"type": "object"},
    "fields": {"type": "array", "items": {"type": "string"}},
    "offset": {"type": "integer"},
    "limit": {"type": "integer"}
  }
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

std::string
not_found(std::string_view tool, std::string_view server, std::span<const std::string> near) {
    std::string guess;
    for (const auto& n : near) {
        guess += std::format("{}`{}`", guess.empty() ? "; did you mean " : " or ", n);
    }
    return std::format("no tool `{}` on `{}`{}; `mcp {{server: \"{}\"}}` lists them{}",
                       tool,
                       server,
                       guess,
                       server,
                       split_hint(tool));
}

// Why `tool` is not on `server`: a lol tool or a placeholder has its own repair.
std::string
missing(std::string_view tool, std::string_view server, std::span<const std::string> near) {
    const auto name = check_tool_name(tool);
    return name ? not_found(tool, server, near) : name.error();
}

std::string
not_served(const Manager::Found& found, std::string_view tool, std::string_view server) {
    return !found.any_tools && found.state != "ready"
               ? std::format("server `{}` is {}", server, found.state)
               : missing(tool, server, found.near);
}

// What a kept result looks like, so the agent can pick a projection without reading it all.
std::string outline(std::string_view text) {
    const auto parsed = parse_json(text);
    if (!parsed) {
        return std::format("text, {} lines",
                           std::ranges::count(text, '\n') + (text.ends_with('\n') ? 0 : 1));
    }
    const auto& v = *parsed;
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

// ---- list --------------------------------------------------------------------------------------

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
        for (std::size_t i = 0; query.empty() && i < std::min(l.dropped.size(), kDropped); ++i) {
            lines += std::format("  cannot be called: {}\n", l.dropped[i]);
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

// ---- describe ----------------------------------------------------------------------------------

asio::awaitable<ToolResult> run_describe(std::shared_ptr<Gateway> g, Args args) {
    const auto server = text_arg(args, "server");
    const auto tool = text_arg(args, "tool");
    if (!server || !tool) {
        co_return fail("describe needs server and tool, copied from `mcp {}`");
    }
    const auto id = resolve_server(*server, g->manager.servers());
    if (!id) {
        co_return fail(id.error());
    }
    const auto found = co_await g->manager.find(*id, *tool);
    if (!found.def) {
        co_return fail(not_served(found, *tool, *id));
    }
    co_return ok(std::format("{} · {}\n{}\ninput schema: {}",
                             *id,
                             *tool,
                             found.def->description,
                             json::serialize(found.def->input_schema)));
}

// ---- call --------------------------------------------------------------------------------------

asio::awaitable<ToolResult> run_call(std::shared_ptr<Gateway> g, Args args, Ctx& ctx) {
    const auto server = text_arg(args, "server");
    const auto tool = text_arg(args, "tool");
    if (!server || !tool) {
        co_return fail("call needs server and tool, copied from `mcp {}`");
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
        co_return fail(not_served(found, *tool, *id));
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
    std::vector<Image> more;
    auto r = convert_result(*raw, &more);
    const auto cap = g->manager.result_cap();
    std::string notes = place_pictures(r, std::move(more), g->manager.image_cap(), ctx);
    if (seen >= kCallWarn) {
        notes += std::format("\nnote: this exact call ran {} times this turn; the {}th is refused",
                             seen,
                             kCallRefuse);
    }
    // The text has its own cap; a picture has its own (place_pictures).
    const auto size_now = [&] { return label.size() + 1 + r.content.size() + notes.size(); };
    if (size_now() > cap) {
        const auto size = r.content.size();
        const auto full = outline(r.content);
        const auto shape = full.substr(0, char_start(full, std::min(kOutline, cap / 4)));
        // The preview leaves most of the cap to the handle line and the paging hint.
        const auto preview =
            config::first_bytes(r.content, std::min(kPreview, cap / 4), ctx.services.known());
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
                                "mcp {{action: \"fetch\", handle: \"{}\"}} with chunk, or path / "
                                "where / fields / offset / limit for JSON{}",
                                *handle,
                                size,
                                shape,
                                preview,
                                *handle,
                                read_only ? ""
                                          : "; this already ran: do not call it again to "
                                            "see the rest");
    }
    r.content = std::format("{}\n{}{}", label, r.content, notes);
    co_return r;
}

// ---- fetch -------------------------------------------------------------------------------------

std::expected<json::value, std::string> at_path(json::value v, std::string_view path) {
    std::string walked;
    while (!path.empty()) {
        auto end = std::min(path.find('.'), path.size());
        auto seg = path.substr(0, end);
        const auto where = walked.empty() ? std::string("the top") : "`" + walked + "`";
        if (v.is_object()) {
            auto& o = v.as_object();
            const auto* next = o.if_contains(seg);
            while (next == nullptr && end < path.size()) { // a key may hold dots (`package.json`)
                end = std::min(path.find('.', end + 1), path.size());
                next = o.if_contains(path.substr(0, end));
            }
            if (next == nullptr) {
                std::string keys;
                for (const auto& [k, _] : o) {
                    keys += keys.empty() ? "" : ", ";
                    keys += k;
                }
                return std::unexpected(
                    std::format("path: no key `{}` at {}; keys: {}", seg, where, keys));
            }
            seg = path.substr(0, end);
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
        path.remove_prefix(std::min(end + 1, path.size()));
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

// Where each page of a kept result starts, and the end of the last one: at most kChunk bytes each,
// and each from where the one before it ends, on a whole character and in front of a key that both
// would have a part of. So the pages before one say where it starts.
std::expected<std::vector<std::size_t>, std::string> pages_of(const Manager& manager,
                                                              const std::string& handle,
                                                              std::size_t size,
                                                              const config::Scrubber* known) {
    std::vector<std::size_t> starts{0};
    while (size - starts.back() > kChunk) {
        const auto text =
            manager.read_kept(handle, starts.back(), kChunk + config::longest_secret(known));
        if (!text) {
            return std::unexpected(text.error());
        }
        const auto page = config::first_bytes(*text, kChunk, known).size();
        // Empty only before a configured key as long as a page.
        starts.push_back(starts.back() + (page > 0 ? page : kChunk));
    }
    starts.push_back(size);
    return starts;
}

asio::awaitable<ToolResult> run_fetch(std::shared_ptr<Gateway> g, Args args, Ctx& ctx) {
    const auto handle = text_arg(args, "handle");
    if (!handle) {
        co_return fail("fetch needs the handle a large result was kept under (r1, r2, …)");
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
    const auto pages_now = [&] {
        return pages_of(g->manager, *handle, *size, ctx.services.known());
    };
    if (!project) {
        const auto starts = pages_now();
        if (!starts) {
            co_return fail(starts.error());
        }
        const auto chunks = starts->size() - 1;
        const auto chunk = int_arg(args, "chunk").value_or(1);
        if (chunk < 1 || static_cast<std::size_t>(chunk) > chunks) {
            co_return fail(std::format(
                "chunk {}: {} has {} chunks of 48 KB (1–{})", chunk, *handle, chunks, chunks));
        }
        const auto c = static_cast<std::size_t>(chunk);
        const auto start = starts->at(c - 1);
        const auto text = g->manager.read_kept(*handle, start, starts->at(c) - start);
        if (!text) {
            co_return fail(text.error());
        }
        co_return ok(std::format("{} · chunk {} of {}\n{}{}", *handle, c, chunks, *text, note));
    }
    const auto all = g->manager.read_kept(*handle, 0, *size);
    if (!all) {
        co_return fail(all.error());
    }
    auto parsed = parse_json(*all);
    if (!parsed) {
        const auto starts = pages_now();
        if (!starts) {
            co_return fail(starts.error());
        }
        co_return fail(std::format("{} is {}: page it with chunk (1–{}) instead of "
                                   "path/where/fields/offset/limit",
                                   *handle,
                                   parsed.error() == json::error::too_deep
                                       ? "nested over 100 levels deep"
                                       : "text, not JSON",
                                   starts->size() - 1));
    }
    auto v = std::move(*parsed);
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
        out.resize(config::first_bytes(out, kChunk, ctx.services.known()).size());
        out += "\n… cut at 48 KB: narrow it with path or fields";
    }
    co_return ok(std::format("{}\n{}{}", header, out, note));
}

// With no action: a kept result is paged, anything else listed. A call is never guessed, since the
// server's tool may act.
asio::awaitable<ToolResult> run_mcp(std::shared_ptr<Gateway> g, Args args, Ctx& ctx) {
    const auto allowed = allowed_actions(kActions, Tier::main);
    const auto action =
        resolve_action(args, "mcp", kActions, allowed, text_arg(args, "handle") ? "fetch" : "list");
    if (!action) {
        co_return fail(action.error());
    }
    if (*action == kCallAction) {
        co_return co_await run_call(std::move(g), std::move(args), ctx);
    }
    if (*action == "describe") {
        co_return co_await run_describe(std::move(g), std::move(args));
    }
    if (*action == "fetch") {
        co_return co_await run_fetch(std::move(g), std::move(args), ctx);
    }
    if (text_arg(args, "tool")) {
        co_return fail("mcp: say what to do with `tool`: action call runs it, describe shows its "
                       "input schema");
    }
    co_return co_await run_list(std::move(g), std::move(args));
}

} // namespace

Tool gateway_tool(Manager& manager, Tier tier) {
    Tool tool{
        .name = "mcp",
        .description =
            "Use the user's MCP servers. `{}` lists their tools. call: run one, server and tool "
            "exactly as listed. describe: its full input schema, when the list line is not "
            "enough. fetch: page a large result kept under a handle.",
        .schema = schema(kSchema),
        .run = [g = std::make_shared<Gateway>(manager, tier)](
                   const Args& args, Ctx& ctx) { return run_mcp(g, args, ctx); },
    };
    const auto allowed = allowed_actions(kActions, Tier::main);
    set_action_enum(tool.schema, allowed);
    return tool;
}

bool is_call(const Args& args) {
    return text_arg(args, "action") == kCallAction;
}

} // namespace lol::tools::mcp
