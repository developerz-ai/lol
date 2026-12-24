#include "lol/app/model_choices.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <string_view>

using namespace lol;
using namespace std::chrono_literals;

namespace {

struct Facts {
    std::map<std::string, provider::ModelInfo, std::less<>> infos;
    std::map<std::string, provider::FuelReading, std::less<>> accounts;
    provider::ScoreIndex scores;

    [[nodiscard]] app::ModelListFacts of(std::string current = {}) const {
        const auto find = [](const auto& map, const std::string& key) {
            const auto it = map.find(key);
            return it == map.end() ? std::nullopt : std::optional{it->second};
        };
        return {
            .info =
                [this, find](std::string_view p, std::string_view m) {
                    return find(infos, std::string{p} + "/" + std::string{m});
                },
            .account = [this, find](std::string_view p) { return find(accounts, std::string{p}); },
            .scrub =
                [](std::string_view said) {
                    return std::string{said.contains("sk-secret") ? "[key]" : said};
                },
            .scores = scores,
            .current = std::move(current)};
    }
};

provider::ModelInfo priced(double in, double out) {
    return {.context = 200'000, .pricing = provider::Pricing{.in = in, .out = out}};
}

} // namespace

TEST_CASE("model choices: a gateway's models keep their source and how it is billed", "[app]") {
    Facts facts;
    auto sol = priced(2.5, 15);
    sol.source = "openai-oauth";
    sol.billing = "subscription";
    facts.infos["work.router/gpt-6.2-sol"] = sol;
    const app::ModelListing listing{
        .providers = {{.name = "work.router",
                       .profile = "work",
                       .url = "https://router.example.com",
                       .models = {{.id = "gpt-6.2-sol"}, {.id = "never-described"}}}},
        .failed = {},
        .without_list = {}};
    const auto rows = app::model_choices(listing, facts.of("work.router/gpt-6.2-sol"));
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].source == "openai-oauth");
    CHECK(rows[0].billing == "subscription");
    CHECK(rows[0].family == "gpt");
    CHECK(rows[0].context == 200'000);
    CHECK(rows[0].price_in == 2.5);
    CHECK(rows[0].current);
    CHECK(rows[1].source == "router"); // nobody says whose it is: the provider's own
    CHECK_FALSE(rows[1].price_in);
    CHECK_FALSE(rows[1].current);

    facts.accounts["work.router"] = {
        .label = "pool 2/3 ready",
        .account = true,
        .sources = {{.id = "openai-oauth", .billing = "subscription", .accounts = 2, .ready = 2},
                    {.id = "zai", .billing = "subscription", .accounts = 1, .needs_login = 1}}};
    const auto sources = app::model_sources(listing, facts.of(), provider::SystemTime{});
    REQUIRE(sources.size() == 2);
    CHECK(sources[0].provider == "work.router");
    CHECK(sources[0].id == "openai-oauth");
    CHECK(sources[0].state.contains("2 of 2 ready"));
    CHECK(sources[1].state.contains("needs login"));
}

TEST_CASE("model choices: a key a gateway says in its own words does not show", "[app]") {
    Facts facts;
    auto echoed = priced(1, 2);
    echoed.source = "acct-sk-secret";
    facts.infos["router/glm-5.4"] = echoed;
    facts.accounts["router"] = {.label = "",
                                .account = true,
                                .sources = {{.id = "acct-sk-secret", .accounts = 1, .ready = 1}}};
    const app::ModelListing listing{.providers = {{.name = "router",
                                                   .profile = "",
                                                   .url = "https://router.example.com",
                                                   .models = {{.id = "glm-5.4"}}}},
                                    .failed = {},
                                    .without_list = {}};
    const auto rows = app::model_choices(listing, facts.of());
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].source == "[key]");
    auto sources = app::model_sources(listing, facts.of(), provider::SystemTime{});
    REQUIRE(sources.size() == 1);
    CHECK(sources[0].id == "[key]"); // the same word, so the heading still finds its block

    facts.accounts["router"] = {.label = "sk-secret: $5 left", .account = true, .sources = {}};
    sources = app::model_sources(listing, facts.of(), provider::SystemTime{});
    REQUIRE(sources.size() == 1);
    CHECK(sources[0].state == "[key]");
}

