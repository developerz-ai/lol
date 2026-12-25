#include "lol/config/host_order.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string_view>

using namespace lol::config;

TEST_CASE("host order: only OpenRouter has hosts to choose from", "[config]") {
    for (const std::string_view url : {"https://router.example.com",
                                       "https://api.z.ai/api/coding/paas/v4",
                                       "https://notopenrouter.ai/api/v1",
                                       "https://openrouter.ai.example.com/v1",
                                       "https://llm.example.com/openrouter.ai",
                                       "https://openrouter.ai@example.com/v1",
                                       ""}) {
        CAPTURE(url);
        CHECK_FALSE(at_openrouter(url));
        CHECK(sort_at(url, "").empty());
        CHECK(sort_at(url, "throughput").empty());
    }
    for (const std::string_view url : {"https://openrouter.ai/api/v1",
                                       "https://OpenRouter.ai:443/api/v1",
                                       "https://eu.openrouter.ai/api/v1",
                                       "https://u:p"
                                       "@openrouter.ai/api/v1"}) {
        CAPTURE(url);
        CHECK(at_openrouter(url));
        CHECK(sort_at(url, "") == "price"); // nobody said anything: the cheapest host
        CHECK(sort_at(url, "throughput") == "throughput");
        CHECK(sort_at(url, "latency") == "latency");
        CHECK(sort_at(url, "balanced").empty());
    }
    CHECK_FALSE(is_sort("fastest"));
    CHECK_FALSE(is_sort(""));
    CHECK(is_sort("balanced"));
}

TEST_CASE("host order: an id is listed without its routing endings", "[config]") {
    struct Row {
        std::string_view id;
        std::string_view listed;
        bool orders;
    };

    // openrouter.ai/docs, Model Variants § Resolving a model ID to its catalog entry.
    for (const auto& row : {Row{"openai/gpt-5.2", "openai/gpt-5.2", false},
                            Row{"z-ai/glm-5.4:free", "z-ai/glm-5.4:free", false},
                            Row{"openai/gpt-5.2:batch", "openai/gpt-5.2:batch", false},
                            Row{"qwen3:8b", "qwen3:8b", false},
                            Row{"x:nitrogen", "x:nitrogen", false},
                            Row{"openai/gpt-5.2:online", "openai/gpt-5.2", false},
                            Row{"openai/gpt-5.2:nitro", "openai/gpt-5.2", true},
                            Row{"openai/gpt-5.2:FLOOR", "openai/gpt-5.2", true},
                            Row{"openai/gpt-5.2:nitro:exacto", "openai/gpt-5.2", true},
                            Row{"z-ai/glm-5.4:free:nitro", "z-ai/glm-5.4:free", true},
                            Row{"z-ai/glm-5.4:nitro:free", "z-ai/glm-5.4:free", true}}) {
        CAPTURE(row.id);
        CHECK(listed_id(row.id) == row.listed);
        CHECK(has_own_order(row.id) == row.orders);
    }
}

TEST_CASE("host order: what a name says of the hosts", "[config]") {
    struct Row {
        std::string_view text;
        std::string_view name;
        std::string_view ending;
        std::string_view word;
    };

    for (const auto& row :
         {Row{"glm", "glm", "", ""},
          Row{"grok fast", "grok fast", "", ""},
          Row{"fastest-model", "fastest-model", "", ""}, // a word of its own only
          Row{"acme/fastest", "acme/fastest", "", ""},
          Row{"glm, cheapest", "glm", ":floor", "cheapest"},
          Row{"glm fastest", "glm", ":nitro", "fastest"},
          Row{"Fastest GLM 5.4", "GLM 5.4", ":nitro", "fastest"},
          Row{"glm, fastest from work", "glm from work", ":nitro", "fastest"},
          Row{"glm from work, fastest", "glm from work", ":nitro", "fastest"},
          Row{"openrouter/z-ai/glm-5.4, fastest", "openrouter/z-ai/glm-5.4", ":nitro", "fastest"},
          Row{"glm-5.4:nitro", "glm-5.4", ":nitro", ""},
          Row{"glm-5.4:floor from work", "glm-5.4 from work", ":floor", ""},
          Row{"glm-5.4:floor, fastest", "glm-5.4", ":floor:nitro", "fastest"}, // the last counts
          Row{"fastest", "", ":nitro", "fastest"}}) {
        CAPTURE(row.text);
        const auto wish = host_wish(row.text);
        CHECK(wish.name == row.name);
        CHECK(wish.ending == row.ending);
        CHECK(wish.word == row.word);
    }
    CHECK(is_host_word("Cheapest"));
    CHECK_FALSE(is_host_word("fast"));
}
