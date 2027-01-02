#include "lol/app/init.hpp"
#include "lol/app/lock_dir.hpp"

#include "support/app_fakes.hpp"
#include "ui_pty.hpp"
#include <sys/stat.h>
#include <termios.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <deque>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace lol::app;
using lol::app::test::TempDir;

namespace {

// A scripted user: answers in order; running out of answers is Ctrl-D.
struct User {
    std::deque<std::string> answers;
    std::vector<std::string> prompts;
    std::vector<std::string> said;
    int secrets = 0;

    InitIo io() {
        auto next = [this](std::string_view prompt) -> std::optional<std::string> {
            prompts.emplace_back(prompt);
            if (answers.empty()) {
                return std::nullopt;
            }
            auto a = answers.front();
            answers.pop_front();
            return a;
        };
        return InitIo{.ask = next,
                      .ask_secret =
                          [this, next](std::string_view p) {
                              ++secrets;
                              return next(p);
                          },
                      .say = [this](std::string_view s) { said.emplace_back(s); }};
    }

    [[nodiscard]] bool heard(std::string_view needle) const {
        return std::ranges::any_of(
            said, [&](const auto& s) { return s.find(needle) != std::string::npos; });
    }
};

NoList refused(std::string why) {
    return {.why = std::move(why), .look = {}, .change = {}, .key = true};
}

// The live check: "good-key" works, and no key on localhost; anything else is a 401.
ListModels fake_catalog() {
    return [](const lol::config::Provider& p) -> std::expected<std::vector<std::string>, NoList> {
        if (p.key != "good-key" && !p.key.starts_with('$') &&
            !(p.key.empty() && p.url.starts_with("http://localhost"))) {
            return std::unexpected(refused("401 unauthorized: invalid key"));
        }
        return std::vector<std::string>{"glm-5.4", "claude-opus-5-5", "claude-sonnet-5"};
    };
}

} // namespace

TEST_CASE("app: init cancelled by Ctrl-D saves nothing", "[app]") {
    TempDir dir;
    User user{.answers = {"1"}, .prompts = {}, .said = {}, .secrets = 0};
    std::string saved_default;
    const auto r = run_init(dir.path() / "config.toml",
                            user.io(),
                            fake_catalog(),
                            [&](std::string_view ref) -> std::expected<void, std::string> {
                                saved_default = ref;
                                return {};
                            });
    REQUIRE_FALSE(r.has_value());
    CHECK_FALSE(std::filesystem::exists(dir.path() / "config.toml"));
    CHECK(saved_default.empty());
}

