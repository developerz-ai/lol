// web (contracts § 3 + § 3a): one read-only tool. `urls` are fetched, `queries` searched. The
// details live in the errors, not in the schema prose, because the schema is re-sent on every step
// (§ 3c).

#include "lol/tools/builtin.hpp"
#include "lol/tools/web/fetch.hpp"
#include "lol/tools/web/look.hpp"
#include "lol/tools/web/search.hpp"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace lol::tools {

namespace {

constexpr std::size_t kMaxUrls = 20;
constexpr std::size_t kMaxQueries = 10;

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

boost::asio::awaitable<ToolResult>
run_web(std::shared_ptr<web::FetchState> state, const Args& args, Ctx& ctx) {
    // null means absent (contracts § 3c): the engines below see only what was really given.
    Args clean;
    for (const auto& [k, v] : args) {
        if (!v.is_null()) {
            clean.emplace(k, v);
        }
    }
    const bool urls = clean.contains("urls");
    const bool queries = clean.contains("queries");
    if (urls && queries) {
        co_return fail("web: both `urls` and `queries` given: make two calls");
    }
    if (urls) {
        if (auto shaped = check_strings(clean, "urls", kMaxUrls, "http(s) URLs"); !shaped) {
            co_return fail(shaped.error());
        }
        if (clean.contains("look")) {
            // "desktop" or "phone"; true is taken as "desktop", the shape a model may send.
            const auto& look = clean.at("look");
            const bool phone = look.is_string() && look.as_string() == "phone";
            const bool desktop = (look.is_string() && look.as_string() == "desktop") ||
                                 (look.is_bool() && look.as_bool());
            if (!phone && !desktop && !(look.is_bool() && !look.as_bool())) {
                co_return fail("web: `look` is \"desktop\" (1280×800) or \"phone\" (390×844)");
            }
            if (phone || desktop) {
                const auto& given = clean.at("urls").as_array();
                if (given.size() != 1) {
                    co_return fail(
                        "web: `look` takes one URL (one picture per call): make one call per page");
                }
                co_return co_await web::run_look(web::full_url(given.front().as_string()),
                                                 phone ? web::kPhone : web::kDesktop,
                                                 ctx);
            }
        }
        co_return co_await web::run_fetch(std::move(state), clean, ctx);
    }
    if (queries) {
        if (auto shaped = check_strings(clean, "queries", kMaxQueries, "search queries"); !shaped) {
            co_return fail(shaped.error());
        }
        co_return co_await web::run_search(clean, ctx);
    }
    co_return fail("web: nothing to do: pass `urls` (1–20 http(s) URLs) to read pages, or "
                   "`queries` (1–10) to search the web");
}

} // namespace

Tool web_tool() {
    return web::web_tool_on(std::make_shared<web::FetchState>());
}

Tool web::web_tool_on(std::shared_ptr<FetchState> state) {
    return Tool{
        .name = "web",
        .description =
            "Read the web, instead of curl in bash: fetch pages (urls) or search (queries).",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "urls": {"type": "array", "items": {"type": "string"}, "minItems": 1, "maxItems": 20},
                "queries": {"type": "array", "items": {"type": "string"}, "minItems": 1, "maxItems": 10},
                "raw": {"type": "boolean", "description": "fetch: the body as is"},
                "look": {"type": "string", "enum": ["desktop", "phone"], "description": "open one URL in Chrome: outline, console errors, screenshot"},
                "question": {"type": "string", "description": "fetch: keep only what answers this"},
                "max": {"type": "integer", "description": "search: results per query, default 8"}
            }
        })json"),
        .run = [state = std::move(state)](const Args& args,
                                          Ctx& ctx) { return run_web(state, args, ctx); },
    };
}

} // namespace lol::tools
