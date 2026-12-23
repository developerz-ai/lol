#include "lol/app/init.hpp"

#include "support/app_fakes.hpp"
#include "ui_pty.hpp"
#include <sys/stat.h>
#include <termios.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <csignal>
#include <deque>
#include <fstream>
#include <iterator>
#include <string>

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
    User user{.answers = {"7", "mar", "https://router.example.com", "bad-key", "good-key", "n", ""},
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
                              "mar",
                              "https://m.example",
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
        User user{.answers = {"openrouter", "", "", "https://other.example/api", ""},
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
            .answers = {std::move(line), "", "", "", ""}, .prompts = {}, .said = {}, .secrets = 0};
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

TEST_CASE("app: init takes no key as keyless when the live check passes", "[app]") {
    TempDir dir;
    const auto file = dir.path() / "config.toml";
    User user{.answers = {"7", "local", "http://localhost:8080/v1", "", "n", ""},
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
    User user{.answers = {"7", "free", "https://gateway.example.com/v1", "", "n", ""},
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
    User user{.answers = {"1", "", "", "", "glm-5.4"}, .prompts = {}, .said = {}, .secrets = 0};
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
    User more{.answers = {"y", "7", "mar", "https://m.example", "good-key", "", ""},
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
    User user{.answers = {"7", "mar", "https://m.example", "good-key", "", ""},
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
                          "mar",
                          "https://m.example",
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
                          "router",
                          "https://r.example",
                          "good-key",
                          "y",
                          "7",
                          "acme",
                          "https://a.example",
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
                          "search",
                          "fallback",
                          "Mar",
                          "mar.x",
                          "m2",
                          "https://m2.example",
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