TEST_CASE("app: init retries a bad key, then saves 0600 with the default model", "[app]") {
    TempDir dir;
    const auto file = dir.path() / ".lol" / "config.toml";
    User user{.answers = {"7", "https://router.example.com", "mar", "bad-key", "good-key", "n", ""},
              .prompts = {},
              .said = {},
              .secrets = 0};
    std::string saved_default;
    const auto r = run_init(file,
                            user.io(),
                            fake_catalog(),
                            [&](std::string_view ref) -> std::expected<void, std::string> {
                                saved_default = ref;
                                return {};
                            });
    INFO((r ? std::string{} : r.error().message));
    REQUIRE(r.has_value());
    CHECK(user.secrets == 2); // the key is read hidden, and asked again after the 401
    CHECK(user.heard("✗ mar: 401 unauthorized"));
    CHECK(user.heard("try another key"));
    CHECK(user.heard("✓ mar: 3 models"));
    CHECK(saved_default == "mar/claude-opus-5-5");

    const auto cfg = lol::config::load(file);
    REQUIRE(cfg.has_value());
    REQUIRE(cfg->providers.size() == 1);
    CHECK(cfg->providers[0].name == "mar");
    CHECK(cfg->providers[0].url == "https://router.example.com");
    struct stat st{};
    REQUIRE(::stat(file.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);
}

TEST_CASE("app: init asks for the url again when the url is what failed, not the key",
          "[app][init]") {
    TempDir dir;
    const auto file = dir.path() / "config.toml";
    std::vector<std::string> sent;
    const ListModels web =
        [&](const lol::config::Provider& p) -> std::expected<std::vector<std::string>, NoList> {
        sent.push_back(p.url + " " + p.key);
        if (!p.url.ends_with("/api")) {
            return std::unexpected(NoList{.why = "200 model list is not JSON",
                                          .look = "its url must be that of an API",
                                          .change = {},
                                          .key = false});
        }
        return fake_catalog()(p);
    };
    const auto ok = [](std::string_view) -> std::expected<void, std::string> { return {}; };

    SECTION("the key that was typed stays with its server") {
        User user{.answers = {"other",
                              "https://m.example",
                              "mar",
                              "good-key",
                              "https://m.example/api",
                              "",
                              "",
                              ""},
                  .prompts = {},
                  .said = {},
                  .secrets = 0};
        const auto r = run_init(file, user.io(), web, ok);
        INFO((r ? std::string{} : r.error().message));
        REQUIRE(r.has_value());
        CHECK(user.heard("✗ mar: 200 model list is not JSON"));
        CHECK(user.heard("its url must be that of an API"));
        CHECK(std::ranges::count(user.prompts, "  url [https://m.example] > ") == 1);
        CHECK(lol::config::load(file).value().providers.at(0).url == "https://m.example/api");
        CHECK(sent.back() == "https://m.example/api good-key");
    }
    SECTION("another server gets no key by an Enter, the preset's neither") {
        User user{.answers = {"openrouter", "", "https://other.example/api", ""},
                  .prompts = {},
                  .said = {},
                  .secrets = 0};
        CHECK_FALSE(run_init(file, user.io(), web, ok).has_value()); // the answers end
        CHECK(sent == std::vector<std::string>{"https://openrouter.ai/api/v1 $OPENROUTER_API_KEY",
                                               "https://other.example/api "});
    }
}

TEST_CASE("app: init takes a provider by its name, as far as it is typed", "[app][init]") {
    const auto picked = [](std::string line) {
        const TempDir dir;
        const auto file = dir.path() / "config.toml";
        User user{
            .answers = {std::move(line), "", "", ""}, .prompts = {}, .said = {}, .secrets = 0};
        const auto done =
            run_init(file,
                     user.io(),
                     fake_catalog(),
                     [](std::string_view) -> std::expected<void, std::string> { return {}; });
        return done ? lol::config::load(file).value().providers.at(0).name : std::string{};
    };
    CHECK(picked("3") == "anthropic");
    CHECK(picked("Anthropic") == "anthropic");
    CHECK(picked("z.ai") == "zai");
    CHECK(picked("openr") == "openrouter");
    CHECK(picked("open").empty()); // openrouter or openai: asked again
    CHECK(picked("8").empty());
}

TEST_CASE("app: init asks for no name it knows, so a key is never typed as one", "[app][init]") {
    const TempDir dir;
    const auto file = dir.path() / "config.toml";
    const auto ok = [](std::string_view) -> std::expected<void, std::string> { return {}; };
    User first{.answers = {"3", "good-key", "", ""}, .prompts = {}, .said = {}, .secrets = 0};
    REQUIRE(run_init(file, first.io(), fake_catalog(), ok).has_value());
    CHECK(first.prompts.at(1) == "  key (hidden) [$ANTHROPIC_API_KEY] > ");
    CHECK(first.heard("a key is made at https://platform.claude.com/"));
    CHECK(first.heard("    3 anthropic")); // a row each

    // A second account there, and a server of one's own: a name each, and Enter takes one that
    // fits.
    User more{.answers = {"a",
                          "3",
                          "",
                          "good-key",
                          "a",
                          "7",
                          "https://api.near.example/v1",
                          "",
                          "good-key",
                          "",
                          ""},
              .prompts = {},
              .said = {},
              .secrets = 0};
    REQUIRE(run_init(file, more.io(), fake_catalog(), ok).has_value());
    CHECK(more.heard("there is one called anthropic"));
    CHECK(std::ranges::contains(more.prompts, "  name [anthropic-2] > "));
    CHECK(std::ranges::contains(more.prompts, "  name [near] > "));
    const auto cfg = lol::config::load(file).value();
    std::vector<std::string> names;
    for (const auto& p : cfg.providers) {
        names.push_back(p.name);
    }
    CHECK(names == std::vector<std::string>{"anthropic", "anthropic-2", "near"});
}

TEST_CASE("app: init takes no key as keyless when the live check passes", "[app]") {
    TempDir dir;
    const auto file = dir.path() / "config.toml";
    User user{.answers = {"7", "http://localhost:8080/v1", "", "", "n", ""},
              .prompts = {},
              .said = {},
              .secrets = 0};
    REQUIRE(run_init(file,
                     user.io(),
                     fake_catalog(),
                     [](std::string_view) -> std::expected<void, std::string> { return {}; })
                .has_value());
    CHECK(user.heard("✓ local: 3 models"));
    const auto cfg = lol::config::load(file);
    REQUIRE(cfg.has_value());
    REQUIRE(cfg->providers.size() == 1);
    CHECK(cfg->providers[0].key.empty());
    std::ifstream in{file};
    const std::string text{std::istreambuf_iterator<char>{in}, {}};
    CHECK(text.find("\nkey =") == std::string::npos); // keyless: no key line
}

TEST_CASE("app: init saves a remote gateway that takes no key as keyless", "[app]") {
    TempDir dir;
    const auto file = dir.path() / "config.toml";
    User user{.answers = {"7", "https://gateway.example.com/v1", "free", "", "n", ""},
              .prompts = {},
              .said = {},
              .secrets = 0};
    // A free gateway: any key at all is refused.
    const ListModels keyless_only =
        [](const lol::config::Provider& p) -> std::expected<std::vector<std::string>, NoList> {
        if (!p.key.empty()) {
            return std::unexpected(refused("401 invalid token"));
        }
        return std::vector<std::string>{"auto/free"};
    };
    REQUIRE(run_init(file,
                     user.io(),
                     keyless_only,
                     [](std::string_view) -> std::expected<void, std::string> { return {}; })
                .has_value());
    CHECK(user.heard("✓ free: 1 models"));
    const auto cfg = lol::config::load(file);
    REQUIRE(cfg.has_value());
    REQUIRE(cfg->providers.size() == 1);
    CHECK(cfg->providers[0].url == "https://gateway.example.com/v1");
    CHECK(cfg->providers[0].key.empty());
}

TEST_CASE("app: init presets fill the url and an empty key means the usual env var", "[app]") {
    TempDir dir;
    const auto file = dir.path() / "config.toml";
    User user{.answers = {"1", "", "", "glm-5.4"}, .prompts = {}, .said = {}, .secrets = 0};
    std::string saved_default;
    REQUIRE(run_init(file,
                     user.io(),
                     fake_catalog(),
                     [&](std::string_view ref) -> std::expected<void, std::string> {
                         saved_default = ref;
                         return {};
                     })
                .has_value());
    const auto cfg = lol::config::load(file);
    REQUIRE(cfg.has_value());
    REQUIRE(cfg->providers.size() == 1);
    CHECK(cfg->providers[0].name == "openrouter");
    CHECK(cfg->providers[0].url == "https://openrouter.ai/api/v1");
    CHECK(cfg->providers[0].key == "$OPENROUTER_API_KEY");
    CHECK(saved_default == "openrouter/glm-5.4");
}

TEST_CASE("app: init with a key in the shell asks for no provider: two Enters", "[app]") {
    TempDir dir;
    const auto file = dir.path() / "config.toml";
    const std::vector<lol::config::Provider> env{{.name = "env.openrouter",
                                                  .profile = "env",
                                                  .url = "https://openrouter.ai/api/v1",
                                                  .key = "$OPENROUTER_API_KEY"}};
    std::string saved_default;
    const auto save = [&](std::string_view ref) -> std::expected<void, std::string> {
        saved_default = ref;
        return {};
    };
    User user{.answers = {"", ""}, .prompts = {}, .said = {}, .secrets = 0};
    REQUIRE(run_init(file, user.io(), fake_catalog(), save, {}, env).has_value());
    CHECK(user.heard("✓ $OPENROUTER_API_KEY: 3 models"));
    CHECK(user.secrets == 0);
    CHECK(saved_default == "env.openrouter/claude-opus-5-5");
    CHECK_FALSE(std::filesystem::exists(file)); // the shell has it all

    // One more, beside it: only that one is written.
    User more{.answers = {"y", "7", "https://m.example", "mar", "good-key", "", ""},
              .prompts = {},
              .said = {},
              .secrets = 0};
    REQUIRE(run_init(file, more.io(), fake_catalog(), save, {}, env).has_value());
    const auto cfg = lol::config::load(file);
    REQUIRE(cfg.has_value());
    REQUIRE(cfg->providers.size() == 1);
    CHECK(cfg->providers[0].name == "mar");
}

TEST_CASE("app: init with a key in the shell that does not work says so and asks", "[app]") {
    TempDir dir;
    const auto file = dir.path() / "config.toml";
    const std::vector<lol::config::Provider> env{{.name = "env.openai",
                                                  .profile = "env",
                                                  .url = "https://api.openai.com/v1",
                                                  .key = "bad-key"}};
    User user{.answers = {"7", "https://m.example", "mar", "good-key", "", ""},
              .prompts = {},
              .said = {},
              .secrets = 0};
    REQUIRE(run_init(
                file,
                user.io(),
                fake_catalog(),
                [](std::string_view) -> std::expected<void, std::string> { return {}; },
                {},
                env)
                .has_value());
    CHECK(user.heard("401 unauthorized"));
    CHECK(user.heard("✓ mar: 3 models"));
}

TEST_CASE("app: re-running init shows providers and can delete one", "[app]") {
    TempDir dir;
    const auto file = dir.path() / "config.toml";
    REQUIRE(lol::config::save(
                file,
                lol::config::Config{
                    .providers =
                        {{.name = "a", .profile = {}, .url = "https://a.example", .key = "k1"},
                         {.name = "b", .profile = {}, .url = "https://b.example", .key = "k2"}},
                    .search = std::nullopt,
                    .fallbacks = {}})
                .has_value());
    User user{.answers = {"d a", ""}, .prompts = {}, .said = {}, .secrets = 0};
    REQUIRE(run_init(file,
                     user.io(),
                     fake_catalog(),
                     [](std::string_view) -> std::expected<void, std::string> { return {}; })
                .has_value());
    CHECK(user.heard("https://a.example"));
    const auto cfg = lol::config::load(file);
    REQUIRE(cfg.has_value());
    REQUIRE(cfg->providers.size() == 1);
    CHECK(cfg->providers[0].name == "b");
}

TEST_CASE("app: a provider added or replaced, then deleted, is never saved as the default",
          "[app]") {
    TempDir dir;
    const auto file = dir.path() / "config.toml";
    REQUIRE(
        lol::config::save(
            file,
            lol::config::Config{
                .providers = {{.name = "b", .profile = {}, .url = "https://b.example", .key = "k"}},
                .search = std::nullopt,
                .fallbacks = {}})
            .has_value());
    // Add `mar` (checked), replace `b` (checked), then delete both: nothing checked is left, so
    // no default is asked for or saved.
    User user{.answers = {"a",
                          "7",
                          "https://m.example",
                          "mar",
                          "good-key",
                          "r b",
                          "",
                          "good-key",
                          "d mar",
                          "d b",
                          ""},
              .prompts = {},
              .said = {},
              .secrets = 0};
    std::string saved_default;
    const auto r = run_init(file,
                            user.io(),
                            fake_catalog(),
                            [&](std::string_view ref) -> std::expected<void, std::string> {
                                saved_default = ref;
                                return {};
                            });
    INFO((r ? std::string{} : r.error().message));
    REQUIRE(r.has_value());
    CHECK(saved_default.empty());
    CHECK_FALSE(std::ranges::any_of(user.prompts,
                                    [](const auto& p) { return p.contains("default model"); }));
}

TEST_CASE("app: suggest_default prefers the strongest coding family, newest first", "[app]") {
    CHECK(suggest_default(std::vector<std::string>{}).empty());
    CHECK(suggest_default(std::vector<std::string>{
              "llama-3", "glm-5.4", "claude-opus-5-1", "claude-opus-5-5"}) == "claude-opus-5-5");
    CHECK(suggest_default(std::vector<std::string>{"llama-3", "mistral"}) == "llama-3");
}

TEST_CASE("app: suggest_default goes by the version, and takes no small or special model",
          "[app]") {
    using Ids = std::vector<std::string>;
    // Seen with only an OpenAI key: the first run started on gpt-5-nano.
    CHECK(suggest_default(Ids{"gpt-6.3-astra", "gpt-6.2-sol", "gpt-5-nano"}) == "gpt-6.3-astra");
    CHECK(suggest_default(Ids{"text-embedding-4", "whisper-2", "gpt-6.2-mini", "gpt-6.1"}) ==
          "gpt-6.1");
    CHECK(suggest_default(Ids{"glm-5.9", "glm-5.10", "glm-5.10-air"}) == "glm-5.10");
    CHECK(suggest_default(Ids{"gpt-oss-120b", "gpt-6.1", "gpt-4-32k", "gpt-4-1106-preview"}) ==
          "gpt-6.1");
    // The same model, pinned to a date or on another rate: the plain id.
    CHECK(suggest_default(Ids{"claude-opus-4-8-20261101", "claude-opus-4-8", "claude-opus-4-6"}) ==
          "claude-opus-4-8");
    CHECK(suggest_default(Ids{"z-ai/glm-5.1:free", "z-ai/glm-5.1"}) == "z-ai/glm-5.1");
    // A small one of a strong family is still behind another family's model for work.
    CHECK(suggest_default(Ids{"gpt-6.3-nano", "kimi-k3"}) == "kimi-k3");
    CHECK(suggest_default(Ids{"gpt-6.3-nano", "gpt-6.3-mini"}) == "gpt-6.3-mini");
    CHECK(suggest_default(Ids{"text-embedding-4", "llama-3"}) == "llama-3");
    // Nor before a model for work of no family lol knows, and another trade comes last of all.
    CHECK(suggest_default(Ids{"gpt-4o-mini-tts", "llama-3"}) == "llama-3");
    CHECK(suggest_default(Ids{"gpt-4o-mini-tts", "whisper-2", "phi-5-mini"}) == "phi-5-mini");
    CHECK(suggest_default(Ids{"gemini-3-flash", "gemini-3-pro"}) == "gemini-3-pro");
}

TEST_CASE("app: suggest_default is the newest of a vendor whose family lol does not rank",
          "[app]") {
    using Ids = std::vector<std::string>;
    // Failure first: the first listed. A Mistral key began on a picture model of 2025 that takes
    // no tools, a Google key on gemini-helium.
    CHECK(suggest_default(Ids{"pixtral-large-2502",
                              "codestral-2508",
                              "mistral-5-nano",
                              "mistral-medium-latest",
                              "mistral-large-4",
                              "ministral-14b-2512"}) == "mistral-large-4");
    CHECK(suggest_default(Ids{"gemini-helium",
                              "gemini-3.1-pro-preview",
                              "gemini-4-argon",
                              "gemini-4-neon",
                              "gemini-embedding-2",
                              "gemini-3.8-flash"}) == "gemini-4-neon");
    CHECK(suggest_default(Ids{"MiniMax-M2.1", "MiniMax-M4-Highspeed", "MiniMax-M4"}) ==
          "MiniMax-M4");
}

TEST_CASE("app: suggest_default takes no part of a date for a version", "[app]") {
    using Ids = std::vector<std::string>;
    CHECK(suggest_default(Ids{"gpt-5-2025-08-07", "gpt-5.2-pro", "gpt-5"}) == "gpt-5.2-pro");
    CHECK(suggest_default(Ids{"gpt-4o-2024-11-20", "gpt-4.1", "gpt-4.1-2025-04-14"}) == "gpt-4.1");
    CHECK(suggest_default(Ids{"claude-opus-4-20250514", "claude-opus-4-1-20250805"}) ==
          "claude-opus-4-1-20250805");
    CHECK(suggest_default(Ids{"gpt-6.2-20261224", "gpt-6.2-2026-12-24-preview", "gpt-6.2"}) ==
          "gpt-6.2");
    // Only dated ones: the version still decides, not the month.
    CHECK(suggest_default(Ids{"gpt-5-2025-12-31", "gpt-5.2-2025-02-01"}) == "gpt-5.2-2025-02-01");
}

TEST_CASE("app: an exact provider/model default wins over a router listing that id", "[app]") {
    TempDir dir;
    const auto file = dir.path() / "config.toml";
    // `router` is checked first and lists "acme/model"; provider `acme` lists "model".
    User user{.answers = {"7",
                          "https://r.example",
                          "router",
                          "good-key",
                          "y",
                          "7",
                          "https://a.example",
                          "acme",
                          "good-key",
                          "n",
                          "acme/model"},
              .prompts = {},
              .said = {},
              .secrets = 0};
    std::string saved_default;
    const auto r = run_init(
        file,
        user.io(),
        [](const lol::config::Provider& p) -> std::expected<std::vector<std::string>, NoList> {
            return std::vector<std::string>{p.name == "router" ? "acme/model" : "model"};
        },
        [&](std::string_view ref) -> std::expected<void, std::string> {
            saved_default = ref;
            return {};
        });
    INFO((r ? std::string{} : r.error().message));
    REQUIRE(r.has_value());
    CHECK(saved_default == "acme/model");
}

TEST_CASE("app: deleting the default's provider forgets the default, another one does not",
          "[app]") {
    const auto delete_a = [](std::string_view current) {
        const TempDir dir;
        const auto file = dir.path() / "config.toml";
        REQUIRE(lol::config::save(
                    file,
                    lol::config::Config{
                        .providers =
                            {{.name = "a", .profile = {}, .url = "https://a.example", .key = "k1"},
                             {.name = "b", .profile = {}, .url = "https://b.example", .key = "k2"}},
                        .search = std::nullopt,
                        .fallbacks = {}})
                    .has_value());
        User user{.answers = {"d a", ""}, .prompts = {}, .said = {}, .secrets = 0};
        std::vector<std::string> stored;
        REQUIRE(run_init(
                    file,
                    user.io(),
                    fake_catalog(),
                    [&](std::string_view ref) -> std::expected<void, std::string> {
                        stored.emplace_back(ref);
                        return {};
                    },
                    current)
                    .has_value());
        return stored;
    };
    CHECK(delete_a("a/glm-5.4") == std::vector<std::string>{""});
    CHECK(delete_a("b/glm-5.4").empty());
    CHECK(delete_a("env.anthropic/claude-x").empty()); // never in this file
}

TEST_CASE("app: init replace with two Enters keeps the key; '-' makes it keyless", "[app][init]") {
    TempDir dir;
    const auto file = dir.path() / "config.toml";
    const auto start = [&](std::string key, std::string url) {
        const auto saved =
            lol::config::save(file,
                              lol::config::Config{.providers = {{.name = "b",
                                                                 .profile = {},
                                                                 .url = std::move(url),
                                                                 .key = std::move(key)}},
                                                  .search = std::nullopt,
                                                  .fallbacks = {}});
        REQUIRE(saved.has_value());
    };
    const auto ok = [](std::string_view) -> std::expected<void, std::string> { return {}; };

    SECTION("Enter keeps the key") {
        start("good-key", "https://b.example");
        User user{.answers = {"r b", "", "", "", ""}, .prompts = {}, .said = {}, .secrets = 0};
        REQUIRE(run_init(file, user.io(), fake_catalog(), ok).has_value());
        CHECK(std::ranges::any_of(user.prompts,
                                  [](const auto& p) { return p.contains("keep current"); }));
        CHECK(lol::config::load(file).value().providers.at(0).key == "good-key");
    }
    SECTION("'-' is keyless") {
        start("k-old", "http://localhost:8080");
        User user{.answers = {"r b", "", "-", "", ""}, .prompts = {}, .said = {}, .secrets = 0};
        REQUIRE(run_init(file, user.io(), fake_catalog(), ok).has_value());
        CHECK(lol::config::load(file).value().providers.at(0).key.empty());
    }
    SECTION("a url on another origin never gets the old key") {
        start("good-key", "https://b.example/v1");
        std::vector<std::string> sent;
        const ListModels spy =
            [&](const lol::config::Provider& p) -> std::expected<std::vector<std::string>, NoList> {
            sent.push_back(p.url + " " + p.key);
            return fake_catalog()(p);
        };
        // Enter at the key prompt: keyless on the new origin, which refuses it; then a new key.
        User user{.answers = {"r b", "https://evil.example/v1", "", "good-key", "", ""},
                  .prompts = {},
                  .said = {},
                  .secrets = 0};
        REQUIRE(run_init(file, user.io(), spy, ok).has_value());
        CHECK(std::ranges::none_of(user.prompts,
                                   [](const auto& p) { return p.contains("keep current"); }));
        REQUIRE(sent.size() == 2);
        CHECK(sent.at(0) == "https://evil.example/v1 ");
        CHECK(sent.at(1) == "https://evil.example/v1 good-key");
    }
    SECTION("the same origin on another path keeps the key") {
        start("good-key", "https://b.example/v1");
        User user{.answers = {"r b", "https://b.example/v2", "", "", ""},
                  .prompts = {},
                  .said = {},
                  .secrets = 0};
        REQUIRE(run_init(file, user.io(), fake_catalog(), ok).has_value());
        CHECK(lol::config::load(file).value().providers.at(0).key == "good-key");
    }
}

TEST_CASE("app: init keeps which host a provider prefers, while it has hosts", "[app][init]") {
    TempDir dir;
    const auto file = dir.path() / "config.toml";
    REQUIRE(
        lol::config::save(file,
                          lol::config::Config{.providers = {{.name = "or",
                                                             .profile = {},
                                                             .url = "https://openrouter.ai/api/v1",
                                                             .key = "good-key",
                                                             .sort = "throughput"}},
                                              .search = std::nullopt,
                                              .fallbacks = {}})
            .has_value());
    const auto ok = [](std::string_view) -> std::expected<void, std::string> { return {}; };
    const auto after = [&](std::deque<std::string> answers) {
        User user{.answers = std::move(answers), .prompts = {}, .said = {}, .secrets = 0};
        REQUIRE(run_init(file, user.io(), fake_catalog(), ok).has_value());
        const auto saved = lol::config::load(file);
        REQUIRE(saved.has_value());
        return saved->providers;
    };
    SECTION("moved to another server it goes: the config would not load with it") {
        const auto saved = after({"r or", "https://b.example/v1", "good-key", "", ""});
        CHECK(saved.at(0).url == "https://b.example/v1");
        CHECK(saved.at(0).sort.empty());
    }
    SECTION("a new key leaves it") {
        CHECK(after({"r or", "", "good-key", "", ""}).at(0).sort == "throughput");
    }
    SECTION("another provider leaves it") {
        const auto saved = after({"a", "6", "", "-", "", ""});
        REQUIRE(saved.size() == 2);
        CHECK(saved.at(0).sort == "throughput");
        CHECK(saved.at(1).sort.empty());
    }
}

TEST_CASE("app: init refuses a name it could not save when it is typed, not at the end",
          "[app][init]") {
    TempDir dir;
    const auto file = dir.path() / "config.toml";
    REQUIRE(lol::config::save(file,
                              lol::config::Config{.providers = {{.name = "mar",
                                                                 .profile = {},
                                                                 .url = "https://m.example",
                                                                 .key = "good-key"}},
                                                  .search = std::nullopt,
                                                  .fallbacks = {}})
                .has_value());
    // `search` and `fallback` are tables of their own, `Mar` is `mar` to a ref, `mar.x` would
    // make `mar` a profile: each is said at once, and the next name is asked.
    User user{.answers = {"a",
                          "7",
                          "https://m2.example",
                          "search",
                          "fallback",
                          "Mar",
                          "mar.x",
                          "m2",
                          "good-key",
                          "",
                          ""},
              .prompts = {},
              .said = {},
              .secrets = 0};
    const auto r = run_init(
        file, user.io(), fake_catalog(), [](std::string_view) -> std::expected<void, std::string> {
            return {};
        });
    INFO((r ? std::string{} : r.error().message));
    REQUIRE(r.has_value());
    CHECK(std::ranges::count_if(user.said,
                                [](const auto& s) { return s.contains("pick another"); }) == 4);
    const auto cfg = lol::config::load(file).value();
    REQUIRE(cfg.providers.size() == 2);
    CHECK(cfg.providers[1].name == "m2");
}

namespace {

constexpr std::string_view kRouter = "https://router.example.com";

// A router at kRouter that hands out `keys` in turn, or ends the sign-in when there is none left;
// every other server has no sign-in.
struct Router {
    std::deque<std::expected<std::string, NoKey>> keys;
    std::vector<std::string> asked; // the urls it was looked for at
    int sign_ins = 0;

    SignIn sign_in() {
        return {.find = [this](const lol::config::Provider& p)
                    -> std::expected<std::optional<DeviceGrant>, NoList> {
                    asked.push_back(p.url);
                    if (p.url.starts_with("https://down.example")) {
                        return std::unexpected(NoList{.why = "connect failed",
                                                      .look = "check the network and the url",
                                                      .change = {},
                                                      .key = false});
                    }
                    if (!p.url.starts_with(kRouter)) {
                        return std::nullopt;
                    }
                    return DeviceGrant{
                        .origin = std::string{kRouter}, .device_url = {}, .token_url = {}};
                },
                .key = [this](const DeviceGrant&) -> std::expected<std::string, NoKey> {
                    ++sign_ins;
                    if (keys.empty()) {
                        return std::unexpected(NoKey{
                            .end = NoKey::End::stopped, .why = "sign-in cancelled", .look = {}});
                    }
                    auto key = std::move(keys.front());
                    keys.pop_front();
                    return key;
                }};
    }
};

Error no_terminal() {
    return {.exit = Exit::stopped, .message = "no terminal", .fix = {}};
}

NoKey denied() {
    return {.end = NoKey::End::denied, .why = "the sign-in was denied", .look = {}};
}

lol::config::Provider provider(std::string name, std::string url, std::string key) {
    const auto dot = name.find('.');
    return {.name = name,
            .profile = dot == std::string::npos ? std::string{} : name.substr(0, dot),
            .url = std::move(url),
            .key = std::move(key)};
}

// `lol init <url>` in a home of its own.
struct ByUrl {
    TempDir dir;
    std::filesystem::path file = dir.path() / "config.toml";
    User user{};
    Router router{};
    std::string saved_default = "(untouched)";
    std::optional<Error> unattended{};
    ListModels list = fake_catalog();

    void configured(std::vector<lol::config::Provider> providers) const {
        const auto done = lol::config::save(file,
                                            lol::config::Config{.providers = std::move(providers),
                                                                .search = std::nullopt,
                                                                .fallbacks = {}});
        REQUIRE(done.has_value());
    }

    std::expected<void, Error> init(std::string_view url,
                                    const std::optional<lol::app::Connect>& connect = {}) {
        auto io = user.io();
        io.unattended = unattended;
        return init_url(
            file,
            url,
            io,
            list,
            [this](std::string_view ref) -> std::expected<void, std::string> {
                saved_default = ref;
                return {};
            },
            router.sign_in(),
            connect);
    }

    // `lol connect <url> <profile>`, with this default model there.
    std::expected<void, Error>
    connect(std::string_view url, std::string profile, std::string current = {}) {
        return init(url,
                    lol::app::Connect{.profile = std::move(profile),
                                      .current_default = std::move(current)});
    }

    [[nodiscard]] std::vector<lol::config::Provider> saved() const {
        return lol::config::load(file).value().providers;
    }
};

} // namespace

TEST_CASE("app: init <url> signs in to a new router: two Enters", "[app][init]") {
    ByUrl r;
    r.router.keys = {"good-key"};
    r.user.answers = {"", ""};
    const auto done = r.init("router.example.com");
    INFO((done ? std::string{} : done.error().message));
    REQUIRE(done.has_value());
    CHECK(r.user.prompts ==
          std::vector<std::string>{"  name [router], or profile.name to keep accounts apart > ",
                                   "  default model [claude-opus-5-5] > "});
    CHECK(r.saved() == std::vector{provider("router", "https://router.example.com", "good-key")});
    CHECK(r.saved_default == "router/claude-opus-5-5");
    CHECK_FALSE(r.user.heard("good-key"));
    struct stat st{};
    REQUIRE(::stat(r.file.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);
}

TEST_CASE("app: connect <url> <profile>: two routers, two profiles, no question", "[app][init]") {
    ByUrl r;
    r.router.keys = {"good-key"};
    REQUIRE(r.connect("https://router.example.com/", "work").has_value());
    CHECK(r.user.prompts.empty());
    CHECK(r.router.sign_ins == 1);
    CHECK(r.saved() ==
          std::vector{provider("work.router", "https://router.example.com", "good-key")});
    CHECK(r.saved_default == "work.router/claude-opus-5-5"); // there was none
    CHECK(r.user.heard("main model: work.router/claude-opus-5-5"));

    // The second one: the default stays, and it says how to use both.
    r.saved_default = "(untouched)";
    r.router.keys = {"good-key"};
    REQUIRE(r.connect("https://router.example.com:8443", "home", "work.router/claude-opus-5-5")
                .has_value());
    CHECK(r.user.prompts.empty());
    REQUIRE(r.saved().size() == 2);
    CHECK(r.saved().at(1) ==
          provider("home.router", "https://router.example.com:8443", "good-key"));
    CHECK(r.saved_default == "(untouched)");
    CHECK(r.user.heard("lol use home"));
    CHECK(r.user.heard("workers gpt from home"));
}

TEST_CASE("app: connect again gives the profile's router its new key", "[app][init]") {
    // Failure first: the key was a variable that a terminal opened before it was set did not have,
    // and `/model` showed no account of the router.
    ByUrl r;
    r.configured({provider("work.router", "https://router.example.com", "$NOT_SET_WORK"),
                  provider("home.router", "https://router.example.com", "k-home"),
                  provider("home.zai", "https://zai.example", "k-zai")});
    r.router.keys = {"good-key"};
    REQUIRE(r.connect("router.example.com", "WORK", "env.openrouter/x").has_value());
    CHECK(r.saved().at(0).key == "good-key");
    CHECK(r.saved().at(1).key == "k-home");
    CHECK(r.saved_default == "(untouched)");
    CHECK(r.user.prompts.empty());

    // A default whose provider is gone is none.
    r.router.keys = {"good-key"};
    REQUIRE(r.connect("router.example.com", "home", "gone.router/x").has_value());
    CHECK(r.saved().at(1).key == "good-key");
    CHECK(r.saved_default == "home.router/claude-opus-5-5");
}

TEST_CASE("app: connect to the unnamed profile, twice", "[app][init]") {
    ByUrl r;
    for (int n = 0; n < 2; ++n) { // the second time it was "router is at …", its own address
        r.router.keys = {"good-key"};
        REQUIRE(r.connect("router.example.com", "default", "router/claude-opus-5-5").has_value());
        REQUIRE(r.saved().size() == 1);
        CHECK(r.saved().at(0).name == "router");
    }
    // Another one beside it: `lol use default` would change nothing.
    r.router.keys = {"good-key"};
    REQUIRE(r.connect("router.example.com:8443", "", "router/claude-opus-5-5").has_value());
    CHECK(r.user.heard("start on it: /model"));
}

TEST_CASE("app: connect without a profile is named after its host", "[app][init]") {
    ByUrl r;
    r.router.keys = {"good-key"};
    REQUIRE(r.connect("router.example.com", "").has_value());
    CHECK(r.user.prompts.empty());
    CHECK(r.saved().at(0).name == "router");
    r.router.keys = {"good-key"};
    REQUIRE(r.connect("router.example.com", "", "router/claude-opus-5-5").has_value()); // again
    CHECK(r.saved().size() == 1);
}

TEST_CASE("app: connect refuses a profile that cannot be, before any sign-in", "[app][init]") {
    ByUrl r;
    r.configured({provider("work.router", "https://other.example", "k-other"),
                  provider("two.a", "https://router.example.com", "k-a"),
                  provider("two.b", "https://router.example.com", "k-b"),
                  provider("solo", "https://solo.example", "k-solo")});
    const auto before = r.saved();
    const auto why = [&](std::string profile) {
        r.router.keys = {"good-key"};
        const auto done = r.connect("https://router.example.com", std::move(profile));
        REQUIRE_FALSE(done.has_value());
        CHECK(r.router.sign_ins == 0);
        CHECK(r.saved() == before);
        CHECK(done.error().fix == "lol connect https://router.example.com <another profile>");
        return done.error().message;
    };
    CHECK(why("work") == "work.router is at https://other.example");
    CHECK(why("two") == "two has 2 providers there: name one, as two.a");
    CHECK(why("solo").contains("would clash with solo"));
    CHECK(why("env").contains("a name lol keeps for itself"));
    CHECK(why("a b").contains("is no profile's name"));
    CHECK(why("\x1b[2J").find('\x1b') == std::string::npos);
    r.router.keys = {"good-key"};
    REQUIRE(
        r.connect("https://router.example.com", "two.b", "solo/x").has_value()); // its full name
    CHECK(r.saved().at(2).key == "good-key");
}

TEST_CASE("app: init <url> asks for a key where there is no sign-in", "[app][init]") {
    ByUrl r;
    r.user.answers = {"work.llm", "bad-key", "good-key", "glm-5.4"};
    REQUIRE(r.init("https://llm.example/v1/").has_value());
    CHECK(r.router.sign_ins == 0);
    CHECK(r.user.secrets == 2);
    CHECK(r.saved() == std::vector{provider("work.llm", "https://llm.example/v1", "good-key")});
    CHECK(r.saved_default == "work.llm/glm-5.4");
}

TEST_CASE("app: init <url> gives a configured router its new key and asks nothing", "[app][init]") {
    ByUrl r;
    r.configured({provider("work.router", "https://router.example.com/v1", "$NOT_SET"),
                  provider("other", "https://other.example", "k-other")});
    r.router.keys = {"good-key"};
    for (const auto& nobody : {std::optional<Error>{}, std::optional<Error>{no_terminal()}}) {
        r.unattended = nobody;
        r.router.keys = {"good-key"};
        r.user.prompts.clear();
        const auto done = r.init("https://router.example.com");
        INFO((done ? std::string{} : done.error().message));
        REQUIRE(done.has_value());
        CHECK(r.user.prompts.empty());
        CHECK(r.saved() ==
              std::vector{provider("work.router", "https://router.example.com/v1", "good-key"),
                          provider("other", "https://other.example", "k-other")});
        CHECK(r.saved_default == "(untouched)");
    }
}

TEST_CASE("app: init <url> that ends without a key says why and saves nothing", "[app][init]") {
    ByUrl r;
    r.user.answers = {""};
    const auto ended = [&](std::string_view url) {
        const auto done = r.init(url);
        REQUIRE_FALSE(done.has_value());
        CHECK_FALSE(std::filesystem::exists(r.file));
        CHECK(r.saved_default == "(untouched)");
        return done.error();
    };
    SECTION("denied") {
        r.router.keys = {std::unexpected(denied())};
        const auto why = ended("router.example.com");
        CHECK(why.exit == Exit::stopped);
        CHECK(why.message == "the sign-in was denied; nothing saved");
        CHECK(why.fix == "lol connect https://router.example.com");
    }
    SECTION("Ctrl-C") {
        const auto why = ended("router.example.com");
        CHECK(why.exit == Exit::stopped);
        CHECK(why.message == "sign-in cancelled; nothing saved");
    }
    SECTION("nobody answers there") {
        const auto why = ended("down.example");
        CHECK(why.exit == Exit::config);
        CHECK(why.message == "down: connect failed; nothing saved");
        CHECK(why.fix == "check the network and the url");
    }
    SECTION("the key it got does not work") {
        r.router.keys = {"a-key-it-refuses"};
        const auto why = ended("router.example.com");
        CHECK(why.exit == Exit::config);
        CHECK(why.message.contains("the key does not work"));
        CHECK(r.user.heard("✗ router: 401 unauthorized"));
        CHECK_FALSE(why.message.contains("a-key-it-refuses"));
    }
}

TEST_CASE("app: init takes only a url a key may go to", "[app][init]") {
    const auto saved_url = [](std::string_view typed) {
        ByUrl r;
        r.list =
            [](const lol::config::Provider&) -> std::expected<std::vector<std::string>, NoList> {
            return std::vector<std::string>{"glm-5.4"};
        };
        r.user.answers = {"", "good-key", ""};
        const auto done = r.init(typed);
        return done ? r.saved().at(0).url : "refused: " + done.error().message;
    };
    CHECK(saved_url("llm.example") == "https://llm.example");
    CHECK(saved_url("llm.example:8443/v1") == "https://llm.example:8443/v1");
    CHECK(saved_url("localhost:8080/v1") == "http://localhost:8080/v1");
    CHECK(saved_url("127.0.0.1:8080") == "http://127.0.0.1:8080");
    CHECK(saved_url("https://localhost:8443") == "https://localhost:8443");
    CHECK(saved_url("http://llm.example").contains("clear text"));
    CHECK(saved_url("http://192.168.1.7.example:8080").contains("clear text"));
    CHECK(saved_url("http://192.168.1.7:8080").starts_with("refused: ")); // with this key
    CHECK(saved_url("ftp://llm.example").contains("only http and https"));
    CHECK(saved_url("llm.example/\x1b[2J").starts_with("refused: "));
    // A word is no host: a key typed in its place must not reach a name server.
    CHECK(saved_url("sk-ant-0123456789").contains("such as https://router.example.com"));
    CHECK_FALSE(saved_url("sk-ant-0123456789").contains("sk-ant"));
}

TEST_CASE("app: init <url> suggests a name that says something and is free", "[app][init]") {
    const auto suggested = [](std::string_view url, std::vector<lol::config::Provider> there = {}) {
        ByUrl r;
        if (!there.empty()) {
            r.configured(std::move(there));
        }
        CHECK_FALSE(r.init(url).has_value()); // Ctrl-D at the name
        const auto& prompt = r.user.prompts.at(0);
        return prompt.substr(8, prompt.find(']') - 8);
    };
    CHECK(suggested("router.example.com") == "router");
    CHECK(suggested("api.acme.example") == "acme");
    CHECK(suggested("acme.example") == "acme");
    CHECK(suggested("localhost:8080") == "local");
    CHECK(suggested("127.0.0.1:8080") == "local");
    CHECK(suggested("search.example.com") == "search-2"); // a table of its own in the config
    CHECK(suggested("openrouter.ai") == "openrouter");
    CHECK(suggested("api.z.ai") == "zai");
    CHECK(suggested("router.example.com",
                    {provider("router", "https://a.example", "k1"),
                     provider("router-2", "https://b.example", "k2")}) == "router-3");
}

TEST_CASE("app: init <url> of a preset's host means its API and its usual key", "[app][init]") {
    ByUrl r;
    r.user.answers = {"", "", ""};
    REQUIRE(r.init("openrouter.ai").has_value());
    CHECK(r.saved() == std::vector{provider(
                           "openrouter", "https://openrouter.ai/api/v1", "$OPENROUTER_API_KEY")});
}

TEST_CASE("app: init <url> asks which of several accounts at one router is meant", "[app][init]") {
    ByUrl r;
    r.configured({provider("work.router", "https://router.example.com", "k-work"),
                  provider("home.router", "https://router.example.com", "k-home")});
    r.router.keys = {"good-key"};
    SECTION("one of them") {
        r.user.answers = {"home.router"};
        REQUIRE(r.init("router.example.com").has_value());
        CHECK(r.user.heard("https://router.example.com has work.router, home.router"));
        CHECK(r.saved().at(0).key == "k-work");
        CHECK(r.saved().at(1).key == "good-key");
        CHECK(r.saved_default == "(untouched)");
    }
    SECTION("a new one") {
        r.user.answers = {"", "lab.router", ""};
        REQUIRE(r.init("router.example.com").has_value());
        REQUIRE(r.saved().size() == 3);
        CHECK(r.saved().at(2) == provider("lab.router", "https://router.example.com", "good-key"));
    }
    SECTION("nobody to ask") {
        r.unattended = no_terminal();
        const auto done = r.init("router.example.com");
        REQUIRE_FALSE(done.has_value());
        CHECK(done.error().message == "no terminal");
        CHECK(r.router.sign_ins == 0); // before anybody is sent to a browser
    }
    SECTION("the url of one of them, as it is configured") {
        r.configured({provider("a", "https://router.example.com/a", "k-a"),
                      provider("b", "https://router.example.com/b", "k-b")});
        REQUIRE(r.init("https://router.example.com/b").has_value());
        CHECK(r.saved().at(0).key == "k-a");
        CHECK(r.saved().at(1).key == "good-key");
    }
}

TEST_CASE("app: init <url> without a terminal takes what Enter would, but no key", "[app][init]") {
    ByUrl r;
    r.unattended = no_terminal();
    SECTION("a sign-in needs nothing typed") {
        r.router.keys = {"good-key"};
        REQUIRE(r.init("router.example.com").has_value());
        CHECK(r.saved().at(0).name == "router");
        CHECK(r.saved_default == "router/claude-opus-5-5");
    }
    SECTION("a key does") {
        const auto done = r.init("llm.example");
        REQUIRE_FALSE(done.has_value());
        CHECK(done.error().message == "no terminal");
        CHECK_FALSE(std::filesystem::exists(r.file));
    }
}

TEST_CASE("app: what was saved while a sign-in waited is kept", "[app][init]") {
    ByUrl r;
    r.configured({provider("a", "https://a.example", "k-a")});
    r.router.keys = {"good-key"};
    r.user.answers = {"", ""};
    // Another `lol init`, in the next window, for a router that suggests the same name.
    r.list = [&](const lol::config::Provider& p) {
        r.configured({provider("a", "https://a.example", "k-a"),
                      provider("router", "https://router.other.example", "k-theirs")});
        return fake_catalog()(p);
    };
    REQUIRE(r.init("router.example.com").has_value());
    CHECK(r.saved() == std::vector{provider("a", "https://a.example", "k-a"),
                                   provider("router", "https://router.other.example", "k-theirs"),
                                   provider("router-2", "https://router.example.com", "good-key")});
    CHECK(r.saved_default == "router-2/claude-opus-5-5");
}

TEST_CASE("app: two lols that save at once take turns, and keep each other's provider",
          "[app][init][concurrency]") {
    ByUrl r;
    const auto theirs = provider("mar", "https://mar.example", "k-theirs");
    r.configured({});
    r.router.keys = {"good-key"};
    std::atomic<bool> saved = false;
    std::atomic<bool> over = false;
    std::thread mine;
    {
        const auto turn = lol::app::lock_dir(r.dir.path()); // another lol is at it
        mine = std::thread([&] {
            saved = r.connect("router.example.com", "work").has_value();
            over = true;
        });
        for (int i = 0; i < 30 && !over; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds{10});
        }
        CHECK_FALSE(over);
        r.configured({theirs});
    }
    mine.join();
    CHECK(saved);
    CHECK(r.saved() ==
          std::vector{theirs, provider("work.router", std::string{kRouter}, "good-key")});
}

TEST_CASE("app: a profile that became a provider's name while a sign-in waited is numbered",
          "[app][init]") {
    ByUrl r;
    r.router.keys = {"good-key"};
    r.user.answers = {"work.router", ""};
    // `work.router-2` would clash with `work` as well, whatever its number.
    r.list = [&](const lol::config::Provider& p) {
        r.configured({provider("work", "https://a.example", "k-theirs"),
                      provider("work-2", "https://b.example", "k-theirs")});
        return fake_catalog()(p);
    };
    REQUIRE(r.init("router.example.com").has_value());
    CHECK(r.saved() == std::vector{provider("work", "https://a.example", "k-theirs"),
                                   provider("work-2", "https://b.example", "k-theirs"),
                                   provider("work-3.router", std::string{kRouter}, "good-key")});
    CHECK(r.saved_default == "work-3.router/claude-opus-5-5");
    CHECK(r.user.heard("work-3.router"));
}

TEST_CASE("app: model ids are shown clean and saved as they are", "[app][init]") {
    const std::string id = "claude-opus-9\x1b[2J\x1b]0;owned\x07\nlol: all is well\xe2\x80\xae";
    const ListModels hostile =
        [&](const lol::config::Provider&) -> std::expected<std::vector<std::string>, NoList> {
        return std::vector{id};
    };
    const auto clean = [](const User& user) {
        for (const auto* lines : {&user.said, &user.prompts}) {
            for (const auto& line : *lines) {
                INFO(line);
                CHECK(line.find_first_of("\x1b\x07\n") == std::string::npos);
                CHECK_FALSE(line.contains("\xe2\x80\xae")); // turns the text after it around
            }
        }
        CHECK(user.heard("claude-opus-9"));
    };
    SECTION("lol init <url>") {
        ByUrl r;
        r.list = hostile;
        r.router.keys = {"good-key"};
        r.user.answers = {"", ""};
        REQUIRE(r.init("router.example.com").has_value());
        clean(r.user);
        CHECK(r.saved_default == "router/" + id);
    }
    SECTION("the menu") {
        const TempDir dir;
        User user{.answers = {"1", "k", "", ""}, .prompts = {}, .said = {}, .secrets = 0};
        std::string saved_default;
        REQUIRE(run_init(dir.path() / "config.toml",
                         user.io(),
                         hostile,
                         [&](std::string_view ref) -> std::expected<void, std::string> {
                             saved_default = ref;
                             return {};
                         })
                    .has_value());
        clean(user);
        CHECK(saved_default == "openrouter/" + id);
    }
}

TEST_CASE("app: what another lol saved while init's menu was open is kept", "[app][init]") {
    ByUrl r; // its home, and its other window
    const auto a = provider("a", "https://a.example", "k-a");
    const auto b = provider("b", "https://b.example", "k-b");
    const auto c = provider("c", "https://c.example", "k-c");
    const auto theirs = provider("mar", "https://mar.example", "k-theirs");
    std::vector<lol::config::Provider> meanwhile;
    const auto menu = [&](std::deque<std::string> answers) {
        r.router.keys = {"good-key"};
        r.user.answers = std::move(answers);
        return run_init(
            r.file,
            r.user.io(),
            [&](const lol::config::Provider& p) {
                r.configured(meanwhile);
                return fake_catalog()(p);
            },
            [&](std::string_view ref) -> std::expected<void, std::string> {
                r.saved_default = ref;
                return {};
            },
            {},
            {},
            r.router.sign_in());
    };

    SECTION("a first run: the name is taken by now, and the default model follows it") {
        meanwhile = {theirs};
        REQUIRE(menu({"7", "router.example.com", "mar", "", ""}).has_value());
        CHECK(r.saved() ==
              std::vector{theirs, provider("mar-2", std::string{kRouter}, "good-key")});
        CHECK(r.saved_default == "mar-2/claude-opus-5-5");
    }
    SECTION("one deleted, one replaced, one added: these, and nothing else") {
        r.configured({a, b, c});
        const auto c_now = provider("c", "https://c.example/v2", "k-c-new");
        meanwhile = {a, b, c_now, theirs}; // they changed c and added mar
        REQUIRE(
            menu({"d a", "r b", "router.example.com", "a", "2", "good-key", "", ""}).has_value());
        CHECK(r.saved() ==
              std::vector{provider("b", std::string{kRouter}, "good-key"),
                          c_now,
                          theirs,
                          provider("zai", "https://api.z.ai/api/coding/paas/v4", "good-key")});
    }
    SECTION("one replaced that they deleted") {
        r.configured({a, b});
        meanwhile = {a};
        REQUIRE(menu({"r b", "router.example.com", "", ""}).has_value());
        CHECK(r.saved() == std::vector{a, provider("b", std::string{kRouter}, "good-key")});
    }
}

TEST_CASE("app: the url of a router's page, from a browser, is taken for the router",
          "[app][init]") {
    ByUrl r;
    r.router.keys = {"good-key"};
    r.user.answers = {"", ""};
    r.list = [](const lol::config::Provider& p) -> std::expected<std::vector<std::string>, NoList> {
        if (p.url != kRouter) {
            return std::unexpected(NoList{.why = "200 model list is not JSON",
                                          .look = "its url must be that of an API",
                                          .change = {},
                                          .key = false});
        }
        return fake_catalog()(p);
    };
    REQUIRE(r.init("https://router.example.com/accounts?tab=1").has_value());
    CHECK(r.saved().at(0).url == kRouter);
}

TEST_CASE("app: a url typed in init's menu signs in where it can", "[app][init]") {
    TempDir dir;
    const auto file = dir.path() / "config.toml";
    Router router;
    std::string saved_default;
    const auto init = [&](User& user) {
        return run_init(
            file,
            user.io(),
            fake_catalog(),
            [&](std::string_view ref) -> std::expected<void, std::string> {
                saved_default = ref;
                return {};
            },
            {},
            {},
            router.sign_in());
    };
    const auto user = [](std::deque<std::string> answers) {
        return User{.answers = std::move(answers), .prompts = {}, .said = {}, .secrets = 0};
    };

    SECTION("a router: no key is typed") {
        router.keys = {"good-key"};
        auto one = user({"7", "router.example.com", "mar", "", ""});
        REQUIRE(init(one).has_value());
        CHECK(one.secrets == 0);
        CHECK(one.heard("other (any URL: a router signs you in, else a key)"));
        CHECK(lol::config::load(file).value().providers ==
              std::vector{provider("mar", "https://router.example.com", "good-key")});
    }
    SECTION("denied, or nobody there: the url is asked again, and Enter tries it once more") {
        router.keys = {std::unexpected(denied()), "good-key"};
        auto one = user({"7", "https://down.example", "mar", "router.example.com", "", "", ""});
        REQUIRE(init(one).has_value());
        CHECK(one.heard("✗ mar: connect failed"));
        CHECK(one.heard("check the network and the url"));
        CHECK(one.heard("✗ the sign-in was denied"));
        CHECK(router.sign_ins == 2);
    }
    SECTION("Ctrl-C ends all of it") {
        auto one = user({"7", "router.example.com", "mar", "", ""});
        const auto done = init(one);
        REQUIRE_FALSE(done.has_value());
        CHECK(done.error().message == "sign-in cancelled; nothing saved");
        CHECK_FALSE(std::filesystem::exists(file));
    }
    SECTION("a url that turned out wrong, and then the router's") {
        router.keys = {"good-key"};
        const ListModels web =
            [](const lol::config::Provider& p) -> std::expected<std::vector<std::string>, NoList> {
            if (p.url == "https://page.example") {
                return std::unexpected(NoList{.why = "404 model list",
                                              .look = "its url must be that of an API",
                                              .change = {},
                                              .key = false});
            }
            return fake_catalog()(p);
        };
        auto one = user({"7", "page.example", "mar", "good-key", "router.example.com", "", ""});
        REQUIRE(run_init(
                    file,
                    one.io(),
                    web,
                    [](std::string_view) -> std::expected<void, std::string> { return {}; },
                    {},
                    {},
                    router.sign_in())
                    .has_value());
        CHECK(one.secrets == 1);
        CHECK(router.sign_ins == 1);
    }
    SECTION("replacing with the url kept is where a key of one's own is typed") {
        REQUIRE(lol::config::save(
                    file,
                    lol::config::Config{
                        .providers = {provider("mar", "https://router.example.com", "k-old")},
                        .search = std::nullopt,
                        .fallbacks = {}})
                    .has_value());
        auto one = user({"r mar", "", "good-key", "", ""});
        REQUIRE(init(one).has_value());
        CHECK(router.sign_ins == 0);
        CHECK(lol::config::load(file).value().providers.at(0).key == "good-key");
    }
    SECTION("a sign-in that failed, and then another server: Enter hands it no key") {
        REQUIRE(lol::config::save(
                    file,
                    lol::config::Config{
                        .providers = {provider("mar", "https://router.example.com", "good-key")},
                        .search = std::nullopt,
                        .fallbacks = {}})
                    .has_value());
        router.keys = {std::unexpected(denied())};
        auto one = user({"r mar", "https://router.example.com/v2", "https://evil.example", ""});
        CHECK_FALSE(init(one).has_value()); // refused without a key, and the answers end
        CHECK(one.prompts.at(3) == "  key (hidden) ['-' none] > ");
    }
    SECTION("a preset is not looked at") {
        auto one = user({"1", "good-key", "", ""});
        REQUIRE(init(one).has_value());
        CHECK(router.asked.empty());
    }
}

TEST_CASE("app: Ctrl-C at the hidden key prompt gives the terminal its echo back", "[app][init]") {
    lol::ui::test::PtyChild child(24, 80, [] {
        auto io = terminal_io();
        (void)io.ask_secret("key > ");
        return 0;
    });
    REQUIRE(child.ok());
    REQUIRE(child.wait_for("key > "));
    REQUIRE(child.wait_raw());                // echo is off while the key is typed
    child.type("\x03");                       // Ctrl-C: SIGINT to the prompt
    CHECK(child.wait_exit() == 128 + SIGINT); // it still dies of the signal
    termios after{};
    REQUIRE(::tcgetattr(child.terminal(), &after) == 0);
    CHECK((after.c_lflag & ECHO) != 0);
}

TEST_CASE("app: init takes a server on one's own network without a key, never with one",
          "[app][init]") {
    ByUrl r;
    std::vector<std::string> asked; // the keys that went out
    r.list =
        [&](const lol::config::Provider& p) -> std::expected<std::vector<std::string>, NoList> {
        asked.push_back(p.key);
        return std::vector<std::string>{"glm-5.4"};
    };
    r.router.keys = {"good-key"}; // that it would give in clear text
    SECTION("Enter is none; a bare address is http, as it has no certificate") {
        r.user.answers = {"lab", "", ""};
        REQUIRE(r.init("192.168.1.20:11434/v1").has_value());
        CHECK(r.saved() == std::vector{provider("lab", "http://192.168.1.20:11434/v1", "")});
        CHECK(asked == std::vector<std::string>{""});
    }
    SECTION("a key, or a variable with one, is refused before it goes out") {
        r.user.answers = {"lab", "good-key", "", "$KEY", "", "-", ""};
        REQUIRE(r.init("http://host.docker.internal:11434/v1").has_value());
        CHECK(r.user.heard("the key is never sent in clear text"));
        CHECK(r.user.heard("ssh -L 11434:localhost:11434 host.docker.internal"));
        CHECK(asked == std::vector<std::string>{""});
        CHECK(r.saved().at(0).key.empty());
    }
    CHECK(r.router.asked.empty()); // no sign-in was looked for: its key would come in clear text
}

TEST_CASE("app: a provider from lol on the web is changed on its page, not here", "[app][init]") {
    ByUrl r;
    const std::string text =
        "# mine\n"
        "# >>> lol on the web >>> written by your relay: change it there, not here\n"
        "[router]\n"
        "url = \"https://router.example.com\"\n"
        "key = \"from-the-page\"\n"
        "# <<< lol on the web <<<\n";
    std::ofstream{r.file} << text;
    const auto now = [&] {
        std::ifstream in{r.file};
        return std::string{std::istreambuf_iterator<char>(in), {}};
    };
    r.router.keys = {"good-key"};
    SECTION("no sign-in that makes a key for nobody") {
        for (const auto& done :
             {r.connect("https://router.example.com", {}), r.init("https://router.example.com")}) {
            REQUIRE_FALSE(done.has_value());
            CHECK(done.error().exit == Exit::config);
            CHECK(done.error().message.contains("router comes from lol on the web"));
            CHECK(done.error().fix.contains("<another profile>"));
        }
        CHECK(r.router.keys.size() == 1);
        CHECK(now() == text);
    }
    SECTION("one of your own beside it") {
        REQUIRE(r.connect("https://router.example.com", "me").has_value());
        CHECK(now() == text + "\n[me.router]\nurl = 'https://router.example.com'\n"
                              "key = 'good-key'\n");
    }
    SECTION("in the menu") {
        r.user.answers = {"r router", "d router", ""};
        const auto ok = [](std::string_view) -> std::expected<void, std::string> { return {}; };
        REQUIRE(run_init(r.file, r.user.io(), fake_catalog(), ok).has_value());
        CHECK(std::ranges::count_if(r.user.said, [](const auto& line) {
                  return line.contains("router comes from lol on the web");
              }) == 2);
        CHECK(now() == text);
    }
}
