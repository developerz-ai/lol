#include "lol/agent/context.hpp"
#include "lol/provider/catalog.hpp"
#include "lol/provider/scores.hpp"
#include "lol/ui/model_list.hpp"
#include "lol/ui/picker.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::ui;
using test::key;
using test::text_key;

namespace {

constexpr std::string_view kSub = "subscription";
constexpr std::string_view kApi = "metered";

// A model of `source`, as a gateway's list has it.
ModelChoice served(std::string_view source,
                   std::string_view billing,
                   std::string_view id,
                   std::optional<double> intel = {},
                   std::optional<double> price_in = {},
                   std::optional<double> price_out = {},
                   std::uint64_t context = 200'000) {
    return {.profile = "default",
            .provider = "router",
            .model = std::string{id},
            .source = std::string{source},
            .billing = std::string{billing},
            .family = lol::agent::model_family(id),
            .context = context,
            .price_in = price_in,
            .price_out = price_out,
            .intel = intel};
}

// A router with 47 models: two plans, a few keys and what its providers give away.
std::vector<ModelChoice> router_list() {
    std::vector<ModelChoice> out{
        served("openai-oauth", kSub, "gpt-6-sol", 163, 1.25, 10, 400'000),
        served("openai-oauth", kSub, "gpt-6-luna", 157, 0.1, 0.4, 400'000),
        served("openai-oauth", kSub, "gpt-6-astra", 169, 2.5, 15, 872'000),
        served("openai-oauth", kSub, "gpt-6.1-sol", 165, 1.25, 10, 400'000),
        served("openai-oauth", kSub, "gpt-6.1-terra", 167, 0.6, 3, 400'000),
        served("openai-oauth", kSub, "gpt-6.2-sol", 168, 1.25, 10, 400'000),
        served("openai-oauth", kSub, "gpt-6.2-astra", 173, 2.5, 15, 872'000),
        served("openai-oauth", kSub, "gpt-6.3-astra", 175, 2.5, 15, 872'000),
        served("openai-oauth", kSub, "gpt-reserve"),
        served("openai-oauth", kSub, "codex-auto-review", {}, {}, {}, 0),
        served("zai", kSub, "glm-4.5-air", {}, 0.2, 1.1, 128'000),
        served("zai", kSub, "glm-4.7", 141, 0.6, 2.2),
        served("zai", kSub, "glm-5", 148, 0.6, 2.2),
        served("zai", kSub, "glm-5-turbo", {}, 1.2, 4),
        served("zai", kSub, "glm-5.3", 155, 0.6, 2.2),
        served("zai", kSub, "glm-5.4", 157, 0.6, 2.2),
        served("openrouter", kApi, "z-ai/glm-5.4", 157, 0.6, 2.2),
        served("openrouter", kApi, "z-ai/glm-5.3", 155, 0.55, 2),
        served("openrouter", kApi, "openai/gpt-6.3-astra", 175, 2.5, 15, 872'000),
        served("openrouter", kApi, "openai/gpt-6.2-sol", 168, 1.25, 10, 400'000),
        served("openrouter", kApi, "openai/gpt-6.1-terra", 167, 0.6, 3, 400'000),
        served("openrouter", kApi, "openai/gpt-6-luna", 157, 0.1, 0.4, 400'000),
        served("openrouter", kApi, "openai/gpt-oss-120b", 139, 0.035, 0.18, 131'072),
        served("openrouter", kApi, "anthropic/claude-opus-5.5", 171, 5, 25, 1'000'000),
        served("openrouter", kApi, "anthropic/claude-fable-5.2", 172, 3, 15, 1'000'000),
        served("openrouter", kApi, "anthropic/claude-sonnet-5.5", 166, 3, 15, 1'000'000),
        served("openrouter", kApi, "anthropic/claude-haiku-5.5", 160, 0.8, 4),
        served("openrouter", kApi, "google/gemini-4-argon", 168, 2, 12, 1'048'576),
        served("openrouter", kApi, "google/gemini-3-flash", 152, 0.3, 2.5, 1'048'576),
        served("openrouter", kApi, "moonshotai/kimi-k3.1-pro", 162, 0.9, 3.5, 262'144),
        served("openrouter", kApi, "moonshotai/kimi-k3", 158, 0.6, 2.5, 262'144),
        served("openrouter", kApi, "deepseek/deepseek-v4.1-flash", 156, 0.035, 0.22, 1'048'576),
        served("openrouter", kApi, "deepseek/deepseek-v4-pro", 154, 0.4, 1.6, 1'048'576),
        served("openrouter", kApi, "x-ai/grok-4.7", 164, 3, 15, 256'000),
        served("openrouter", kApi, "qwen/qwen4-max", 159, 1.2, 6, 262'144),
        served("openrouter", kApi, "qwen/qwen4-35b-a3b", 150, 0.1, 0.4, 262'144),
        served("openrouter", kApi, "mistralai/mistral-large-2411", {}, 2, 6, 128'000),
        served("openrouter", kApi, "minimax/minimax-m4", 155, 0.3, 1.2),
        served("cerebras", "free", "gpt-oss-120b", 139, {}, {}, 131'072),
        served("cerebras", "free", "qwen-3-235b", {}, {}, {}, 131'072),
        served("openrouter", "free", "z-ai/glm-5.3:free", {}, 0, 0),
        served("openrouter", "free", "google/gemma-4-31b-it:free", {}, 0, 0, 262'144),
        served("openrouter", "free", "meta/muse-ember-1.1:free", {}, 0, 0, 1'048'576),
        served("openrouter", "free", "nvidia/nemotron-3-ultra-550b-a55b:free", {}, 0, 0, 262'144),
        served("openrouter", "free", "tencent/hy4-flash:free", {}, 0, 0, 262'144),
        served("openrouter", "free", "openrouter/free", {}, 0, 0),
        served("openrouter", "free", "~x/flint-latest:free", {}, 0, 0),
    };
    out[5].current = true;
    return out;
}

std::vector<Source> router_sources() {
    return {{.provider = "router",
             .id = "openai-oauth",
             .billing = std::string{kSub},
             .state = "2 of 2 ready · 5h 38% used, resets 14:05 · week 61% · 1.2M tok today"},
            {.provider = "router",
             .id = "zai",
             .billing = std::string{kSub},
             .state = "cooling until 13:13"},
            {.provider = "router",
             .id = "openrouter",
             .billing = std::string{kApi},
             .state = "2 of 2 ready · $3.10 today"},
            {.provider = "other", .id = "cerebras", .billing = "free", .state = "not this one"}};
}

std::string staff_fixture(std::string_view name) {
    const std::ifstream in{std::filesystem::path{LOL_SOURCE_DIR} / "tests" / "fixtures" / "staff" /
                               name,
                           std::ios::binary};
    REQUIRE(in.good());
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

// OpenRouter's list as it was, with as many old models of small vendors as bring it to 340.
std::vector<ModelChoice> openrouter_list() {
    const auto listed =
        lol::provider::parse_model_list(staff_fixture("openrouter-2026-12-16.json")).value();
    const auto scores =
        lol::provider::ScoreIndex::parse(staff_fixture("eci-scores-2026-12-16.csv")).value();
    std::vector<ModelChoice> out;
    for (const auto& m : listed) {
        const auto score = scores.find(m.id);
        const bool free = m.id.ends_with(":free");
        out.push_back(served("openrouter",
                             free ? "free" : kApi,
                             m.id,
                             score ? std::optional{score->value} : std::nullopt,
                             m.pricing ? std::optional{m.pricing->in} : std::nullopt,
                             m.pricing ? std::optional{m.pricing->out} : std::nullopt,
                             static_cast<std::uint64_t>(m.context)));
        out.back().provider = "openrouter";
    }
    for (int i = 0; out.size() < 340; ++i) {
        const bool free = i % 6 == 0;
        out.push_back(served("openrouter",
                             free ? "free" : kApi,
                             std::format("lab-{}/{}-{}.{}-{}b{}",
                                         i % 31,
                                         std::string(1, static_cast<char>('a' + (i % 23))) + "lm",
                                         1 + (i % 4),
                                         i % 10,
                                         7 + i,
                                         free ? ":free" : ""),
                             {},
                             free ? 0 : 0.05 * (i % 9),
                             free ? 0 : 0.1 * (i % 9),
                             32'768));
        out.back().provider = "openrouter";
    }
    return out;
}

// What shows for `query`, as ids.
std::vector<std::string> found(const std::vector<ModelChoice>& models, std::string_view query) {
    std::vector<std::string> out;
    for (const auto i : ModelList{models, {}}.find(query).rows) {
        out.push_back(models.at(i).model);
    }
    return out;
}

std::string marked(const std::vector<ModelChoice>& models, std::string_view query) {
    const auto f = ModelList{models, {}}.find(query);
    return f.rows.empty() ? "" : models.at(f.rows.at(f.marked)).model;
}

void type(Picker& picker, std::string_view text) {
    for (const char c : text) {
        picker.key(text_key(static_cast<char32_t>(c)));
    }
}

std::size_t line_with(const std::vector<std::string>& lines, std::string_view text) {
    const auto at = std::ranges::find_if(lines, [&](const auto& l) { return l.contains(text); });
    return static_cast<std::size_t>(at - lines.begin());
}

using V = std::vector<std::string>;

} // namespace

TEST_CASE("ui model list: what matches nothing leaves nothing to pick", "[ui]") {
    const auto all = router_list();
    CHECK(found(all, "xyzzy").empty());
    CHECK(found(all, "glm opus").empty()); // every word must match
    CHECK(found(all, "gpt 9.9").empty());  // another version is no typo
    CHECK(found(all, "gpt9.9").empty());
    CHECK(found(all, "cheap opus").empty()); // $5 per million
    Picker picker{"/model · model", ModelList{all, {}}};
    type(picker, "xyzzy");
    CHECK(picker.key(key(KeyKind::enter)) == FormState::open);
    CHECK(picker.render(80, 20, Style{}) == V{" /model · model  ❯ xyzzy", "   no match"});
}

TEST_CASE("ui model list: words in any order, separators or not", "[ui]") {
    const auto all = router_list();
    CHECK(marked(all, "astra 6.3") == "gpt-6.3-astra");
    CHECK(marked(all, "6.3 astra gpt") == "gpt-6.3-astra");
    CHECK(marked(all, "GPT63") == "gpt-6.3-astra");
    CHECK(marked(all, "glm5.4") == "glm-5.4");
    CHECK(marked(all, "glm 5.4") == "glm-5.4");
    CHECK(marked(all, "glm-5.4") == "glm-5.4");
    CHECK(marked(all, "kimi k3.1") == "moonshotai/kimi-k3.1-pro");
    CHECK(marked(all, " - ") == "gpt-6.2-sol"); // nothing typed yet
}

TEST_CASE("ui model list: the best match is first and marked", "[ui]") {
    const auto all = router_list();
    // Whoever types a whole name means it, though a better one starts with it.
    CHECK(marked(all, "glm 5") == "glm-5");
    CHECK(marked(all, "gpt") == "gpt-6.3-astra"); // the most capable one, on the plan first
    CHECK(marked(all, "opus") == "anthropic/claude-opus-5.5");

    // A word that starts a part, before one inside a part; letters all over only if there is
    // neither.
    const std::vector<ModelChoice> ranked{served("a", kApi, "x/scoder", 170),
                                          served("a", kApi, "x/c-o-dextrose", 175),
                                          served("a", kApi, "x/qwen-coder", 120)};
    CHECK(found(ranked, "coder") == V{"x/qwen-coder", "x/scoder"});
    CHECK(found(ranked, "cdxt") == V{"x/c-o-dextrose"});
    // `5` starts `5.4`, and nothing in 55.
    const std::vector<ModelChoice> cut{served("a", kApi, "m-55", 175),
                                       served("a", kApi, "m-5.4", 120)};
    CHECK(marked(cut, "m5") == "m-5.4");
}

TEST_CASE("ui model list: the source, the billing and the price are found too", "[ui]") {
    const auto all = router_list();
    CHECK(found(all, "sub glm") ==
          V{"glm-5.4", "glm-5.3", "glm-5", "glm-4.7", "glm-5-turbo", "glm-4.5-air"});
    CHECK(found(all, "api glm") == V{"z-ai/glm-5.4", "z-ai/glm-5.3"});
    CHECK(found(all, "cerebras").size() == 2);
    CHECK(found(all, "free").size() == 9);
    CHECK(found(all, "zai cheap") == found(all, "cheap zai"));
    for (const auto& id : found(all, "cheap api")) {
        const auto m = std::ranges::find(all, id, &ModelChoice::model);
        INFO(id);
        CHECK(m->price_in.value_or(9) < 1);
    }
    // A filter that is also a name: the name first.
    const std::vector<ModelChoice> named{served("a", kSub, "big", 175),
                                         served("a", kApi, "sub-1", 100)};
    CHECK(marked(named, "sub") == "sub-1");
    CHECK(found(named, "sub").size() == 2);
}

TEST_CASE("ui model list: one slip in a word is forgiven when nothing else matches", "[ui]") {
    const auto all = router_list();
    CHECK(marked(all, "cladue") == "anthropic/claude-fable-5.2");
    CHECK(marked(all, "gtp") == "gpt-6.3-astra");
    CHECK(marked(all, "gemni") == "google/gemini-4-argon");
    CHECK(marked(all, "opuss 5.5") == "anthropic/claude-opus-5.5");
    CHECK(marked(all, "sonmet") == "anthropic/claude-sonnet-5.5");
    CHECK(found(all, "gmp").empty()); // too short to guess at
}

TEST_CASE("ui model list: the strongest family first, and in it the more capable, the newer",
          "[ui]") {
    const std::vector<ModelChoice> all{
        served("p", kSub, "old-9"),
        served("p", kSub, "glm-5", 148),
        served("p", kSub, "glm-5.4", 157),
        served("p", kSub, "glm-5.5-20261101"),
        served("p", kSub, "glm-5.5-20261201"),
        served("p", kSub, "glm-5.5"),
        served("p", kSub, "glm-9-7b", 101),
        served("p", kSub, "gpt-6.2-sol", 168),
        served("p", kSub, "gpt-6.3-astra", 175),
    };
    // Who has no score stands by its version; by score alone or by version alone two of the rest
    // could not be told apart from it.
    CHECK(found(all, "") == V{"gpt-6.3-astra",
                              "gpt-6.2-sol",
                              "glm-5.4",
                              "glm-5.5",
                              "glm-5.5-20261201",
                              "glm-5.5-20261101",
                              "glm-5",
                              "glm-9-7b",
                              "old-9"});
    using N = std::vector<int>;
    CHECK(model_version("z-ai/glm-5.4") == N{5, 4});
    CHECK(model_version("01-ai/yi-large") == N{});
    CHECK(model_version("gpt-oss-120b") == N{});
    CHECK(model_version("claude-opus-4-8-20261101") == N{4, 8});
    CHECK(model_version("gpt-4o-2024-08-06") == N{4});
}

TEST_CASE("ui model list: a block with many models shows its best and says how many more", "[ui]") {
    const auto all = openrouter_list();
    REQUIRE(all.size() == 340);
    const ModelList list{all, {}};
    const auto start = list.find("");
    CHECK(start.rows.size() == 24); // 12 of the paid ones, 12 of the free
    const auto rows = list.render("", start, 100, 60, Style{});
    const auto api = static_cast<std::size_t>(std::ranges::count(all, kApi, &ModelChoice::billing));
    CHECK(rows.at(15) == std::format("     +{} more: type to search", api - 12));
    CHECK(rows.back() == std::format("     +{} more: type to search", 340 - api - 12));
    for (const std::string_view family : {"gpt", "claude", "gemini"}) {
        CHECK(std::ranges::count_if(start.rows, [&](auto i) {
                  return all[i].family == family && all[i].billing == kApi;
              }) <= 3);
    }
    // What is typed is looked for in all of them.
    CHECK(marked(all, "luna gpt 6") == "openai/gpt-6-luna");
    CHECK(found(all, "lab").size() == 340 - 129);
    CHECK(list.render("", list.find("lab"), 100, 400, Style{}).back().contains("more:") == false);

    // The one in use shows, however weak it is; a block of one family fills its room.
    auto one = std::vector<ModelChoice>{};
    for (int i = 0; i < 30; ++i) {
        one.push_back(served("p", kSub, std::format("claude-{}", 10 + i), 100 + i));
    }
    one.front().current = true;
    const auto few = found(one, "");
    CHECK(few.size() == 13);
    CHECK(few.front() == "claude-39");
    CHECK(few.back() == "claude-10");
    CHECK(marked(one, "") == "claude-10");
}

TEST_CASE("ui model list: arrows skip the headings", "[ui]") {
    const auto all = router_list();
    Picker picker{"/model · model", ModelList{all, router_sources()}};
    type(picker, "glm 5.4");
    CHECK(all[picker.matches()[0]].source == "zai");
    picker.key(key(KeyKind::down)); // over `API · openrouter`
    const auto rows = picker.render(100, 20, Style{});
    REQUIRE(rows.size() == 6);
    CHECK(rows[2] == "   subscription · zai · cooling until 13:13");
    CHECK(rows[4] == "   API · openrouter · 2 of 2 ready · $3.10 today");
    CHECK(rows[5].starts_with(" ▸   glm   z-ai/glm-5.4"));
    // What a source used today stands over what costs money, not over what it gives away.
    Picker free{"/model · model", ModelList{all, router_sources()}};
    type(free, "gemma");
    CHECK(free.render(100, 20, Style{}).at(2) == "   free · openrouter");
    CHECK(picker.key(key(KeyKind::enter)) == FormState::done);
    CHECK(all.at(picker.picked().value_or(0)).model == "z-ai/glm-5.4");
}

TEST_CASE("ui model list: the marked row and its heading stay in view", "[ui]") {
    const auto all = router_list();
    const auto sources = router_sources();
    for (const std::size_t room : {1UZ, 2UZ, 3UZ, 5UZ, 8UZ, 20UZ, 80UZ}) {
        Picker picker{"/model · model", ModelList{all, sources}};
        for (std::size_t n = 0; n < 60; ++n) {
            const auto rows = picker.render(100, room, Style{});
            INFO(room << " rows, " << n << " down");
            CHECK(rows.size() <= room + 1);
            const auto mark = line_with(rows, " ▸ ");
            REQUIRE(mark < rows.size());
            if (room > 1) {
                const auto heads = std::span{rows}.first(mark);
                CHECK(std::ranges::any_of(heads, [](const auto& l) {
                    return l.starts_with("   subscription · ") || l.starts_with("   API · ") ||
                           l.starts_with("   free · ");
                }));
            }
            // What is cut off below says so, but where the marked row and its heading need the
            // room.
            const bool whole = std::ranges::any_of(
                rows, [](const auto& l) { return l.contains("~x/flint-latest:free"); });
            CHECK(rows.back().starts_with("   ↓ ") == (room > 2 && !whole));
            picker.key(key(n < 20 ? KeyKind::down : n < 45 ? KeyKind::up : KeyKind::tab));
        }
    }
}

TEST_CASE("ui model list: it takes the room the window has", "[ui]") {
    const auto all = router_list();
    const auto drawn = [&](std::size_t height) {
        test::VtSink sink{height, 100};
        Screen screen{sink, {.size = {.rows = height, .cols = 100}, .style = {}, .sync = false}};
        REQUIRE(screen.open(1));
        test::ScriptedKeys keys{{{}, {key(KeyKind::enter)}}};
        const auto picked = run_model_picker(screen, keys, all, router_sources(), Style{});
        REQUIRE(picked.has_value());
        CHECK(picked->model == "gpt-6.2-sol"); // Enter at once keeps what is in use
        CHECK(picked->provider == "router");
        CHECK(picked->source == "openai-oauth");
        auto rows = sink.vt().screen();
        std::erase_if(rows, [](const auto& l) { return l.empty(); });
        CHECK(line_with(rows, " ▸ ✓ ") < rows.size());
        CHECK(line_with(rows, "   subscription · openai-oauth") < rows.size());
        return rows;
    };
    CHECK(drawn(50).size() == 46); // a rule, the title, the labels and all of the list
    CHECK_FALSE(drawn(50).back().contains("↓"));
    // Else a few rows of the transcript stay above it.
    CHECK(drawn(40).size() == 36);
    CHECK(drawn(40).back() == "   ↓ 9 more: free · cerebras, free · openrouter");
    CHECK(drawn(24).size() == 20);
    CHECK(drawn(24).back() ==
          "   ↓ 23 more: API · openrouter, free · cerebras, free · openrouter, subscription · zai");
    CHECK(drawn(12).size() <= 12);
}

TEST_CASE("ui model list: what is cut off below is named, what is not in view first", "[ui]") {
    const auto all = router_list();
    const ModelList list{all, {}};
    const auto last = [&](std::size_t marked, std::size_t width, std::size_t rows) {
        auto found = list.find("");
        found.marked = marked;
        return list.render("", found, width, rows, Style{}).back();
    };
    CHECK(last(0, 100, 7) == "   ↓ 33 more: subscription · zai, API · openrouter, "
                             "free · cerebras, free · openrouter, subscriptio…");
    CHECK(last(0, 40, 7) == "   ↓ 32 more: subscription · zai, API ·…");
    CHECK(last(0, 100, 80).contains("↓") == false);
    CHECK(last(36, 100, 10).contains("↓") == false); // the last one marked: nothing is below
    CHECK(last(35, 100, 10).contains("flint"));      // and its row fits in place of the hint
    CHECK(last(34, 100, 10) == "   ↓ 2 more: free · openrouter");
    // As much while searching.
    const auto found = list.find("openrouter");
    CHECK(list.render("", found, 100, 10, Style{}).back().starts_with("   ↓ "));
}

TEST_CASE("ui model list: without a source the list is plain names", "[ui]") {
    std::vector<ModelChoice> plain{
        {.profile = "a", .provider = "zai", .model = "glm-5", .context = 200'000},
        {.profile = "a", .provider = "zai", .model = "glm-5.4", .intel = 157, .current = true}};
    test::VtSink sink{12, 60};
    Screen screen{sink, {.size = {.rows = 12, .cols = 60}, .style = {}, .sync = false}};
    REQUIRE(screen.open(1));
    test::ScriptedKeys keys{{{}, {key(KeyKind::enter)}}};
    const auto picked = run_model_picker(screen, keys, plain, {}, Style{});
    REQUIRE(picked.has_value());
    CHECK(picked->model == "glm-5");
    const auto rows = sink.vt().screen();
    CHECK(rows[1] == " /model · model  ❯");
    CHECK(rows[2] == " ▸ glm-5");
    CHECK(rows[3] == "   glm-5.4");
}

TEST_CASE("ui model list: a plan's price never reads as the bill, unknown stays blank", "[ui]") {
    const auto rows_of = [](const ModelChoice& m) {
        const std::vector<ModelChoice> all{m};
        const ModelList list{all, {}};
        return list.render("", list.find(""), 100, 20, Style{}).back();
    };
    CHECK(rows_of(served("p", kSub, "gpt-6", 170, 2.5, 15)) ==
          " ▸   gpt   gpt-6      200k   sub ($2.50 / $15)     170");
    CHECK(rows_of(served("p", kApi, "gpt-6", 170.4, 2.5, 15)) ==
          " ▸   gpt   gpt-6      200k   $2.50 / $15          170");
    CHECK(rows_of(served("p", kSub, "gpt-6")) == " ▸   gpt   gpt-6      200k   sub");
    CHECK(rows_of(served("p", "free", "gpt-6")) == " ▸   gpt   gpt-6      200k   free");
    CHECK(rows_of(served("p", kApi, "gpt-6", {}, {}, {}, 0)) == " ▸   gpt   gpt-6");
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    CHECK(rows_of(served("p", kApi, "gpt-6", nan, nan, -1, 0)) == " ▸   gpt   gpt-6");
}

TEST_CASE("ui model list: no row is wider than the terminal, nor drives it", "[ui]") {
    auto all = router_list();
    all.push_back(served("evil\x1b]2;x\a", "pre\npaid", "a\rb\x1b[2J/c\nd", 150, 1, 2));
    all.back().family = "日本語日本語日本語";
    auto sources = router_sources();
    sources[1].state = "\x1b[2Jcooling\nuntil 13:13";
    for (std::size_t width = 20; width <= 200; ++width) {
        for (const std::string_view query : {"", "glm", "api openrouter gpt", "pre", "xyzzy"}) {
            Picker picker{"/model · model", ModelList{all, sources}};
            type(picker, query);
            for (const auto& row : picker.render(width, 90, Style{.color = true})) {
                INFO(width << ": " << test::visible(row));
                CHECK(text::width(row) <= width);
                CHECK_FALSE(row.contains("\x1b[2J"));
                CHECK_FALSE(row.contains("\x1b]"));
                CHECK(row.find_first_of("\r\n\a") == std::string::npos);
            }
        }
    }
}

TEST_CASE("ui model list: when narrow the index goes first, the id stays", "[ui]") {
    const auto all = router_list();
    const ModelList list{all, {}};
    const auto labels = [&](std::size_t width) {
        return list.render("", list.find("glm-5"), width, 20, Style{}).at(1);
    };
    CHECK(labels(100).contains("intel"));
    CHECK(labels(100).contains("$ in / out"));
    CHECK_FALSE(labels(66).contains("intel"));
    CHECK(labels(66).contains("$ in / out"));
    CHECK_FALSE(labels(50).contains("$ in / out"));
    CHECK(labels(50).contains("context"));
    CHECK(list.render("", list.find("glm-5"), 20, 20, Style{}).at(2) == " ▸   glm-5");
}

TEST_CASE("ui model list: with colour and without it the same text", "[ui]") {
    const auto all = router_list();
    const ModelList list{all, router_sources()};
    const auto plain = list.render("", list.find(""), 120, 60, Style{});
    auto painted = list.render("", list.find(""), 120, 60, Style{.color = true});
    std::ranges::transform(
        painted, painted.begin(), [](const auto& l) { return text::strip_ansi(l); });
    CHECK(plain == painted);
}

TEST_CASE("ui model list: how it looks", "[ui]") {
    std::string out;
    const auto show = [&out](const ModelList& list, std::string_view query, std::size_t width) {
        Picker picker{"/model · model", list};
        type(picker, query);
        out += test::joined(picker.render(width, 40, Style{}));
        out += '\n';
    };
    const auto router = router_list();
    const ModelList gateway{router, router_sources()};
    const auto models = openrouter_list();
    const std::vector<Source> credit{{.provider = "openrouter",
                                      .id = "openrouter",
                                      .billing = std::string{kApi},
                                      .state = "$41.70 of $50 left"}};
    const ModelList openrouter{models, credit};
    for (const auto width : {80UZ, 140UZ}) {
        show(gateway, "", width);
        show(gateway, "glm", width);
        show(openrouter, "", width);
        show(openrouter, "fable claude", width);
    }
    show(gateway, "", 50);
    test::check_golden("picker_models", out);
}
