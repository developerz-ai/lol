#include "lol/config/refs.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <vector>

using Catch::Matchers::ContainsSubstring;
using lol::config::CatalogModel;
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
        {"mar/claude-opus-5-5", "", "mar/claude-opus-5-5"},
        {"personal.zai/glm-5.4", "", "personal.zai/glm-5.4"},
        {"MAR/Claude-Opus-4-1", "", "mar/claude-opus-4-1"},
        {"openrouter/moonshotai/kimi-k3", "", "openrouter/moonshotai/kimi-k3"},
        // exact id, then shortest unique path suffix
        {"glm-5.1", "", "personal.zai/glm-5.1"},
        {"kimi-k2", "", "openrouter/moonshotai/kimi-k2"},
        // fuzzy, in the default profile, newest first
        {"opus", "", "mar/claude-opus-5-5"},
        {"opus", "env", "env.anthropic/claude-opus-5-5"},
        {"Opus 4.1", "", "mar/claude-opus-4-1"},
        {"opus5", "", "mar/claude-opus-5-5"},
        {"glm 5.4", "personal", "personal.zai/glm-5.4"},
        {"glm", "personal", "personal.zai/glm-5.4"},
        {"gpt", "", "openrouter/openai/gpt-6"},
        // "from <provider words>" narrows by provider name, host or id prefix
        {"glm 5.4 from z.ai", "", "personal.zai/glm-5.4"},
        {"glm 5.4 from the router", "", "mar/zai/glm-5.4"},
        {"kimi k3 from the router's openrouter", "", "mar/openrouter/moonshotai/kimi-k3"},
        {"kimi k3 from openrouter", "", "openrouter/moonshotai/kimi-k3"},
        {"opus from anthropic", "", "env.anthropic/claude-opus-5-5"},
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

TEST_CASE("refs: the resolution is one line", "[config][refs]") {
    const lol::config::Resolution resolution{.provider = "mar", .model = "claude-opus-5-5"};
    CHECK(lol::config::describe(" opus ", resolution) == "opus → mar/claude-opus-5-5");
}
