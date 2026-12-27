#include "lol/config/refs.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <vector>

using Catch::Matchers::ContainsSubstring;
using lol::config::CatalogProvider;
using lol::config::Code;
using lol::config::resolve;

namespace {

// The setup of 02 § Naming: a router (`mar`) that also serves OpenRouter ids, OpenRouter itself,
// z.ai in the "personal" profile and Anthropic from the environment.
std::vector<CatalogProvider> catalog() {
    return {
        {.name = "mar",
         .profile = "",
         .url = "https://router.example.com",
         .models = {{.id = "claude-opus-4-1", .created = 0},
                    {.id = "claude-opus-5-5", .created = 0},
                    {.id = "claude-sonnet-5", .created = 0},
                    {.id = "openrouter/moonshotai/kimi-k3", .created = 0},
                    {.id = "zai/glm-5.4", .created = 0}}},
        {.name = "openrouter",
         .profile = "",
         .url = "https://openrouter.ai/api/v1",
         .models = {{.id = "moonshotai/kimi-k3", .created = 1'780'000'000},
                    {.id = "moonshotai/kimi-k2", .created = 1'750'000'000},
                    {.id = "openai/gpt-6", .created = 1'790'000'000}}},
        {.name = "personal.zai",
         .profile = "personal",
         .url = "https://api.z.ai/api/coding/paas/v4",
         .models = {{.id = "glm-5.4", .created = 0}, {.id = "glm-5.1", .created = 0}}},
        {.name = "env.anthropic",
         .profile = "env",
         .url = "https://api.anthropic.com",
         .models = {{.id = "claude-opus-5-5", .created = 0}}},
    };
}

std::string ref(std::string_view name, std::string_view default_profile = "") {
    const auto providers = catalog();
    const auto resolved = resolve(name, providers, default_profile);
    REQUIRE(resolved.has_value());
    return resolved->ref();
}

} // namespace

TEST_CASE("refs: unknown names are errors with a fix", "[config][refs]") {
    const auto providers = catalog();
    const auto none = resolve("llama 9", providers, "");
    REQUIRE_FALSE(none.has_value());
    CHECK(none.error().code == Code::no_match);
    CHECK(none.error().fix == "lol models");
    CHECK_FALSE(resolve("  ", providers, "").has_value());
    CHECK_FALSE(resolve("opus from nowhere", providers, "").has_value());
    CHECK_FALSE(resolve("opus", std::vector<CatalogProvider>{}, "").has_value());

    // A full ref is exact: a known provider with an unknown id never falls back to fuzzy.
    const auto exact = resolve("mar/claude-opus-9", providers, "");
    REQUIRE_FALSE(exact.has_value());
    CHECK_THAT(exact.error().message, ContainsSubstring("mar lists no model \"claude-opus-9\""));
}

TEST_CASE("refs: every name form of 02 resolves", "[config][refs]") {
    struct Row {
        std::string_view name;
        std::string_view default_profile;
        std::string_view want;
    };

    const auto rows = std::vector<Row>{
        // full refs are exact, case-insensitive
        {.name = "mar/claude-opus-5-5", .default_profile = "", .want = "mar/claude-opus-5-5"},
        {.name = "personal.zai/glm-5.4", .default_profile = "", .want = "personal.zai/glm-5.4"},
        {.name = "MAR/Claude-Opus-4-1", .default_profile = "", .want = "mar/claude-opus-4-1"},
        {.name = "openrouter/moonshotai/kimi-k3",
         .default_profile = "",
         .want = "openrouter/moonshotai/kimi-k3"},
        // exact id, then shortest unique path suffix
        {.name = "glm-5.1", .default_profile = "", .want = "personal.zai/glm-5.1"},
        {.name = "kimi-k2", .default_profile = "", .want = "openrouter/moonshotai/kimi-k2"},
        // fuzzy, in the default profile, newest first
        {.name = "opus", .default_profile = "", .want = "mar/claude-opus-5-5"},
        {.name = "opus", .default_profile = "env", .want = "env.anthropic/claude-opus-5-5"},
        {.name = "Opus 4.1", .default_profile = "", .want = "mar/claude-opus-4-1"},
        {.name = "opus5", .default_profile = "", .want = "mar/claude-opus-5-5"},
        {.name = "glm 5.4", .default_profile = "personal", .want = "personal.zai/glm-5.4"},
        {.name = "glm", .default_profile = "personal", .want = "personal.zai/glm-5.4"},
        {.name = "gpt", .default_profile = "", .want = "openrouter/openai/gpt-6"},
        // "from <provider words>" narrows by provider name, host or id prefix
        {.name = "glm 5.4 from z.ai", .default_profile = "", .want = "personal.zai/glm-5.4"},
        {.name = "glm 5.4 from the router", .default_profile = "", .want = "mar/zai/glm-5.4"},
        {.name = "kimi k3 from the router's openrouter",
         .default_profile = "",
         .want = "mar/openrouter/moonshotai/kimi-k3"},
        {.name = "kimi k3 from openrouter",
         .default_profile = "",
         .want = "openrouter/moonshotai/kimi-k3"},
        {.name = "opus from anthropic",
         .default_profile = "",
         .want = "env.anthropic/claude-opus-5-5"},
    };
    for (const auto& row : rows) {
        INFO(row.name << " (default profile \"" << row.default_profile << "\")");
        CHECK(ref(row.name, row.default_profile) == row.want);
    }
}

TEST_CASE("refs: ties go to the default profile, then the newest, then catalog order",
          "[config][refs]") {
    const std::vector<CatalogProvider> providers{
        {.name = "a",
         .profile = "",
         .url = "https://a.example.com",
         .models = {{.id = "m-1", .created = 5}}},
        {.name = "b",
         .profile = "",
         .url = "https://b.example.com",
         .models = {{.id = "m-1", .created = 5}}},
        {.name = "w.c",
         .profile = "w",
         .url = "https://c.example.com",
         .models = {{.id = "m-1", .created = 1}}},
        {.name = "d",
         .profile = "",
         .url = "https://d.example.com",
         .models = {{.id = "m-0", .created = 9}}},
    };
    CHECK(resolve("m", providers, "").value().ref() == "d/m-0"); // created beats version
    CHECK(resolve("m-1", providers, "").value().ref() == "a/m-1");
    CHECK(resolve("m-1", providers, "w").value().ref() == "w.c/m-1");
}

TEST_CASE("refs: the exact name wins over a longer one, however the vendor is spelled",
          "[config][refs]") {
    const std::vector<CatalogProvider> providers{
        {.name = "openrouter",
         .profile = "",
         .url = "https://openrouter.ai/api/v1",
         .models = {{.id = "z-ai/glm-5.4", .created = 60},
                    {.id = "z-ai/glm-5.3-flash", .created = 50},
                    {.id = "z-ai/glm-5.3", .created = 40},
                    {.id = "z-ai/glm-4.7", .created = 30},
                    {.id = "z-ai/glm-4.6v", .created = 20},
                    {.id = "z-ai/glm-4.6", .created = 10},
                    {.id = "anthropic/claude-opus-5.6", .created = 55},
                    {.id = "anthropic/claude-opus-5.5", .created = 45}}}};
    const auto want = [&](std::string_view name, std::string_view id) {
        INFO(name);
        const auto found = resolve(name, providers, "");
        REQUIRE(found.has_value());
        CHECK(found->model == id);
    };
    // Failure first: the vision model, which is newer and whose name only starts the same.
    want("zai/glm-4.6", "z-ai/glm-4.6");
    want("z.ai/glm-4.6", "z-ai/glm-4.6");
    want("glm 4.6", "z-ai/glm-4.6");
    want("glm 5.3", "z-ai/glm-5.3"); // and not the newer flash
    want("zai/glm-4.6v", "z-ai/glm-4.6v");
    want("glm 5.3 flash", "z-ai/glm-5.3-flash");
    // The vendor's name alone, or beside the family's, in either order.
    want("zai", "z-ai/glm-5.4");
    want("glm/zai", "z-ai/glm-5.4");
    want("glm", "z-ai/glm-5.4");
    // Failure first: one 5 stood for both, so the newer 5.6 won.
    want("opus 5.5", "anthropic/claude-opus-5.5");
    want("opus 5", "anthropic/claude-opus-5.6");
    CHECK_FALSE(resolve("glm 6.4", providers, "").has_value());
}

TEST_CASE("refs: a date is no part of the version in front of it", "[config][refs]") {
    const std::vector<CatalogProvider> providers{
        {.name = "openrouter",
         .profile = "",
         .url = "https://openrouter.ai/api/v1",
         .models = {{.id = "deepseek/deepseek-v4.1-flash-1214", .created = 90},
                    {.id = "deepseek/deepseek-v4.1-flash-1017", .created = 80},
                    {.id = "deepseek/deepseek-v4-pro-0813", .created = 70},
                    {.id = "deepseek/deepseek-v4-flash-0731", .created = 60},
                    {.id = "qwen/qwen3-235b-a22b-2507", .created = 50}}}};
    // Failure first: "no model matches", as the id has a word between the two.
    for (const auto& [name, id] : std::vector<std::pair<std::string_view, std::string_view>>{
             {"deepseek v4 0731", "deepseek/deepseek-v4-flash-0731"},
             {"deepseek v4 0813", "deepseek/deepseek-v4-pro-0813"},
             {"deepseek v4.1 1017", "deepseek/deepseek-v4.1-flash-1017"},
             {"qwen3 2507", "qwen/qwen3-235b-a22b-2507"}}) {
        INFO(name);
        const auto found = resolve(name, providers, "");
        REQUIRE(found.has_value());
        CHECK(found->model == id);
    }
}

TEST_CASE("refs: deepseek as people write it, and never a variant nobody asked for",
          "[config][refs]") {
    const std::vector<CatalogProvider> providers{
        {.name = "openrouter",
         .profile = "",
         .url = "https://openrouter.ai/api/v1",
         .models = {{.id = "deepseek/deepseek-v4.1-flash-1214:batch", .created = 95},
                    {.id = "deepseek/deepseek-v4.1-flash-1214:tee", .created = 95},
                    {.id = "deepseek/deepseek-v4.1-flash-1214", .created = 90},
                    {.id = "deepseek/deepseek-v4-pro-0813", .created = 70},
                    {.id = "mistralai/devstral-2-1214", .created = 99},
                    {.id = "acme/ds-coder", .created = 10}}}};
    const auto found = [&](std::string_view name) {
        const auto r = resolve(name, providers, "");
        return r ? r->model : r.error().message;
    };
    // Failure first: no model matches "ds 1214".
    for (const auto* name : {"ds 1214",
                             "ds",
                             "DS flash",
                             "ds 4.1",
                             "dsv4.1 flash",
                             "ds-v4.1",
                             "deepseek 4.1",
                             "deepseek 1214"}) {
        INFO(name);
        CHECK(found(name) == "deepseek/deepseek-v4.1-flash-1214");
    }
    CHECK(found("ds 4 pro") == "deepseek/deepseek-v4-pro-0813");
    CHECK(found("ds 1214 batch") == "deepseek/deepseek-v4.1-flash-1214:batch");
    CHECK(found("ds coder") == "acme/ds-coder"); // one that is called so
    CHECK(found("ds 9") == "no model matches \"ds 9\"");
    CHECK(near("ds 9", providers, "", 1).at(0).model.starts_with("deepseek/"));

    // Nor with nothing else to pick, or in use: but one that costs nothing is a model like others.
    const std::vector<CatalogProvider> alone{
        {.name = "openrouter",
         .profile = "",
         .url = "https://openrouter.ai/api/v1",
         .models = {{.id = "deepseek/deepseek-v4.1-flash-1214:batch", .created = 95},
                    {.id = "z-ai/glm-5.3", .created = 80},
                    {.id = "z-ai/glm-5.3:free", .created = 81}}}};
    const std::string batch = "openrouter/deepseek/deepseek-v4.1-flash-1214:batch";
    CHECK_FALSE(resolve("ds 1214", alone, "").has_value());
    CHECK_FALSE(resolve("ds 1214", alone, "", batch).has_value());
    CHECK(resolve("ds 1214 batch", alone, "").value().ref() == batch);
    CHECK(resolve(batch, alone, "").value().ref() == batch);
    CHECK(resolve("glm", alone, "").value().model == "z-ai/glm-5.3:free");
}

TEST_CASE("refs: a full ref that a provider lacks falls back to an exact id only",
          "[config][refs]") {
    const std::vector<CatalogProvider> providers{
        {.name = "openai",
         .profile = "",
         .url = "https://api.openai.com/v1",
         .models = {{.id = "gpt-5", .created = 0}}},
        {.name = "router",
         .profile = "",
         .url = "https://router.example.com",
         .models = {{.id = "openai/gpt-6", .created = 0}}},
    };
    CHECK(resolve("openai/gpt-6", providers, "").value().ref() == "router/openai/gpt-6");
    CHECK_FALSE(resolve("openai/gpt", providers, "").has_value()); // never fuzzy
}

TEST_CASE("refs: a full ref must agree with its from words", "[config][refs]") {
    const auto providers = catalog();
    CHECK_FALSE(resolve("mar/claude-opus-5-5 from anthropic", providers, "").has_value());
    CHECK(resolve("mar/claude-opus-5-5 from the router", providers, "").value().ref() ==
          "mar/claude-opus-5-5");
}

TEST_CASE("refs: a word for the host is for OpenRouter's models only", "[config][refs]") {
    const auto providers = catalog();
    const auto why = [&](std::string_view name, std::string_view profile = "") {
        const auto found = resolve(name, providers, profile);
        REQUIRE_FALSE(found.has_value());
        return found.error();
    };
    // Never moved to OpenRouter for the word alone: what serves it may be paid for already.
    CHECK(why("opus, fastest").code == Code::invalid);
    CHECK_THAT(
        why("opus, fastest").message,
        ContainsSubstring("\"fastest\" says which of OpenRouter's hosts answers, and this is "
                          "mar/claude-opus-5-5"));
    CHECK_THAT(why("personal.zai/glm-5.4:nitro").message, ContainsSubstring("\":nitro\""));
    CHECK_THAT(why("cheapest").message, ContainsSubstring("not which model"));
    CHECK(why("cheapest").fix == "name the model too: glm, cheapest");
    CHECK(why("llama 9, fastest").code == Code::no_match);
    CHECK(why("openrouter/openai/gpt-9:nitro").code == Code::no_match);

    CHECK(ref("gpt 6, fastest") == "openrouter/openai/gpt-6:nitro");
    CHECK(ref("cheapest gpt 6") == "openrouter/openai/gpt-6:floor");
    CHECK(ref("kimi k3 from openrouter, fastest") == "openrouter/moonshotai/kimi-k3:nitro");
    CHECK(ref("kimi k3, fastest from openrouter") == "openrouter/moonshotai/kimi-k3:nitro");
    CHECK(ref("openrouter/openai/gpt-6 fastest") == "openrouter/openai/gpt-6:nitro");
    CHECK(ref("openrouter/openai/gpt-6:floor") == "openrouter/openai/gpt-6:floor");
    CHECK(ref("gpt-6:nitro") == "openrouter/openai/gpt-6:nitro");
    // A router's OpenRouter account takes the ending too, and the router passes it on.
    CHECK(ref("mar/openrouter/moonshotai/kimi-k3, fastest") ==
          "mar/openrouter/moonshotai/kimi-k3:nitro");
    const std::vector<CatalogProvider> router{
        {.name = "r",
         .profile = "",
         .url = "https://router.example.com",
         .models = {{.id = "z-ai/glm-5.4", .sold_as = {"openrouter", "OpenRouter"}},
                    {.id = "deepseek/deepseek-v4:floor", .sold_as = {"openrouter"}},
                    {.id = "deepseek/deepseek-v4", .sold_as = {"openrouter"}}}}};
    CHECK(resolve("glm, cheapest", router, "").value().ref() == "r/z-ai/glm-5.4:floor");
    // One the router lists with its ending is that one.
    CHECK(resolve("r/deepseek/deepseek-v4:floor", router, "").value().ref() ==
          "r/deepseek/deepseek-v4:floor");

    // The model in use is the same one on whatever host, and its plain name asks for no host.
    CHECK(resolve("kimi", providers, "", "openrouter/moonshotai/kimi-k2:nitro").value().ref() ==
          "openrouter/moonshotai/kimi-k2");
    CHECK(lol::config::near("gpt 9, fastest", providers, "").at(0).ref() ==
          "openrouter/openai/gpt-6");
}

TEST_CASE("refs: the resolution is one line", "[config][refs]") {
    const lol::config::Resolution resolution{.provider = "mar", .model = "claude-opus-5-5"};
    CHECK(lol::config::describe(" opus ", resolution) == "opus → mar/claude-opus-5-5");
}

TEST_CASE("refs: profile/provider/model, as the picker shows it, is the same full ref",
          "[config][refs]") {
    const auto providers = catalog();
    // Before: "personal" names no provider, and the fuzzy levels found nothing.
    const auto missing = resolve("personal/zai/glm-9", providers, "");
    REQUIRE_FALSE(missing.has_value());
    CHECK_THAT(missing.error().message, ContainsSubstring("personal.zai lists no model"));
    CHECK(ref("personal/zai/glm-5.1") == "personal.zai/glm-5.1");
    CHECK(ref("Personal/ZAI/glm-5.1") == "personal.zai/glm-5.1");
    CHECK(ref("env/anthropic/claude-opus-5-5") == "env.anthropic/claude-opus-5-5");
    CHECK(ref("default/mar/claude-sonnet-5") == "mar/claude-sonnet-5");
    CHECK(ref("default/openrouter/openai/gpt-6") == "openrouter/openai/gpt-6");
    // Two parts still win when the first names a provider: a router's own slashed ids.
    CHECK(ref("mar/zai/glm-5.4") == "mar/zai/glm-5.4");
    CHECK(ref("personal.zai/glm-5.4") == "personal.zai/glm-5.4");
}

TEST_CASE("refs: two routers, one in use: the other only when the words name it",
          "[config][refs]") {
    // Main on home's Claude, subagents on work's ChatGPT or OpenRouter.
    const std::vector<std::string> claude{"anthropic-oauth", "Claude"};
    const std::vector<std::string> chatgpt{"openai-oauth", "ChatGPT"};
    const std::vector<std::string> openrouter{"openrouter", "OpenRouter"};
    const std::vector<CatalogProvider> providers{
        {.name = "home.router",
         .profile = "home",
         .url = "https://router.home.example",
         .models = {{.id = "claude-opus-5-6", .created = 0, .sold_as = claude},
                    {.id = "gpt-6.2-sol", .created = 0, .sold_as = chatgpt},
                    {.id = "z-ai/glm-5.3:free", .created = 0, .sold_as = {"kilo", "Kilo"}},
                    {.id = "deepseek/deepseek-v4.1-flash", .created = 0, .sold_as = openrouter}}},
        {.name = "work.router",
         .profile = "work",
         .url = "https://router-ai.work.example",
         .models = {{.id = "gpt-6.3-astra", .created = 0, .sold_as = chatgpt},
                    {.id = "gpt-6.2-sol", .created = 0, .sold_as = chatgpt},
                    {.id = "glm-5.3", .created = 0, .sold_as = {"zai", "z.ai"}},
                    {.id = "z-ai/glm-5.4", .created = 0, .sold_as = openrouter},
                    {.id = "MiniMax-M4", .created = 0, .sold_as = {"minimax", "MiniMax"}}}},
        {.name = "env.openrouter",
         .profile = "env",
         .url = "https://openrouter.ai/api/v1",
         .models = {{.id = "z-ai/glm-5.4", .created = 0}, {.id = "acme/one", .created = 0}}},
    };
    const auto want = [&](std::string_view name, std::string_view ref) {
        INFO(name);
        const auto found = resolve(name, providers, "home");
        REQUIRE(found.has_value());
        CHECK(found->ref() == ref);
    };
    // Nothing named: the one in use, also where the other's spelling fits better.
    want("gpt", "home.router/gpt-6.2-sol");
    want("chatgpt", "home.router/gpt-6.2-sol");
    want("glm-5.3", "home.router/z-ai/glm-5.3:free");
    want("openrouter deepseek", "home.router/deepseek/deepseek-v4.1-flash");
    // Named, in any of the ways people say it.
    for (const auto* name : {"gpt from work",
                             "chatgpt from work",
                             "ChatGPT on my work router",
                             "gpt via work.router",
                             "work chatgpt",
                             "work/chatgpt",
                             "work/gpt-6.3-astra",
                             "gpt from router-ai.work.example"}) {
        want(name, "work.router/gpt-6.3-astra");
    }
    want("gpt 6.2 from work", "work.router/gpt-6.2-sol");
    want("gpt from chatgpt on work", "work.router/gpt-6.3-astra");
    want("glm 5.3 from z.ai via work", "work.router/glm-5.3");
    want("glm from work's openrouter", "work.router/z-ai/glm-5.4");
    want("glm from work's z.ai", "work.router/glm-5.3");
    want("deepseek from openrouter", "home.router/deepseek/deepseek-v4.1-flash");
    // Only the other one has it.
    want("minimax", "work.router/MiniMax-M4");
    // Failure first: home's OpenRouter has the model and work's does not, and home's was taken for
    // "deepseek from work openrouter": the words name whose account pays.
    for (const auto* name : {"deepseek from work openrouter",
                             "deepseek from work",
                             "work openrouter deepseek",
                             "work/deepseek"}) {
        INFO(name);
        CHECK_FALSE(resolve(name, providers, "home").has_value());
    }
    CHECK_FALSE(resolve("work/claude", providers, "home").has_value()); // work has none
    // A name that is only a place is no model: `/model work` picked its newest.
    for (const auto* name : {"work", "router", "work router", "router/glm-5.3 pro"}) {
        INFO(name);
        CHECK_FALSE(resolve(name, providers, "home").has_value());
    }
    // A file's `model:` stays with the accounts in use, unless it says where.
    const auto file = [&](std::string_view name) {
        const auto found = resolve(name, providers, "home");
        REQUIRE(found.has_value());
        return may_run_on(*found, name, providers, "home");
    };
    CHECK(file("gpt"));
    CHECK_FALSE(file("minimax"));
    CHECK(file("minimax from work"));
    CHECK(file("work/minimax"));
    CHECK(file("work.router/MiniMax-M4"));
}

TEST_CASE("refs: the unnamed profile answers to `default`", "[config][refs]") {
    const std::vector<CatalogProvider> providers{
        {.name = "home.router", .profile = "home", .url = "", .models = {{.id = "gpt-6.2-sol"}}},
        {.name = "router", .profile = "", .url = "", .models = {{.id = "gpt-6.3-astra"}}}};
    for (const auto* name : {"gpt from default", "default/gpt", "default/gpt-6.3-astra"}) {
        INFO(name);
        const auto found = resolve(name, providers, "home");
        REQUIRE(found.has_value());
        CHECK(found->ref() == "router/gpt-6.3-astra");
    }
}

TEST_CASE("refs: what is paid for comes before what is billed by the token", "[config][refs]") {
    // Failure first: 120 was taken for a version over 6, and "gpt from work" left the plan.
    const std::vector<CatalogProvider> providers{
        {.name = "work.router",
         .profile = "work",
         .url = "",
         .models = {{.id = "gpt-6.3-astra",
                     .sold_as = {"openai-oauth", "ChatGPT"},
                     .billing = "subscription"},
                    {.id = "openai/gpt-oss-120b",
                     .created = 9,
                     .sold_as = {"openrouter"},
                     .billing = "metered"},
                    {.id = "z-ai/glm-5.4", .sold_as = {"openrouter"}, .billing = "metered"}}}};
    const auto ref = [&](std::string_view name, std::string_view in_use = {}) {
        const auto found = resolve(name, providers, "work", in_use);
        return found ? found->ref() : std::string{"none"};
    };
    CHECK(ref("gpt") == "work.router/gpt-6.3-astra");
    CHECK(ref("gpt from work") == "work.router/gpt-6.3-astra");
    CHECK(ref("gpt from openrouter") == "work.router/openai/gpt-oss-120b"); // said so
    CHECK(ref("gpt oss") == "work.router/openai/gpt-oss-120b");
    CHECK(ref("glm") == "work.router/z-ai/glm-5.4"); // there is no other
    CHECK(ref("gpt", "work.router/openai/gpt-oss-120b") == "work.router/openai/gpt-oss-120b");
}

TEST_CASE("refs: planning with my claude, work with the other router's openrouter hy4 flash",
          "[config][refs]") {
    // As a router lists them: all of one age.
    const std::vector<std::string> claude{"anthropic-oauth", "Claude"};
    const std::vector<std::string> openrouter{"openrouter", "OpenRouter"};
    std::vector<CatalogProvider> providers{
        {.name = "home.router",
         .profile = "home",
         .url = "https://router.home.example",
         .models = {{.id = "claude-haiku-5-5", .created = 7, .sold_as = claude},
                    {.id = "claude-opus-5-6", .created = 7, .sold_as = claude},
                    {.id = "claude-fable-5-2", .created = 7, .sold_as = claude},
                    {.id = "tencent/hy4-flash", .created = 7, .sold_as = openrouter}}},
        {.name = "work.router",
         .profile = "work",
         .url = "https://router-ai.work.example",
         .models = {{.id = "tencent/hy4", .created = 1, .sold_as = openrouter},
                    {.id = "tencent/hy4-flash", .created = 2, .sold_as = openrouter},
                    {.id = "tencent/hy4.1-flash", .created = 9, .sold_as = openrouter},
                    {.id = "deepseek/deepseek-v4.1-flash", .created = 5, .sold_as = openrouter},
                    {.id = "gpt-6.3-astra", .created = 9, .sold_as = {"openai-oauth"}}}},
    };
    const auto ref = [&](std::string_view name, std::string_view in_use = {}) {
        const auto found = resolve(name, providers, "home", in_use);
        return found ? found->ref() : "none: " + found.error().message;
    };
    for (const auto* name : {"hy4 flash from work openrouter",
                             "work openrouter hy4 flash",
                             "openrouter hy4 flash from work",
                             "work openrouter hy 4 flash",
                             "hy4flash from work's openrouter",
                             "work hy4-flash",
                             "work/hy4 flash",
                             "work/tencent/hy4-flash"}) {
        INFO(name);
        CHECK(ref(name) == "work.router/tencent/hy4-flash"); // as said, not the newer 4.1
    }
    CHECK(ref("hy4 flash") == "home.router/tencent/hy4-flash");

    // "My claude" is the one that was picked, where there is one; a kind that was said is that.
    CHECK(ref("claude") == "home.router/claude-opus-5-6");
    CHECK(ref("claude", "home.router/claude-fable-5-2") == "home.router/claude-fable-5-2");
    CHECK(ref("claude haiku", "home.router/claude-fable-5-2") == "home.router/claude-haiku-5-5");
    CHECK(ref("gpt from work", "home.router/claude-fable-5-2") == "work.router/gpt-6.3-astra");
    CHECK(ref("work/hy4", "work.router/tencent/hy4-flash") == "work.router/tencent/hy4");

    // "Or something like that": what is there instead, the nearest first, and only there.
    std::erase_if(providers[1].models, [](const auto& m) { return m.id == "tencent/hy4-flash"; });
    CHECK(ref("hy4 flash from work") == "work.router/tencent/hy4.1-flash"); // a hy4 flash too
    CHECK(ref("hy5 flash from work") == "none: no model matches \"hy5 flash from work\"");
    const auto close = near("hy5 flash from work openrouter", providers, "home");
    REQUIRE(close.size() == 3);
    CHECK(close[0].ref() == "work.router/tencent/hy4.1-flash");
    CHECK(close[1].ref() == "work.router/tencent/hy4");
    CHECK(close[2].ref() == "work.router/deepseek/deepseek-v4.1-flash");
    CHECK(near("work openrouter hy5 flash", providers, "home", 1) == std::vector{close[0]});
    CHECK(near("kimi from work", providers, "home").empty()); // like none there
}

TEST_CASE("refs: a provider's bare name reaches its key from the env", "[config][refs]") {
    const auto providers = catalog();
    // OPENROUTER_API_KEY alone makes `env.openrouter`; people write `openrouter/…`.
    CHECK(ref("anthropic/claude-opus-5-5") == "env.anthropic/claude-opus-5-5");
    CHECK(ref("ANTHROPIC/claude-opus-5-5") == "env.anthropic/claude-opus-5-5");
    // A provider of that name in the config still wins.
    CHECK(ref("openrouter/openai/gpt-6") == "openrouter/openai/gpt-6");
    // Only an exact model: anything else is the usual resolution's answer.
    const auto missing = resolve("anthropic/claude-opus-9", providers, "");
    REQUIRE_FALSE(missing.has_value());
    CHECK_THAT(missing.error().message, ContainsSubstring("no model matches"));

    // Slashed ids from the env alone; then a configured provider of that name wins.
    std::vector<CatalogProvider> env_only{
        {.name = "env.openrouter",
         .profile = "env",
         .url = "https://openrouter.ai/api/v1",
         .models = {{.id = "vendor/model:free", .created = 0}}},
        {.name = "env.openai",
         .profile = "env",
         .url = "https://api.openai.com/v1",
         .models = {{.id = "gpt-6", .created = 0}}},
    };
    const auto via_env = resolve("openrouter/vendor/model:free", env_only, "");
    REQUIRE(via_env.has_value());
    CHECK(via_env->ref() == "env.openrouter/vendor/model:free");
    env_only.push_back({.name = "openrouter",
                        .profile = "",
                        .url = "https://openrouter.ai/api/v1",
                        .models = {{.id = "vendor/model:free", .created = 0}}});
    const auto own = resolve("openrouter/vendor/model:free", env_only, "");
    REQUIRE(own.has_value());
    CHECK(own->ref() == "openrouter/vendor/model:free");

    // A router's exact id beats the shorthand: `openai/gpt-6` stays the router's.
    env_only.push_back({.name = "mar",
                        .profile = "",
                        .url = "https://router.example.com",
                        .models = {{.id = "openai/gpt-6", .created = 0}}});
    const auto router = resolve("openai/gpt-6", env_only, "");
    REQUIRE(router.has_value());
    CHECK(router->ref() == "mar/openai/gpt-6");
    // "from" words that rule the env provider out leave the fuzzy levels to answer.
    const std::vector<CatalogProvider> with_router{
        {.name = "env.openai",
         .profile = "env",
         .url = "https://api.openai.com/v1",
         .models = {{.id = "gpt-6", .created = 0}}},
        {.name = "router",
         .profile = "",
         .url = "https://gateway.example.com",
         .models = {{.id = "openai/gpt-6-preview", .created = 0}}},
    };
    const auto from_router = resolve("openai/gpt-6 from router", with_router, "");
    REQUIRE(from_router.has_value());
    CHECK(from_router->ref() == "router/openai/gpt-6-preview");
    // A loose name still reaches the router's model by the fuzzy levels.
    const auto loose = resolve("openai/gpt", env_only, "");
    REQUIRE(loose.has_value());
    CHECK(loose->ref() == "mar/openai/gpt-6");
    const auto explicit_env = resolve("env.openai/gpt-6", env_only, "");
    REQUIRE(explicit_env.has_value());
    CHECK(explicit_env->ref() == "env.openai/gpt-6");
}
