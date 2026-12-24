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