TEST_CASE("model choices: OpenRouter's free models are a block apart", "[app]") {
    Facts facts;
    facts.infos["openrouter/z-ai/glm-5.4"] = priced(0.6, 2.2);
    facts.infos["openrouter/z-ai/glm-5.4:free"] = priced(0, 0);
    auto any = priced(0, 0);
    any.price_varies = true; // openrouter/auto: whoever answers sets the price
    facts.infos["openrouter/openrouter/auto"] = any;
    facts.accounts["openrouter"] = {.label = "$41.70 of $50 left", .account = true};
    const app::ModelListing listing{.providers = {{.name = "openrouter",
                                                   .profile = "",
                                                   .url = "https://openrouter.ai/api/v1",
                                                   .models = {{.id = "z-ai/glm-5.4"},
                                                              {.id = "z-ai/glm-5.4:free"},
                                                              {.id = "openrouter/auto"}}}},
                                    .failed = {},
                                    .without_list = {}};
    const auto rows = app::model_choices(listing, facts.of());
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].profile == "default");
    CHECK(rows[0].billing == "metered");
    CHECK(rows[0].family == "glm");
    CHECK(rows[1].billing == "free");
    CHECK(rows[2].billing == "metered");
    const auto sources = app::model_sources(listing, facts.of(), provider::SystemTime{});
    REQUIRE(sources.size() == 1);
    CHECK(sources[0].billing == "metered");
    CHECK(sources[0].state == "$41.70 of $50 left");
}

TEST_CASE("model choices: a router's :free model is free though its account is metered", "[app]") {
    Facts facts;
    provider::ModelInfo metered{.billing = "metered", .source = "kilo"};
    facts.infos["router/z-ai/glm-5.3:free"] = metered;
    facts.infos["router/z-ai/glm-5.4"] = metered;
    facts.infos["router/kilo-auto/free"] = metered;
    facts.infos["router/acme/carefree"] = metered;
    const app::ModelListing listing{.providers = {{.name = "router",
                                                   .profile = "",
                                                   .url = "https://router.example.com",
                                                   .models = {{.id = "z-ai/glm-5.3:free"},
                                                              {.id = "z-ai/glm-5.4"},
                                                              {.id = "kilo-auto/free"},
                                                              {.id = "acme/carefree"}}}},
                                    .failed = {},
                                    .without_list = {}};
    const auto rows = app::model_choices(listing, facts.of());
    REQUIRE(rows.size() == 4);
    CHECK(rows[0].billing == "free");
    CHECK(rows[1].billing == "metered");
    CHECK(rows[2].billing == "free");
    CHECK(rows[3].billing == "metered"); // a word that ends so says nothing
}

TEST_CASE("model choices: a source is billed as most of its models when the router does not say",
          "[app]") {
    const std::vector<ui::ModelChoice> models{{.source = "zai", .billing = "subscription"},
                                              {.source = "zai", .billing = "subscription"},
                                              {.source = "zai", .billing = "metered"},
                                              {.source = "kilo", .billing = ""}};
    std::vector<ui::SourceFacts> sources{
        {.id = "zai"}, {.id = "kilo"}, {.id = "openrouter", .billing = "metered"}, {.id = "gone"}};
    app::add_billing(sources, models);
    CHECK(sources[0].billing == "subscription");
    CHECK(sources[1].billing.empty()); // nobody knows
    CHECK(sources[2].billing == "metered");
    CHECK(sources[3].billing.empty());
}

TEST_CASE("model choices: what a source used today, and its windows, reach the screen", "[app]") {
    const std::vector<provider::PoolSource> pool{
        {.id = "openrouter",
         .billing = "metered",
         .accounts = 1,
         .ready = 1,
         .back_at = provider::SystemTime{5min},
         .windows = {{.name = "five_hour", .used = 0.38, .resets_at = {}}},
         .usage = provider::PoolUsage{.requests = 4, .tokens = 1200, .cost_usd = 3.1}}};
    const auto facts = app::source_facts(pool);
    REQUIRE(facts.size() == 1);
    CHECK(facts[0].tokens_today == 1200);
    CHECK(facts[0].cost_today == 3.1);
    CHECK(facts[0].back_at == provider::SystemTime{5min});
    REQUIRE(facts[0].windows.size() == 1);
    CHECK(facts[0].windows[0].used == 0.38);
}
