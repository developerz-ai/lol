#include "lol/app/model_choices.hpp"

#include "support/config_fakes.hpp"
#include "support/provider_fakes.hpp"
#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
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

// What a multi-ai-router answered on 2026-12-24.
std::string router_answer(std::string_view name) {
    const std::ifstream in{std::filesystem::path{LOL_SOURCE_DIR} / "tests" / "fixtures" / "router" /
                               name,
                           std::ios::binary};
    REQUIRE(in.good());
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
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
    CHECK(rows[0].name == "ChatGPT");
    CHECK(rows[0].billing == "subscription");
    CHECK(rows[0].family == "gpt");
    CHECK(rows[0].context == 200'000);
    CHECK(rows[0].price_in == 2.5);
    CHECK(rows[0].current);
    CHECK(rows[1].source == "router"); // nobody says whose it is: the provider's own
    CHECK(rows[1].name == "router");
    CHECK_FALSE(rows[1].price_in);
    CHECK_FALSE(rows[1].current);

    facts.accounts["work.router"] = {
        .label = "pool 2/3 ready",
        .account = true,
        .sources = {{.id = "openai-oauth", .billing = "subscription", .accounts = 2, .ready = 2},
                    {.id = "zai", .billing = "subscription", .accounts = 1, .needs_login = 1}}};
    const auto sources = app::model_sources(listing, facts.of(), provider::SystemTime{});
    REQUIRE(sources.size() == 2);
    CHECK(sources[0].profile == "work");
    CHECK(sources[0].provider == "work.router");
    CHECK(sources[0].id == "openai-oauth");
    CHECK(sources[0].name == "ChatGPT");
    CHECK(sources[0].state.contains("2 of 2 ready"));
    CHECK_FALSE(sources[0].idle);
    CHECK(sources[1].name == "z.ai");
    CHECK(sources[1].state.contains("needs login"));
    CHECK(sources[1].idle);
}

TEST_CASE("model choices: of two gateways in a profile each source says which it is behind",
          "[app]") {
    Facts facts;
    for (const auto* p : {"work.near", "work.far", "home.router"}) {
        facts.infos[std::string{p} + "/opus"] = {.billing = "subscription",
                                                 .source = "anthropic-oauth"};
    }
    facts.accounts["work.far"] = {
        .account = true, .sources = {{.id = "anthropic-oauth", .accounts = 1, .ready = 1}}};
    const auto listed = [](std::string name, std::string profile) {
        return config::CatalogProvider{.name = std::move(name),
                                       .profile = std::move(profile),
                                       .url = "https://router.example.com",
                                       .models = {{.id = "opus"}}};
    };
    const app::ModelListing listing{.providers = {listed("work.near", "work"),
                                                  listed("work.far", "work"),
                                                  listed("work.zai", "work"),
                                                  listed("home.router", "home")},
                                    .failed = {},
                                    .without_list = {}};
    const auto rows = app::model_choices(listing, facts.of());
    REQUIRE(rows.size() == 4);
    CHECK(rows[0].name == "Claude (near)");
    CHECK(rows[1].name == "Claude (far)");
    CHECK(rows[2].name == "z.ai"); // no gateway: its own name, as people know it
    CHECK(rows[3].name == "Claude");
    const auto sources = app::model_sources(listing, facts.of(), provider::SystemTime{});
    REQUIRE(sources.size() == 1);
    CHECK(sources[0].name == "Claude (far)");
}

TEST_CASE("model choices: what two routers answered, as /model shows it", "[app][ui]") {
    struct Retzset {
        Retzset() = default;
        Retzset(const Retzset&) = delete;
        Retzset& operator=(const Retzset&) = delete;
        Retzset(Retzset&&) = delete;
        Retzset& operator=(Retzset&&) = delete;

        ~Retzset() { ::tzset(); }
    } const retzset; // declared before the guard: re-reads TZ after the guard puts it back

    const config::test::ScopedEnv tz{"TZ", "UTC0"};
    ::tzset();

    Facts facts;
    const auto listed = provider::parse_model_list(router_answer("models-2026-12-24.json")).value();
    const auto provider_of = [&](const std::string& profile, auto&& serves) {
        config::CatalogProvider p{.name = profile + ".router",
                                  .profile = profile,
                                  .url = "https://router.example.com",
                                  .models = {}};
        for (const auto& m : listed) {
            if (serves(m)) {
                facts.infos[p.name + "/" + m.id] = m;
                p.models.push_back({.id = m.id});
            }
        }
        return p;
    };
    // One key reaches all of it, the other only the free models.
    const app::ModelListing listing{
        .providers = {provider_of("work", [](const auto& m) { return m.source == "kilo"; }),
                      provider_of("home", [](const auto&) { return true; })},
        .failed = {},
        .without_list = {}};
    auto pool = provider::testing::must(
        provider::reading_from_router_providers(router_answer("providers-2026-12-24.json")));
    facts.accounts["home.router"] = pool;
    std::erase_if(pool.sources, [](const auto& s) { return s.id != "kilo"; });
    facts.accounts["work.router"] = pool;
    // A newer router says the budget in dollars too.
    for (auto& s : facts.accounts["home.router"].sources) {
        for (auto& w : s.windows) {
            if (w.name == "spend_limit") {
                w.limit_usd = 200;
                w.left_usd = 200 * (1 - w.used);
            }
        }
    }
    const auto now = provider::testing::must(provider::parse_rfc3339("2026-12-24T18:45:00Z"));
    const auto current = facts.of("work.router/z-ai/glm-5.3:free");
    ui::ModelPicker picker{model_choices(listing, current), model_sources(listing, current, now)};
    std::string out;
    const auto show = [&](std::size_t width, std::size_t rows) {
        out += ui::test::joined(picker.render(width, rows, ui::Style{})) + "\n";
    };
    for (const auto width : {150UZ, 100UZ, 60UZ}) {
        show(width, 40);
    }
    show(100, 8);
    picker.key(ui::test::key(ui::KeyKind::down)); // Claude, at home
    picker.key(ui::test::key(ui::KeyKind::enter));
    show(100, 20);
    picker.key(ui::test::key(ui::KeyKind::esc));
    for (const char c : std::string_view{"glm"}) {
        picker.key(ui::test::text_key(static_cast<char32_t>(c)));
    }
    show(100, 20);
    ui::test::check_golden("model_sources", out);
}

TEST_CASE("model choices: a provider that gave no list is in it, with why", "[app]") {
    Facts facts;
    facts.infos["env.openrouter/acme/one"] = priced(1, 2);
    const app::ModelListing listing{
        .providers = {{.name = "env.openrouter",
                       .profile = "env",
                       .url = "https://openrouter.ai/api/v1",
                       .models = {{.id = "acme/one"}}}},
        .failed =
            {{.line = "work.router: key $K is not set",
              .fix = "lol connect https://r.example work",
              .provider = "work.router",
              .profile = "work",
              .why = "key $K is not set"},
             {.line = "local: 404", .fix = "f", .provider = "local", .profile = "", .why = "404"}},
        .without_list = {"local"}};
    CHECK(app::model_choices(listing, facts.of()).at(0).name == "OpenRouter");
    const auto sources = app::model_sources(listing, facts.of(), provider::SystemTime{});
    REQUIRE(sources.size() == 3);
    CHECK(sources[0].name == "OpenRouter");
    CHECK(sources[0].state == "cheapest host first"); // nobody asked what is left on its account
    CHECK_FALSE(sources[0].cut_off);
    CHECK(sources[1].name == "work.router");
    CHECK(sources[1].profile == "work");
    CHECK(sources[1].cut_off);
    CHECK(sources[1].state == "key $K is not set");
    CHECK(sources[1].fix == "lol connect https://r.example work");
    CHECK_FALSE(sources[2].cut_off); // it answers, and serves what is named
    CHECK(sources[2].profile == "default");
    CHECK(sources[2].state == "has no list of its models");
}

TEST_CASE("model choices: a vendor's own key is billed by the token, a coding plan is not",
          "[app]") {
    Facts facts;
    facts.infos["anthropic/claude-opus-5-6"] = priced(4, 20);
    facts.infos["zai/glm-5.4"] = priced(0, 0); // as models.dev has the plan
    const auto listed = [](std::string name, std::string url, std::string model) {
        return config::CatalogProvider{.name = std::move(name),
                                       .profile = "",
                                       .url = std::move(url),
                                       .models = {{.id = std::move(model)}}};
    };
    const app::ModelListing listing{
        .providers = {listed("anthropic", "https://api.anthropic.com", "claude-opus-5-6"),
                      listed("zai", "https://api.z.ai/api/coding/paas/v4", "glm-5.4"),
                      listed("local", "http://localhost:8080/v1", "qwen")},
        .failed = {},
        .without_list = {}};
    const auto rows = app::model_choices(listing, facts.of());
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].billing == "metered");
    CHECK(rows[1].billing == "subscription");
    CHECK(rows[2].billing.empty()); // nobody can say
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
    CHECK(sources[0].state == "$41.70 of $50 left · cheapest host first");
}

