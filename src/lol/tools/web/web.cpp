// web (contracts § 3 + § 3a): one read-only tool, two actions. fetch reads `urls`, search runs
// `queries`; with no `action` the arguments say which. The details live in the errors, not in the
// schema prose, because the schema is re-sent on every step (§ 3c).

#include "lol/tools/builtin.hpp"
#include "lol/tools/web/fetch.hpp"
#include "lol/tools/web/search.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace lol::tools {

namespace {

constexpr std::array<Action, 2> kActions{
    {{.name = "fetch", .read_only = true}, {.name = "search", .read_only = true}}};
constexpr std::size_t kMaxUrls = 20;
constexpr std::size_t kMaxQueries = 10;

bool given(const Args& args, std::string_view key) {
    const auto* v = args.if_contains(key);
    return v != nullptr && !v->is_null();
}

// `key` holds 1..max strings; the error says exactly what to send.
std::expected<void, std::string>
check_strings(const Args& args, std::string_view key, std::size_t max, std::string_view what) {
    const auto& v = args.at(key);
    const bool shaped = v.is_array() && !v.as_array().empty() && v.as_array().size() <= max &&
                        std::ranges::all_of(v.as_array(), [](const boost::json::value& e) {
                            return e.is_string();
                        });
    if (!shaped) {
        return std::unexpected(std::format("web: `{}` must be a list of 1–{} {}", key, max, what));
    }
    return {};
}

// The action this call runs: the given one (checked against the tier's list), else inferred.
std::expected<std::string, std::string> pick_action(const Args& args) {
    if (given(args, "action")) {
        const auto allowed = allowed_actions(kActions, Tier::main);
        return resolve_action(args, "web", kActions, allowed, "");
    }
    const bool urls = given(args, "urls");
    const bool queries = given(args, "queries");
    if (urls && queries) {
        return std::unexpected(std::string(
            "web: both `urls` and `queries` given: say which with `action` (fetch reads the urls, "
            "search runs the queries), or make two calls"));
    }
    if (urls) {
        return std::string("fetch");
    }
    if (queries) {
        return std::string("search");
    }
    return std::unexpected(std::string(
        "web: nothing to do: pass `urls` (1–20 http(s) URLs) to read pages, or `queries` (1–10) "
        "to search the web"));
}

boost::asio::awaitable<ToolResult>
run_web(std::shared_ptr<web::FetchState> state, const Args& args, Ctx& ctx) {
    auto action = pick_action(args);
    if (!action) {
        co_return fail(action.error());
    }
    // null means absent (contracts § 3c): the engines below see only what was really given.
    Args clean;
    for (const auto& [k, v] : args) {
        if (!v.is_null() && k != "action") {
            clean.emplace(k, v);
        }
    }
    if (*action == "fetch") {
        if (!given(clean, "urls")) {
            co_return fail(given(clean, "queries")
                               ? "web: fetch needs `urls` (1–20 http(s) URLs); to run the "
                                 "`queries`, use action search"
                               : "web: fetch needs `urls`: 1–20 http(s) URLs");
        }
        if (auto shaped = check_strings(clean, "urls", kMaxUrls, "http(s) URLs"); !shaped) {
            co_return fail(shaped.error());
        }
        co_return co_await web::run_fetch(std::move(state), clean, ctx);
    }
    if (!given(clean, "queries")) {
        co_return fail(given(clean, "urls")
                           ? "web: search needs `queries` (1–10); to read the `urls`, use "
                             "action fetch"
                           : "web: search needs `queries`: 1–10 search queries");
    }
    if (auto shaped = check_strings(clean, "queries", kMaxQueries, "search queries"); !shaped) {
        co_return fail(shaped.error());
    }
    co_return co_await web::run_search(clean, ctx);
}

} // namespace

Tool web_tool() {
    auto state = std::make_shared<web::FetchState>();
    Tool tool{
        .name = "web",
        .description = "Read the web, instead of curl in bash: fetch pages (urls) or search "
                       "(queries). Read-only.",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "action": {"type": "string", "description": "default: fetch for urls, search for queries"},
                "urls": {"type": "array", "items": {"type": "string"}, "minItems": 1, "maxItems": 20},
                "queries": {"type": "array", "items": {"type": "string"}, "minItems": 1, "maxItems": 10},
                "raw": {"type": "boolean", "description": "fetch: the body as is"},
                "question": {"type": "string", "description": "fetch: keep only what answers this"},
                "max": {"type": "integer", "description": "search: results per query (default 8)"}
            }
        })json"),
        .run = [state](const Args& args, Ctx& ctx) { return run_web(state, args, ctx); },
    };
    const auto allowed = allowed_actions(kActions, Tier::main);
    set_action_enum(tool.schema, allowed);
    return tool;
}

} // namespace lol::tools