TEST_CASE("model choices: which host OpenRouter is asked for is said, also without a credit",
          "[app]") {
    const Facts facts;
    app::ModelListing listing{.providers = {{.name = "openrouter",
                                             .profile = "",
                                             .url = "https://openrouter.ai/api/v1",
                                             .models = {{.id = "z-ai/glm-5.4"}}}},
                              .failed = {},
                              .without_list = {}};
    const auto states = [&](std::string sort) {
        listing.providers[0].sort = std::move(sort);
        std::vector<std::string> out;
        for (const auto& s : app::model_sources(listing, facts.of(), provider::SystemTime{})) {
            out.push_back(s.state);
        }
        return out;
    };
    CHECK(states("balanced").empty()); // lol asks for nothing, so it says nothing
    CHECK(states("") == std::vector<std::string>{"cheapest host first"});
    CHECK(states("throughput") == std::vector<std::string>{"fastest host first"});
    CHECK(states("latency") == std::vector<std::string>{"lowest-latency host first"});
    // The model in use is marked, on whatever host it runs.
    CHECK(app::model_choices(listing, facts.of("openrouter/z-ai/glm-5.4:nitro")).at(0).current);

    listing.providers[0].url = "https://router.example.com";
    CHECK(states("").empty()); // a router's order is its own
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
         .windows = {{.name = "five_hour", .used = 0.38, .resets_at = {}},
                     {.name = "spend_limit", .used = 0.1, .limit_usd = 200, .left_usd = 180}},
         .usage = provider::PoolUsage{.requests = 4, .tokens = 1200, .cost_usd = 3.1}}};
    const auto facts = app::source_facts(pool);
    REQUIRE(facts.size() == 1);
    CHECK(facts[0].tokens_today == 1200);
    CHECK(facts[0].cost_today == 3.1);
    CHECK(facts[0].back_at == provider::SystemTime{5min});
    REQUIRE(facts[0].windows.size() == 2);
    CHECK(facts[0].windows[0].used == 0.38);
    CHECK(facts[0].windows[1].limit_usd == 200.0);
    CHECK(facts[0].windows[1].left_usd == 180.0);
}
